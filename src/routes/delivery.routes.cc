/* /img: the images themselves (public: <img src> cannot send an API key).

     GET /img/<id>                            the current original, byte for byte
     GET /img/w_200,h_200,c_fill,f_webp/<id>  transformed on the fly with vipspp (see image/transform.hpp)
     GET /img/v3/<id>   GET /img/v3/w_200/<id>  one exact version (Stage 3.5)
     GET /img/s--<appId>[.<expires>].<mac>--/...  signed URL (Stage 4, security/signing.hpp)

   Stage 4: SIGNED_DELIVERY=transforms makes every transformation need a signature (nobody can make
   the server render sizes you didn't hand out), =all makes every image need one. Images uploaded
   with access=private always do. Private images are sent "Cache-Control: private" (no CDN), and a
   signed link with an expiry is never cached past it.

   Since Stage 3.5 an image can be replaced (new version), so:
     /img/v<n>/...  never changes: Cache-Control immutable, one year (use versionUrl from the API)
     /img/<id>      is "the latest": max-age=DELIVERY_MAX_AGE, then the browser revalidates with the
                    ETag (which contains the version) and gets a cheap 304 if nothing changed.
   Trashed images answer 404 like deleted ones. f_auto picks AVIF / WebP / the original format from
   the browser's Accept header, so it answers with Vary: Accept.

   Stage 10: layers (l_<id>, l_text:...) and automatic watermarks (images/watermarks.hpp). An image
   that a watermark matches is watermarked on every delivery, /img/<id> included (rendered in its own
   format); only a URL signed by an admin app may add fl_no_watermark. Layer images and watermarks are
   part of the cache key, so a new logo version or a changed watermark never serves a stale picture.

   Stage 3: every result is made once and kept in the TransformCache (X-Cache: HIT / MISS).
   Identical requests that arrive together share one render (single-flight). Renders are CPU work on
   a public route: at most TRANSFORM_CONCURRENCY run at once; a request waits up to
   TRANSFORM_QUEUE_TIMEOUT ms for a free slot, then gets 503 + Retry-After.                         */
#include <vipspp/vipspp.hpp>

#include <drogon/utils/coroutine.h>

#include <atomic>
#include <coroutine>
#include <deque>
#include <mutex>
#include <chrono>
#include <set>

#include "cache/single_flight.hpp"
#include "cdn/cdn.hpp"
#include "cache/transform_cache.hpp"
#include "config/config.hpp"
#include "config/pools.hpp"
#include "image/render.hpp"
#include "image/transform.hpp"
#include "images/layers.hpp"
#include "images/watermarks.hpp"
#include "image/media.hpp"
#include "routes/ids.hpp"
#include "images/moderation.hpp"
#include "routes/routes.hpp"
#include "security/signing.hpp"
#include <regex>
#include <filesystem>
#include <cstdio>
#include <cstring>
#include "video/ffmpeg.hpp"
#include "video/jobs.hpp"
#include "video/vtransform.hpp"
#include "video/tracks.hpp"

namespace imagepp::routes {

namespace {

struct Found {
    metadata::ImageRecord rec;
    std::optional<std::string> path;  // local file: zero-copy sendFile
};

// 0.28.0: the render slots are a first-come, first-served line. Before, a waiting request looked for
// a free slot every 20 ms: a slot that came free sat unused for up to 20 ms, and an unlucky request
// could lose every look to newer ones until TRANSFORM_QUEUE_TIMEOUT gave it a 503 (the comparison
// test: 77 renders/s, 9x 503, p95 811 ms). Now the slot goes straight to the oldest waiting request,
// on its own event loop, the moment a render ends.
class Slots : public std::enable_shared_from_this<Slots> {
  public:
    explicit Slots(int max) : max_(max) {}
    class Slot {
      public:
        explicit Slot(std::shared_ptr<Slots> s) : s_(std::move(s)) {}
        Slot(Slot &&o) noexcept : s_(std::move(o.s_)) {}
        Slot &operator=(Slot &&o) noexcept {
            if (this != &o) {
                if (s_) s_->release();
                s_ = std::move(o.s_);
            }
            return *this;
        }
        Slot(const Slot &) = delete;
        Slot &operator=(const Slot &) = delete;
        ~Slot() {
            if (s_) s_->release();
        }

      private:
        std::shared_ptr<Slots> s_;
    };

    std::optional<Slot> tryTake() {
        std::lock_guard<std::mutex> lk(m_);
        if (inUse_ >= max_ || !waiting_.empty()) return std::nullopt;
        inUse_++;
        return Slot(shared_from_this());
    }

    // co_await slots->take(loop, timeout): a slot, or nothing when none came free in time
    struct Waiter {
        trantor::EventLoop *loop = nullptr;
        std::coroutine_handle<> h;
        bool done = false, granted = false;
        trantor::TimerId timer{};
    };
    struct Take {
        std::shared_ptr<Slots> s;
        trantor::EventLoop *loop;
        std::chrono::milliseconds timeout;
        std::shared_ptr<Waiter> w = std::make_shared<Waiter>();
        bool fast = false;
        bool await_ready() {
            std::lock_guard<std::mutex> lk(s->m_);
            if (s->inUse_ < s->max_ && s->waiting_.empty()) {
                s->inUse_++;
                fast = true;
            }
            return fast || !loop || timeout.count() <= 0;
        }
        void await_suspend(std::coroutine_handle<> h) {
            w->loop = loop;
            w->h = h;
            std::lock_guard<std::mutex> lk(s->m_);
            s->waiting_.push_back(w);
            auto weak = std::weak_ptr<Slots>(s);
            auto wp = w;
            // runs on this loop, after await_suspend returned: the lock is free again by then
            w->timer = loop->runAfter(timeout.count() / 1000.0, [weak, wp] {
                if (auto self = weak.lock()) {
                    std::unique_lock<std::mutex> lk2(self->m_);
                    if (wp->done) return;  // granted meanwhile: its resume is already queued
                    wp->done = true;
                    std::erase(self->waiting_, wp);
                }
                wp->h.resume();
            });
        }
        std::optional<Slot> await_resume() {
            if (fast || w->granted) return Slot(s);
            return std::nullopt;
        }
    };
    Take take(trantor::EventLoop *loop, std::chrono::milliseconds timeout) { return Take{shared_from_this(), loop, timeout}; }

  private:
    void release() {
        std::shared_ptr<Waiter> next;
        {
            std::lock_guard<std::mutex> lk(m_);
            if (waiting_.empty()) {
                inUse_--;
                return;
            }
            next = waiting_.front();  // the place goes over as it is: inUse_ stays the same
            waiting_.pop_front();
            next->done = next->granted = true;
        }
        next->loop->queueInLoop([next] {
            next->loop->invalidateTimer(next->timer);
            next->h.resume();
        });
    }

