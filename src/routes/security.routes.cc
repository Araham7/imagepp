/* Stage 4: apps, signing and the audit log (mounted inside /api/v1).

     GET    /api/v1/apps/me                                   any key: who am I, what may I do
     POST   /api/v1/apps         {"name", "permissions"}      admin: new app -> {id, secret, connectionString}
     GET    /api/v1/apps                                      admin: list (never secrets)
     GET    /api/v1/apps/:id                                  admin
     PATCH  /api/v1/apps/:id     {"name"?, "permissions"?}    admin
     POST   /api/v1/apps/:id/rotate                           admin: new secret (old one stops working)
     DELETE /api/v1/apps/:id                                  admin: revoke (kept for the audit log)

     POST   /api/v1/sign/url     {"id", "transformation"?, "version"?, "expiresIn"?}   read
            (root signs with the server's own "_sys" signer, so the dashboard can preview anything)
            transformation as the server reads it ("w_400/l_text:arial_30:Hi%20there"); the URL
            returned has it percent-encoded for the wire
            -> {url, expiresAt}   signed with the calling app's secret
     POST   /api/v1/sign/upload  {"id"?, "access"?}           upload
            -> {uploadUrl, fields: {key, timestamp, signature, ...}}  for a browser to post with "file"
     POST   /api/v1/sign/upload  {"id", "replace": true, "version"?}   upload + write (0.17)
            the browser's upload becomes a new version of that image (the editor's "save");
            with "version" it is refused (409) if someone saved another version in between

     GET    /api/v1/audit        ?limit=50&offset=0&action=&actor=     admin                          */
#include <express/express.hpp>

#include <chrono>

#include "config/config.hpp"
#include "middlewares/auth.middleware.hpp"
#include "routes/ids.hpp"
#include "routes/routes.hpp"
#include "security/signing.hpp"

namespace imagepp::routes {

namespace {

std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

express::Json appJson(const metadata::AppRecord &a) {
    express::Json perms(::Json::arrayValue);
    for (const auto &p : security::permissionsList(security::parsePermissions(a.permissions))) perms.append(p);
    express::Json j = express::obj("id", a.id, "name", a.name, "permissions", perms, "createdAt",
                                   static_cast<int64_t>(a.createdAt), "lastUsedAt", static_cast<int64_t>(a.lastUsedAt),
                                   "active", a.revokedAt == 0);
    if (a.revokedAt) j["revokedAt"] = static_cast<int64_t>(a.revokedAt);
    return j;
}

// IMAGEPP_URL=imagepp://<appId>:<secret>@host[:port][?secure=true]   (like CLOUDINARY_URL)
std::string connectionString(const express::Req &req, const std::string &appId, const std::string &secret) {
    std::string base = baseUrl(req);
    bool secure = base.rfind("https://", 0) == 0;
    std::string host = base.substr(base.find("://") + 3);
    return "imagepp://" + appId + ":" + secret + "@" + host + (secure ? "?secure=true" : "");
}

unsigned permsFromJson(const express::Json &v) {
    std::string csv;
    if (v.isString()) {
        csv = v.asString();
    } else if (v.isArray()) {
        for (const auto &p : v) {
            if (!p.isString()) throw express::HttpError(400, "permissions: a list of strings");
            csv += (csv.empty() ? "" : ",") + p.asString();
        }
    } else {
        throw express::HttpError(400, "permissions: [\"upload\", \"read\", \"write\", \"admin\"] (any subset)");
    }
    unsigned p = 0;
    try {
        p = security::parsePermissions(csv);
    } catch (const std::invalid_argument &e) {
        throw express::HttpError(400, e.what());
    }
    if (!p) throw express::HttpError(400, "give the app at least one permission");
    return p;
}

std::string appName(const express::Json &v) {
    if (!v.isString()) throw express::HttpError(400, "name: a string");
    std::string n = v.asString();
    if (n.empty() || n.size() > 100) throw express::HttpError(400, "name: 1-100 characters");
    for (unsigned char ch : n)
        if (ch < 0x20 || ch == 0x7f) throw express::HttpError(400, "name: no control characters");
    return n;
}

// signing needs a secret: only apps have one (root API_KEY is the bootstrap key)
const security::Principal &appCaller(const express::Req &req) {
    const auto *p = middlewares::principal(req);
    if (!p || p->isRoot())
        throw express::HttpError(400, "Signing needs an app key (create one with POST /api/v1/apps and call with appId:secret)");
    return *p;
}

}  // namespace

// percent-encode what can't stand in a URL path as is ('%', spaces, '+' (the server reads it as a
// space), non-ASCII ...); '/' stays
std::string encodePath(const std::string &path) {
    static const char *digits = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : path) {
        bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    std::string_view("-_.~,:!$&'()*=@/").find(static_cast<char>(c)) != std::string_view::npos;
        if (safe) out += static_cast<char>(c);
        else {
            out += '%';
            out += digits[c >> 4];
            out += digits[c & 15];
        }
    }
    return out;
}

