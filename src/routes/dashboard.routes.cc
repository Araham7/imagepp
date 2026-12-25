/* Stage 9: what the dashboard (/admin) needs from the API, mounted inside /api/v1.

     POST   /api/v1/session        {"key": "<API_KEY or appId:secret>"}   -> 201 + cookie ipp_session, {csrfToken, ...}
     GET    /api/v1/session                                              -> the logged-in key, csrfToken, expiry (401 if none)
     DELETE /api/v1/session                                              -> 204, cookie cleared
     GET    /api/v1/system                                               any key: version, features, limits (no secrets)
     GET    /api/v1/stats                                                read: library numbers + uploads per day (30 days)
     GET    /api/v1/stats/usage     ?days=30                             admin: API calls, uploads, deliveries per day + per key
     GET    /api/v1/events          Last-Event-ID / ?after=  ?format=json&wait=25   live events (SSE)
     POST   /api/v1/tags/rename     {"from", "to"}                       write: on every image
     DELETE /api/v1/tags/:tag                                            write: from every image
     POST   /api/v1/transforms/validate {"transformation"}               read: is this URL part valid? (nothing rendered)

   Image lists (/images, /search, /moderation) take ?thumb=w_320,h_320,c_fill: each image gets a
   "thumbnailUrl" (a plain versioned URL when anyone may see it, otherwise signed for 10-20 minutes). */
#include <express/express.hpp>

#include <trantor/net/EventLoop.h>

#include <algorithm>
#include <chrono>
#include <map>

#include "ai/ai.hpp"
#include "config/config.hpp"
#include "image/transform.hpp"
#include "images/organize.hpp"
#include "middlewares/auth.middleware.hpp"
#include "routes/routes.hpp"
#include "security/signing.hpp"
#include "stats/usage.hpp"
#include "video/ffmpeg.hpp"
#include "video/jobs.hpp"

#include <vipspp/vipspp.hpp>

#include "image/faces.hpp"