    int max_;
    int inUse_ = 0;
    std::mutex m_;
    std::deque<std::shared_ptr<Waiter>> waiting_;
};

// f_auto: the best format this browser says it accepts
using image::defaultFormatOf;
using image::pickAutoFormat;

// decode, transform, encode (blocking: run inside express::offload)
std::string renderHttp(const std::string &original, const image::Transform &t, vipspp::Format format, int maxDim,
                       const image::LayerImages *layers) {
    try {
        return image::render(original, t, format, maxDim, nullptr, layers);
    } catch (const image::RenderLimitError &e) {
        throw express::HttpError(400, e.what());
    } catch (const image::FeatureUnavailable &e) {
        throw express::HttpError(501, e.what());
    } catch (const vipspp::Error &e) {
        std::string m = e.what();
        if (m.find("timed out") != std::string::npos)
            throw express::HttpError(503, "The image took too long to make (RENDER_TIMEOUT); try a smaller size").header("Retry-After", "5");
        throw express::HttpError(422, std::string("Cannot transform this image: ") + e.what());
    }
}

image::ClientHints hintsOf(const express::Req &req) {
    image::ClientHints h;
    auto num = [](const std::string &v) {
        try {
            return v.empty() ? 0.0 : std::stod(v);
        } catch (const std::exception &) {
            return 0.0;
        }
    };
    std::string w = req.header("sec-ch-width");
    if (w.empty()) w = req.header("width");
    h.width = static_cast<int>(std::clamp(num(w), 0.0, 100000.0));
    std::string d = req.header("sec-ch-dpr");
    if (d.empty()) d = req.header("dpr");
    h.dpr = std::clamp(num(d), 0.0, 10.0);
    return h;
}


// Caching headers go on successful image responses only: an error (404 / 503 ...) must never be
// cached, nor carry an image Content-Type.
// how the request was let in (Stage 4)
struct Access {
    bool isSigned = false;
    std::int64_t expires = 0;  // signed URL valid until (0 = forever)
    unsigned perms = 0;        // the signing app's permissions
};

struct Caching {
    std::string etag;
    bool pinned = false;        // URL names a version: the bytes can never change
    int maxAge = 300;           // for "latest" URLs
    bool privateImage = false;  // only the viewer's browser may keep it, never a shared cache / CDN
    std::int64_t expires = 0;   // signed link end: nobody may keep it longer
};

void cacheHeaders(express::Res &res, const Caching &c) {
    res.set("ETag", c.etag);
    std::int64_t age = c.pinned ? 31536000 : c.maxAge;
    if (c.expires) {
        auto left = c.expires - std::chrono::duration_cast<std::chrono::seconds>(
                                    std::chrono::system_clock::now().time_since_epoch()).count();
        age = std::max<std::int64_t>(0, std::min<std::int64_t>(age, left));
    }
    std::string cc = std::string(c.privateImage ? "private" : "public") + ", max-age=" + std::to_string(age);
    if (c.pinned && !c.expires && !c.privateImage) cc += ", immutable";
    res.set("Cache-Control", cc);
}

void checkPrivate(const metadata::ImageRecord &r, const Access &a) {
    if (r.access == "private" && !a.isSigned)
        throw express::HttpError(401, "Private image: open it through a signed URL (POST /api/v1/sign/url)");
}

// pending / rejected images (Stage 10c) do not exist for the public, cached copies included
bool visible(const metadata::ImageRecord &r, const Access &a) {
    return r.deliverable() || images::mayViewUnapproved(a.isSigned, a.perms);
}
void checkModeration(const metadata::ImageRecord &r, const Access &a) {
    if (!visible(r, a)) throw express::HttpError(404, "Image not found");
}

void notModified(express::Res &res, const Caching &c) {
    cacheHeaders(res, c);
    res.sendStatus(304);
}

void imageHeaders(express::Res &res, const Caching &c, const std::string &mime, const char *xcache = nullptr) {
    cacheHeaders(res, c);
    res.set("Content-Type", mime);
    if (xcache) res.set("X-Cache", xcache);
    if (mime == "application/pdf") {
        // shown in the browser's PDF viewer, never sniffed as something else, and no scripts / forms
        // of the PDF may reach this site (CSP sandbox)
        res.set("Content-Disposition", "inline");
        res.set("X-Content-Type-Options", "nosniff");
        res.set("Content-Security-Policy", "sandbox");
    }
}

std::string versionTag(const metadata::ImageRecord &r) { return r.id + ".v" + std::to_string(r.version); }

// everything the delivery handlers share
struct Ctx {
    std::shared_ptr<storage::Storage> store;
    std::shared_ptr<images::ImageService> images;
    std::shared_ptr<cache::TransformCache> cache;
    std::shared_ptr<cache::SingleFlight> flights;
    std::shared_ptr<Slots> slots;
    int maxDim = 2500;
    int maxAge = 300;
    std::chrono::milliseconds queueTimeout{2000};
    std::shared_ptr<security::Authenticator> auth;
    std::string signedDelivery = "off";
    image::NamedLookup named;  // t_<name> (Stage 5)
    std::shared_ptr<images::Watermarks> watermarks;  // Stage 10 (may be null)
    std::function<bool(const std::string &)> unsignedNamed;  // "t_avatar" alone and allowed without signature
    // Stage 11
    std::shared_ptr<video::MediaJobs> media;  // null: no ffmpeg
    std::shared_ptr<images::Mappings> mappings;  // upload mappings (Stage 8b)
    std::shared_ptr<cdn::Cdn> cdn;               // CDN tags: a mapping URL gets its image's tag once it is known
    std::shared_ptr<metadata::MetadataStore> meta;
    std::string streamSecret;                 // makes streaming folder names unguessable
    int mediaWait = 20;                       // seconds a request waits for a video job
    int maxVideoDim = 4096;                   // largest w_ / h_ of a video result
};

// /img/[tx/]initials:<name>: letters on a colour from the name. A pure function of the URL, so
// cached for a year; not kept in the disk cache (it's tiny and fast to draw).
express::Task<> serveInitials(std::shared_ptr<Ctx> ctx, express::Req req, express::Res res, std::string name,
                              std::string transforms) {
    for (auto &c : name)
        if (c == '_' || c == '+') c = ' ';
    if (name.empty() || name.size() > 100) throw express::HttpError(400, "initials: give a name of 1-100 characters");
    image::Transform t;
    try {
        if (!transforms.empty()) t = image::parseTransform(transforms, ctx->maxDim, ctx->named).resolved(hintsOf(req), ctx->maxDim);
    } catch (const image::TransformError &e) {
        throw express::HttpError(400, std::string("Bad transformation: ") + e.what());
    }
    if (!t.layers.empty()) throw express::HttpError(400, "Bad transformation: initials avatars have no layers");
    if (t.page || t.density || t.animated) throw express::HttpError(400, "Bad transformation: initials avatars have no pages (pg_ / dn_ / fl_animated)");
    std::string format = t.format.empty() ? "png" : t.format == "auto" ? pickAutoFormat(req.header("accept"), "png") : t.format;
    if (t.format == "auto") res.vary("Accept");
    auto outFormat = vipspp::formatFromString(format);
    if (!outFormat || !vipspp::supports(*outFormat)) throw express::HttpError(415, "This server cannot produce " + format + " images");
    std::string fp = cache::TransformCache::fingerprint("initials|" + name + "|" + t.canonical(), format);
    Caching caching{"\"initials-" + fp.substr(0, 20) + "\"", true, ctx->maxAge, false, 0};
    if (req.header("if-none-match") == caching.etag) {
        notModified(res, caching);
        co_return;
    }
    int maxDim = ctx->maxDim;
    auto bytes = co_await express::offload(pools::render(), [name, t, outFormat, maxDim] {
        try {
            return image::renderInitials(name, t, *outFormat, maxDim);
        } catch (const image::RenderLimitError &e) {
            throw express::HttpError(400, e.what());
        } catch (const vipspp::Error &e) {
            throw express::HttpError(422, std::string("Cannot draw initials: ") + e.what());
        }
    });
    imageHeaders(res, caching, vipspp::mimeType(*outFormat));
    res.send(std::move(bytes));
}

// a poster of a video (one frame) or the sound wave of a video / audio, made from the stored file and
// then handed to the image renderer like an uploaded picture (Stage 11)
struct PosterSpec {
    bool waveform = false;
    std::int64_t atMs = 0;
    int width = 800, height = 200;
    std::string color = "4f46e5", background;
    std::string tag() const {
        return waveform ? "|wave=" + std::to_string(width) + "x" + std::to_string(height) + ":" + color + ":" + background
                        : "|frame=" + std::to_string(atMs);
    }
};

// the picture the poster / waveform starts from (PNG), made from the stored video (blocking)
std::string mediaPicture(storage::Storage &store, const metadata::ImageRecord &rec, const PosterSpec &p) {
    auto probe = video::Probe::fromJson(rec.media, rec.format);
    std::shared_ptr<video::TempFile> tmp;
    std::string path;
    if (auto lp = store.localPath(rec.storageKey)) path = *lp;
    else {
        tmp = std::make_shared<video::TempFile>(probe.ext);
        if (!store.getToFile(rec.storageKey, tmp->path())) throw express::HttpError(404, "Image not found");
        path = tmp->path();
    }
    try {
        return p.waveform ? video::waveform(path, probe, p.width, p.height, p.color, p.background) : video::frame(path, probe, p.atMs);
    } catch (const video::MediaError &e) {
        throw express::HttpError(e.status(), e.what());
    }
}

express::Task<> serveTransformed(std::shared_ptr<Ctx> ctx, express::Req req, express::Res res, std::string id,
                                 std::string transforms, std::optional<int> version, Access access,
                                 std::optional<PosterSpec> poster = std::nullopt);
express::Task<> serveMedia(std::shared_ptr<Ctx> ctx, express::Req req, express::Res res, metadata::ImageRecord rec,
                           std::string transforms, bool pinned, Access access);

express::Task<> serveOriginal(std::shared_ptr<Ctx> ctx, express::Req req, express::Res res, std::string id,
                              std::optional<int> version, Access access) {
    if (!isImageId(id)) throw express::HttpError(404, "Image not found");
    auto svc = ctx->images;
    auto store = ctx->store;
    auto found = co_await express::offload([svc, store, id, version]() -> std::optional<Found> {
        auto rec = svc->resolve(id, version);
        if (!rec) return std::nullopt;
        return Found{*rec, store->localPath(rec->storageKey)};
    });
    if (!found) throw express::HttpError(404, version ? "Image version not found" : "Image not found");

    checkModeration(found->rec, access);
    checkPrivate(found->rec, access);
    if (found->rec.isMedia()) {  // Stage 11: range requests, watermarks through ffmpeg
        co_await serveMedia(ctx, req, res, found->rec, "", version.has_value(), access);
        co_return;
    }
    if (ctx->watermarks && !ctx->watermarks->layersFor(found->rec).empty()) {
        // a watermarked image is never sent as it was uploaded
        co_await serveTransformed(ctx, req, res, id, "", version, access);
        co_return;
    }
    Caching caching{"\"" + versionTag(found->rec) + "\"", version.has_value(), ctx->maxAge,
                    found->rec.access == "private" || !found->rec.deliverable(), access.expires};
    if (req.header("if-none-match") == caching.etag) {
        notModified(res, caching);
        co_return;
    }
    if (found->path) {
        imageHeaders(res, caching, found->rec.mime);
        res.sendFile(*found->path);
        co_return;
    }
    auto key = found->rec.storageKey;  // drivers without a local file (S3 later)
    auto bytes = co_await express::offload([store, key] { return store->get(key); });
    if (!bytes) throw express::HttpError(404, "Image not found");
    imageHeaders(res, caching, found->rec.mime);
    res.send(std::move(*bytes));
}

express::Task<> serveTransformed(std::shared_ptr<Ctx> ctx, express::Req req, express::Res res, std::string id,
                                 std::string transforms, std::optional<int> version, Access access, std::optional<PosterSpec> poster) {
    if (!isImageId(id)) throw express::HttpError(404, "Image not found");
    if (!poster) {  // Stage 11: a video / audio has its own transformations
        auto svc0 = ctx->images;
        auto peek = co_await express::offload([svc0, id, version] { return svc0->resolve(id, version); });
        if (peek && peek->isMedia()) {
            checkModeration(*peek, access);
            checkPrivate(*peek, access);
            co_await serveMedia(ctx, req, res, *peek, transforms, version.has_value(), access);
            co_return;
        }
    }
    int maxDim = ctx->maxDim;
    image::Transform parsed, t;
    try {
        if (!transforms.empty()) parsed = image::parseTransform(transforms, maxDim, ctx->named);
        t = parsed.resolved(hintsOf(req), maxDim);
    } catch (const image::TransformError &e) {
        throw express::HttpError(400, std::string("Bad transformation: ") + e.what());
    }
    static_assert(security::Admin == 8u, "mayBypassWatermark checks bit 8");
    if (t.noWatermark && !images::mayBypassWatermark(access.isSigned, access.perms))
        throw express::HttpError(403, "fl_no_watermark works only in a URL signed by an app with the admin permission");
    if (transforms.empty()) t.quality = 90;  // the original, watermarked: keep it close to the upload
    if (parsed.widthAuto) res.vary("Sec-CH-Width"), res.vary("Width");
    if (parsed.dprAuto) res.vary("Sec-CH-DPR"), res.vary("DPR");

    auto svc = ctx->images;
    auto store = ctx->store;
    auto cache = ctx->cache;
    auto rec = co_await express::offload([svc, id, version] { return svc->resolve(id, version); });
    if (rec && !visible(*rec, access)) rec.reset();  // waiting for moderation: as if it were missing
    bool fallback = false;
    if (!rec && !t.defaultImage.empty()) {  // d_<id>: show the default image instead
        auto def = t.defaultImage;
        rec = co_await express::offload([svc, def] { return svc->resolve(def, std::nullopt); });
        if (rec && !visible(*rec, access)) rec.reset();
        fallback = rec.has_value();
    }
    if (!rec) throw express::HttpError(404, version ? "Image version not found" : "Image not found");
    checkPrivate(*rec, access);

    // automatic watermarks of this image (not with fl_no_watermark), drawn after the URL's own layers
    std::set<std::string> trusted;
    if (ctx->watermarks && !t.noWatermark)
        for (auto &l : ctx->watermarks->layersFor(*rec)) {
            if (l.kind == image::LayerKind::Image) trusted.insert(l.imageId);
            t.layers.push_back(std::move(l));
        }
    std::vector<metadata::ImageRecord> layerRecs;
    if (t.hasImageLayers()) {
        bool isSigned = access.isSigned;
        auto tt = t;
        try {
            layerRecs = co_await express::offload([svc, tt, isSigned, trusted] {
                return images::resolveLayers(
                    tt, [svc](const std::string &lid) { return svc->resolve(lid, std::nullopt); }, isSigned, trusted);
            });
        } catch (const images::LayerError &e) {
            // a missing logo of an automatic watermark must not turn into a clean picture
            throw express::HttpError(e.status == 401 ? 401 : (trusted.empty() ? 404 : 500), e.what());
        }
        for (const auto &l : layerRecs)
            if (!trusted.count(l.id) && !visible(l, access))
                throw express::HttpError(404, "Overlay image '" + l.id + "' not found");
    }

    if (rec->format == "pdf" && !image::mediaOptions().allowPdf)
        throw express::HttpError(415, "PDF support is switched off on this server (ALLOW_PDF)");
    if ((t.page || t.density) && !(rec->format == "pdf" || rec->animated()) && !(t.page == 1 && !t.density))
        throw express::HttpError(400, std::string("Bad transformation: ") + (t.density ? "dn_ is for PDFs only" : "pg_ is for animations and PDFs"));
    bool animatedOut = rec->animated() && !t.page;
    std::string basis = image::formatBasis(rec->format, t);
    std::string format = t.format.empty() ? defaultFormatOf(basis)
                         : t.format == "auto" ? pickAutoFormat(req.header("accept"), basis, animatedOut)
                                              : t.format;
    auto outFormat = vipspp::formatFromString(format);
    if (!outFormat || !vipspp::supports(*outFormat))
        throw express::HttpError(415, "This server cannot produce " + format + " images");
    if (t.format == "auto") res.vary("Accept");

    // the version is part of the fingerprint: v2 and v3 of one id never share a cached result
    std::string fp = cache::TransformCache::versionedFingerprint(t.canonical() + images::layerTag(layerRecs) + (poster ? poster->tag() : ""),
                                                                 rec->version, format);
    // a stand-in (d_) may be replaced by the real image any moment: never "immutable"
    Caching caching{"\"" + versionTag(*rec) + "-" + fp.substr(0, 16) + "\"", version.has_value() && !fallback, ctx->maxAge,
                    rec->access == "private" || !rec->deliverable(), access.expires};
    std::string mime = vipspp::mimeType(*outFormat);
    if (req.header("if-none-match") == caching.etag) {
        notModified(res, caching);
        co_return;
    }

    // 1. made before?
    std::string imageId = rec->id;  // the default image's id when d_ stepped in
    std::string key = cache::TransformCache::keyFor(imageId, fp, vipspp::extension(*outFormat));
    if (cache->enabled()) {
        auto hit = co_await express::offload([cache, key, format] { return cache->lookup(key, format); });
        if (hit) {
            imageHeaders(res, caching, mime, "HIT");
            if (hit->path)
                res.sendFile(*hit->path);
            else
                res.send(std::move(hit->bytes));
            co_return;
        }
    }
    cache->countMiss();

    // 2. somebody is making exactly this right now? wait for their result
    auto flights = ctx->flights;
    auto [flight, leader] = flights->join(key);
    if (!leader) {
        cache->countShared();
        auto shared = co_await cache::wait(flight);
        imageHeaders(res, caching, mime, "MISS");
        res.send(std::string(*shared));
        co_return;
    }

    // 3. make it: wait for a free slot (not forever), render, keep it
    bool finished = false;
    try {
        auto slot = co_await ctx->slots->take(trantor::EventLoop::getEventLoopOfCurrentThread(), ctx->queueTimeout);
        if (!slot) throw express::HttpError(503, "Server busy, try again").header("Retry-After", "1");

        auto storageKey = rec->storageKey;
        auto mediaRec = *rec;
        auto out = co_await express::offload(pools::render(), [store, cache, storageKey, t, outFormat, maxDim, layerRecs, poster, mediaRec] {
            std::optional<std::string> original;
            if (poster) original = mediaPicture(*store, mediaRec, *poster);
            else original = store->get(storageKey);
            if (!original) throw express::HttpError(404, "Image not found");
            image::LayerImages layerImages;
            try {
                layerImages = images::loadLayers(*store, layerRecs);
            } catch (const images::LayerError &e) {
                throw express::HttpError(500, e.what());
            }
            auto bytes = std::make_shared<const std::string>(renderHttp(*original, t, *outFormat, maxDim, &layerImages));
            cache->countRender();
            return bytes;
        });
        slot.reset();  // the next render in line starts now, not after this answer is sent
        // 0.28.0: keeping the result (a file + a database row) is quick work: it no longer holds a
        // render thread (about 6% more renders a second in the cache-miss test). The finished flight
        // stays until the result is kept, so a request that comes in meanwhile gets these bytes
        // instead of making them again.
        flight->finish(out, nullptr);
        finished = true;
        if (cache->enabled()) {
            express::pool().post([cache, flights, key, imageId, out] {
                try {
                    cache->store(key, imageId, *out);
                } catch (const std::exception &e) {
                    // a full disk must not break image delivery: serve it, just don't keep it
                    std::fprintf(stderr, "⚠️  cache: could not keep %s: %s\n", key.c_str(), e.what());
                }
                flights->leave(key);
            });
        } else {
            flights->leave(key);
        }
        imageHeaders(res, caching, mime, "MISS");
        res.send(std::string(*out));
    } catch (...) {
        if (!finished) {  // after finish() the flight is already handed on (see above)
            flight->finish(nullptr, std::current_exception());
            flights->leave(key);
        }
        throw;
    }
}


// ---------------------------------------------------------------- Stage 11: video and audio

struct ByteRange {
    std::uint64_t offset = 0, length = 0;
    bool partial = false, bad = false;
    bool asked = false;  // the request named one valid range (also "bytes=0-", which is the whole file)
};

// "bytes=0-499", "bytes=500-", "bytes=-500" (one range; several ranges get the whole file)
ByteRange parseRange(const std::string &h, std::uint64_t size) {
    ByteRange r{0, size, false, false};
    if (h.rfind("bytes=", 0) != 0 || h.find(',') != std::string::npos) return r;
    std::string spec = h.substr(6);
    auto dash = spec.find('-');
    if (dash == std::string::npos) return r;
    std::string a = spec.substr(0, dash), b = spec.substr(dash + 1);
    static const std::regex digits("^[0-9]{1,18}$");
    if ((!a.empty() && !std::regex_match(a, digits)) || (!b.empty() && !std::regex_match(b, digits))) return r;
    if (a.empty()) {
        if (b.empty()) return r;
        std::uint64_t n = std::stoull(b);
        if (n == 0 || size == 0) return ByteRange{0, 0, false, true};
        n = std::min(n, size);
        r.offset = size - n;
        r.length = n;
    } else {
        std::uint64_t from = std::stoull(a);
        if (from >= size) return ByteRange{0, 0, false, true};
        std::uint64_t to = b.empty() ? size - 1 : std::min<std::uint64_t>(std::stoull(b), size - 1);
        if (to < from) return ByteRange{0, 0, false, true};
        r.offset = from;
        r.length = to - from + 1;
    }
    r.partial = !(r.offset == 0 && r.length == size);
    r.asked = true;
    return r;
}

// REMOTE_RANGE_SIZE: the most one answer reads from a storage driver without local files (S3)
std::uint64_t remoteRangeBytes() {
    static const std::uint64_t n = [] {
        try {
            return std::max<std::uint64_t>(64 * 1024, express::parseBytes(config::get().remoteRangeSize));
        } catch (...) {
            return std::uint64_t{8} * 1024 * 1024;
        }
    }();
    return n;
}

// a stored file (local path, or read in ranges from the storage driver), with Range / 206 / 416
express::Task<> sendRanged(express::Req req, express::Res res, Caching caching, std::string mime, std::optional<std::string> path,
                           std::shared_ptr<storage::Storage> store, std::string key, const char *xcache) {
    std::uint64_t size = 0;
    if (path) {
        std::error_code ec;
        size = std::filesystem::file_size(*path, ec);
        if (ec) throw express::HttpError(404, "Not found");
    } else {
        auto st = co_await express::offload([store, key] { return store->stat(key); });
        if (!st) throw express::HttpError(404, "Not found");
        size = st->size;
    }
    cacheHeaders(res, caching);
    res.set("Accept-Ranges", "bytes");
    if (xcache) res.set("X-Cache", xcache);
    std::string ifRange = req.header("if-range");
    auto r = parseRange(ifRange.empty() || ifRange == caching.etag ? req.header("range") : "", size);
    if (r.bad) {
        res.set("Content-Range", "bytes */" + std::to_string(size));
        res.status(416).type("text/plain").send("Range not satisfiable");
        co_return;
    }
    drogon::HttpResponsePtr resp;
    if (path) {
        resp = r.partial ? drogon::HttpResponse::newFileResponse(*path, r.offset, r.length, true, "", drogon::CT_CUSTOM, mime)
                         : drogon::HttpResponse::newFileResponse(*path, "", drogon::CT_CUSTOM, mime);
    } else if (!r.asked && size > remoteRangeBytes() && req.method() == "HEAD") {
        resp = drogon::HttpResponse::newStreamResponse([](char *, std::size_t) -> std::size_t { return 0; }, "", drogon::CT_CUSTOM, mime);
        resp->addHeader("Content-Length", std::to_string(size));
    } else if (!r.asked && size > remoteRangeBytes()) {
        // no Range on a big remote file (a download, curl): through a temporary file, never all in memory
        auto tmp = std::make_shared<video::TempFile>("part");
        bool got = co_await express::offload([store, key, tmp] { return store->getToFile(key, tmp->path()); });
        if (!got) throw express::HttpError(404, "Not found");
        std::FILE *f = std::fopen(tmp->path().c_str(), "rb");
        if (!f) throw express::HttpError(500, "Cannot read the file");
        auto file = std::shared_ptr<std::FILE>(f, [tmp](std::FILE *fp) { std::fclose(fp); });  // tmp lives as long as the file
        resp = drogon::HttpResponse::newStreamResponse(
            [file](char *buf, std::size_t n) mutable -> std::size_t {
                if (!buf || !file) {  // the end, or the client went away
                    file.reset();
                    return 0;
                }
                std::size_t got = std::fread(buf, 1, n, file.get());
                if (got == 0) file.reset();
                return got;
            },
            "", drogon::CT_CUSTOM, mime);
        resp->addHeader("Content-Length", std::to_string(size));
    } else {
        // a remote file is read into memory one part at a time: a range bigger than REMOTE_RANGE_SIZE
        // (browsers start a <video> with "bytes=0-") is answered with its first REMOTE_RANGE_SIZE bytes
        // as 206; the player asks for the rest
        if (r.asked && r.length > remoteRangeBytes()) {
            r.length = remoteRangeBytes();
            r.partial = true;
        }
        auto bytes = co_await express::offload([store, key, r] { return store->getRange(key, r.offset, r.length); });
        if (!bytes) throw express::HttpError(404, "Not found");
        resp = drogon::HttpResponse::newHttpResponse();
        resp->setBody(std::move(*bytes));
        resp->setContentTypeCodeAndCustomString(drogon::CT_CUSTOM, mime);
        if (r.partial)
            resp->addHeader("Content-Range", "bytes " + std::to_string(r.offset) + "-" + std::to_string(r.offset + r.length - 1) + "/" +
                                                 std::to_string(size));
    }
    if (r.partial) resp->setStatusCode(drogon::k206PartialContent);
    res.sendRaw(resp);
}

std::string streamMime(const std::string &name) {
    auto ends = [&](const char *e) { return name.size() >= std::strlen(e) && name.compare(name.size() - std::strlen(e), std::strlen(e), e) == 0; };
    if (ends(".m3u8")) return "application/vnd.apple.mpegurl";
    if (ends(".mpd")) return "application/dash+xml";
    if (ends(".ts")) return "video/mp2t";
    if (ends(".m4s")) return "video/iso.segment";
    if (ends(".mp4")) return "video/mp4";
    return "application/octet-stream";
}

// what a video / audio request turns into: the cache key, and the job that makes it
struct MediaPlan {
    video::VideoTransform vt;
    video::Output out;
    std::string fp, key;
    video::JobSpec spec;
    std::string overlayPng;  // made now, stored at spec.overlayKey before the job runs
    bool picture = false;
};

express::Task<MediaPlan> planMedia(std::shared_ptr<Ctx> ctx, metadata::ImageRecord rec, std::string transforms, Access access) {
    MediaPlan p;
    auto probe = video::Probe::fromJson(rec.media, rec.format);
    try {
        p.vt = video::parseVideoTransform(transforms, probe, ctx->maxVideoDim);
    } catch (const video::VideoTransformError &e) {
        throw express::HttpError(400, std::string("Bad transformation: ") + e.what());
    }
    if (p.vt.noWatermark && !images::mayBypassWatermark(access.isSigned, access.perms))
        throw express::HttpError(403, "fl_no_watermark works only in a URL signed by an app with the admin permission");
    if (p.vt.isPicture()) {
        p.picture = true;
        co_return p;
    }
    p.out = video::outputOf(p.vt, probe);

    // the URL's layers and the automatic watermarks: drawn once on a transparent picture of the
    // frame size, which ffmpeg lays over every frame (streams: the source size, before scaling)
    image::Transform lt;
    std::vector<metadata::ImageRecord> layerRecs;
    if (!p.vt.isAudioOut() && !p.vt.isPeaks()) {  // the waveform's data (0.24.0) has no pictures to mark
        if (!p.vt.layerComponents.empty()) {
            std::string text;
            for (const auto &c : p.vt.layerComponents) text += (text.empty() ? "" : "/") + c;
            try {
                lt = image::parseTransform(text, ctx->maxDim, ctx->named);
            } catch (const image::TransformError &e) {
                throw express::HttpError(400, std::string("Bad transformation: ") + e.what());
            }
        }
        std::set<std::string> trusted;
        if (ctx->watermarks && !p.vt.noWatermark)
            for (auto &l : ctx->watermarks->layersFor(rec)) {
                if (l.kind == image::LayerKind::Image) trusted.insert(l.imageId);
                lt.layers.push_back(std::move(l));
            }
        if (lt.hasImageLayers()) {
            auto svc = ctx->images;
            bool isSigned = access.isSigned;
            try {
                layerRecs = co_await express::offload([svc, lt, isSigned, trusted] {
                    return images::resolveLayers(
                        lt, [svc](const std::string &lid) { return svc->resolve(lid, std::nullopt); }, isSigned, trusted);
                });
            } catch (const images::LayerError &e) {
                throw express::HttpError(e.status == 401 ? 401 : (trusted.empty() ? 404 : 500), e.what());
            }
            for (const auto &l : layerRecs)
                if (!trusted.count(l.id) && !visible(l, access)) throw express::HttpError(404, "Overlay image '" + l.id + "' not found");
        }
    }
    std::string layersText = lt.layers.empty() ? "" : "|layers=" + lt.canonical() + images::layerTag(layerRecs);
    p.fp = cache::TransformCache::versionedFingerprint(p.vt.canonical() + layersText, rec.version, p.out.ext);
    if (p.vt.isStreaming()) {
        std::string token = express::crypto::createHash("sha256").update(ctx->streamSecret + "|" + p.fp).digest("hex").substr(0, 24);
        p.spec.streamPrefix = "derived/" + rec.id + "/" + token;
        p.spec.streamBase = "/img/_s/" + rec.id + "/" + token + "/";
        p.key = p.spec.streamPrefix + (p.vt.streaming == "hls" ? "/master.m3u8" : "/manifest.mpd");
    } else {
        p.key = cache::TransformCache::keyFor(rec.id, p.fp, p.out.ext);
    }
    p.spec.key = p.key;
    p.spec.imageId = rec.id;
    p.spec.version = rec.version;
    p.spec.storageKey = rec.storageKey;
    p.spec.format = rec.format;
    p.spec.media = rec.media;
    p.spec.transformation = transforms;
    if (!lt.layers.empty()) {
        int W = p.vt.isStreaming() ? probe.width / 2 * 2 : p.out.width, H = p.vt.isStreaming() ? probe.height / 2 * 2 : p.out.height;
        auto store = ctx->store;
        auto layers = lt.layers;
        p.overlayPng = co_await express::offload(pools::render(), [store, layerRecs, layers, W, H] {
            image::LayerImages images;
            try {
                images = images::loadLayers(*store, layerRecs);
            } catch (const images::LayerError &e) {
                throw express::HttpError(500, e.what());
            }
            try {
                auto canvas = vipspp::Image::create(W, H, vipspp::Color{0, 0, 0, 0});
                image::drawLayers(canvas, layers, &images);
                return canvas.png().toBuffer();
            } catch (const vipspp::Error &e) {
                throw express::HttpError(422, std::string("Cannot draw the layers: ") + e.what());
            }
        });
        p.spec.overlayKey = "derived/" + rec.id + "/" + p.fp + "-overlay.png";
    }
    co_return p;
}

// 0.27.0: co_await waitForJob(...): back on this loop when the job of `key` ends on this server, or
// after `seconds` at the latest (then the caller asks again: a job on another server of a cluster
// only shows in the shared queue). Before, a request looked every 0.4 s, so a finished transcode
// was noticed ~0.2 s late on average (load test: answers at 1.2 / 1.6 / 2.0 s steps).
struct JobWait {
    std::shared_ptr<video::MediaJobs> jobs;
    std::string key;
    trantor::EventLoop *loop;
    double seconds;
    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> h) {
        struct State {
            std::atomic<bool> fired{false};
            std::coroutine_handle<> h;
            trantor::EventLoop *loop;
            std::uint64_t id = 0;
        };
        auto st = std::make_shared<State>();
        st->h = h;
        st->loop = loop;
        auto fire = [st] {
            if (st->fired.exchange(true)) return;
            st->loop->queueInLoop([h = st->h] { h.resume(); });
        };
        auto id = jobs->whenSettled(key, fire);
        auto j = jobs;
        auto k = key;
        loop->runAfter(seconds, [st, fire, j, k, id] {
            j->forget(k, id);
            fire();
        });
    }
    void await_resume() const noexcept {}
};

// ask for the job (and keep the overlay picture where the worker finds it)
video::MediaJobs::Status requestJob(const std::shared_ptr<Ctx> &ctx, const MediaPlan &p) {
    if (!p.overlayPng.empty() && !ctx->cache->lookupAny(p.spec.overlayKey)) ctx->cache->store(p.spec.overlayKey, p.spec.imageId, p.overlayPng);
    return ctx->media->request(p.spec);
}

// 0.24.0: /img/fl_subtitles[:<track>]/<id>, /img/fl_chapters[,f_json]/<id> - a text track of the file.
// Tracks are not part of a version (they can change without a new upload): a short max-age and an ETag
// from the text, also on /img/v<n>/ URLs.
express::Task<> serveTrack(std::shared_ptr<Ctx> ctx, express::Req req, express::Res res, metadata::ImageRecord rec,
                           video::TrackRequest want, Access access) {
    auto meta = ctx->meta;
    auto id = rec.id;
    auto picked = co_await express::offload([meta, id, want]() -> std::optional<metadata::TrackRecord> {
        if (!meta) return std::nullopt;
        if (!want.chapters && !want.trackId.empty()) {
            auto t = meta->findTrack(id, want.trackId);
            if (t && t->kind == "chapters") return std::nullopt;
            return t;
        }
        auto all = meta->listTracks(id, true);
        std::optional<metadata::TrackRecord> first;
        for (auto &t : all) {
            if ((t.kind == "chapters") != want.chapters) continue;
            if (want.chapters || t.isDefault) return t;
            if (!first) first = t;
        }
        return first;
    });
    if (!picked)
        throw express::HttpError(404, want.chapters ? "This file has no chapters"
                                 : want.trackId.empty() ? "This file has no subtitles"
                                                        : "This file has no subtitles '" + want.trackId + "'");
    std::string body;
    if (want.format == "json") {
        try {
            body = express::stringify(video::chaptersJson(video::parseCaptions(picked->body, video::kMaxChapters)));
        } catch (const video::TrackError &e) {
            throw express::HttpError(500, std::string("The stored chapters can't be read: ") + e.what());
        }
    } else {
        body = picked->body;
    }
    bool privateOrHidden = rec.access == "private" || !rec.deliverable();
    std::string tag = express::crypto::createHash("sha256").update(want.format + "|" + body).digest("hex").substr(0, 20);
    Caching caching{"\"t-" + tag + "\"", false, std::min(ctx->maxAge, 60), privateOrHidden, access.expires};
    if (req.header("if-none-match") == caching.etag) {
        notModified(res, caching);
        co_return;
    }
    cacheHeaders(res, caching);
    if (!picked->lang.empty()) res.set("Content-Language", picked->lang);
    res.type(want.format == "json" ? "application/json" : "text/vtt").send(std::move(body));
}

express::Task<> serveMedia(std::shared_ptr<Ctx> ctx, express::Req req, express::Res res, metadata::ImageRecord rec,
                           std::string transforms, bool pinned, Access access) {
    std::optional<video::TrackRequest> track;
    try {
        track = video::parseTrackRequest(transforms);
    } catch (const video::TrackError &e) {
        throw express::HttpError(400, std::string("Bad transformation: ") + e.what());
    }
    if (track) {
        co_await serveTrack(ctx, req, res, rec, *track, access);
        co_return;
    }
    bool watermarked = ctx->watermarks && !ctx->watermarks->layersFor(rec).empty();
    bool privateOrHidden = rec.access == "private" || !rec.deliverable();
    if (transforms.empty() && !watermarked) {  // the file as it was uploaded (cleaned)
        Caching caching{"\"" + versionTag(rec) + "\"", pinned, ctx->maxAge, privateOrHidden, access.expires};
        if (req.header("if-none-match") == caching.etag) {
            notModified(res, caching);
            co_return;
        }
        auto store = ctx->store;
        auto key = rec.storageKey;
        co_await sendRanged(req, res, caching, rec.mime, store->localPath(key), store, key, nullptr);
        co_return;
    }
    if (!ctx->media) throw express::HttpError(501, "Video and audio transformations need ffmpeg on the server");
    if (transforms.empty()) transforms = "q_90";  // watermarked original: close to the upload
    auto plan = co_await planMedia(ctx, rec, transforms, access);
    if (plan.vt.isSprite()) {  // 0.22.0: the timeline pictures (one sheet) and their WebVTT
        auto probe = video::Probe::fromJson(rec.media, rec.format);
        auto layout = video::spriteLayout(plan.vt, probe);
        res.set("X-Sprite", layout.header());
        res.set("Access-Control-Expose-Headers", "X-Sprite");
        if (plan.vt.format == "vtt") {
            Caching caching{"\"" + versionTag(rec) + "-" + plan.fp.substr(0, 16) + "\"", pinned, ctx->maxAge, privateOrHidden, access.expires};
            if (req.header("if-none-match") == caching.etag) {
                notModified(res, caching);
                co_return;
            }
            // the sheet: this version, the same size / quality; signed (by the server) when the file needs a signature
            std::string sheetTx = "fl_sprite";
            if (plan.vt.width) sheetTx += ",w_" + std::to_string(plan.vt.width);
            if (plan.vt.quality) sheetTx += ",q_" + std::to_string(plan.vt.quality);
            std::string rest = "v" + std::to_string(rec.version) + "/" + sheetTx + "/" + rec.id;
            std::string base = deliveryBase(req);
            std::string url = base + "/img/" + encodePath(rest);
            bool open = !access.isSigned && rec.access != "private" && rec.deliverable() && ctx->signedDelivery == "off";
            if (!open && ctx->auth)
                if (auto secret = ctx->auth->systemSecret())
                    url = base + "/img/" + security::urlToken(security::Authenticator::kSystemSigner, *secret, rest, access.expires) + "/" +
                          encodePath(rest);
            // ask for the sheet now: it is often ready before the player first needs it
            try {
                auto sheet = co_await planMedia(ctx, rec, sheetTx, access);
                co_await express::offload([ctx, sheet] { requestJob(ctx, sheet); });
            } catch (const std::exception &e) {
                std::fprintf(stderr, "⚠️  sprite for %s: %s\n", rec.id.c_str(), e.what());
            }
            cacheHeaders(res, caching);
            res.type("text/vtt").send(video::spriteVtt(layout, probe.durationMs, url));
            co_return;
        }
    }
    if (plan.picture) {
        auto probe = video::Probe::fromJson(rec.media, rec.format);
        PosterSpec ps;
        ps.waveform = plan.vt.waveform;
        ps.atMs = video::posterTimeMs(plan.vt, probe);
        if (ps.waveform) {
            ps.width = plan.vt.width ? std::min(plan.vt.width, 4000) : 800;
            ps.height = plan.vt.height ? std::min(plan.vt.height, 1000) : 200;
            if (!plan.vt.color.empty()) ps.color = plan.vt.color;
            ps.background = plan.vt.background;
        }
        std::string text = plan.vt.imageText;
        if (plan.vt.waveform && text.find("f_") == std::string::npos) text = "f_png" + (text.empty() ? "" : "/" + text);
        co_await serveTransformed(ctx, req, res, rec.id, text, pinned ? std::optional<int>(rec.version) : std::nullopt, access, ps);
        co_return;
    }
    Caching caching{"\"" + versionTag(rec) + "-" + plan.fp.substr(0, 16) + "\"", pinned, ctx->maxAge, privateOrHidden, access.expires};
    if (req.header("if-none-match") == caching.etag) {
        notModified(res, caching);
        co_return;
    }
    auto cache = ctx->cache;
    auto key = plan.key;
    auto hit = co_await express::offload([cache, key] { return cache->lookupAny(key); });
    const char *how = "HIT";
    if (!hit) {
        how = "MISS";
        auto st = co_await express::offload([ctx, plan] { return requestJob(ctx, plan); });
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(ctx->mediaWait);
        trantor::EventLoop *loop = trantor::EventLoop::getEventLoopOfCurrentThread();
        while (st.state == video::MediaJobs::State::Pending && loop && std::chrono::steady_clock::now() < deadline) {
            double left = std::chrono::duration<double>(deadline - std::chrono::steady_clock::now()).count();
            co_await JobWait{ctx->media, plan.spec.key, loop, std::clamp(left, 0.05, 2.0)};
            st = co_await express::offload([ctx, plan] { return requestJob(ctx, plan); });
        }
        if (st.state == video::MediaJobs::State::Failed) throw express::HttpError(422, "This could not be made: " + st.error);
        if (st.state == video::MediaJobs::State::Pending) {
            res.set("Retry-After", "5");
            res.set("Cache-Control", "no-store");
            res.status(202).json(express::obj("status", "processing", "progress", st.progress, "retryAfter", 5, "message",
                                              "The video is being made; ask again in a few seconds"));
            co_return;
        }
        hit = co_await express::offload([cache, key] { return cache->lookupAny(key); });
        if (!hit) throw express::HttpError(500, "The video was made but is missing from the cache");
    }
    std::string mime = plan.vt.isStreaming() ? streamMime(key) : plan.out.mime;
    auto store = ctx->store;
    co_await sendRanged(req, res, caching, mime, hit->path, store, key, how);
}

// /img/_s/<id>/<token>/<file...>: the parts of an HLS / DASH package. The token is secret-derived and
// only reachable through the playlist (which went through every check); the files never change.
express::Task<> serveStreamPart(std::shared_ptr<Ctx> ctx, express::Req req, express::Res res, std::vector<std::string> segs) {
    static const std::regex token("^[0-9a-f]{24}$");
    if (segs.size() < 4 || !isImageId(segs[1]) || !std::regex_match(segs[2], token)) throw express::HttpError(404, "Not found");
    std::string key = "derived/" + segs[1] + "/" + segs[2];
    for (std::size_t i = 3; i < segs.size(); i++) key += "/" + segs[i];
    try {
        storage::validateKey(key);
    } catch (const storage::InvalidKeyError &) {
        throw express::HttpError(404, "Not found");
    }
    auto cache = ctx->cache;
    auto hit = co_await express::offload([cache, key] { return cache->lookupAny(key); });
    if (!hit) throw express::HttpError(404, "Not found");
    Caching caching{"\"" + segs[2] + "-" + segs.back() + "\"", true, ctx->maxAge, false, 0};
    if (req.header("if-none-match") == caching.etag) {
        notModified(res, caching);
        co_return;
    }
    co_await sendRanged(req, res, caching, streamMime(key), hit->path, ctx->store, key, "HIT");
}

// one /img request, split into its path segments
express::Task<> dispatch(std::shared_ptr<Ctx> ctx, express::Req req, express::Res res, std::vector<std::string> segs) {
    if (segs.front() == "_s") {  // parts of a video stream (Stage 11)
        co_await serveStreamPart(ctx, req, res, std::move(segs));
        co_return;
    }
    Access access;
    if (security::looksLikeUrlToken(segs.front())) {
        auto token = security::parseUrlToken(segs.front());
        if (!token) throw express::HttpError(401, "Invalid signature");
        segs.erase(segs.begin());
        if (segs.empty()) throw express::HttpError(404, "Not found");
        std::string rest;
        for (const auto &s : segs) rest += (rest.empty() ? "" : "/") + s;
        auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        auto auth = ctx->auth;
        auto t = *token;
        auto checked = co_await express::offload([auth, t, rest, now] {
            unsigned perms = 0;
            auto c = auth->verifyUrl(t, rest, now, &perms);
            return std::make_pair(c, perms);
        });
        if (checked.first == security::UrlCheck::Expired) throw express::HttpError(401, "This link has expired");
        if (checked.first != security::UrlCheck::Ok) throw express::HttpError(401, "Invalid signature");
        access = Access{true, token->expires, checked.second};
    }
    std::optional<int> version;
    if (segs.size() >= 2) {
        version = parseVersionToken(segs.front());
        if (version) segs.erase(segs.begin());
    }
    // Stage 8b: an upload mapping: [components/]@<mapping>/<path at the origin>
    std::optional<std::pair<std::string, std::string>> mapped;
    for (std::size_t i = 0; i < segs.size(); i++) {
        if (segs[i].size() > 1 && segs[i][0] == '@') {
            if (i + 1 >= segs.size()) throw express::HttpError(404, "Not found");
            std::string path;
            for (std::size_t k = i + 1; k < segs.size(); k++) path += (k > i + 1 ? "/" : "") + segs[k];
            mapped = std::make_pair(segs[i].substr(1), path);
            segs.resize(i);
            segs.push_back("");  // the id goes here once known
            break;
        }
    }
    if (segs.size() > 9 || (version && segs.empty())) throw express::HttpError(404, "Not found");
    // everything between the version and the id: one or more "/"-separated components
    std::string transforms;
    for (std::size_t i = 0; i + 1 < segs.size(); i++) transforms += (i ? "/" : "") + segs[i];
    std::string id = segs.back();

    // SIGNED_DELIVERY=transforms: named transformations marked "unsigned allowed" stay open
    bool openNamed = !transforms.empty() && ctx->unsignedNamed && ctx->unsignedNamed(transforms);
    if (!access.isSigned &&
        (ctx->signedDelivery == "all" || (ctx->signedDelivery == "transforms" && !transforms.empty() && !openNamed)))
        throw express::HttpError(401, ctx->signedDelivery == "all" ? "This server serves signed URLs only"
                                                                   : "Transformations need a signed URL on this server");
    if (mapped) {
        if (!ctx->mappings) throw express::HttpError(404, "Not found");
        auto maps = ctx->mappings;
        auto [name, path] = *mapped;
        auto key = "map:" + name + "/" + path;
        auto [flight, leader] = ctx->flights->join(key);
        if (!leader) {
            auto got = co_await cache::wait(flight);  // another request is fetching the same path
            id = *got;
        } else {
            try {
                auto rec = co_await express::offload([maps, name, path] { return maps->resolve(name, path); });
                id = rec.id;
                flight->finish(std::make_shared<const std::string>(id), nullptr);
                ctx->flights->leave(key);
            } catch (const images::MappingError &e) {
                flight->finish(nullptr, std::make_exception_ptr(express::HttpError(e.status(), e.what())));
                ctx->flights->leave(key);
                throw express::HttpError(e.status(), e.what());
            } catch (...) {
                flight->finish(nullptr, std::current_exception());
                ctx->flights->leave(key);
                throw;
            }
        }
        // the tag middleware saw only the path's last part ("shoe.jpg"): give the answer its image's tag,
        // so purging the image also purges its @mapping URLs at the CDN (0.21.1)
        if (ctx->cdn && ctx->cdn->tagsOn() && isImageId(id)) {
            res.set("Cache-Tag", ctx->cdn->cacheTag(id));
            res.set("Surrogate-Key", ctx->cdn->surrogateKey(id));
            if (ctx->cdn->bunnyTags()) res.set("CDN-Tag", ctx->cdn->bunnyTag(id));
        }
    }
    if (id.rfind("initials:", 0) == 0) {
        if (version) throw express::HttpError(404, "Not found");
        co_await serveInitials(ctx, req, res, id.substr(9), transforms);
    } else if (transforms.empty()) {
        co_await serveOriginal(ctx, req, res, id, version, access);
    } else {
        co_await serveTransformed(ctx, req, res, id, transforms, version, access);
    }
}

}  // namespace

