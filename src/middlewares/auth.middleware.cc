#include "middlewares/auth.middleware.hpp"

#include <cctype>

namespace imagepp::middlewares {

namespace {
// "https://img.example.com:8443/x" -> "img.example.com:8443"
std::string hostOf(const std::string &origin) {
    auto p = origin.find("://");
    if (p == std::string::npos) return "";
    std::string rest = origin.substr(p + 3);
    auto slash = rest.find('/');
    if (slash != std::string::npos) rest.resize(slash);
    for (auto &c : rest) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return rest;
}

std::string lower(std::string s) {
    for (auto &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
}  // namespace

express::Middleware authenticate(std::shared_ptr<security::Authenticator> auth, std::shared_ptr<security::Sessions> sessions) {
    return [auth, sessions](express::Req req, express::Res, express::Next next) {
        // CORS preflight carries no credentials by design; let cors() answer it
        if (req.method() == "OPTIONS") return next();
        if (auto p = auth->fromHeaders(req.header("authorization"), req.header("x-api-key"))) {
            req.set("principal", *p);
            return next();
        }
        // the Media Library widget inside another site's page (an iframe has no cookies of ours): its
        // short-lived token in a header. A header can't be added by another site's form or link, so no
        // CSRF token is needed for it.
        if (std::string t = req.header("x-imagepp-session"); sessions && !t.empty()) {
            auto s = sessions->check(t);
            if (!s) throw express::HttpError(401, "The media library's session has ended: open it again");
            req.set("principal", s->principal);
            req.set("session", *s);
            return next();
        }
        std::string token = sessions ? req.cookie(kSessionCookie) : std::string();
        if (!token.empty()) {
            if (auto s = sessions->check(token)) {
                const std::string &m = req.method();
                bool safe = m == "GET" || m == "HEAD";
                // logging in again with a stale page open must work: the login itself needs no token
                bool login = m == "POST" && req.path() == "/session";
                if (!safe && !login) {
                    std::string origin = req.header("origin");
                    if (!origin.empty() && origin != "null" && hostOf(origin) != lower(req.header("host")))
                        throw express::HttpError(403, "Cross-site request refused");
                    if (!security::Sessions::csrfMatches(*s, req.header("x-csrf-token")))
                        throw express::HttpError(403, "Missing or wrong X-CSRF-Token (the dashboard gets it at login: GET /api/v1/session)");
                }
                req.set("principal", s->principal);
                req.set("session", *s);
                return next();
            }
            req.set("staleSession", true);
        }
        if (auth->open())  // development without API_KEY (a warning was printed at startup)
            req.set("principal", security::Principal{"root", "root", security::Admin});
        next();
    };
}

const security::ActiveSession *session(const express::Req &req) {
    if (!req.has("session")) return nullptr;
    return &req.get<security::ActiveSession>("session");
}

const security::Principal *principal(const express::Req &req) {
    if (!req.has("principal")) return nullptr;
    return &req.get<security::Principal>("principal");
}

express::Middleware need(security::Permission perm) {
    return [perm](express::Req req, express::Res, express::Next next) {
        if (req.method() == "OPTIONS") return next();
        const auto *p = principal(req);
        if (!p && req.has("staleSession"))
            throw express::HttpError(401, "Your dashboard session has ended: log in again (POST /api/v1/session)");
        if (!p)
            throw express::HttpError(401, "API key required: send 'Authorization: Bearer <API_KEY or appId:secret>'")
                .header("WWW-Authenticate", "Bearer realm=\"imagepp\"");
        if (!p->can(perm))
            throw express::HttpError(403, "This key may not do that (needs the '" +
                                              security::permissionsString(static_cast<unsigned>(perm)) + "' permission)");
        next();
    };
}

}  // namespace imagepp::middlewares
