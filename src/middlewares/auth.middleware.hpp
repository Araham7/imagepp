#pragma once
/* Auth middleware for /api/v1 (Stage 4).

     r.use(authenticate(auth));          // who is it? (sets req "principal"; wrong credentials -> 401)
     r.get("/images", need(Read), ...);  // may they? (no credentials -> 401, missing permission -> 403)

   Credentials: see security/auth.hpp. Without API_KEY (development only) requests without
   credentials act as root, like before. Image delivery (/img) has its own rules (signed URLs).

   Stage 9: the dashboard logs in once (POST /api/v1/session) and then sends the ipp_session cookie
   instead of a key. Requests with the cookie that change something (anything but GET / HEAD)
   need X-CSRF-Token, and a cross-site Origin is refused. A key header always wins over the cookie. */

#include <express/express.hpp>

#include <memory>

#include "security/auth.hpp"
#include "security/sessions.hpp"

namespace imagepp::middlewares {

inline constexpr const char *kSessionCookie = "ipp_session";

express::Middleware authenticate(std::shared_ptr<security::Authenticator> auth,
                                 std::shared_ptr<security::Sessions> sessions = nullptr);
express::Middleware need(security::Permission p);

// the caller, set by authenticate(); nullptr if none
const security::Principal *principal(const express::Req &req);
// the dashboard session behind this request; nullptr when it came with a key (or nothing)
const security::ActiveSession *session(const express::Req &req);

}  // namespace imagepp::middlewares
