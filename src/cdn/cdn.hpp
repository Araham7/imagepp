#pragma once
/* CDN mode (Stage 8b): imagepp behind Cloudflare, Fastly, Bunny or any CDN that can purge by tag.

   - Every /img answer carries the image's tag twice, for each CDN's header:
       Cache-Tag: ipp-<id>,ipp-all        (Cloudflare)
       Surrogate-Key: ipp-<id> ipp-all    (Fastly, and most others)
     and, with CDN_PROVIDER=bunny (0.30.0), CDN-Tag: ipp-<id> (Bunny purges one tag per call and does
     not document several tags in one header, so "all" there is a purge of the whole pull zone).
   - When an image changes (new version, deleted, renamed, made private, rejected, cache cleared ...)
     its tag is purged; watermarks, named transformations, folder moves and "clear the whole cache"
     purge ipp-all. Purges are collected for CDN_PURGE_DELAY ms and sent together, tried 3 times.
   - CDN_URL: the URLs in API answers (url, versionUrl, eager, signed URLs) use the CDN's host.

   Providers (CDN_PROVIDER):
     cloudflare  POST {api}/zones/<CDN_ZONE_ID>/purge_cache {"tags": [...]}   Bearer CDN_API_TOKEN
     fastly      POST {api}/service/<CDN_SERVICE_ID>/purge  Surrogate-Key: a b c   Fastly-Key: CDN_API_TOKEN
     bunny       POST {api}/pullzone/<CDN_ZONE_ID>/purgeCache {"CacheTag": "ipp-<id>"} (one call per tag;
                 {} = the whole pull zone)   AccessKey: CDN_API_TOKEN
     webhook     POST CDN_PURGE_URL {"tags": [...], "ids": [...], "all": bool} signed:
                 X-Imagepp-Signature: sha256=<hex HMAC of the body with CDN_API_TOKEN>
     none        tags are still sent when CDN_TAGS=true (purge them yourself)                       */

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <express/json.hpp>

namespace imagepp::cdn {

struct Options {
    std::string provider = "none";  // none | cloudflare | fastly | bunny | webhook
    std::string url;                // CDN_URL (public base for delivery URLs), "" = PUBLIC_URL / the request's host
    bool tags = false;              // send Cache-Tag / Surrogate-Key
    std::string tagPrefix = "ipp-";
    std::string zoneId, serviceId, apiToken, purgeUrl;
    std::string apiBase;            // "" = the provider's own API (tests point it elsewhere)
    int delayMs = 1000;
};

struct Status {
    std::string provider;
    bool tags = false;
    std::string url;
    std::int64_t queued = 0, sent = 0, failed = 0, lastPurgeAt = 0;
    std::int64_t pending = 0;  // ids (and "all") waiting for the next send
    std::string lastError;
};

class Cdn {
  public:
    explicit Cdn(Options o);
    ~Cdn();
    Cdn(const Cdn &) = delete;
    Cdn &operator=(const Cdn &) = delete;

    bool tagsOn() const { return o_.tags; }
    bool purging() const { return o_.provider != "none"; }
    const Options &options() const { return o_; }
    // the two header values for an image ("" id: only the all-tag)
    std::string cacheTag(const std::string &id) const;
    std::string surrogateKey(const std::string &id) const;
    // Bunny's CDN-Tag (0.30.0): one tag, the image's own ("" for no image: send no header)
    bool bunnyTags() const { return o_.tags && o_.provider == "bunny"; }
    std::string bunnyTag(const std::string &id) const { return id.empty() ? "" : o_.tagPrefix + id; }

    void purgeImage(const std::string &id);  // queued, sent after delayMs
    void purgeAll();
    void flush();                            // send what is queued now (blocking)
    // what an audited action means for the CDN (routes call this from audit())
    void onAction(const std::string &action, const std::string &target, const std::string &detail);
    // a webhook / live event (background changes too)
    void onEvent(const std::string &type, const std::string &id);
    Status status() const;

  private:
    void run();
    bool send(const std::vector<std::string> &ids, bool all, std::string &error);
    Options o_;
    mutable std::mutex m_;
    std::condition_variable cv_;
    std::set<std::string> ids_;
    bool all_ = false, stop_ = false;
    std::thread worker_;
    Status st_;
};

}  // namespace imagepp::cdn