namespace imagepp::routes {

namespace {

std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

const security::Principal &caller(const express::Req &req) {
    const auto *p = middlewares::principal(req);
    if (!p) {
        if (req.has("staleSession")) throw express::HttpError(401, "Your dashboard session has ended: log in again (POST /api/v1/session)");
        throw express::HttpError(401, "API key required: send 'Authorization: Bearer <API_KEY or appId:secret>' or log in")
            .header("WWW-Authenticate", "Bearer realm=\"imagepp\"");
    }
    return *p;
}

express::Json permsJson(unsigned perms) {
    express::Json a(::Json::arrayValue);
    for (const auto &p : security::permissionsList(perms)) a.append(p);
    return a;
}

express::Json whoJson(const security::Principal &p) {
    return express::obj("id", p.actor, "name", p.name, "permissions", permsJson(p.perms), "root", p.isRoot());
}

std::string tagParam(const std::string &raw, const char *name) {
    try {
        auto t = images::tagsFromCsv(raw);
        if (t.size() != 1 || raw.find(',') != std::string::npos) throw std::invalid_argument("one tag");
        return t.front();
    } catch (const std::invalid_argument &) {
        throw express::HttpError(400, std::string(name) + ": one tag (letters, digits, '-', '_', '.', ':', at most 64)");
    }
}

// a thumbnail transformation from ?thumb=: short, valid, no named transforms or layers
std::string thumbTransform(const std::string &tx, int maxDim) {
    if (tx.size() > 200 || tx.find("//") != std::string::npos || tx.front() == '/' || tx.back() == '/')
        throw express::HttpError(400, "thumb: a transformation like w_320,h_320,c_fill (at most 200 characters)");
    if (tx.find("l_") != std::string::npos || tx.find("t_") != std::string::npos)
        throw express::HttpError(400, "thumb: no layers (l_) or named transformations (t_)");
    try {
        image::parseTransform(tx, maxDim);
    } catch (const image::TransformError &e) {
        throw express::HttpError(400, std::string("thumb: ") + e.what());
    }
    return tx;
}

// the thumbnail's size options with a still format: f_auto / f_mp4 ... become f_jpg (f_png for waveforms)
std::string posterThumb(const std::string &tx, const std::string &still, bool sizeOnly = false) {
    std::string out;
    std::size_t start = 0;
    while (start <= tx.size()) {
        auto end = tx.find(',', start);
        if (end == std::string::npos) end = tx.size();
        std::string part = tx.substr(start, end - start);
        bool keep = !part.empty() && part.rfind("f_", 0) != 0 && part.rfind("fl_", 0) != 0;
        if (sizeOnly) keep = part.rfind("w_", 0) == 0 || part.rfind("h_", 0) == 0;  // a waveform is drawn at that size
        if (keep) out += part + ",";
        start = end + 1;
    }
    return out + still;
}
}  // namespace

void addThumbnails(express::Json &images, const std::vector<metadata::ImageRecord> &rows, const express::Req &req,
                   const Services &services) {
    const auto &c = config::get();
    std::string tx = thumbTransform(req.query("thumb"), c.maxTransformDimension);
    std::string base = baseUrl(req);
    std::optional<std::string> secret = services.auth ? services.auth->systemSecret() : std::nullopt;
    // the same URL for 10-20 minutes, so the browser can cache the thumbnails while you scroll
    std::int64_t expires = (nowSeconds() / 600 + 2) * 600;
    for (::Json::ArrayIndex i = 0; i < images.size() && i < rows.size(); i++) {
        const auto &r = rows[i];
        // a video gets a poster (a still JPEG), a sound its waveform (PNG): never the media itself
        std::string t = tx;
        if (r.kind() == "video") t = posterThumb(tx, "f_jpg");
        else if (r.kind() == "audio") t = "fl_waveform," + posterThumb(tx, "f_png", true);
        std::string rest = "v" + std::to_string(r.version) + "/" + t + "/" + r.id;
        bool open = r.access != "private" && r.deliverable() && c.signedDelivery == "off";
        if (open)
            images[i]["thumbnailUrl"] = base + "/img/" + encodePath(rest);
        else if (secret)
            images[i]["thumbnailUrl"] =
                base + "/img/" + security::urlToken(security::Authenticator::kSystemSigner, *secret, rest, expires) + "/" + encodePath(rest);
        else
            images[i]["thumbnailUrl"] = express::Json();  // null: private / pending images need MASTER_SECRET to be previewed
    }
}

// ---------------------------------------------------------------- live events
void eventRoutes(express::Router &r, const Services &services) {
    auto bus = services.events;
    const auto &c = config::get();
    auto limit = express::rateLimit({.windowMs = 60 * 1000, .limit = 600, .message = "Too many event requests, slow down"});
    auto authn = middlewares::authenticate(services.auth, services.sessions);
    bool off = c.maxEventStreams == 0;

    r.get("/events", limit, authn, [bus, off](express::Req req, express::Res res) {
        const auto &p = caller(req);
        if (!p.can(security::Read) && !p.can(security::Moderate))
            throw express::HttpError(403, "This key may not see events (needs 'read' or 'moderate')");
        bool json = req.query("format") == "json";
        if (!bus || off) throw express::HttpError(503, "Live events are off on this server (MAX_EVENT_STREAMS=0)");

        // admin: everything; read: images + moderation; moderate only: the moderation queue
        events::Filter filter;
        if (p.can(security::Admin)) {
            filter = nullptr;
        } else if (p.can(security::Read)) {
            filter = [](const std::string &t) { return t.rfind("image.", 0) == 0 || t.rfind("moderation.", 0) == 0; };
        } else {
            filter = [](const std::string &t) { return t.rfind("moderation.", 0) == 0; };
        }

        std::string from = req.header("last-event-id");
        if (from.empty()) from = req.query("lastEventId");
        if (from.empty()) from = req.query("after");
        std::int64_t after = bus->lastId();  // a new listener starts from now
        if (!from.empty()) {
            try {
                std::size_t used = 0;
                long long v = std::stoll(from, &used);
                if (used != from.size() || v < 0) throw std::invalid_argument(from);
                after = std::min<std::int64_t>(v, bus->lastId());
            } catch (const std::exception &) {
                throw express::HttpError(400, "Last-Event-ID / after: an event id (a whole number)");
            }
        }
        double wait = 25;
        if (!req.query("wait").empty()) {
            wait = std::atof(req.query("wait").c_str());
            if (!(wait >= 0 && wait <= 30)) throw express::HttpError(400, "wait: 0-30 seconds");
        }
        bool lost = false;
        bus->since(after, filter, 1, &lost);

        res.set("Cache-Control", "no-store");
        res.set("X-Accel-Buffering", "no");  // nginx: don't hold the answer back
        auto send = [res, json, after, lost](std::vector<events::Event> evs) mutable {
            if (json) {
                express::Json list(::Json::arrayValue);
                std::int64_t last = after;
                for (const auto &e : evs) {
                    list.append(express::obj("id", static_cast<int64_t>(e.id), "type", e.type, "data", express::parseJson(e.data),
                                             "at", static_cast<int64_t>(e.at)));
                    last = e.id;
                }
                res.json(express::obj("events", list, "lastId", static_cast<int64_t>(last), "resync", lost));
                return;
            }
            std::string body = "retry: 1000\n\n";
            if (lost) body += "event: resync\ndata: {}\n\n";  // events were missed: reload the lists
            for (const auto &e : evs)
                body += "id: " + std::to_string(e.id) + "\nevent: " + e.type + "\ndata: " + e.data + "\n\n";
            if (evs.empty()) body += "id: " + std::to_string(after) + "\nevent: ping\ndata: {}\n\n";
            res.type("text/event-stream").send(body);
        };
        trantor::EventLoop *loop = res.state().loop;
        events::Schedule schedule = [loop](double s, std::function<void()> fn) {
            if (loop) loop->runAfter(s, std::move(fn));
            else fn();
        };
        if (json && wait == 0) return send(bus->since(after, filter));
        auto got = bus->wait(after, filter, send, wait, schedule);
        if (got == events::EventBus::WaitResult::Busy) {
            if (json) throw express::HttpError(503, "Too many live event listeners; try again soon").header("Retry-After", "5");
            // EventSource gives up on an error status: answer normally and ask it to come back later
            res.type("text/event-stream").send("retry: 5000\n\nid: " + std::to_string(after) + "\nevent: ping\ndata: {}\n\n");
        }
    });
}

// ---------------------------------------------------------------- the rest
void dashboardRoutes(express::Router &r, const Services &services) {
    auto meta = services.metadata;
    auto sessions = services.sessions;
    auto usage = services.usage;
    auto cache = services.cache;
    const Services S = services;
    using middlewares::need;
    using security::Admin;
    using security::Read;
    using security::Write;

    // ---- login / who am I / logout
    r.post("/session", [sessions, S](express::Req req, express::Res res) -> express::Task<> {
        if (!sessions) throw express::HttpError(503, "Dashboard logins are not set up on this server");
        const auto &b = req.json();
        std::string key;
        if (b.isObject() && b.isMember("key")) {
            if (!b["key"].isString()) throw express::HttpError(400, "key: text");
            key = b["key"].asString();
        }
        if (key.size() > 512) throw express::HttpError(400, "key: too long");
        std::string ip = req.ip(), ua = req.header("user-agent");
        security::NewSession made;
        try {
            made = co_await express::offload([sessions, key, ip, ua] { return sessions->login(key, ip, ua); });
        } catch (const express::HttpError &e) {
            if (S.audit && (e.status() == 401 || e.status() == 403)) S.audit->record("anonymous", "session.login_failed", "", ip, "");
            throw;
        }
        const auto &cfg = config::get();
        res.cookie(middlewares::kSessionCookie, made.token,
                   {.httpOnly = true,
                    // HTTPS (directly, or behind Caddy with BEHIND_PROXY): Secure. A plain-HTTP install
                    // on an IP address must still be able to log in, so not "always in production".
                    .secure = req.secure() || cfg.publicUrl.rfind("https://", 0) == 0,
                    .maxAge = sessions->options().maxSeconds,
                    .path = "/api/v1",
                    .sameSite = "Strict"});
        if (S.audit) S.audit->record(made.principal.actor, "session.login", "", ip, express::stringify(express::obj("userAgent", ua.substr(0, 200))));
        res.set("Cache-Control", "no-store");
        res.status(201).json(express::obj("csrfToken", made.csrf, "expiresAt", static_cast<int64_t>(made.expiresAt),
                                          "idleTimeout", sessions->options().idleSeconds, "app", whoJson(made.principal)));
    });

    // Stage 9+: a short-lived session for the Media Library widget inside another site's page
    // (iframe). The site's server asks with its app key and hands the token to its page.
    r.post("/embed/token", [sessions, S](express::Req req, express::Res res) -> express::Task<> {
        const auto &p = caller(req);
        if (!p.can(security::Read)) throw express::HttpError(403, "This key may not read the library (needs 'read')");
        if (middlewares::session(req)) throw express::HttpError(403, "Ask with an app key from your server, not from a browser session");
        const auto &b = req.json();
        if (!b.isObject() || !b["origin"].isString()) throw express::HttpError(400, "Send JSON like {\"origin\": \"https://shop.example.com\"}");
        std::string origin = b["origin"].asString();
        const auto &allowed = config::get().embedOrigins;
        if (std::find(allowed.begin(), allowed.end(), origin) == allowed.end())
            throw express::HttpError(403, "This origin is not in EMBED_ORIGINS on the server");
        int ttl = b["ttl"].isInt() ? b["ttl"].asInt() : 1800;
        if (ttl < 60 || ttl > 4 * 3600) throw express::HttpError(400, "ttl: 60..14400 seconds");
        if (!sessions) throw express::HttpError(501, "Sessions are off");
        security::Principal who = p;
        auto ip = req.ip();
        auto ua = req.header("user-agent");
        auto made = co_await express::offload([sessions, who, ip, ua, ttl] { return sessions->issue(who, ip, ua, ttl, "embed"); });
        if (S.audit) S.audit->record(who.actor, "embed.token", "", ip, origin);
        std::string url = baseUrl(req) + "/admin/embed?mode=inline&origin=" + express::detail::uriEncode(origin) + "#token=" + made.token;
        res.set("Cache-Control", "no-store");
        res.json(express::obj("token", made.token, "expiresAt", static_cast<int64_t>(made.expiresAt), "url", url));
    });

    r.get("/session", [](express::Req req, express::Res res) {
        const auto *s = middlewares::session(req);
        if (!s) {
            caller(req);  // 401 with the right message
            throw express::HttpError(401, "Not logged in to the dashboard (this request used a key)");
        }
        res.set("Cache-Control", "no-store");
        res.json(express::obj("app", whoJson(s->principal), "csrfToken", s->csrf, "createdAt", static_cast<int64_t>(s->createdAt),
                              "expiresAt", static_cast<int64_t>(s->expiresAt), "idleExpiresAt",
                              static_cast<int64_t>(s->idleExpiresAt)));
    });

    r.del("/session", [sessions, S](express::Req req, express::Res res) -> express::Task<> {
        std::string token = req.cookie(middlewares::kSessionCookie);
        const auto *s = middlewares::session(req);
        std::string actor = s ? s->principal.actor : "";
        if (sessions && !token.empty()) co_await express::offload([sessions, token] { sessions->logout(token); });
        if (S.audit && !actor.empty()) S.audit->record(actor, "session.logout", "", req.ip(), "");
        res.clearCookie(middlewares::kSessionCookie, "/api/v1");
        res.sendStatus(204);
    });

    // ---- what this server can do (no secrets)
    r.get("/system", [S](express::Req req, express::Res res) {
        caller(req);
        const auto &c = config::get();
        express::Json folders(::Json::arrayValue);
        for (const auto &f : c.moderationFolders) folders.append(f);
        auto a = ai::availability();  // Stage 10d (Tesseract is checked once, then remembered)
        express::Json aiJson = express::obj("tagging", a.tagging, "ocr", a.ocr, "moderation", a.moderation, "backgroundRemoval",
                                            a.backgroundRemoval, "enhance", a.enhance, "objectRemoval", a.objectRemoval,
                                            "taggingOnUpload", c.aiTagging, "ocrOnUpload", c.aiOcr);
        // Stage 11: what the dashboard needs to offer video / audio uploads (resumable above MAX_UPLOAD_SIZE)
        bool tools = video::available();
        express::Json mediaJson = express::obj(
            "available", tools, "video", tools && c.allowVideo, "audio", tools && c.allowAudio, "resumable", tools,
            "maxMediaSize", c.maxMediaSize, "maxMediaBytes", static_cast<uint64_t>(express::parseBytes(c.maxMediaSize)),
            "chunkBytes", static_cast<uint64_t>(express::parseBytes(c.uploadChunkSize)), "maxDuration", c.maxMediaDuration,
            "maxDimension", c.maxVideoDimension, "queue", S.media ? S.media->backend() : std::string("off"), "workers",
            c.mediaWorkers);
        if (tools) mediaJson["encoder"] = video::encoderStatusJson();  // 0.23.0: GPU / hardware or CPU
        express::Json origins(::Json::arrayValue);
        for (const auto &o : c.embedOrigins) origins.append(o);
        express::Json embedJson = express::obj("enabled", !c.embedOrigins.empty(), "origins", origins);
        express::Json poolsJson(::Json::arrayValue);  // 0.25.0: worker pools (render, upload, default) right now
        for (const auto &p : express::poolStats())
            poolsJson.append(express::obj("name", p.name, "threads", p.threads, "queued", static_cast<uint64_t>(p.queued),
                                          "running", static_cast<uint64_t>(p.running), "done", static_cast<uint64_t>(p.done)));
        res.json(express::obj(
            "name", "imagepp", "version", IMAGEPP_VERSION, "libvips", vipspp::libvipsVersion(), "libvipsThreads", vipspp::concurrency(),
            "libvipsThreadpoolFix", vipspp::libvipsThreadpoolFixed(), "publicUrl", c.publicUrl,
            "features",
            express::obj("avif", vipspp::supports(vipspp::Format::Avif), "faces", image::FaceDetector::instance().available(),
                         "pdf", c.allowPdf, "animated", true, "signing", !c.masterSecret.empty(), "webhooks",
                         c.webhooks && !c.masterSecret.empty(), "trash", c.trashRetentionDays > 0, "remoteUpload", c.remoteUpload,
                         "stripMetadata", c.stripMetadata, "auditLog", c.auditLog, "liveEvents", c.maxEventStreams > 0),
            "limits",
            express::obj("maxUploadSize", c.maxUploadSize, "maxUploadBytes", static_cast<uint64_t>(express::parseBytes(c.maxUploadSize)),
                         "maxDimension", c.maxDimension, "maxTransformDimension", c.maxTransformDimension, "maxFrames",
                         c.maxFrames, "maxPdfPages", c.maxPdfPages, "maxVersions", c.maxVersions, "trashRetentionDays",
                         c.trashRetentionDays),
            "ai", aiJson, "media", mediaJson, "embed", embedJson, "pools", poolsJson, "moderation", express::obj("mode", c.moderation, "folders", folders), "delivery",
            express::obj("signedDelivery", c.signedDelivery, "maxAge", c.deliveryMaxAge), "session",
            express::obj("idleMinutes", c.sessionIdleMinutes, "maxHours", c.sessionMaxHours)));
    });

    // ---- home screen numbers
    r.get("/stats", need(Read), [meta, cache](express::Req, express::Res res) -> express::Task<> {
        auto today = nowSeconds() / 86400 * 86400;
        auto since = today - 29 * 86400;
        auto [st, cs] = co_await express::offload([meta, cache, since] {
            return std::make_pair(meta->libraryStats(since), cache ? cache->stats() : cache::CacheStats{});
        });
        std::map<std::string, std::int64_t> perDay(st.uploadsPerDay.begin(), st.uploadsPerDay.end());
        express::Json days(::Json::arrayValue);
        for (int i = 0; i < 30; i++) {
            std::string d = stats::dayOf(since + static_cast<std::int64_t>(i) * 86400);
            days.append(express::obj("date", d, "count", static_cast<int64_t>(perDay.count(d) ? perDay[d] : 0)));
        }
        express::Json formats(::Json::arrayValue);
        for (const auto &f : st.byFormat)
            formats.append(express::obj("format", f.format, "images", static_cast<int64_t>(f.images), "bytes", static_cast<int64_t>(f.bytes)));
        res.json(express::obj(
            "images", static_cast<int64_t>(st.images), "bytes", static_cast<int64_t>(st.bytes), "privateImages",
            static_cast<int64_t>(st.privateImages), "folders", static_cast<int64_t>(st.folders), "tags", static_cast<int64_t>(st.tags),
            "moderation", express::obj("pending", static_cast<int64_t>(st.pending), "rejected", static_cast<int64_t>(st.rejected)),
            "trash", express::obj("images", static_cast<int64_t>(st.trash), "bytes", static_cast<int64_t>(st.trashBytes)),
            "versions", express::obj("count", static_cast<int64_t>(st.versions), "bytes", static_cast<int64_t>(st.versionBytes)),
            "byFormat", formats, "uploadsPerDay", days, "cache", cacheJson(cs)));
    });

    r.get("/stats/usage", need(Admin), [meta, usage](express::Req req, express::Res res) -> express::Task<> {
        if (!usage) throw express::HttpError(503, "Usage counters are not set up on this server");
        int days = std::atoi(req.query("days", "30").c_str());
        if (days < 1 || days > 366) throw express::HttpError(400, "days: 1-366");
        auto today = nowSeconds() / 86400 * 86400;
        auto since = today - static_cast<std::int64_t>(days - 1) * 86400;
        std::string first = stats::dayOf(since);
        auto [rows, apps] = co_await express::offload([usage, meta, first] { return std::make_pair(usage->since(first), meta->listApps()); });
        std::map<std::string, std::string> names{{"root", "root (API_KEY)"}, {"public", "image delivery"}, {"anonymous", "no key"}};
        for (const auto &a : apps) names[a.id] = a.name;

        struct Sum {
            std::int64_t api = 0, up = 0, upBytes = 0, del = 0, ren = 0, hits = 0, served = 0;
            void add(const metadata::UsageRow &r) {
                api += r.apiCalls;
                up += r.uploads;
                upBytes += r.uploadBytes;
                del += r.deliveries;
                ren += r.renders;
                hits += r.cacheHits;
                served += r.bytesServed;
            }
            express::Json json() const {
                return express::obj("apiCalls", static_cast<int64_t>(api), "uploads", static_cast<int64_t>(up), "uploadBytes",
                                    static_cast<int64_t>(upBytes), "deliveries", static_cast<int64_t>(del), "renders",
                                    static_cast<int64_t>(ren), "cacheHits", static_cast<int64_t>(hits), "bytesServed",
                                    static_cast<int64_t>(served));
            }
        };
        std::map<std::string, Sum> byDay, byActor;
        Sum total;
        for (const auto &row : rows) {
            byDay[row.day].add(row);
            byActor[row.actor].add(row);
            total.add(row);
        }
        express::Json perDay(::Json::arrayValue);
        for (int i = 0; i < days; i++) {
            std::string d = stats::dayOf(since + static_cast<std::int64_t>(i) * 86400);
            auto j = byDay.count(d) ? byDay[d].json() : Sum{}.json();
            j["date"] = d;
            perDay.append(j);
        }
        express::Json perActor(::Json::arrayValue);
        for (const auto &[actor, sum] : byActor) {
            auto j = sum.json();
            j["actor"] = actor;
            j["name"] = names.count(actor) ? names[actor] : actor;
            perActor.append(j);
        }
        res.json(express::obj("days", days, "from", first, "to", stats::dayOf(today), "total", total.json(), "perDay", perDay,
                              "perActor", perActor));
    });

    // ---- tags across the library
    r.post("/tags/rename", need(Write), [meta, S](express::Req req, express::Res res) -> express::Task<> {
        const auto &b = req.json();
        if (!b.isObject() || !b["from"].isString() || !b["to"].isString())
            throw express::HttpError(400, "Send JSON like {\"from\": \"old-tag\", \"to\": \"new-tag\"}");
        std::string from = tagParam(b["from"].asString(), "from"), to = tagParam(b["to"].asString(), "to");
        if (from == to) throw express::HttpError(400, "from and to are the same tag");
        auto ids = co_await express::offload([meta, from, to] { return meta->renameTag(from, to); });
        audit(S, req, "tag.rename", from, express::stringify(express::obj("to", to, "images", static_cast<int64_t>(ids.size()))));
        if (S.webhooks)
            for (const auto &id : ids) S.webhooks->emitById("image.updated", id, baseUrl(req));
        res.json(express::obj("from", from, "to", to, "changed", static_cast<int64_t>(ids.size())));
    });

    r.del("/tags/:tag", need(Write), [meta, S](express::Req req, express::Res res) -> express::Task<> {
        std::string tag = tagParam(req.param("tag"), "tag");
        auto ids = co_await express::offload([meta, tag] { return meta->removeTag(tag); });
        audit(S, req, "tag.delete", tag, express::stringify(express::obj("images", static_cast<int64_t>(ids.size()))));
        if (S.webhooks)
            for (const auto &id : ids) S.webhooks->emitById("image.updated", id, baseUrl(req));
        res.json(express::obj("tag", tag, "changed", static_cast<int64_t>(ids.size())));
    });

    // ---- is this transformation valid? (the playground checks before it loads a preview)
    auto named = services.named;
    r.post("/transforms/validate", need(Read), [named](express::Req req, express::Res res) {
        const auto &b = req.json();
        if (!b.isObject() || !b["transformation"].isString())
            throw express::HttpError(400, "Send JSON like {\"transformation\": \"w_400,h_300,c_fill/e_sepia\"}");
        std::string tx = b["transformation"].asString();
        if (tx.size() > 1500) throw express::HttpError(400, "transformation: at most 1500 characters");
        const auto &c = config::get();
        express::Json errors(::Json::arrayValue);
        std::string canonical;
        try {
            auto lookup = named ? named->lookupFn() : image::NamedLookup{};
            auto t = image::parseTransform(tx, c.maxTransformDimension, lookup);
            canonical = t.canonical();
        } catch (const image::TransformError &e) {
            errors.append(express::obj("message", e.what()));
        } catch (const std::invalid_argument &e) {
            errors.append(express::obj("message", e.what()));
        }
        express::Json out = express::obj("ok", errors.empty(), "transformation", tx, "errors", errors);
        if (errors.empty()) out["canonical"] = canonical;
        res.json(out);
    });
}

}  // namespace imagepp::routes
