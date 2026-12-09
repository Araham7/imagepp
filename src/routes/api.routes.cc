/* /api/v1: the management API.
     POST   /api/v1/upload        multipart field "file"  -> 201 {id, url, format, width, height, bytes, ...}
     GET    /api/v1/images        ?limit=20&offset=0       -> {total, count, images: [...]}
     GET    /api/v1/images/:id                             -> {id, url, ...}            404 if unknown
     DELETE /api/v1/images/:id                             -> 204                      404 if unknown
     DELETE /api/v1/images/:id/cache                       -> 200 {removed}  this image's cached transforms
     DELETE /api/v1/cache                                  -> 200 {removed}  every cached transform
     GET    /api/v1/cache/stats                            -> {entries, bytes, hitRate, ...}
   Every route needs the admin key (Authorization: Bearer <API_KEY>) and is rate limited per IP.
   Stage 4 replaces the single key with per-app keys and signed uploads.                              */
#include <chrono>

#include "config/config.hpp"
#include "image/image_info.hpp"
#include "routes/ids.hpp"
#include "middlewares/api_key.middleware.hpp"
#include "routes/routes.hpp"

namespace imagepp::routes {

namespace {

std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// the uploader's file name is only shown back, never used as a path: keep it short and printable
std::string cleanName(const std::string &name) {
    std::string out;
    for (unsigned char ch : name)
        if (ch >= 0x20 && ch != 0x7F) out += static_cast<char>(ch);
    if (out.size() > 200) out.resize(200);
    return out;
}

}  // namespace

express::Json imageJson(const metadata::ImageRecord &r, const express::Req &req) {
    std::string base = config::get().publicUrl;
    if (base.empty()) base = req.protocol() + "://" + req.header("host");
    return express::obj("id", r.id, "url", base + "/img/" + r.id, "format", r.format, "mime", r.mime, "width", r.width,
                        "height", r.height, "bytes", static_cast<int64_t>(r.bytes), "originalName", r.originalName,
                        "createdAt", static_cast<int64_t>(r.createdAt));
}

express::Router api(const Services &services) {
    auto store = services.storage;
    auto meta = services.metadata;
    auto cache = services.cache;
    const auto &c = config::get();
    express::Router r;

    // every /api/v1 request: per-IP rate limit first (also slows down key guessing), then the API key
    const long long fifteenMinutes = 15 * 60 * 1000;
    r.use(express::rateLimit({.windowMs = fifteenMinutes, .limit = c.apiRateLimit}));
    r.use(middlewares::requireApiKey(c.apiKey));
    auto uploadLimit = express::rateLimit(
        {.windowMs = fifteenMinutes, .limit = c.uploadRateLimit, .message = "Too many uploads, try again later"});

    // memory storage: the bytes go to our Storage, not to a temp folder
    auto upload = express::upload({.memory = true, .limits = {.fileSize = c.maxUploadSize, .files = 1, .fields = 20}});
    int maxDim = c.maxDimension;

    r.post("/upload", uploadLimit, upload.single("file"), [store, meta, maxDim](express::Req req, express::Res res) -> express::Task<> {
        const express::UploadedFile *f = express::file(req, "file");
        if (!f) throw express::HttpError(400, "Send the image as multipart/form-data in the 'file' field");

        // trust the bytes, not the file name or Content-Type
        auto info = image::detect(f->buffer);
        if (!info) throw express::HttpError(415, "Unsupported file: only JPEG, PNG and WebP images are accepted");
        if (info->width > maxDim || info->height > maxDim)
            throw express::HttpError(422, "Image is " + std::to_string(info->width) + "x" + std::to_string(info->height) +
                                              "; the limit is " + std::to_string(maxDim) + "x" + std::to_string(maxDim));

        metadata::ImageRecord rec;
        rec.id = newImageId();
        rec.format = info->name;
        rec.mime = info->mime;
        rec.width = info->width;
        rec.height = info->height;
        rec.bytes = f->buffer.size();
        rec.storageKey = "originals/" + rec.id + "." + info->ext;
        rec.originalName = cleanName(f->originalname);
        rec.createdAt = nowSeconds();

        auto bytes = std::make_shared<std::string>(f->buffer);  // owned copy: safe across co_await
        co_await express::offload([store, meta, rec, bytes] {
            store->put(rec.storageKey, *bytes);  // bytes first, then the row: a row never points at nothing
            try {
                meta->insert(rec);
            } catch (...) {
                store->remove(rec.storageKey);
                throw;
            }
        });
        res.status(201).json(imageJson(rec, req));
    });

    r.get("/images", [meta](express::Req req, express::Res res) -> express::Task<> {
        int limit = std::clamp(std::atoi(req.query("limit", "20").c_str()), 1, 100);
        int offset = std::max(0, std::atoi(req.query("offset", "0").c_str()));
        auto [rows, total] = co_await express::offload([meta, limit, offset] {
            return std::make_pair(meta->list(limit, offset), meta->count());
        });
        express::Json list(::Json::arrayValue);
        for (const auto &row : rows) list.append(imageJson(row, req));
        res.json(express::obj("total", static_cast<int64_t>(total), "count", static_cast<int64_t>(rows.size()), "limit",
                              limit, "offset", offset, "images", list));
    });

    r.get("/images/:id", [meta](express::Req req, express::Res res) -> express::Task<> {
        std::string id = req.param("id");
        if (!isImageId(id)) throw express::HttpError(404, "Image not found");
        auto rec = co_await express::offload([meta, id] { return meta->find(id); });
        if (!rec) throw express::HttpError(404, "Image not found");
        res.json(imageJson(*rec, req));
    });

    r.del("/images/:id", [store, meta, cache](express::Req req, express::Res res) -> express::Task<> {
        std::string id = req.param("id");
        if (!isImageId(id)) throw express::HttpError(404, "Image not found");
        bool found = co_await express::offload([store, meta, cache, id] {
            auto rec = meta->find(id);
            if (!rec) return false;
            meta->remove(id);  // row first: from now on nobody gets a link to it (derived rows go with it)
            store->remove(rec->storageKey);
            cache->purgeImage(id);  // and every resized copy
            return true;
        });
        if (!found) throw express::HttpError(404, "Image not found");
        res.sendStatus(204);
    });

    r.del("/images/:id/cache", [meta, cache](express::Req req, express::Res res) -> express::Task<> {
        std::string id = req.param("id");
        if (!isImageId(id)) throw express::HttpError(404, "Image not found");
        auto removed = co_await express::offload([meta, cache, id]() -> std::optional<std::int64_t> {
            if (!meta->find(id)) return std::nullopt;
            return cache->purgeImage(id);
        });
        if (!removed) throw express::HttpError(404, "Image not found");
        res.json(express::obj("removed", static_cast<int64_t>(*removed)));
    });

    r.del("/cache", [cache](express::Req, express::Res res) -> express::Task<> {
        auto removed = co_await express::offload([cache] { return cache->purgeAll(); });
        res.json(express::obj("removed", static_cast<int64_t>(removed)));
    });

    r.get("/cache/stats", [cache](express::Req, express::Res res) -> express::Task<> {
        auto s = co_await express::offload([cache] { return cache->stats(); });
        res.json(cacheJson(s));
    });

    return r;
}

express::Json cacheJson(const cache::CacheStats &s) {
    return express::obj("enabled", s.enabled, "entries", static_cast<int64_t>(s.entries), "bytes", static_cast<int64_t>(s.bytes),
                        "maxBytes", static_cast<uint64_t>(s.maxBytes), "hits", static_cast<uint64_t>(s.hits), "misses",
                        static_cast<uint64_t>(s.misses), "renders", static_cast<uint64_t>(s.renders), "shared",
                        static_cast<uint64_t>(s.shared), "hitRate", s.hitRate);
}

}  // namespace imagepp::routes
