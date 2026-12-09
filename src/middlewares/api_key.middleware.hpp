#pragma once
/* requireApiKey: protects the management API (/api/v1) with one admin key from API_KEY.

     Authorization: Bearer <API_KEY>        (or)        X-API-Key: <API_KEY>

   Missing or wrong key -> 401 {"error": "..."} + WWW-Authenticate: Bearer.
   Image delivery (/img/<id>) stays public: <img src="..."> cannot send headers.
   Without API_KEY (development only; production refuses to start) the API stays open.
   Multiple keys, per-app secrets and signed URLs come in Stage 4.                                    */
#include <express/express.hpp>

#include <string>

namespace imagepp::middlewares {

// pure check, used by the middleware and the tests: does this request carry `key`?
bool hasValidApiKey(const std::string &authorizationHeader, const std::string &xApiKeyHeader, const std::string &key);

express::Middleware requireApiKey(std::string key);

}  // namespace imagepp::middlewares
