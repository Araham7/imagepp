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
express::Json imageJsonAt(const metadata::ImageRecord &r, const std::string &base);  // same, for a known base URL
std::string baseUrl(const express::Req &req);

// folders, tags, bulk edits, presets, named transforms (organize.routes.cc), mounted inside api()
void organizeRoutes(express::Router &r, const Services &services);
// apps, signing, audit (security.routes.cc), mounted inside api()
void securityRoutes(express::Router &r, const Services &services);
// one audit log line for this request's caller, plus the matching webhook event (Stage 10c)
void audit(const Services &s, const express::Req &req, const std::string &action, const std::string &target,
           const std::string &detail = "");
// webhooks + moderation (webhooks.routes.cc), mounted inside api()
void webhookRoutes(express::Router &r, const Services &services);
void moderationRoutes(express::Router &r, const Services &services);
// the caller's name for "moderated by"
std::string actorOf(const express::Req &req);
// cache statistics for /api/v1/cache/stats and /health
express::Json cacheJson(const cache::CacheStats &s);

}  // namespace imagepp::routes
