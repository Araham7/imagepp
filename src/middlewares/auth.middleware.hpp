#pragma once
/* Auth middleware for /api/v1 (Stage 4).

     r.use(authenticate(auth));          // who is it? (sets req "principal"; wrong credentials -> 401)
     r.get("/images", need(Read), ...);  // may they? (no credentials -> 401, missing permission -> 403)

   Credentials: see security/auth.hpp. Without API_KEY (development only) requests without
   credentials act as root, like before. Image delivery (/img) has its own rules (signed URLs).    */

#include <express/express.hpp>

#include <memory>

#include "security/auth.hpp"

namespace imagepp::middlewares {

express::Middleware authenticate(std::shared_ptr<security::Authenticator> auth);
express::Middleware need(security::Permission p);

// the caller, set by authenticate(); nullptr if none
const security::Principal *principal(const express::Req &req);

}  // namespace imagepp::middlewares
