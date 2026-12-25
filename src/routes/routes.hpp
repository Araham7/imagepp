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
// base of /img URLs in answers: CDN_URL when set, else baseUrl (Stage 8b)
std::string deliveryBase(const express::Req &req);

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
// Stage 9, dashboard (dashboard.routes.cc): /session, /system, /stats, /stats/usage, tag rename /
// delete, /transforms/validate; mounted inside api()
void dashboardRoutes(express::Router &r, const Services &services);
// GET /events (live events): mounted inside api() before its general rate limit
void eventRoutes(express::Router &r, const Services &services);
// ?thumb=w_320,h_320,c_fill on image lists: a "thumbnailUrl" per image (signed when it must be)
void addThumbnails(express::Json &images, const std::vector<metadata::ImageRecord> &rows, const express::Req &req,
                   const Services &services);
// percent-encode a delivery path for the wire ('/' stays)
std::string encodePath(const std::string &path);
// Stage 10d (ai.routes.cc): GET /ai, POST /images/:id/analyze, POST /images/:id/remove-object; inside api()
void aiRoutes(express::Router &r, const Services &services);
// resumable uploads (Stage 11); createLimit: the upload rate limit (0.27.0: a new session counts as an upload)
void uploadRoutes(express::Router &r, const Services &services, express::Middleware createLimit);
// 0.24.0 (tracks.routes.cc): subtitles / captions / chapters of a video or sound, inside api()
void trackRoutes(express::Router &r, const Services &services);
express::Json trackJson(const metadata::TrackRecord &t, const std::string &base);
express::Json tracksJson(const std::vector<metadata::TrackRecord> &list, const std::string &base);
// start the jobs for these video / audio transformations of `rec` (Stage 11); one result per entry
// base: the start of the result URLs (deliveryBase(req): CDN_URL, PUBLIC_URL or the request's own host)
express::Task<express::Json> prepareMedia(const Services &services, metadata::ImageRecord rec, std::vector<std::string> list,
                                          std::string base);
// a new version of an existing image, with its moderation and analysis (api.routes.cc).
// expectVersion > 0: only if that is still the current version (409 otherwise)
express::Task<metadata::ImageRecord> replaceImage(const Services &S, express::Req req, const std::string &id,
                                                  std::shared_ptr<images::NewVersion> v, int expectVersion);
// cache statistics for /api/v1/cache/stats and /health
express::Json cacheJson(const cache::CacheStats &s);

}  // namespace imagepp::routes
