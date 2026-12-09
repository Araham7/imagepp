/* /img: the images themselves (public: <img src> cannot send an API key).

     GET /img/<id>                          the original, byte for byte
     GET /img/w_200,h_200,c_fill,f_webp/<id>  transformed on the fly with vipspp (see image/transform.hpp)

   Both are cacheable forever (Cache-Control: immutable): an id never changes its bytes, and the same
   transformation of it always gives the same result. f_auto picks AVIF / WebP / the original format
   from the browser's Accept header, so it answers with Vary: Accept.

   Transforms cost CPU, and this route is public: TRANSFORM_CONCURRENCY caps how many run at once
   (more -> 503 + Retry-After). Stage 3 adds a disk cache so each result is only made once.        */
#include <vipspp/vipspp.hpp>

#include <atomic>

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
        Slot(const Slot &) = delete;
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

// short, stable fingerprint of the transformation for the ETag (FNV-1a, 64 bit)
std::string fingerprint(const std::string &text) {
    std::uint64_t h = 1469598103934665603ull;
    for (unsigned char ch : text) {
        h ^= ch;
        h *= 1099511628211ull;
    }
    static const char *hex = "0123456789abcdef";
    std::string out;
    for (int i = 60; i >= 0; i -= 4) out += hex[(h >> i) & 0xF];
    return out;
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

void cacheHeaders(express::Res &res, const std::string &etag) {
    res.set("ETag", etag);
    res.set("Cache-Control", "public, max-age=31536000, immutable");
}

}  // namespace

express::Router delivery(const Services &services) {
    auto store = services.storage;
    auto meta = services.metadata;
    const auto &c = config::get();
    int maxDim = c.maxTransformDimension;
    auto slots = std::make_shared<Slots>(c.transformConcurrency);
    express::Router r;

    // ---- original
    r.get("/:id", [store, meta](express::Req req, express::Res res) -> express::Task<> {
        std::string id = req.param("id");
        if (!isImageId(id)) throw express::HttpError(404, "Image not found");
        auto found = co_await express::offload([store, meta, id]() -> std::optional<Found> {
            auto rec = meta->find(id);
            if (!rec) return std::nullopt;
            return Found{*rec, store->localPath(rec->storageKey)};
        });
        if (!found) throw express::HttpError(404, "Image not found");

        std::string etag = "\"" + id + "\"";
        cacheHeaders(res, etag);
        if (req.header("if-none-match") == etag) {
            res.sendStatus(304);
            co_return;
        }
        res.set("Content-Type", found->rec.mime);
        if (found->path) {
            res.sendFile(*found->path);
            co_return;
        }
        auto key = found->rec.storageKey;  // drivers without a local file (S3 later)
        auto bytes = co_await express::offload([store, key] { return store->get(key); });
        if (!bytes) throw express::HttpError(404, "Image not found");
        res.send(std::move(*bytes));
    });

    // ---- transformed
    r.get("/:transforms/:id", [store, meta, maxDim, slots](express::Req req, express::Res res) -> express::Task<> {
        std::string id = req.param("id");
        if (!isImageId(id)) throw express::HttpError(404, "Image not found");
        image::Transform t;
        try {
            t = image::parseTransform(req.param("transforms"), maxDim);
        } catch (const image::TransformError &e) {
            throw express::HttpError(400, std::string("Bad transformation: ") + e.what());
        }

        auto rec = co_await express::offload([meta, id] { return meta->find(id); });
        if (!rec) throw express::HttpError(404, "Image not found");

        std::string format = t.format.empty() ? (rec->format == "png" || rec->format == "webp" ? rec->format : "jpeg")
                             : t.format == "auto" ? pickAutoFormat(req.header("accept"), rec->format)
                                                  : t.format;
        auto outFormat = vipspp::formatFromString(format);
        if (!outFormat || !vipspp::supports(*outFormat))
            throw express::HttpError(415, "This server cannot produce " + format + " images");
        if (t.format == "auto") res.vary("Accept");

        std::string etag = "\"" + id + "-" + fingerprint(t.canonical() + "|" + format) + "\"";
        cacheHeaders(res, etag);
        if (req.header("if-none-match") == etag) {
            res.sendStatus(304);
            co_return;
        }

        auto slot = slots->tryTake();
        if (!slot) throw express::HttpError(503, "Server busy, try again").header("Retry-After", "1");

        auto key = rec->storageKey;
        std::string out = co_await express::offload([store, key, t, outFormat, maxDim] {
            auto bytes = store->get(key);
            if (!bytes) throw express::HttpError(404, "Image not found");
            try {
                auto img = vipspp::Image::load(*bytes);
                if (t.resizes()) img.resize(t.width, t.height, resizeOptions(t.crop));
                // w_ alone on a very tall image (or h_ on a very wide one) can still blow up
                if (img.width() > maxDim || img.height() > maxDim)
                    throw express::HttpError(400, "Result would be " + std::to_string(img.width()) + "x" +
                                                      std::to_string(img.height()) + "; the limit is " +
                                                      std::to_string(maxDim) + " per side");
                img.toFormat(*outFormat, t.quality);
                return img.toBuffer();
            } catch (const vipspp::Error &e) {
                throw express::HttpError(422, std::string("Cannot transform this image: ") + e.what());
            }
        });
        res.set("Content-Type", vipspp::mimeType(*outFormat));
        res.send(std::move(out));
    });

    return r;
}

}  // namespace imagepp::routes
