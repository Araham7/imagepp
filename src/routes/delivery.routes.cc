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

   Stage 3: every result is made once and kept in the TransformCache (X-Cache: HIT / MISS).
   Identical requests that arrive together share one render (single-flight). Renders are CPU work on
   a public route: at most TRANSFORM_CONCURRENCY run at once; a request waits up to
   TRANSFORM_QUEUE_TIMEOUT ms for a free slot, then gets 503 + Retry-After.                         */
#include <vipspp/vipspp.hpp>

#include <drogon/utils/coroutine.h>

#include <atomic>
#include <chrono>

#include "cache/single_flight.hpp"
#include "cache/transform_cache.hpp"
#include "config/config.hpp"
#include "image/transform.hpp"
#include "routes/ids.hpp"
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
std::string pickAutoFormat(const std::string &accept, const std::string &original) {
    if (accept.find("image/avif") != std::string::npos && vipspp::supports(vipspp::Format::Avif)) return "avif";
    if (accept.find("image/webp") != std::string::npos) return "webp";
    return original == "png" || original == "webp" || original == "jpeg" ? original : "jpeg";
}

vipspp::ResizeOptions resizeOptions(image::Crop c) {
    switch (c) {
        case image::Crop::Fill: return {.fit = vipspp::Fit::Cover};
        case image::Crop::Thumb: return {.fit = vipspp::Fit::Cover, .position = vipspp::Position::Attention};
        case image::Crop::Fit: return {.fit = vipspp::Fit::Inside};
        case image::Crop::Scale: break;
    }
    return {.fit = vipspp::Fit::Fill};
}

// decode, transform, encode (blocking: run inside express::offload)
std::string render(const std::string &original, const image::Transform &t, vipspp::Format format, int maxDim) {
    try {
        auto img = vipspp::Image::load(original);
        if (t.resizes()) img.resize(t.width, t.height, resizeOptions(t.crop));
        // w_ alone on a very tall image (or h_ on a very wide one) can still blow up
        if (img.width() > maxDim || img.height() > maxDim)
            throw express::HttpError(400, "Result would be " + std::to_string(img.width()) + "x" + std::to_string(img.height()) +
                                              "; the limit is " + std::to_string(maxDim) + " per side");
        img.toFormat(format, t.quality);
        return img.toBuffer();
    } catch (const vipspp::Error &e) {
        throw express::HttpError(422, std::string("Cannot transform this image: ") + e.what());
    }
}

// Caching headers go on successful image responses only: an error (404 / 503 ...) must never be
// cached, nor carry an image Content-Type.
// how the request was let in (Stage 4)
struct Access {
    bool isSigned = false;
    std::int64_t expires = 0;  // signed URL valid until (0 = forever)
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

void notModified(express::Res &res, const Caching &c) {
    cacheHeaders(res, c);
    res.sendStatus(304);
}

void imageHeaders(express::Res &res, const Caching &c, const std::string &mime, const char *xcache = nullptr) {
    cacheHeaders(res, c);
    res.set("Content-Type", mime);
    if (xcache) res.set("X-Cache", xcache);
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
};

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

    checkPrivate(found->rec, access);
    Caching caching{"\"" + versionTag(found->rec) + "\"", version.has_value(), ctx->maxAge,
                    found->rec.access == "private", access.expires};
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
    image::Transform t;
    try {
        t = image::parseTransform(transforms, maxDim);
    } catch (const image::TransformError &e) {
        throw express::HttpError(400, std::string("Bad transformation: ") + e.what());
    }

    auto svc = ctx->images;
    auto store = ctx->store;
    auto cache = ctx->cache;
    auto rec = co_await express::offload([svc, id, version] { return svc->resolve(id, version); });
    if (!rec) throw express::HttpError(404, version ? "Image version not found" : "Image not found");
    checkPrivate(*rec, access);

    std::string format = t.format.empty() ? (rec->format == "png" || rec->format == "webp" ? rec->format : "jpeg")
                         : t.format == "auto" ? pickAutoFormat(req.header("accept"), rec->format)
                                              : t.format;
    auto outFormat = vipspp::formatFromString(format);
    if (!outFormat || !vipspp::supports(*outFormat))
        throw express::HttpError(415, "This server cannot produce " + format + " images");
    if (t.format == "auto") res.vary("Accept");

    // the version is part of the fingerprint: v2 and v3 of one id never share a cached result
    std::string fp = cache::TransformCache::fingerprint(t.canonical() + "|v" + std::to_string(rec->version), format);
    Caching caching{"\"" + versionTag(*rec) + "-" + fp.substr(0, 16) + "\"", version.has_value(), ctx->maxAge,
                    rec->access == "private", access.expires};
    std::string mime = vipspp::mimeType(*outFormat);
    if (req.header("if-none-match") == caching.etag) {
        notModified(res, caching);
        co_return;
    }

    // 1. made before?
    std::string key = cache::TransformCache::keyFor(id, fp, vipspp::extension(*outFormat));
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
        auto out = co_await express::offload([store, cache, storageKey, key, id, t, outFormat, maxDim] {
            auto original = store->get(storageKey);
            if (!original) throw express::HttpError(404, "Image not found");
            auto bytes = std::make_shared<const std::string>(render(*original, t, *outFormat, maxDim));
            cache->countRender();
            try {
                cache->store(key, id, *bytes);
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
        auto check = co_await express::offload([auth, t, rest, now] { return auth->verifyUrl(t, rest, now); });
        if (check == security::UrlCheck::Expired) throw express::HttpError(401, "This link has expired");
        if (check != security::UrlCheck::Ok) throw express::HttpError(401, "Invalid signature");
        access = Access{true, token->expires};
    }
    std::optional<int> version;
    if (segs.size() >= 2) {
        version = parseVersionToken(segs.front());
        if (version) segs.erase(segs.begin());
    }
    if (segs.size() > 2 || (version && segs.empty())) throw express::HttpError(404, "Not found");
    std::string transforms = segs.size() == 2 ? segs[0] : "";
    std::string id = segs.back();

    if (!access.isSigned && (ctx->signedDelivery == "all" || (ctx->signedDelivery == "transforms" && !transforms.empty())))
        throw express::HttpError(401, ctx->signedDelivery == "all" ? "This server serves signed URLs only"
                                                                   : "Transformations need a signed URL on this server");
    if (transforms.empty())
        co_await serveOriginal(ctx, req, res, id, version, access);
    else
        co_await serveTransformed(ctx, req, res, id, transforms, version, access);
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
    ctx->signedDelivery = c.signedDelivery;
    express::Router r;

    // /img/[s--signature--/][v<n>/][transformation/]<id>: 1 to 4 path segments
    for (const char *path : {"/:a", "/:a/:b", "/:a/:b/:c", "/:a/:b/:c/:d"}) {
        r.get(path, [ctx](express::Req req, express::Res res) -> express::Task<> {
            std::vector<std::string> segs;
            for (const char *k : {"a", "b", "c", "d"}) {
                std::string v = req.param(k);
                if (!v.empty()) segs.push_back(v);
            }
            co_await dispatch(ctx, req, res, std::move(segs));
        });
    }

    return r;
}

}  // namespace imagepp::routes