namespace {
std::shared_ptr<Ctx> makeCtx(const Services &services) {
    const auto &c = config::get();
    auto ctx = std::make_shared<Ctx>();
    ctx->store = services.storage;
    ctx->images = services.images;
    ctx->cache = services.cache;
    ctx->flights = std::make_shared<cache::SingleFlight>();
    ctx->slots = std::make_shared<Slots>(c.transformConcurrency);
    ctx->maxDim = c.maxTransformDimension;
    ctx->maxAge = c.deliveryMaxAge;
    ctx->queueTimeout = std::chrono::milliseconds(c.transformQueueTimeoutMs);
    ctx->auth = services.auth;
    if (services.named) {
        auto named = services.named;
        ctx->named = named->lookupFn();
        ctx->unsignedNamed = [named](const std::string &seg) { return named->openWithoutSignature(seg); };
    }
    ctx->signedDelivery = c.signedDelivery;
    ctx->watermarks = services.watermarks;
    ctx->media = services.media;
    ctx->meta = services.metadata;
    ctx->streamSecret = !c.masterSecret.empty() ? c.masterSecret : !c.apiKey.empty() ? c.apiKey : c.dbPath + "|imagepp";
    ctx->mediaWait = c.mediaWait;
    ctx->maxVideoDim = c.maxVideoDimension;
    ctx->mappings = services.mappings;
    ctx->cdn = services.cdn;
    return ctx;
}
}  // namespace

