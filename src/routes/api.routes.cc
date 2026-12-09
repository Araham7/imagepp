/* /api/v1: the management API.
     POST   /api/v1/upload        multipart field "file"  -> 201 {id, url, versionUrl, version, format, ...}
     GET    /api/v1/images        ?limit=20&offset=0       -> {total, count, images: [...]}   (not the trash)
     GET    /api/v1/images/:id                             -> {id, url, ...}            404 if unknown / trashed
     DELETE /api/v1/images/:id                             -> 204  into the trash (TRASH_RETENTION_DAYS)
     DELETE /api/v1/images/:id?permanent=true              -> 204  gone for good, with every version
   Stage 3.5, trash + versions + rename:
     POST   /api/v1/images/:id/restore                     -> 200 {...}  out of the trash, same id + URLs
     GET    /api/v1/trash         ?limit=20&offset=0       -> {total, retentionDays, images: [{..., deletedAt, purgeAt}]}
     DELETE /api/v1/trash                                  -> 200 {removed}  empty the trash now
     PUT    /api/v1/images/:id    multipart field "file"  -> 200 {...}  new version (old one kept, MAX_VERSIONS)
     GET    /api/v1/images/:id/versions                    -> {current, versions: [{version, url, ...}]}
     POST   /api/v1/images/:id/versions/:version/restore   -> 200 {...}  that version becomes current again
     DELETE /api/v1/images/:id/versions/:version           -> 204  delete one older version
     POST   /api/v1/images/:id/rename   {"id": "user-42"}  -> 200 {...}  new id (old URLs stop working)
   Cache:
     DELETE /api/v1/images/:id/cache                       -> 200 {removed}  this image's cached transforms
     DELETE /api/v1/cache                                  -> 200 {removed}  every cached transform
     GET    /api/v1/cache/stats                            -> {entries, bytes, hitRate, ...}
   Stage 4, apps + signing + audit (routes/security.routes.cc):
     POST   /api/v1/images/:id/access  {"access": "private"} -> 200 {...}  private = signed URLs only
     /api/v1/apps, /api/v1/apps/me, /api/v1/sign/url, /api/v1/sign/upload, /api/v1/audit

   Every route is rate limited per IP and needs a key with the right permission (security/auth.hpp):
   root API_KEY or an app "appId:secret". POST /upload also accepts a signed upload instead.          */
#include <algorithm>
#include <map>
#include <chrono>

#include "config/config.hpp"
#include "image/image_info.hpp"
#include "routes/ids.hpp"
#include "image/clean_original.hpp"
#include "middlewares/auth.middleware.hpp"
#include "routes/routes.hpp"

