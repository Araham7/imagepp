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
#include <cstdio>
#include <cctype>
#include <map>
#include <filesystem>
#include <fstream>
#include <chrono>

#include "config/config.hpp"
#include "config/pools.hpp"
#include "image/image_info.hpp"
#include "image/media.hpp"
#include "routes/ids.hpp"
#include "image/clean_original.hpp"
#include "image/render.hpp"
#include "images/organize.hpp"
#include "images/presets.hpp"
#include "net/remote_fetch.hpp"
#include "middlewares/auth.middleware.hpp"
#include "images/layers.hpp"
#include "images/analysis.hpp"
#include "routes/uploads.hpp"
#include "video/ingest.hpp"
#include "routes/routes.hpp"

namespace imagepp::routes {

namespace {

// 0.27.0: an upload of bytes that are already stored lists the oldest 10 copies in duplicateOf (and
// all of them in "duplicateCount"). Before, it listed every copy: after 3,000 uploads of one default avatar
// the answer was 57 KB and uploads fell from 140 /s to 28 /s (load test). GET /images/:id/duplicates
// pages through all of them.
constexpr int kDuplicateIds = 10;

// the end of a resumable upload: a small form with an "upload" field and no file (multipart or urlencoded)
bool isResumableFinish(const express::Req &req) {
    const std::string len = req.header("content-length");  // look at the size before copying the body
    if (len.empty() || len.size() > 4 || std::atoi(len.c_str()) > 8192) return false;
    const std::string b = req.body();
    if (b.empty()) return false;
    if (b.find("name=\"file\"") != std::string::npos || b.find("filename=") != std::string::npos) return false;
    return b.find("name=\"upload\"") != std::string::npos || b.rfind("upload=", 0) == 0 || b.find("&upload=") != std::string::npos;
}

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

// a video / audio as a new version: checked, cleaned, hashed (blocking: call inside offload)
void ingestVersion(images::NewVersion &v, const video::Sniff &s) {
    video::Ingested in;
    try {
        in = video::ingest(v.path, std::static_pointer_cast<video::TempFile>(v.keep), s, config::get().stripMetadata);
    } catch (const video::MediaError &e) {
        throw express::HttpError(e.status(), e.what());
    }
    v.info.name = in.probe.format;
    v.info.mime = in.probe.mime;
    v.info.ext = in.probe.ext;
    v.info.width = in.probe.width;
    v.info.height = in.probe.height;
    v.path = in.path;
    v.keep = in.file;
    v.media = in.probe.json();
    v.hash = in.hash;
    v.size = in.size;
    v.poster = in.poster;
    v.durationMs = in.probe.durationMs;
}

// the uploaded file, checked like a new upload
images::NewVersion readUpload(const express::Req &req, int maxDim) {
    const express::UploadedFile *f = express::file(req, "file");
    if (!f) throw express::HttpError(400, "Send the image as multipart/form-data in the 'file' field");
    // trust the bytes, not the file name or Content-Type
    auto info = image::detect(f->buffer);
    if (!info && video::sniff(std::string_view(f->buffer).substr(0, 64))) {  // Stage 11: video / audio
        images::NewVersion v;
        auto tmp = std::make_shared<video::TempFile>("upload");
        video::writeFile(tmp->path(), f->buffer);
        v.path = tmp->path();
        v.keep = tmp;
        v.media = "pending";  // filled by ingestVersion() in the worker
        return v;
    }
    if (!info) throw express::HttpError(415, "Unsupported file: only JPEG, PNG, WebP and GIF images (and PDFs when ALLOW_PDF is on) are accepted");
    if (info->width > maxDim || info->height > maxDim)
        throw express::HttpError(422, "Image is " + std::to_string(info->width) + "x" + std::to_string(info->height) +
                                          "; the limit is " + std::to_string(maxDim) + "x" + std::to_string(maxDim));
    return images::NewVersion{f->buffer, *info, ""};
}

// frames / pages limits, PDF switch, a PDF's page size (blocking: call inside offload)
void probe(images::NewVersion &v) {
    try {
        image::probeUpload(v.bytes, v.info);
    } catch (const image::MediaError &e) {
        throw express::HttpError(e.status(), e.what());
    }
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

std::int64_t num(const std::string &v, const char *name) {
    if (v.empty()) return 0;
    try {
        std::size_t used = 0;
        long long n = std::stoll(v, &used);
        if (used != v.size() || n < 0) throw std::invalid_argument(name);
        return n;
    } catch (const std::exception &) {
        throw express::HttpError(400, std::string(name) + ": a whole number");
    }
}

std::vector<std::string> queryList(const express::Req &req, const char *name) {
    // ?tag=a,b
    return images::tagsFromCsv(req.query(name));
}

metadata::SearchQuery searchQuery(const express::Req &req) {
    metadata::SearchQuery q;
    try {
        if (req.queries().count("folder")) q.folder = images::normalizeFolder(req.query("folder"));
        q.recursive = req.query("recursive") == "true" || req.query("recursive") == "1";
        q.allTags = queryList(req, "tag");
        q.anyTags = queryList(req, "anyTag");
    } catch (const std::invalid_argument &e) {
        throw express::HttpError(400, e.what());
    }
    q.format = req.query("format") == "jpg" ? "jpeg" : req.query("format");
    q.access = req.query("access");
    if (!q.access.empty() && q.access != "public" && q.access != "private") throw express::HttpError(400, "access: public or private");
    q.kind = req.query("kind");
    if (!q.kind.empty() && q.kind != "image" && q.kind != "video" && q.kind != "audio")
        throw express::HttpError(400, "kind: image, video or audio");
    q.moderation = req.query("moderation");
    if (!q.moderation.empty() && !images::validStatus(q.moderation))
        throw express::HttpError(400, "moderation: approved, pending or rejected");
    q.text = req.query("q");
    if (q.text.size() > 200) throw express::HttpError(400, "q: at most 200 characters");
    q.ocr = req.query("ocr");  // Stage 10d: the text in the picture contains
    if (q.ocr.size() > 200) throw express::HttpError(400, "ocr: at most 200 characters");
    q.contentHash = req.query("hash");
    for (const auto &[k, v] : req.queries()) {
        if (k.rfind("context.", 0) == 0) {
            q.contextKey = k.substr(8);
            q.contextValue = v;
            for (char c : q.contextKey)
                if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.'))
                    throw express::HttpError(400, "context key: letters, digits, '-', '_', '.'");
        }
    }
    q.minWidth = static_cast<int>(num(req.query("minWidth"), "minWidth"));
    q.maxWidth = static_cast<int>(num(req.query("maxWidth"), "maxWidth"));
    q.minHeight = static_cast<int>(num(req.query("minHeight"), "minHeight"));
    q.maxHeight = static_cast<int>(num(req.query("maxHeight"), "maxHeight"));
    q.minBytes = num(req.query("minBytes"), "minBytes");
    q.maxBytes = num(req.query("maxBytes"), "maxBytes");
    q.createdAfter = num(req.query("createdAfter"), "createdAfter");
    q.createdBefore = num(req.query("createdBefore"), "createdBefore");
    std::string sort = req.query("sort", "created_at");
    if (sort == "created") sort = "created_at";
    if (sort == "updated") sort = "updated_at";
    if (sort != "created_at" && sort != "updated_at" && sort != "bytes" && sort != "width" && sort != "height" && sort != "id")
        throw express::HttpError(400, "sort: created_at, updated_at, bytes, width, height or id");
    q.sort = sort;
    q.ascending = req.query("order") == "asc";
    q.limit = std::clamp(std::atoi(req.query("limit", "20").c_str()), 1, 100);
    q.offset = std::max(0, std::atoi(req.query("offset", "0").c_str()));
    return q;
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

std::string deliveryBase(const express::Req &req) {
    const auto &cdn = config::get().cdnUrl;
    return cdn.empty() ? baseUrl(req) : cdn;
}

express::Json imageJson(const metadata::ImageRecord &r, const express::Req &req) { return imageJsonAt(r, baseUrl(req)); }

express::Json imageJsonAt(const metadata::ImageRecord &r, const std::string &requestBase) {
    const std::string &base = config::get().cdnUrl.empty() ? requestBase : config::get().cdnUrl;  // Stage 8b: CDN_URL
    express::Json j = express::obj(
        "id", r.id, "url", base + "/img/" + r.id, "versionUrl", base + "/img/v" + std::to_string(r.version) + "/" + r.id,
        "version", r.version, "format", r.format, "mime", r.mime, "width", r.width, "height", r.height, "bytes",
        static_cast<int64_t>(r.bytes), "originalName", r.originalName, "createdAt", static_cast<int64_t>(r.createdAt),
        "updatedAt", static_cast<int64_t>(r.updatedAt ? r.updatedAt : r.createdAt));
    j["access"] = r.access.empty() ? "public" : r.access;
    j["folder"] = r.folder;
    express::Json tags(::Json::arrayValue);
    for (const auto &t : r.tags) tags.append(t);
    j["tags"] = tags;
    j["context"] = images::contextToJson(r.context);
    if (!r.contentHash.empty()) j["hash"] = r.contentHash;
    if (!r.placeholder.empty()) j["placeholder"] = r.placeholder;
    if (r.pages > 1) j["pages"] = r.pages;
    if (r.animated()) {
        j["animated"] = true;
        j["duration"] = static_cast<int64_t>(r.durationMs);
        j["loop"] = r.loop;
    }
    if (r.trashed()) j["deletedAt"] = static_cast<int64_t>(r.deletedAt);
    {
        express::Json m = express::obj("status", r.moderation.empty() ? "approved" : r.moderation);
        if (!r.moderatedBy.empty()) m["by"] = r.moderatedBy;
        if (r.moderatedAt) m["at"] = static_cast<int64_t>(r.moderatedAt);
        if (!r.moderationReason.empty()) m["reason"] = r.moderationReason;
        j["moderation"] = m;
    }
    if (r.isMedia()) {  // Stage 11
        j["kind"] = r.kind();
        try {
            auto m = express::parseJson(r.media);
            if (m.isObject()) {
                m.removeMember("kind");
                j["media"] = m;
            }
        } catch (const std::exception &) {
        }
        j["duration"] = static_cast<::Json::Int64>(r.durationMs);
    } else {
        j["kind"] = "image";
    }
    if (!r.analysis.empty()) {  // Stage 10d: what the AI found for this version
        try {
            auto a = express::parseJson(r.analysis);
            if (a.isObject()) j["analysis"] = a;
        } catch (const std::exception &) {
        }
    }
    return j;
}

std::string actorOf(const express::Req &req) {
    const auto *p = middlewares::principal(req);
    return p ? p->actor : "anonymous";
}

namespace {
// audit action -> webhook event ("" = none). image.delete_permanent / trash.empty / the janitor send
// image.purged through ImageService's onPurged hook; bulk edits and moderation emit per image themselves.
const char *eventFor(const std::string &action) {
    if (action == "image.upload") return "image.uploaded";
    if (action == "image.update" || action == "image.access" || action == "image.rename") return "image.updated";
    if (action == "image.trash") return "image.deleted";
    if (action == "image.restore") return "image.restored";
    if (action == "image.replace" || action == "version.restore") return "image.version_created";
    return "";
}
}  // namespace

void audit(const Services &s, const express::Req &req, const std::string &action, const std::string &target,
           const std::string &detail) {
    if (s.audit) s.audit->record(actorOf(req), action, target, req.ip(), detail);
    if (s.cdn) s.cdn->onAction(action, target, detail);  // Stage 8b: purge what changed at the CDN
    if (s.cluster) s.cluster->onAction(action);           // ... and tell the other servers
    if (!s.webhooks || target.empty()) return;
    std::string type = eventFor(action);
    if (type.empty()) return;
    try {
        auto rec = s.metadata->findAny(target);  // the image as it is now, not when the worker gets to it
        if (!rec) return;
        express::Json extra;
        if (action == "image.rename") {
            auto d = express::parseJson(detail);
            if (d.isObject() && d["from"].isString()) extra = express::obj("previousId", d["from"].asString());
        }
        s.webhooks->emit(type, *rec, baseUrl(req), extra);
    } catch (const std::exception &) {
        // an event is never worth failing the request for
    }
}

namespace {
// MODERATION=auto (Stage 10d): the AI score for these bytes. Without the model, or when it fails, the
// decision is "pending": a person looks (never approved unchecked).
images::AnalysisResult autoModerate(const images::Analyzer *analyzer, const std::string &bytes, int version) {
    images::AnalysisResult r;
    r.version = version;
    r.at = nowSeconds();
    r.decision = "pending";
    if (!analyzer) {
        r.errors.push_back("moderation: AI analysis is not set up on this server");
        return r;
    }
    try {
        auto got = analyzer->analyze(bytes, images::AnalysisTasks{.moderation = true});
        got.version = version;
        return got;
    } catch (const std::exception &e) {
        r.errors.push_back(std::string("moderation: ") + e.what());
        return r;
    }
}

std::string rejectReason(const images::AnalysisResult &r) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "AI moderation: score %.2f", r.score);
    return buf;
}

// MODERATION=auto on a video or a sound, the same for an upload and a new version (0.21.1):
// a video: AI_MODERATION_FRAMES frames spread over the whole video, the worst one decides (a frame
// without a score keeps it pending). A sound has no pictures: AI_MODERATION_AUDIO says whether it waits
// for a person (default) or goes out unchecked (`unchecked` true, no verdict).
struct MediaVerdict {
    std::optional<images::AnalysisResult> worst;
    bool unchecked = false;
};
MediaVerdict moderateMedia(const images::Analyzer *analyzer, const std::string &path, const video::Probe &probe, int version) {
    MediaVerdict out;
    auto rank = [](const std::string &d) { return d == "rejected" ? 2 : d == "pending" ? 1 : 0; };
    if (probe.kind == "video")
        for (const auto &f : video::sampleFrames(path, probe, config::get().aiModerationFrames)) {
            auto v = autoModerate(analyzer, f, version);
            if (!out.worst || rank(v.decision) > rank(out.worst->decision) ||
                (rank(v.decision) == rank(out.worst->decision) && v.score > out.worst->score))
                out.worst = v;
        }
    if (!out.worst && probe.kind == "audio" && config::get().aiModerationAudio == "approve") out.unchecked = true;
    return out;
}
}  // namespace

// a new version of an existing image (PUT /images/:id and signed "replace" uploads)
// expectVersion > 0: only if that is still the current version (409 otherwise: someone else saved first)
express::Task<metadata::ImageRecord> replaceImage(const Services &S, express::Req req, const std::string &id,
                                                  std::shared_ptr<images::NewVersion> v, int expectVersion) {
    auto svc = S.images;
    auto mod = S.moderation;
    auto meta = S.metadata;
    auto analyzer = S.analyzer;
    auto rec = co_await express::offload(pools::upload(), [svc, meta, id, v, mod, analyzer, expectVersion] {
        if (expectVersion > 0) {
            auto now = meta->find(id);
            if (!now) throw express::HttpError(404, "Image not found");
            if (now->version != expectVersion)
                throw express::HttpError(409, "The image changed since you opened it (now version " + std::to_string(now->version) +
                                                  ", you edited version " + std::to_string(expectVersion) + ")");
        }
        std::string visual;  // what the AI moderation looks at (a picture)
        std::optional<MediaVerdict> media;  // a video / sound under MODERATION=auto: judged like an upload
        if (v->isMedia()) {
            std::ifstream in(v->path, std::ios::binary);
            std::string head(64, '\0');
            in.read(head.data(), 64);
            head.resize(static_cast<std::size_t>(in.gcount()));
            auto s = video::sniff(head);
            if (!s) throw express::HttpError(415, "Unsupported file");
            if (!video::available()) throw express::HttpError(415, "Video and audio need ffmpeg on the server (not found)");
            ingestVersion(*v, *s);
            auto cur = meta->find(id);
            if (mod && cur && mod->mode(cur->folder, "") == "auto")  // without the model every frame stays "pending"
                media = moderateMedia(analyzer.get(), v->path, video::Probe::fromJson(v->media, v->info.name), cur->version + 1);
            visual = v->poster;
        } else {
            probe(*v);
            clean(*v);
            visual = v->bytes;
        }
        auto r = svc->replace(id, *v);
        // new bytes in a moderated folder: someone (or the AI, MODERATION=auto) has to look again
        std::string how = mod ? mod->mode(r.folder, "") : "";
        if (how == "auto" && media && media->unchecked) {
            mod->markPending(id);  // also drops cached copies of the old version
            meta->setModeration(id, "approved", "ai", nowSeconds(), "sound: not checked (AI_MODERATION_AUDIO=approve)");
        } else if (how == "auto") {
            images::AnalysisResult verdict;
            if (media && media->worst) verdict = *media->worst;  // every frame, not just the poster
            else if (!media && !visual.empty()) verdict = autoModerate(analyzer.get(), visual, r.version);
            if (media ? !media->worst : visual.empty()) verdict.decision = "pending";
            verdict.version = r.version;
            mod->markPending(id);  // also drops cached copies of the old version
            if (verdict.decision != "pending")
                meta->setModeration(id, verdict.decision, "ai", nowSeconds(), verdict.decision == "rejected" ? rejectReason(verdict) : "");
            if (analyzer) analyzer->save(id, verdict, false);
            if (auto now = meta->find(id)) r = *now;
        } else if (!how.empty() && r.moderation != "pending") {
            mod->markPending(id);
            r.moderation = "pending";
            r.moderatedBy.clear();
            r.moderationReason.clear();
        }
        if (analyzer) analyzer->enqueue(id, r.version, analyzer->onUpload());
        return r;
    });
    audit(S, req, "image.replace", id, "{\"version\":" + std::to_string(rec.version) + "}");
    if (S.webhooks && S.moderation && S.moderation->needs(rec.folder, "")) {
        if (rec.moderation == "pending") S.webhooks->emit("moderation.pending", rec, baseUrl(req));
        else if (rec.moderatedBy == "ai")
            S.webhooks->emit(rec.moderation == "approved" ? "moderation.approved" : "moderation.rejected", rec, baseUrl(req),
                             express::obj("by", "ai"));
    }
    co_return rec;
}

int versionField(const std::string &v) {
    if (v.empty()) return 0;
    std::size_t used = 0;
    int n = 0;
    try {
        n = std::stoi(v, &used);
    } catch (const std::exception &) {
        used = 0;
    }
    if (used != v.size() || n < 1) throw express::HttpError(400, "version must be a whole number, 1 or more");
    return n;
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
    // live events (Stage 9) reconnect after every batch: their own limit, not the general one
    eventRoutes(r, services);
    r.use(express::rateLimit({.windowMs = fifteenMinutes, .limit = c.apiRateLimit}));
    r.use(middlewares::authenticate(auth, services.sessions));
    if (auto usage = services.usage)  // daily counters per caller (Stage 9)
        r.use([usage](express::Req req, express::Res, express::Next next) {
            if (req.method() != "OPTIONS") usage->apiCall(actorOf(req));
            next();
        });
    // UPLOAD_RATE_LIMIT counts both ways in: POST /upload and the start of a resumable upload (0.27.0:
    // before, tus sessions were only under API_RATE_LIMIT, and each one makes files on disk). The end of
    // a resumable upload (POST /upload with only upload=<id>) is not counted again: its session was. A
    // request that only looks like one is refused by the handler (unknown session, or 'upload' with
    // 'file' / 'url'), so nothing is stored without a count.
    auto uploadLimit = express::rateLimit({.windowMs = fifteenMinutes,
                                           .limit = c.uploadRateLimit,
                                           .message = "Too many uploads, try again later",
                                           .skip = [](const express::Req &req) { return isResumableFinish(req); }});
    uploadRoutes(r, services, uploadLimit);  // resumable uploads (Stage 11): /api/v1/uploads

    // memory storage: the bytes go to our Storage, not to a temp folder
    auto upload = express::upload({.memory = true, .limits = {.fileSize = c.maxUploadSize, .files = 1, .fields = 30}});
    int maxDim = c.maxDimension;

    // upload: multipart "file" (or "url"), optional id, folder, tags, context, access, preset,
    // eager, onDuplicate. Who may: a key with "upload", a signed upload (key, timestamp,
    // signature), or nobody at all with an unsigned preset ({file, preset} only).
    int ttl = c.uploadSignatureTtl;
    auto named = services.named;
    auto eager = services.eager;
    r.post("/upload", uploadLimit, upload.single("file"), [store, meta, maxDim, auth, ttl, named, eager, S](express::Req req, express::Res res) -> express::Task<> {
        const auto &cfg = config::get();
        const express::Json &f = express::fields(req);
        std::map<std::string, std::string> fields;
        if (f.isObject())
            for (const auto &k : f.getMemberNames())
                if (f[k].isString()) fields[k] = f[k].asString();
        auto field = [&](const char *k) {
            auto it = fields.find(k);
            return it == fields.end() ? std::string() : it->second;
        };

        // ---- Stage 11: the end of a resumable upload (upload=<session id>): its fields and its uploader
        std::optional<UploadSession> session;
        std::shared_ptr<UploadSessionLock> sessionLock;  // held until the end: no piece lands while it is made into an image
        if (!field("upload").empty()) {
            std::string sid = field("upload");
            sessionLock = co_await express::offload([sid] { return lockUploadSession(sid); });
            session = co_await express::offload([sid] { return loadUploadSession(sid); });
            if (!session) throw express::HttpError(404, "Upload session not found (finished, cancelled or expired)");
            if (!session->complete())
                throw express::HttpError(409, "The upload is not complete: " + std::to_string(session->offset) + " of " +
                                                  std::to_string(session->length) + " bytes arrived");
            if (express::file(req, "file") || fields.count("url")) throw express::HttpError(400, "Send 'upload' alone, not with 'file' or 'url'");
            if (session->isSigned)
                for (const auto &[k, v] : fields)
                    if (k != "upload")
                        throw express::HttpError(400, "A signed resumable upload takes its fields from the signature; field '" + k + "' given");
            std::map<std::string, std::string> merged = session->fields;
            for (const auto &[k, v] : fields)
                if (k != "upload") merged[k] = v;
            merged.erase("key");
            merged.erase("signature");
            merged.erase("timestamp");
            fields = merged;
            if (!middlewares::principal(req))
                req.set("principal", security::Principal{session->actor, session->actorName, session->perms});
        }

        // ---- preset (needed first: it may allow unsigned uploads)
        std::optional<images::Preset> preset;
        if (!field("preset").empty()) {
            std::string name = field("preset");
            auto stored = co_await express::offload([meta, name] { return meta->findPreset(name); });
            if (!stored) throw express::HttpError(400, "Unknown preset '" + name + "'");
            preset = images::Preset::fromJson(name, express::parseJson(stored->settings), [](const std::string &) {});
        }

        // ---- who is uploading
        const auto *p = middlewares::principal(req);
        std::string how = "key";
        if (!p) {
            bool signedTry = fields.count("signature") || fields.count("key");
            if (!signedTry && preset && preset->allowUnsigned) {
                for (const auto &[k, v] : fields)
                    if (k != "preset") throw express::HttpError(400, "Unsigned uploads accept only 'file' and 'preset' (field '" + k + "' given)");
                req.set("principal", security::Principal{"unsigned-preset:" + preset->name, preset->name, security::Upload});
                how = "unsigned";
            } else {
                auto now = nowSeconds();
                auto who = co_await express::offload([auth, fields, now, ttl] { return auth->verifyUpload(fields, now, ttl); });
                // a signed "replace" also needs write: kept on the principal so the check below sees it
                unsigned perms = security::Upload | (who.can(security::Write) ? security::Write : 0u);
                req.set("principal", security::Principal{"signed-upload:" + who.actor, who.name, perms});
                how = "signed";
            }
        } else if (!p->can(security::Upload)) {
            throw express::HttpError(403, "This key may not upload (needs the 'upload' permission)");
        }

        // ---- a new version of an image that is already there (the editor's "save"), not a new image
        if (field("replace") == "true") {
            if (how == "unsigned") throw express::HttpError(400, "Unsigned uploads can't replace images");
            if (!middlewares::principal(req)->can(Write))
                throw express::HttpError(403, "Replacing an image needs the 'write' permission");
            for (const auto &[k, v] : fields)
                if (k != "id" && k != "replace" && k != "version" && k != "key" && k != "timestamp" && k != "signature")
                    throw express::HttpError(400, "A replace upload takes only 'file' (and id, version); field '" + k + "' given");
            std::string id = field("id");
            if (id.empty() || !isImageId(id)) throw express::HttpError(400, "A replace upload needs the image 'id'");
            if (!express::file(req, "file")) throw express::HttpError(400, "Send the new image in the 'file' field");
            auto v = std::make_shared<images::NewVersion>(readUpload(req, maxDim));
            v->originalName = cleanName(express::file(req, "file")->originalname);
            int expect = versionField(field("version"));
            auto rec = co_await replaceImage(S, req, id, v, expect);
            if (S.usage) S.usage->upload(actorOf(req), static_cast<std::int64_t>(rec.bytes));
            res.json(imageJson(rec, req));
            co_return;
        }

        // ---- settings: preset, then the request's own fields
        metadata::ImageRecord rec;
        std::vector<std::string> eagerList;
        std::string onDuplicate = cfg.onDuplicate;
        std::string incoming;
        std::string eagerError;
        try {
            if (preset) {
                if (preset->folder) rec.folder = *preset->folder;
                rec.tags = preset->tags;
                rec.context = preset->context;
                if (preset->access) rec.access = *preset->access;
                eagerList = preset->eager;
                if (!preset->onDuplicate.empty()) onDuplicate = preset->onDuplicate;
                incoming = preset->transformation;
            }
            if (fields.count("folder")) rec.folder = images::normalizeFolder(field("folder"));
            if (fields.count("tags")) {
                auto extra = images::tagsFromCsv(field("tags"));
                rec.tags.insert(rec.tags.end(), extra.begin(), extra.end());
            }
            rec.tags = images::normalizeTags(rec.tags);
            if (fields.count("context")) rec.context = images::contextFromText(field("context"));
            if (fields.count("access")) rec.access = accessParam(field("access"));
            if (fields.count("eager")) {
                auto extra = images::splitEager(field("eager"));
                eagerList.insert(eagerList.end(), extra.begin(), extra.end());
            }
            if (eagerList.size() > 10) throw std::invalid_argument("eager: at most 10 transformations");
            for (const auto &e : eagerList) {
                try {
                    eager->validate(e);
                } catch (const image::TransformError &err) {
                    eagerError = "Bad transformation: " + std::string(err.what());  // fine if the upload is a video
                }
            }
            if (fields.count("onDuplicate")) {
                onDuplicate = field("onDuplicate");
                if (onDuplicate != "allow" && onDuplicate != "reject" && onDuplicate != "reuse")
                    throw std::invalid_argument("onDuplicate: allow, reject or reuse");
            }
        } catch (const image::TransformError &e) {
            throw express::HttpError(400, std::string("Bad transformation: ") + e.what());
        } catch (const std::invalid_argument &e) {
            throw express::HttpError(400, e.what());
        }
        if (rec.access.empty()) rec.access = "public";
        rec.id = field("id").empty() ? newImageId() : field("id");
        if (!isImageId(rec.id)) throw express::HttpError(422, "id must be 1-64 letters, digits, '-' or '_' (and not v + digits)");

        // ---- the bytes: a file, or a URL
        auto bytes = std::make_shared<std::string>();
        const express::UploadedFile *file = express::file(req, "file");
        std::string url = field("url");
        if (file && !url.empty()) throw express::HttpError(400, "Send a 'file' or a 'url', not both");
        std::uint64_t limit = express::parseBytes(cfg.maxUploadSize);
        if (preset && preset->maxBytes) limit = std::min<std::uint64_t>(limit, preset->maxBytes);
        std::string mediaPath;                     // Stage 11: a video / audio upload, as a file
        std::shared_ptr<video::TempFile> mediaTmp;
        std::optional<video::Sniff> sniff;
        if (session) {
            rec.originalName = cleanName(session->name);
            std::string partPath = session->path;
            std::string head = co_await express::offload(pools::upload(), [partPath] {
                std::ifstream in(partPath, std::ios::binary);
                std::string h(64, '\0');
                in.read(h.data(), 64);
                h.resize(static_cast<std::size_t>(in.gcount()));
                return h;
            });
            sniff = video::sniff(head);
            if (sniff) mediaPath = partPath;
            else {
                if (session->length > limit) throw express::HttpError(413, "Image is larger than " + std::to_string(limit) + " bytes");
                *bytes = co_await express::offload(pools::upload(), [partPath] { return video::readFile(partPath); });
            }
        } else if (file) {
            *bytes = file->buffer;
            rec.originalName = cleanName(file->originalname);
        } else if (!url.empty()) {
            if (!cfg.remoteUpload) throw express::HttpError(400, "Upload from URL is turned off on this server");
            if (how == "unsigned") throw express::HttpError(400, "Unsigned uploads can't fetch URLs");
            net::FetchOptions fo{.maxBytes = limit, .allowPrivate = cfg.remoteUploadAllowPrivate};
            auto got = co_await express::offload(pools::upload(), [url, fo] {
                try {
                    return net::fetchRemote(url, fo);
                } catch (const net::FetchError &e) {
                    throw express::HttpError(e.status(), e.what());
                }
            });
            *bytes = std::move(got.bytes);
            rec.originalName = cleanName(got.fileName);
        } else {
            throw express::HttpError(400, "Send the image as multipart/form-data in the 'file' field (or a 'url')");
        }
        std::optional<image::Info> info;
        if (mediaPath.empty()) {
            info = image::detect(*bytes);
            if (!info) {
                sniff = video::sniff(std::string_view(*bytes).substr(0, 64));
                if (sniff) {  // a video / audio: ffmpeg works on files
                    mediaTmp = std::make_shared<video::TempFile>("upload");
                    auto tmpPath = mediaTmp->path();
                    co_await express::offload(pools::upload(), [tmpPath, bytes] { video::writeFile(tmpPath, *bytes); });
                    mediaPath = tmpPath;
                    bytes->clear();
                    bytes->shrink_to_fit();
                }
            }
        }
        if (!mediaPath.empty()) {
            if (!S.media) throw express::HttpError(415, "Video and audio need ffmpeg on the server (not found)");
            std::uint64_t mlimit = express::parseBytes(cfg.maxMediaSize);
            if (preset && preset->maxBytes) mlimit = std::min<std::uint64_t>(mlimit, preset->maxBytes);
            std::error_code ec;
            if (std::filesystem::file_size(mediaPath, ec) > mlimit)
                throw express::HttpError(413, "The file is larger than " + std::to_string(mlimit) + " bytes");
        } else {
        if (!eagerError.empty()) throw express::HttpError(400, eagerError);
        if (bytes->size() > limit) throw express::HttpError(413, "Image is larger than " + std::to_string(limit) + " bytes");
        if (!info) throw express::HttpError(415, "Unsupported file: JPEG, PNG, WebP and GIF images, PDFs (ALLOW_PDF), and MP4 / MOV / WebM / MKV videos and MP3 / M4A / WAV / Ogg / FLAC audio are accepted");
        if (preset && !preset->allowedFormats.empty() &&
            std::find(preset->allowedFormats.begin(), preset->allowedFormats.end(), info->name) == preset->allowedFormats.end())
            throw express::HttpError(415, "This preset accepts only some formats; " + info->name + " is not one of them");
        if (info->width > maxDim || info->height > maxDim)
            throw express::HttpError(422, "Image is " + std::to_string(info->width) + "x" + std::to_string(info->height) +
                                              "; the limit is " + std::to_string(maxDim) + "x" + std::to_string(maxDim));
        }
        rec.createdAt = nowSeconds();
        rec.updatedAt = rec.createdAt;

        // ---- process, check duplicates, store (blocking work)
        auto lookup = named ? named->lookupFn() : image::NamedLookup{};
        struct Outcome {
            metadata::ImageRecord rec;
            std::vector<std::string> duplicates;  // the oldest 10 at most (0.27.0)
            std::int64_t duplicateCount = 0;      // all of them
            bool reused = false;
        };
        const std::string modMode = S.moderation ? S.moderation->mode(rec.folder, preset ? preset->moderation : "") : "";
        const bool pending = !modMode.empty();
        auto analyzer = S.analyzer;
        std::vector<std::string> allowedFormats = preset ? preset->allowedFormats : std::vector<std::string>{};
        Outcome out;
        if (!mediaPath.empty()) {
            out = co_await express::offload(pools::upload(), [store, meta, rec, mediaPath, mediaTmp, sniff, onDuplicate, pending, modMode, analyzer,
                                             allowedFormats]() mutable {
                video::Ingested in;
                try {
                    in = video::ingest(mediaPath, mediaTmp, *sniff, config::get().stripMetadata);
                } catch (const video::MediaError &e) {
                    throw express::HttpError(e.status(), e.what());
                }
                if (!allowedFormats.empty() && std::find(allowedFormats.begin(), allowedFormats.end(), in.probe.format) == allowedFormats.end())
                    throw express::HttpError(415, "This preset accepts only some formats; " + in.probe.format + " is not one of them");
                Outcome o;
                rec.contentHash = in.hash;
                for (const auto &d : meta->findByHash(rec.contentHash, kDuplicateIds)) o.duplicates.push_back(d.id);
                if (!o.duplicates.empty()) o.duplicateCount = std::ssize(o.duplicates) < kDuplicateIds ? std::ssize(o.duplicates) : meta->countByHash(rec.contentHash);
                if (!o.duplicates.empty() && onDuplicate == "reject")
                    throw express::HttpError(409, "The same file is already stored as '" + o.duplicates.front() + "'");
                if (!o.duplicates.empty() && onDuplicate == "reuse") {
                    o.rec = *meta->find(o.duplicates.front());
                    o.reused = true;
                    return o;
                }
                rec.format = in.probe.format;
                rec.mime = in.probe.mime;
                rec.width = in.probe.width;
                rec.height = in.probe.height;
                rec.bytes = in.size;
                rec.placeholder = in.poster.empty() ? "" : images::ImageService::placeholderFor(in.poster);
                rec.pages = 1;
                rec.durationMs = in.probe.durationMs;
                rec.loop = 0;
                rec.media = in.probe.json();
                if (pending) rec.moderation = "pending";
                if (modMode == "auto") {
                    auto mv = moderateMedia(analyzer.get(), in.path, in.probe, 1);
                    auto &worst = mv.worst;
                    if (mv.unchecked) {
                        rec.moderation = "approved";
                        rec.moderatedBy = "ai";
                        rec.moderatedAt = nowSeconds();
                        rec.moderationReason = "sound: not checked (AI_MODERATION_AUDIO=approve)";
                    } else if (worst) {
                        rec.moderation = worst->decision;
                        if (worst->decision != "pending") {
                            rec.moderatedBy = "ai";
                            rec.moderatedAt = nowSeconds();
                            if (worst->decision == "rejected") rec.moderationReason = rejectReason(*worst);
                        }
                        rec.analysis = images::mergeAnalysis("", *worst, {});
                    } else
                        rec.moderation = "pending";
                }
                rec.storageKey = images::ImageService::newOriginalKey(in.probe.ext);
                if (meta->findAny(rec.id)) throw express::HttpError(409, "An image with id '" + rec.id + "' already exists");
                store->putFile(rec.storageKey, in.path);
                try {
                    meta->insert(rec);
                } catch (const metadata::MetadataError &) {
                    store->remove(rec.storageKey);
                    throw express::HttpError(409, "An image with id '" + rec.id + "' already exists");
                } catch (...) {
                    store->remove(rec.storageKey);
                    throw;
                }
                o.rec = meta->find(rec.id).value_or(rec);
                return o;
            });
            if (session) {
                std::string sid = session->id;
                co_await express::offload([sid] { dropUploadSession(sid); });
            }
        } else
        out = co_await express::offload(pools::upload(), [store, meta, rec, bytes, info = *info, incoming, onDuplicate, lookup, maxDim, pending,
                                              modMode, analyzer]() mutable {
            images::NewVersion v{std::move(*bytes), info, rec.originalName};
            probe(v);
            if (!incoming.empty()) {
                // the preset's transformation replaces the original (e.g. limit it to 1024 px)
                try {
                    auto t = image::parseTransform(incoming, maxDim, lookup).resolved({}, maxDim);
                    std::string fmt = t.format.empty() || t.format == "auto" ? image::defaultFormatOf(image::formatBasis(info.name, t)) : t.format;
                    // layers of the preset (e.g. a watermark baked into the stored original): chosen by an admin
                    image::LayerImages layerImages;
                    try {
                        auto recs = images::resolveLayers(t, [meta](const std::string &lid) { return meta->find(lid); }, true);
                        layerImages = images::loadLayers(*store, recs);
                    } catch (const images::LayerError &e) {
                        throw express::HttpError(400, std::string("Preset transformation: ") + e.what());
                    }
                    v.bytes = image::render(v.bytes, t, *vipspp::formatFromString(fmt), maxDim, nullptr, &layerImages);
                    auto again = image::detect(v.bytes);
                    if (!again) throw express::HttpError(422, "The preset's transformation made an unreadable image");
                    v.info = *again;
                } catch (const image::TransformError &e) {
                    throw express::HttpError(400, std::string("Preset transformation: ") + e.what());
                } catch (const image::RenderLimitError &e) {
                    throw express::HttpError(400, e.what());
                } catch (const image::FeatureUnavailable &e) {
                    throw express::HttpError(501, e.what());
                } catch (const vipspp::Error &e) {
                    throw express::HttpError(422, std::string("Cannot transform this image: ") + e.what());
                }
            } else {
                clean(v);
            }
            Outcome o;
            rec.contentHash = images::ImageService::contentHash(v.bytes);
            for (const auto &d : meta->findByHash(rec.contentHash, kDuplicateIds)) o.duplicates.push_back(d.id);
            if (!o.duplicates.empty()) o.duplicateCount = std::ssize(o.duplicates) < kDuplicateIds ? std::ssize(o.duplicates) : meta->countByHash(rec.contentHash);
            if (!o.duplicates.empty() && onDuplicate == "reject")
                throw express::HttpError(409, "The same image is already stored as '" + o.duplicates.front() + "'");
            if (!o.duplicates.empty() && onDuplicate == "reuse") {
                o.rec = *meta->find(o.duplicates.front());
                o.reused = true;
                return o;
            }
            rec.format = v.info.name;
            rec.mime = v.info.mime;
            rec.width = v.info.width;
            rec.height = v.info.height;
            rec.bytes = v.bytes.size();
            rec.placeholder = images::ImageService::placeholderFor(v.bytes);
            {
                auto m = image::mediaOf(v.bytes);
                rec.pages = m.pages;
                rec.durationMs = m.durationMs;
                rec.loop = m.loop;
            }
            if (pending) rec.moderation = "pending";
            if (modMode == "auto") {  // the AI decides now, so the answer already says approved / rejected
                auto verdict = autoModerate(analyzer.get(), v.bytes, 1);
                rec.moderation = verdict.decision;
                if (verdict.decision != "pending") {
                    rec.moderatedBy = "ai";
                    rec.moderatedAt = nowSeconds();
                    if (verdict.decision == "rejected") rec.moderationReason = rejectReason(verdict);
                }
                rec.analysis = images::mergeAnalysis("", verdict, {});
            }
            // a random key, not the id: ids can be renamed, keys never move
            rec.storageKey = images::ImageService::newOriginalKey(v.info.ext);
            if (meta->findAny(rec.id)) throw express::HttpError(409, "An image with id '" + rec.id + "' already exists");
            store->put(rec.storageKey, v.bytes);  // bytes first, then the row: a row never points at nothing
            try {
                meta->insert(rec);
            } catch (const metadata::MetadataError &) {
                store->remove(rec.storageKey);
                throw express::HttpError(409, "An image with id '" + rec.id + "' already exists");
            } catch (...) {
                store->remove(rec.storageKey);
                throw;
            }
            o.rec = meta->find(rec.id).value_or(rec);
            return o;
        });

        auto j = imageJson(out.rec, req);
        if (out.reused) {
            j["reused"] = true;
            audit(S, req, "image.upload_reused", out.rec.id, "{\"how\":\"" + how + "\"}");
            res.status(200).json(j);
            co_return;
        }
        if (!out.duplicates.empty()) {
            express::Json d(::Json::arrayValue);
            for (const auto &id : out.duplicates) d.append(id);
            j["duplicateOf"] = d;
            j["duplicateCount"] = static_cast<::Json::Int64>(out.duplicateCount);
        }
        if (!eagerList.empty() && out.rec.isMedia()) {
            auto prepared = co_await prepareMedia(S, out.rec, eagerList, deliveryBase(req));  // like picture eager URLs
            j["eager"] = prepared;
        } else if (!eagerList.empty()) {
            eager->enqueue(out.rec, eagerList);
            express::Json e(::Json::arrayValue);
            for (const auto &t : eagerList)
                e.append(express::obj("transformation", t, "url", deliveryBase(req) + "/img/" + t + "/" + out.rec.id, "status", "queued"));
            j["eager"] = e;
        }
        audit(S, req, "image.upload", out.rec.id, "{\"how\":\"" + how + "\"}");
        if (S.usage) S.usage->upload(actorOf(req), static_cast<std::int64_t>(out.rec.bytes));
        if (out.rec.moderation == "pending" && S.webhooks) S.webhooks->emit("moderation.pending", out.rec, baseUrl(req));
        else if (out.rec.moderatedBy == "ai" && S.webhooks)
            S.webhooks->emit(out.rec.moderation == "approved" ? "moderation.approved" : "moderation.rejected", out.rec, baseUrl(req),
                             express::obj("by", "ai"));
        // Stage 10d: tags / text in the background ("image.analyzed" when done)
        if (S.analyzer && out.rec.kind() != "audio") S.analyzer->enqueue(out.rec.id, out.rec.version, S.analyzer->onUpload());
        if (session && !out.rec.isMedia()) {
            std::string sid = session->id;
            co_await express::offload([sid] { dropUploadSession(sid); });
        }
        res.status(201).json(j);
    });

    // list + search: GET /api/v1/images?folder=avatars&recursive=true&tag=a,b&anyTag=x,y&format=png
    //   &access=private&context.userId=42&q=text&minWidth=&maxWidth=&minBytes=&createdAfter=&sort=bytes&order=asc
    auto search = [meta, S](express::Req req, express::Res res) -> express::Task<> {
        auto q = searchQuery(req);
        auto [rows, total] = co_await express::offload([meta, q] { return std::make_pair(meta->search(q), meta->countSearch(q)); });
        express::Json list(::Json::arrayValue);
        for (const auto &row : rows) list.append(imageJson(row, req));
        if (!req.query("thumb").empty()) addThumbnails(list, rows, req, S);  // Stage 9: dashboard grid
        res.json(express::obj("total", static_cast<int64_t>(total), "count", static_cast<int64_t>(rows.size()), "limit",
                              q.limit, "offset", q.offset, "images", list));
    };
    r.get("/images", need(Read), search);
    r.get("/search", need(Read), search);

    r.get("/images/:id", need(Read), [meta, store](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedId(req);
        auto rec = co_await express::offload([meta, store, id]() -> std::optional<metadata::ImageRecord> {
            auto r = meta->find(id);
            if (r && r->placeholder.empty()) {  // made before Stage 6: make the placeholder once, now
                if (auto bytes = store->get(r->storageKey)) {
                    r->placeholder = images::ImageService::placeholderFor(*bytes);
                    if (!r->placeholder.empty()) meta->setPlaceholder(id, r->placeholder);
                }
            }
            return r;
        });
        if (!rec) throw express::HttpError(404, "Image not found");
        auto j = imageJson(*rec, req);
        if (rec->isMedia()) {  // 0.24.0: its subtitles / chapters (without their text)
            auto rid = rec->id;
            auto tracks = co_await express::offload([meta, rid] { return meta->listTracks(rid); });
            j["tracks"] = tracksJson(tracks, deliveryBase(req));
        }
        res.json(j);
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
        int expect = versionField(req.query("ifVersion"));
        auto rec = co_await replaceImage(S, req, id, v, expect);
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

    // ---- Stage 8b: the CDN in front of imagepp
    r.get("/cdn", need(Admin), [S](express::Req, express::Res res) {
        if (!S.cdn) throw express::HttpError(501, "CDN mode is not set up");
        auto st = S.cdn->status();
        res.json(express::obj("provider", st.provider, "tags", st.tags, "url", st.url, "queued", static_cast<int64_t>(st.queued), "sent",
                              static_cast<int64_t>(st.sent), "failed", static_cast<int64_t>(st.failed), "pending", static_cast<int64_t>(st.pending), "lastPurgeAt",
                              static_cast<int64_t>(st.lastPurgeAt), "lastError", st.lastError));
    });
    // {"ids": ["a", "b"]} or {"all": true}; "wait": true sends now and answers with the result
    r.post("/cdn/purge", need(Admin), [S](express::Req req, express::Res res) -> express::Task<> {
        if (!S.cdn || !S.cdn->purging())
            throw express::HttpError(501, "No CDN to purge: set CDN_PROVIDER (cloudflare, fastly or webhook)");
        const auto &b = req.json();
        if (!b.isObject()) throw express::HttpError(400, "Send JSON like {\"ids\": [\"abc\"]} or {\"all\": true}");
        bool all = b["all"].isBool() && b["all"].asBool();
        std::vector<std::string> ids;
        if (b.isMember("ids")) {
            if (!b["ids"].isArray() || b["ids"].size() > 1000) throw express::HttpError(400, "ids: a list of up to 1000 image ids");
            for (const auto &x : b["ids"]) {
                if (!x.isString() || !isImageId(x.asString())) throw express::HttpError(400, "ids: not an image id");
                ids.push_back(x.asString());
            }
        }
        if (!all && ids.empty()) throw express::HttpError(400, "Send {\"ids\": [...]} or {\"all\": true}");
        if (all) S.cdn->purgeAll();
        for (const auto &id : ids) S.cdn->purgeImage(id);
        if (S.audit) S.audit->record(actorOf(req), "cdn.purge", all ? "" : (ids.size() == 1 ? ids[0] : ""), req.ip(),
                                     express::stringify(express::obj("all", all, "count", static_cast<int64_t>(ids.size()))));
        if (b["wait"].isBool() && b["wait"].asBool()) {
            auto cdn = S.cdn;
            co_await express::offload([cdn] { cdn->flush(); });
            auto st = S.cdn->status();
            if (!st.lastError.empty()) throw express::HttpError(502, "The CDN refused the purge: " + st.lastError);
            res.json(express::obj("purged", true, "all", all, "ids", static_cast<int64_t>(ids.size())));
            co_return;
        }
        res.status(202).json(express::obj("queued", true, "all", all, "ids", static_cast<int64_t>(ids.size())));
    });

    r.get("/cache/stats", need(Read), [cache](express::Req, express::Res res) -> express::Task<> {
        auto s = co_await express::offload([cache] { return cache->stats(); });
        res.json(cacheJson(s));
    });

    // Stage 11: start video / audio results now (so the first viewer does not wait), see the queue
    r.post("/images/:id/prepare", need(Write), [S](express::Req req, express::Res res) -> express::Task<> {
        std::string id = checkedId(req);
        const auto &b = req.json();
        if (!b.isObject() || !b["transformations"].isArray() || b["transformations"].empty() || b["transformations"].size() > 10)
            throw express::HttpError(400, "Send {\"transformations\": [\"w_640,f_mp4\", \"sp_hls\", ...]} (1-10)");
        std::vector<std::string> list;
        for (const auto &t : b["transformations"]) {
            if (!t.isString() || t.asString().empty()) throw express::HttpError(400, "transformations: strings");
            list.push_back(t.asString());
        }
        auto meta = S.metadata;
        auto rec = co_await express::offload([meta, id] { return meta->find(id); });
        if (!rec) throw express::HttpError(404, "Image not found");
        if (!rec->isMedia()) throw express::HttpError(400, "prepare is for videos and audio (images are made on request, or with eager)");
        auto out = co_await prepareMedia(S, *rec, list, deliveryBase(req));
        res.json(express::obj("id", rec->id, "results", out));
    });
    r.get("/media/jobs", need(Read), [S](express::Req req, express::Res res) -> express::Task<> {
        if (!S.media) {
            res.json(express::obj("available", false));
            co_return;
        }
        auto media = S.media;
        auto c = co_await express::offload([media] { return media->counts(); });
        auto j = express::obj("available", true, "backend", c.backend, "waiting", static_cast<::Json::Int64>(c.waiting), "active",
                              static_cast<::Json::Int64>(c.active), "failed", static_cast<::Json::Int64>(c.failed), "encoder",
                              std::string(video::encoderName(video::activeEncoder())));  // 0.23.0: who makes H.264 now
        if (req.query("list") == "true" || req.query("list") == "1") {  // the dashboard's Video jobs page
            auto list = co_await express::offload([media] { return media->list(50); });
            express::Json arr(::Json::arrayValue);
            for (const auto &e : list) {
                auto item = express::obj("key", e.key, "imageId", e.imageId, "transformation", e.transformation, "state", e.state, "error",
                                         e.error, "progress", e.progress, "queuedAt", static_cast<::Json::Int64>(e.queuedAt), "startedAt",
                                         static_cast<::Json::Int64>(e.startedAt), "finishedAt", static_cast<::Json::Int64>(e.finishedAt));
                // 0.23.0: who made it (cpu | nvenc | vaapi | qsv | v4l2m2m) and what failed first
                if (!e.encoder.empty()) item["encoder"] = e.encoder;
                if (!e.fallbackFrom.empty()) item["fallbackFrom"] = e.fallbackFrom;
                arr.append(item);
            }
            j["jobs"] = arr;
        }
        res.json(j);
    });
    // a failed job again / a waiting one out of the queue: {"key": "..."} (keys come from ?list=true)
    r.post("/media/jobs/retry", need(Write), [S](express::Req req, express::Res res) -> express::Task<> {
        if (!S.media) throw express::HttpError(501, "Video and audio need ffmpeg on the server");
        const auto &b = req.json();
        if (!b.isObject() || !b["key"].isString()) throw express::HttpError(400, "Send {\"key\": \"...\"}");
        auto media = S.media;
        std::string key = b["key"].asString();
        bool ok = co_await express::offload([media, key] { return media->retry(key); });
        if (!ok) throw express::HttpError(404, "No failed job with this key on this server");
        if (S.audit) S.audit->record(actorOf(req), "media.retry", "", req.ip(), key);
        res.status(202).json(express::obj("queued", true));
    });
    r.post("/media/jobs/cancel", need(Write), [S](express::Req req, express::Res res) -> express::Task<> {
        if (!S.media) throw express::HttpError(501, "Video and audio need ffmpeg on the server");
        const auto &b = req.json();
        if (!b.isObject() || !b["key"].isString()) throw express::HttpError(400, "Send {\"key\": \"...\"}");
        auto media = S.media;
        std::string key = b["key"].asString();
        bool ok = co_await express::offload([media, key] { return media->cancel(key); });
        if (!ok) throw express::HttpError(409, "Only a waiting job can be cancelled");
        if (S.audit) S.audit->record(actorOf(req), "media.cancel", "", req.ip(), key);
        res.json(express::obj("cancelled", true));
    });

    organizeRoutes(r, services);
    securityRoutes(r, services);
    webhookRoutes(r, services);
    moderationRoutes(r, services);
    aiRoutes(r, services);
    trackRoutes(r, services);
    dashboardRoutes(r, services);
    return r;
}

express::Json cacheJson(const cache::CacheStats &s) {
    return express::obj("enabled", s.enabled, "entries", static_cast<int64_t>(s.entries), "bytes", static_cast<int64_t>(s.bytes),
                        "maxBytes", static_cast<uint64_t>(s.maxBytes), "hits", static_cast<uint64_t>(s.hits), "misses",
                        static_cast<uint64_t>(s.misses), "renders", static_cast<uint64_t>(s.renders), "shared",
                        static_cast<uint64_t>(s.shared), "hitRate", s.hitRate);
}

}  // namespace imagepp::routes