// eager video / audio results (upload presets, POST /api/v1/images/:id/prepare): the jobs are
// started, nothing is waited for. Pictures (posters, waveforms) are made on their first request.
express::Task<express::Json> prepareMedia(const Services &services, metadata::ImageRecord rec, std::vector<std::string> list,
                                          std::string base) {
    express::Json out(::Json::arrayValue);
    auto ctx = makeCtx(services);
    for (const auto &t : list) {
        auto j = express::obj("transformation", t, "url", base + "/img/" + t + "/" + rec.id);
        try {
            if (!ctx->media) throw express::HttpError(501, "Video and audio transformations need ffmpeg on the server");
            auto plan = co_await planMedia(ctx, rec, t, Access{true, 0, 0});
            if (plan.picture) {
                j["status"] = "on request";
            } else {
                auto st = co_await express::offload([ctx, plan] { return requestJob(ctx, plan); });
                j["status"] = st.state == video::MediaJobs::State::Done ? "ready" : st.state == video::MediaJobs::State::Failed ? "failed" : "queued";
                if (!st.error.empty()) j["error"] = st.error;
            }
        } catch (const express::HttpError &e) {
            j["status"] = "failed";
            j["error"] = e.what();
        }
        out.append(j);
    }
    co_return out;
}

express::Router delivery(const Services &services) {
    auto ctx = makeCtx(services);
    express::Router r;

    // /img/[s--signature--/][v<n>/][component/...]<id>: 1 to 11 path segments
    static const char *const names[] = {"a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k"};
    std::string path;
    for (const char *n : names) {
        path += std::string("/:") + n;
        r.get(path, [ctx](express::Req req, express::Res res) -> express::Task<> {
            std::vector<std::string> segs;
            for (const char *k : names) {
                std::string v = req.param(k);
                if (!v.empty()) segs.push_back(v);
            }
            co_await dispatch(ctx, req, res, std::move(segs));
        });
    }

    return r;
}

}  // namespace imagepp::routes
