/* /img: the images themselves (public: <img src> cannot send an API key).

     GET /img/<id>                            the current original, byte for byte
     GET /img/w_200,h_200,c_fill,f_webp/<id>  transformed on the fly with vipspp (see image/transform.hpp)
     GET /img/v3/<id>   GET /img/v3/w_200/<id>  one exact version (Stage 3.5)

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
struct Caching {
    std::string etag;
    bool pinned = false;  // URL names a version: the bytes can never change
    int maxAge = 300;     // for "latest" URLs
};

void cacheHeaders(express::Res &res, const Caching &c) {
    res.set("ETag", c.etag);
    res.set("Cache-Control", c.pinned ? std::string("public, max-age=31536000, immutable")
                                      : "public, max-age=" + std::to_string(c.maxAge));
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
};

express::Task<> serveOriginal(std::shared_ptr<Ctx> ctx, express::Req req, express::Res res, std::string id,
                              std::optional<int> version) {
    if (!isImageId(id)) throw express::HttpError(404, "Image not found");
    auto svc = ctx->images;
    auto store = ctx->store;
    auto found = co_await express::offload([svc, store, id, version]() -> std::optional<Found> {
        auto rec = svc->resolve(id, version);
        if (!rec) return std::nullopt;
        return Found{*rec, store->localPath(rec->storageKey)};
    });
    if (!found) throw express::HttpError(404, version ? "Image version not found" : "Image not found");

    Caching caching{"\"" + versionTag(found->rec) + "\"", version.has_value(), ctx->maxAge};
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
                                 std::string transforms, std::optional<int> version) {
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

    std::string format = t.format.empty() ? (rec->format == "png" || rec->format == "webp" ? rec->format : "jpeg")
                         : t.format == "auto" ? pickAutoFormat(req.header("accept"), rec->format)
                                              : t.format;
    auto outFormat = vipspp::formatFromString(format);
    if (!outFormat || !vipspp::supports(*outFormat))
        throw express::HttpError(415, "This server cannot produce " + format + " images");
    if (t.format == "auto") res.vary("Accept");

    // the version is part of the fingerprint: v2 and v3 of one id never share a cached result
    std::string fp = cache::TransformCache::fingerprint(t.canonical() + "|v" + std::to_string(rec->version), format);
    Caching caching{"\"" + versionTag(*rec) + "-" + fp.substr(0, 16) + "\"", version.has_value(), ctx->maxAge};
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
    express::Router r;

    // /img/<id>
    r.get("/:id", [ctx](express::Req req, express::Res res) -> express::Task<> {
        co_await serveOriginal(ctx, req, res, req.param("id"), std::nullopt);
    });

    // /img/v3/<id>  or  /img/w_200,f_webp/<id>
    r.get("/:first/:id", [ctx](express::Req req, express::Res res) -> express::Task<> {
        std::string first = req.param("first");
        if (auto v = parseVersionToken(first))
            co_await serveOriginal(ctx, req, res, req.param("id"), v);
        else
            co_await serveTransformed(ctx, req, res, req.param("id"), first, std::nullopt);
    });

    // /img/v3/w_200,f_webp/<id>
    r.get("/:version/:transforms/:id", [ctx](express::Req req, express::Res res) -> express::Task<> {
        auto v = parseVersionToken(req.param("version"));
        if (!v) throw express::HttpError(404, "Not found: expected /img/v<number>/<transformations>/<id>");
        co_await serveTransformed(ctx, req, res, req.param("id"), req.param("transforms"), v);
    });

    return r;
}

}  // namespace imagepp::routes