void securityRoutes(express::Router &r, const Services &services) {
    auto auth = services.auth;
    auto meta = services.metadata;
    const Services S = services;
    using middlewares::need;
    using security::Admin;

    r.get("/apps/me", [](express::Req req, express::Res res) {
        const auto *p = middlewares::principal(req);
        if (!p) throw express::HttpError(401, "API key required").header("WWW-Authenticate", "Bearer realm=\"imagepp\"");
        express::Json perms(::Json::arrayValue);
        for (const auto &n : security::permissionsList(p->perms)) perms.append(n);
        res.json(express::obj("id", p->actor, "name", p->name, "root", p->isRoot(), "permissions", perms));
    });

    r.post("/apps", need(Admin), [auth, S](express::Req req, express::Res res) -> express::Task<> {
        const auto &b = req.json();
        if (!b.isObject()) throw express::HttpError(400, "Send JSON like {\"name\": \"website\", \"permissions\": [\"upload\", \"read\"]}");
        std::string name = appName(b["name"]);
        unsigned perms = permsFromJson(b["permissions"]);
        auto made = co_await express::offload([auth, name, perms] { return auth->createApp(name, perms); });
        audit(S, req, "app.create", made.app.id, "{\"permissions\":\"" + made.app.permissions + "\"}");
        auto j = appJson(made.app);
        j["secret"] = made.secret;
        j["connectionString"] = connectionString(req, made.app.id, made.secret);
        j["note"] = "The secret is shown only now. Keep it on your server, never in a browser or app bundle.";
        res.status(201).json(j);
    });

    r.get("/apps", need(Admin), [meta](express::Req, express::Res res) -> express::Task<> {
        auto apps = co_await express::offload([meta] { return meta->listApps(); });
        express::Json list(::Json::arrayValue);
        for (const auto &a : apps) list.append(appJson(a));
        res.json(express::obj("count", static_cast<int64_t>(apps.size()), "apps", list));
    });

    r.get("/apps/:appId", need(Admin), [meta](express::Req req, express::Res res) -> express::Task<> {
        std::string id = req.param("appId");
        auto a = co_await express::offload([meta, id] { return meta->findApp(id); });
        if (!a) throw express::HttpError(404, "App not found");
        res.json(appJson(*a));
    });

    r.patch("/apps/:appId", need(Admin), [auth, S](express::Req req, express::Res res) -> express::Task<> {
        std::string id = req.param("appId");
        const auto &b = req.json();
        if (!b.isObject()) throw express::HttpError(400, "Send JSON with name and/or permissions");
        std::optional<std::string> name;
        std::optional<unsigned> perms;
        if (b.isMember("name")) name = appName(b["name"]);
        if (b.isMember("permissions")) perms = permsFromJson(b["permissions"]);
        auto a = co_await express::offload([auth, id, name, perms] { return auth->update(id, name, perms); });
        audit(S, req, "app.update", id, "{\"permissions\":\"" + a.permissions + "\"}");
        res.json(appJson(a));
    });

    r.post("/apps/:appId/rotate", need(Admin), [auth, S](express::Req req, express::Res res) -> express::Task<> {
        std::string id = req.param("appId");
        auto made = co_await express::offload([auth, id] { return auth->rotate(id); });
        if (S.sessions) co_await express::offload([S, id] { return S.sessions->endAllOf(id); });  // its dashboard logins end
        audit(S, req, "app.rotate", id);
        auto j = appJson(made.app);
        j["secret"] = made.secret;
        j["connectionString"] = connectionString(req, made.app.id, made.secret);
        res.json(j);
    });

    r.del("/apps/:appId", need(Admin), [auth, S](express::Req req, express::Res res) -> express::Task<> {
        std::string id = req.param("appId");
        auto a = co_await express::offload([auth, id] { return auth->revoke(id); });
        if (S.sessions) co_await express::offload([S, id] { return S.sessions->endAllOf(id); });
        audit(S, req, "app.revoke", id);
        res.json(appJson(a));
    });

    // ---- signing
    r.post("/sign/url", need(security::Read), [auth, meta](express::Req req, express::Res res) -> express::Task<> {
        // root (API_KEY, e.g. the dashboard) signs with the server's own signer (Stage 9)
        const auto *who = middlewares::principal(req);
        const bool system = who && who->isRoot();
        if (system && !auth->systemSecret()) throw express::HttpError(503, "Signed URLs need MASTER_SECRET in the server's .env");
        const auto &caller = system ? *who : appCaller(req);
        const auto &b = req.json();
        if (!b.isObject() || !b["id"].isString()) throw express::HttpError(400, "Send JSON like {\"id\": \"...\", \"transformation\": \"w_200,h_200,c_fill\", \"expiresIn\": 3600}");
        std::string id = b["id"].asString();
        if (!isImageId(id)) throw express::HttpError(404, "Image not found");
        std::string tx = b["transformation"].isString() ? b["transformation"].asString() : "";
        if (tx.size() > 1500 || tx.find("//") != std::string::npos || (!tx.empty() && (tx.front() == '/' || tx.back() == '/')))
            throw express::HttpError(400, "transformation: like w_200,f_webp or w_400/l_logo,g_south_east (at most 1500 characters)");
        int version = b["version"].isInt() ? b["version"].asInt() : 0;
        if (b.isMember("version") && version < 1) throw express::HttpError(400, "version: a number from 1");
        std::int64_t expiresIn = b["expiresIn"].isInt64() ? b["expiresIn"].asInt64() : 0;
        if (expiresIn < 0 || expiresIn > 10LL * 365 * 86400) throw express::HttpError(400, "expiresIn: seconds, 0 = never");

        std::string appId = system ? std::string(security::Authenticator::kSystemSigner) : caller.actor;
        auto found = co_await express::offload([auth, meta, appId, id, system]() -> std::optional<std::string> {
            if (!meta->find(id)) return std::nullopt;
            if (system) return auth->systemSecret();
            auto a = meta->findApp(appId);
            if (!a) return std::nullopt;
            return auth->secretOf(*a);
        });
        if (!found) throw express::HttpError(404, "Image not found");
        std::string rest = (version ? "v" + std::to_string(version) + "/" : "") + (tx.empty() ? "" : tx + "/") + id;
        std::int64_t expires = expiresIn ? nowSeconds() + expiresIn : 0;
        // the signature covers the path as the server sees it (decoded); the URL carries it encoded
        std::string url = deliveryBase(req) + "/img/" + security::urlToken(appId, *found, rest, expires) + "/" + encodePath(rest);
        express::Json j = express::obj("url", url);
        if (expires) j["expiresAt"] = static_cast<int64_t>(expires);
        res.json(j);
    });

    r.post("/sign/upload", need(security::Upload), [auth, meta](express::Req req, express::Res res) -> express::Task<> {
        const auto &caller = appCaller(req);
        const auto &b = req.json();
        std::map<std::string, std::string> fields;
        if (b.isObject()) {
            if (b.isMember("id")) {
                if (!b["id"].isString() || !isImageId(b["id"].asString()))
                    throw express::HttpError(422, "id must be 1-64 letters, digits, '-' or '_' (and not v + digits)");
                fields["id"] = b["id"].asString();
            }
            if (b.isMember("access")) {
                std::string a = b["access"].isString() ? b["access"].asString() : "";
                if (a != "public" && a != "private") throw express::HttpError(400, "access must be 'public' or 'private'");
                fields["access"] = a;
            }
            if (b.isMember("replace") && !b["replace"].isBool()) throw express::HttpError(400, "replace must be true or false");
            if (b.get("replace", false).asBool()) {
                if (!caller.can(security::Write)) throw express::HttpError(403, "Signing a replace needs the 'write' permission");
                if (!fields.count("id")) throw express::HttpError(400, "replace needs the image 'id'");
                if (fields.count("access")) throw express::HttpError(400, "replace keeps the image's access: leave 'access' out");
                auto id = fields["id"];
                auto found = co_await express::offload([meta, id] { return meta->find(id); });
                if (!found) throw express::HttpError(404, "Image not found");
                fields["replace"] = "true";
                if (b.isMember("version")) {
                    if (!b["version"].isInt() || b["version"].asInt() < 1) throw express::HttpError(400, "version must be 1 or more");
                    fields["version"] = std::to_string(b["version"].asInt());
                }
            }
        }
        fields["timestamp"] = std::to_string(nowSeconds());
        std::string appId = caller.actor;
        auto secret = co_await express::offload([auth, meta, appId]() -> std::optional<std::string> {
            auto a = meta->findApp(appId);
            if (!a) return std::nullopt;
            return auth->secretOf(*a);
        });
        if (!secret) throw express::HttpError(401, "App not found");
        fields["signature"] = security::uploadSignature(*secret, fields);
        fields["key"] = appId;
        express::Json f(::Json::objectValue);
        for (const auto &[k, v] : fields) f[k] = v;
        res.json(express::obj("uploadUrl", baseUrl(req) + "/api/v1/upload", "fields", f, "expiresAt",
                              static_cast<int64_t>(nowSeconds() + config::get().uploadSignatureTtl)));
    });

    // ---- audit log
    auto log = services.audit;
    r.get("/audit", need(Admin), [meta, log](express::Req req, express::Res res) -> express::Task<> {
        metadata::AuditQuery q;
        q.limit = std::clamp(std::atoi(req.query("limit", "50").c_str()), 1, 500);
        q.offset = std::max(0, std::atoi(req.query("offset", "0").c_str()));
        q.action = req.query("action");
        q.actor = req.query("actor");
        auto [rows, total] = co_await express::offload([meta, log, q] {
            if (log) log->flush();  // include what happened a moment ago
            return std::make_pair(meta->listAudit(q), meta->countAudit(q));
        });
        express::Json list(::Json::arrayValue);
        for (const auto &e : rows) {
            express::Json j = express::obj("id", static_cast<int64_t>(e.id), "at", static_cast<int64_t>(e.at), "actor", e.actor,
                                           "action", e.action, "target", e.target, "ip", e.ip);
            if (!e.detail.empty()) {
                try {
                    j["detail"] = express::parseJson(e.detail);
                } catch (const std::exception &) {
                    j["detail"] = e.detail;
                }
            }
            list.append(j);
        }
        res.json(express::obj("total", static_cast<int64_t>(total), "count", static_cast<int64_t>(rows.size()), "limit",
                              q.limit, "offset", q.offset, "entries", list));
    });
}

}  // namespace imagepp::routes
