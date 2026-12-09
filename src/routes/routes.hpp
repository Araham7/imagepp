#pragma once
// Every router of imagepp. app.cc mounts them.
#include <express/express.hpp>

#include "app.hpp"

namespace imagepp::routes {

express::Router health(const Services &services);    // GET /  and  GET /health
express::Router api(const Services &services);       // /api/v1: upload, list, info, delete
express::Router delivery(const Services &services);  // /img/<id> and /img/<transforms>/<id>

// {"id", "url", "versionUrl", "version", "format", "width", ...} for API responses.
// url = PUBLIC_URL (or this request's host) + /img/<id>  (always the current version)
// versionUrl = .../img/v<version>/<id>                  (this exact version, cached forever)
express::Json imageJson(const metadata::ImageRecord &r, const express::Req &req);
std::string baseUrl(const express::Req &req);
// cache statistics for /api/v1/cache/stats and /health
express::Json cacheJson(const cache::CacheStats &s);

}  // namespace imagepp::routes
