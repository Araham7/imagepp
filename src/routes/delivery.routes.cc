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
#include <chrono>
#include <set>

#include "cache/single_flight.hpp"
#include "cache/transform_cache.hpp"
#include "config/config.hpp"
#include "image/render.hpp"
#include "image/transform.hpp"
#include "images/layers.hpp"
#include "images/watermarks.hpp"
#include "image/media.hpp"
#include "routes/ids.hpp"
#include "images/moderation.hpp"
#include "routes/routes.hpp"
#include "security/signing.hpp"

namespace imagepp::routes {

namespace {

struct Found {
    metadata::ImageRecord rec;
    std::optional<std::string> path;  // local file: zero-copy sendFile
};

// counts running transforms; a Slot gives its place back however the request ends
class Slots {
  public:
    explicit Slots(int max) : max_(max) {}
    class Slot {
      public:
        explicit Slot(std::atomic<int> *n) : n_(n) {}
        Slot(Slot &&o) noexcept : n_(o.n_) { o.n_ = nullptr; }
        Slot &operator=(Slot &&o) noexcept {
            if (this != &o) {
                if (n_) n_->fetch_sub(1);
                n_ = o.n_;
                o.n_ = nullptr;
            }
            return *this;
        }
        Slot(const Slot &) = delete;
        Slot &operator=(const Slot &) = delete;
        ~Slot() {
            if (n_) n_->fetch_sub(1);
        }

      private:
        std::atomic<int> *n_;
    };
    std::optional<Slot> tryTake() {
        if (inUse_.fetch_add(1) >= max_) {
            inUse_.fetch_sub(1);
            return std::nullopt;
        }
        return Slot(&inUse_);
    }

  private:
    int max_;
    std::atomic<int> inUse_{0};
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
    auto bytes = co_await express::offload([name, t, outFormat, maxDim] {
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

express::Task<> serveTransformed(std::shared_ptr<Ctx> ctx, express::Req req, express::Res res, std::string id,
                                 std::string transforms, std::optional<int> version, Access access);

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
                                 std::string transforms, std::optional<int> version, Access access) {
    if (!isImageId(id)) throw express::HttpError(404, "Image not found");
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
    std::string fp = cache::TransformCache::versionedFingerprint(t.canonical() + images::layerTag(layerRecs), rec->version, format);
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
    try {
        auto slot = ctx->slots->tryTake();
        auto deadline = std::chrono::steady_clock::now() + ctx->queueTimeout;
        trantor::EventLoop *loop = trantor::EventLoop::getEventLoopOfCurrentThread();
        while (!slot && loop && std::chrono::steady_clock::now() < deadline) {
            co_await drogon::sleepCoro(loop, 0.02);
            slot = ctx->slots->tryTake();
        }
        if (!slot) throw express::HttpError(503, "Server busy, try again").header("Retry-After", "1");

        auto storageKey = rec->storageKey;
        auto out = co_await express::offload([store, cache, storageKey, key, imageId, t, outFormat, maxDim, layerRecs] {
            auto original = store->get(storageKey);
            if (!original) throw express::HttpError(404, "Image not found");
            image::LayerImages layerImages;
            try {
                layerImages = images::loadLayers(*store, layerRecs);
            } catch (const images::LayerError &e) {
                throw express::HttpError(500, e.what());
            }
            auto bytes = std::make_shared<const std::string>(renderHttp(*original, t, *outFormat, maxDim, &layerImages));
            cache->countRender();
            try {
                cache->store(key, imageId, *bytes);
            } catch (const std::exception &e) {
                // a full disk must not break image delivery: serve it, just don't keep it
                std::fprintf(stderr, "⚠️  cache: could not keep %s: %s\n", key.c_str(), e.what());
            }
            return bytes;
        });
        flight->finish(out, nullptr);
        flights->leave(key);
        imageHeaders(res, caching, mime, "MISS");
        res.send(std::string(*out));
    } catch (...) {
        flight->finish(nullptr, std::current_exception());
        flights->leave(key);
        throw;
    }
}

// one /img request, split into its path segments
express::Task<> dispatch(std::shared_ptr<Ctx> ctx, express::Req req, express::Res res, std::vector<std::string> segs) {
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

express::Router delivery(const Services &services) {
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