namespace imagepp::routes {

namespace {

std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// "v3" or "3" in /versions/:version -> 3
int versionParam(const express::Req &req) {
    std::string v = req.param("version");
    if (!v.empty() && v[0] != 'v') v = "v" + v;
    auto n = parseVersionToken(v);
    if (!n) throw express::HttpError(404, "Version not found");
    return *n;
}

std::string checkedId(const express::Req &req) {
    std::string id = req.param("id");
    if (!isImageId(id)) throw express::HttpError(404, "Image not found");
    return id;
}

// the uploaded file, checked like a new upload
images::NewVersion readUpload(const express::Req &req, int maxDim) {
    const express::UploadedFile *f = express::file(req, "file");
    if (!f) throw express::HttpError(400, "Send the image as multipart/form-data in the 'file' field");
    // trust the bytes, not the file name or Content-Type
    auto info = image::detect(f->buffer);
    if (!info) throw express::HttpError(415, "Unsupported file: only JPEG, PNG and WebP images are accepted");
    if (info->width > maxDim || info->height > maxDim)
        throw express::HttpError(422, "Image is " + std::to_string(info->width) + "x" + std::to_string(info->height) +
                                          "; the limit is " + std::to_string(maxDim) + "x" + std::to_string(maxDim));
    return images::NewVersion{f->buffer, *info, ""};
}

// STRIP_METADATA: lossless EXIF/GPS removal (blocking: call inside offload)
void clean(images::NewVersion &v) {
    if (!config::get().stripMetadata) return;
    try {
        auto c = image::cleanOriginal(std::move(v.bytes), v.info);
        v.bytes = std::move(c.bytes);
        v.info = c.info;
    } catch (const std::runtime_error &e) {
        throw express::HttpError(422, std::string("Image could not be cleaned of metadata: ") + e.what());
    }
}

std::string accessParam(const std::string &a) {
    if (a.empty() || a == "public") return "public";
    if (a == "private") return "private";
    throw express::HttpError(400, "access must be 'public' or 'private'");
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

std::string baseUrl(const express::Req &req) {
    std::string base = config::get().publicUrl;
    if (base.empty()) base = req.protocol() + "://" + req.header("host");
    return base;
}

express::Json imageJson(const metadata::ImageRecord &r, const express::Req &req) {
    std::string base = baseUrl(req);
    express::Json j = express::obj(
        "id", r.id, "url", base + "/img/" + r.id, "versionUrl", base + "/img/v" + std::to_string(r.version) + "/" + r.id,
        "version", r.version, "format", r.format, "mime", r.mime, "width", r.width, "height", r.height, "bytes",
        static_cast<int64_t>(r.bytes), "originalName", r.originalName, "createdAt", static_cast<int64_t>(r.createdAt),
        "updatedAt", static_cast<int64_t>(r.updatedAt ? r.updatedAt : r.createdAt));
    j["access"] = r.access.empty() ? "public" : r.access;
    if (r.trashed()) j["deletedAt"] = static_cast<int64_t>(r.deletedAt);
    return j;
}

void audit(const Services &s, const express::Req &req, const std::string &action, const std::string &target,
           const std::string &detail) {
    if (!s.audit) return;
    const auto *p = middlewares::principal(req);
    s.audit->record(p ? p->actor : "anonymous", action, target, req.ip(), detail);
}

express::Router api(const Services &services) {
    auto store = services.storage;
    auto meta = services.metadata;
    auto cache = services.cache;
    auto svc = services.images;
    auto auth = services.auth;
    const Services S = services;  // copied into handlers that write the audit log
    const auto &c = config::get();
    express::Router r;
    using security::Admin;
    using security::Read;
    using security::Write;
    using middlewares::need;

    // every /api/v1 request: per-IP rate limit first (also slows down key guessing), then who is it
    const long long fifteenMinutes = 15 * 60 * 1000;
    r.use(express::rateLimit({.windowMs = fifteenMinutes, .limit = c.apiRateLimit}));
    r.use(middlewares::authenticate(auth));
    auto uploadLimit = express::rateLimit(
        {.windowMs = fifteenMinutes, .limit = c.uploadRateLimit, .message = "Too many uploads, try again later"});

    // memory storage: the bytes go to our Storage, not to a temp folder
    auto upload = express::upload({.memory = true, .limits = {.fileSize = c.maxUploadSize, .files = 1, .fields = 20}});
    int maxDim = c.maxDimension;

    // an API key with "upload", or a signed upload (browser straight to imagepp): key, timestamp,
    // signature + the signed fields (id, access). Optional fields: id (choose the id), access.
    int ttl = c.uploadSignatureTtl;
    r.post("/upload", uploadLimit, upload.single("file"), [store, meta, maxDim, auth, ttl, S](express::Req req, express::Res res) -> express::Task<> {
        const express::Json &f = express::fields(req);
        auto field = [&](const char *k) { return f.isObject() && f[k].isString() ? f[k].asString() : std::string(); };
        const auto *p = middlewares::principal(req);
        bool signedUpload = false;
        if (!p) {
            std::map<std::string, std::string> all;
            if (f.isObject())
                for (const auto &k : f.getMemberNames())
                    if (f[k].isString()) all[k] = f[k].asString();
            auto now = nowSeconds();
            auto who = co_await express::offload([auth, all, now, ttl] { return auth->verifyUpload(all, now, ttl); });
            req.set("principal", security::Principal{"signed-upload:" + who.actor, who.name, security::Upload});
            signedUpload = true;
        } else if (!p->can(security::Upload)) {
            throw express::HttpError(403, "This key may not upload (needs the 'upload' permission)");
        }

        auto v = std::make_shared<images::NewVersion>(readUpload(req, maxDim));
        metadata::ImageRecord rec;
        rec.id = field("id").empty() ? newImageId() : field("id");
        if (!isImageId(rec.id)) throw express::HttpError(422, "id must be 1-64 letters, digits, '-' or '_' (and not v + digits)");
        rec.access = accessParam(field("access"));
        rec.originalName = cleanName(express::file(req, "file")->originalname);
        rec.createdAt = nowSeconds();
        rec.updatedAt = rec.createdAt;

        rec = co_await express::offload([store, meta, rec, v]() mutable {
            clean(*v);
            rec.format = v->info.name;
            rec.mime = v->info.mime;
            rec.width = v->info.width;
            rec.height = v->info.height;
            rec.bytes = v->bytes.size();
            // a random key, not the id: ids can be renamed, keys never move
            rec.storageKey = images::ImageService::newOriginalKey(v->info.ext);
            if (meta->findAny(rec.id)) throw express::HttpError(409, "An image with id '" + rec.id + "' already exists");
            store->put(rec.storageKey, v->bytes);  // bytes first, then the row: a row never points at nothing
            try {
                meta->insert(rec);
            } catch (const metadata::MetadataError &) {
                store->remove(rec.storageKey);
                throw express::HttpError(409, "An image with id '" + rec.id + "' already exists");
            } catch (...) {
                store->remove(rec.storageKey);
                throw;
            }
            return rec;
        });
        audit(S, req, "image.upload", rec.id, signedUpload ? "{\"signed\":true}" : "");
        res.status(201).json(imageJson(rec, req));
    });

    r.get("/images", need(Read), [meta](express::Req req, express::Res res) -> express::Task<> {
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

    r.get("/images/:id", need(Read), [meta](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedId(req);
        auto rec = co_await express::offload([meta, id] { return meta->find(id); });
        if (!rec) throw express::HttpError(404, "Image not found");
        res.json(imageJson(*rec, req));
    });

    // into the trash, or for good with ?permanent=true (also works on something already in the trash)
    r.del("/images/:id", need(Write), [svc, S](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedId(req);
        bool permanent = req.query("permanent") == "true" || req.query("permanent") == "1";
        auto rec = co_await express::offload([svc, id, permanent] { return svc->remove(id, permanent); });
        audit(S, req, permanent || !svc->trashEnabled() ? "image.delete_permanent" : "image.trash", id);
        res.sendStatus(204);
    });

    r.post("/images/:id/restore", need(Write), [svc, S](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedId(req);
        auto rec = co_await express::offload([svc, id] { return svc->restore(id); });
        audit(S, req, "image.restore", id);
        res.json(imageJson(rec, req));
    });

    r.get("/trash", need(Read), [meta, svc](express::Req req, express::Res res) -> express::Task<> {
        int limit = std::clamp(std::atoi(req.query("limit", "20").c_str()), 1, 100);
        int offset = std::max(0, std::atoi(req.query("offset", "0").c_str()));
        auto [rows, total] = co_await express::offload([meta, limit, offset] {
            return std::make_pair(meta->listTrash(limit, offset), meta->countTrash());
        });
        express::Json list(::Json::arrayValue);
        for (const auto &row : rows) {
            auto j = imageJson(row, req);
            j["purgeAt"] = static_cast<int64_t>(svc->purgeAt(row));
            list.append(j);
        }
        res.json(express::obj("total", static_cast<int64_t>(total), "count", static_cast<int64_t>(rows.size()), "limit",
                              limit, "offset", offset, "retentionDays", svc->options().trashRetentionDays, "images", list));
    });

    r.del("/trash", need(Admin), [svc, S](express::Req req, express::Res res) -> express::Task<> {
        auto removed = co_await express::offload([svc] { return svc->emptyTrash(); });
        audit(S, req, "trash.empty", "", "{\"removed\":" + std::to_string(removed) + "}");
        res.json(express::obj("removed", static_cast<int64_t>(removed)));
    });

    // ---- versions
    r.put("/images/:id", uploadLimit, need(Write), upload.single("file"), [svc, maxDim, S](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedId(req);
        auto v = std::make_shared<images::NewVersion>(readUpload(req, maxDim));
        v->originalName = cleanName(express::file(req, "file")->originalname);
        auto rec = co_await express::offload([svc, id, v] {
            clean(*v);
            return svc->replace(id, *v);
        });
        audit(S, req, "image.replace", id, "{\"version\":" + std::to_string(rec.version) + "}");
        res.json(imageJson(rec, req));
    });

    r.get("/images/:id/versions", need(Read), [meta](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedId(req);
        auto found = co_await express::offload([meta, id]() -> std::optional<std::pair<metadata::ImageRecord, std::vector<metadata::VersionRecord>>> {
            auto cur = meta->find(id);
            if (!cur) return std::nullopt;
            return std::make_pair(*cur, meta->versions(id));
        });
        if (!found) throw express::HttpError(404, "Image not found");
        const auto &[cur, old] = *found;
        std::string base = baseUrl(req);
        auto entry = [&](int version, const std::string &format, int w, int h, std::uint64_t bytes, const std::string &name,
                         std::int64_t at, bool current) {
            return express::obj("version", version, "current", current, "url",
                                base + "/img/v" + std::to_string(version) + "/" + id, "format", format, "width", w, "height",
                                h, "bytes", static_cast<int64_t>(bytes), "originalName", name, "createdAt",
                                static_cast<int64_t>(at));
        };
        express::Json list(::Json::arrayValue);
        list.append(entry(cur.version, cur.format, cur.width, cur.height, cur.bytes, cur.originalName,
                          cur.updatedAt ? cur.updatedAt : cur.createdAt, true));
        for (const auto &v : old) list.append(entry(v.version, v.format, v.width, v.height, v.bytes, v.originalName, v.createdAt, false));
        res.json(express::obj("id", id, "current", cur.version, "versions", list));
    });

    r.post("/images/:id/versions/:version/restore", need(Write), [svc, S](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedId(req);
        int version = versionParam(req);
        auto rec = co_await express::offload([svc, id, version] { return svc->restoreVersion(id, version); });
        audit(S, req, "version.restore", id, "{\"from\":" + std::to_string(version) + ",\"version\":" + std::to_string(rec.version) + "}");
        res.json(imageJson(rec, req));
    });

    r.del("/images/:id/versions/:version", need(Write), [svc, S](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedId(req);
        int version = versionParam(req);
        co_await express::offload([svc, id, version] { svc->removeVersion(id, version); });
        audit(S, req, "version.delete", id, "{\"version\":" + std::to_string(version) + "}");
        res.sendStatus(204);
    });

    // ---- rename
    r.post("/images/:id/rename", need(Write), [svc, S](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedId(req);
        const auto &body = req.json();
        if (!body.isObject() || !body["id"].isString())
            throw express::HttpError(400, "Send JSON like {\"id\": \"user-42-avatar\"}");
        std::string to = body["id"].asString();
        auto rec = co_await express::offload([svc, id, to] { return svc->rename(id, to); });
        audit(S, req, "image.rename", to, "{\"from\":\"" + id + "\"}");
        res.json(imageJson(rec, req));
    });

    // ---- access (Stage 4): private images are delivered through signed URLs only
    r.post("/images/:id/access", need(Write), [meta, S](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedId(req);
        const auto &body = req.json();
        if (!body.isObject() || !body["access"].isString())
            throw express::HttpError(400, "Send JSON like {\"access\": \"private\"}");
        std::string access = accessParam(body["access"].asString());
        auto rec = co_await express::offload([meta, id, access]() -> std::optional<metadata::ImageRecord> {
            if (!meta->find(id)) return std::nullopt;
            meta->setAccess(id, access);
            return meta->find(id);
        });
        if (!rec) throw express::HttpError(404, "Image not found");
        audit(S, req, "image.access", id, "{\"access\":\"" + access + "\"}");
        res.json(imageJson(*rec, req));
    });

    r.del("/images/:id/cache", need(Write), [meta, cache, S](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedId(req);
        auto removed = co_await express::offload([meta, cache, id]() -> std::optional<std::int64_t> {
            if (!meta->find(id)) return std::nullopt;
            return cache->purgeImage(id);
        });
        if (!removed) throw express::HttpError(404, "Image not found");
        audit(S, req, "cache.purge_image", id);
        res.json(express::obj("removed", static_cast<int64_t>(*removed)));
    });

    r.del("/cache", need(Admin), [cache, S](express::Req req, express::Res res) -> express::Task<> {
        auto removed = co_await express::offload([cache] { return cache->purgeAll(); });
        audit(S, req, "cache.purge_all", "");
        res.json(express::obj("removed", static_cast<int64_t>(removed)));
    });

    r.get("/cache/stats", need(Read), [cache](express::Req, express::Res res) -> express::Task<> {
        auto s = co_await express::offload([cache] { return cache->stats(); });
        res.json(cacheJson(s));
    });

    securityRoutes(r, services);
    return r;
}

express::Json cacheJson(const cache::CacheStats &s) {
    return express::obj("enabled", s.enabled, "entries", static_cast<int64_t>(s.entries), "bytes", static_cast<int64_t>(s.bytes),
                        "maxBytes", static_cast<uint64_t>(s.maxBytes), "hits", static_cast<uint64_t>(s.hits), "misses",
                        static_cast<uint64_t>(s.misses), "renders", static_cast<uint64_t>(s.renders), "shared",
                        static_cast<uint64_t>(s.shared), "hitRate", s.hitRate);
}

}  // namespace imagepp::routes
