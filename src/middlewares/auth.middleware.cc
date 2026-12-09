#include "middlewares/auth.middleware.hpp"

namespace imagepp::middlewares {

express::Middleware authenticate(std::shared_ptr<security::Authenticator> auth) {
    return [auth](express::Req req, express::Res, express::Next next) {
        // CORS preflight carries no credentials by design; let cors() answer it
        if (req.method() == "OPTIONS") return next();
        if (auto p = auth->fromHeaders(req.header("authorization"), req.header("x-api-key")))
            req.set("principal", *p);
        else if (auth->open())  // development without API_KEY (a warning was printed at startup)
            req.set("principal", security::Principal{"root", "root", security::Admin});
        next();
    };
}

const security::Principal *principal(const express::Req &req) {
    if (!req.has("principal")) return nullptr;
    return &req.get<security::Principal>("principal");
}

express::Middleware need(security::Permission perm) {
    return [perm](express::Req req, express::Res, express::Next next) {
        if (req.method() == "OPTIONS") return next();
        const auto *p = principal(req);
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
