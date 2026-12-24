#pragma once
/* Dashboard logins (Stage 9).

     POST /api/v1/session {"key": "<API_KEY or appId:secret>"}  -> cookie ipp_session + a CSRF token

   - Only keys with "admin" or "moderate" may log in (root API_KEY counts as admin).
   - The cookie holds 32 random bytes; the database keeps only their SHA-256, so a copied database
     opens no session.
   - A session ends after SESSION_IDLE_MINUTES without a request, after SESSION_MAX_HOURS in any
     case, on logout, and as soon as its app is revoked or rotated (or API_KEY changes, for root).
   - Requests that change something must send X-CSRF-Token: <the token from the login>.
   - LOGIN_RATE_LIMIT failed logins per IP per 15 minutes, then 429 until the window has passed.
   - At most 20 sessions per key: logging in a 21st time ends the oldest one.

   Methods block (SQLite): call them inside express::offload(), or from a middleware (check() is
   served from memory most of the time).                                                         */

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include "metadata/metadata_store.hpp"
#include "security/auth.hpp"

namespace imagepp::security {

struct SessionOptions {
    int idleSeconds = 30 * 60;
    int maxSeconds = 12 * 3600;
    int loginLimit = 5;             // failed logins per IP ...
    int loginWindowSeconds = 15 * 60;  // ... in this window
    int maxPerActor = 20;
    int maxEmbedPerActor = 1000;  // Media Library widget tokens of one key (apart from the 20 logins)
};

struct NewSession {
    std::string token;  // goes into the cookie, never stored
    std::string csrf;
    std::int64_t expiresAt = 0;
    Principal principal;
};

struct ActiveSession {
    Principal principal;  // with the app's current permissions
    std::string tokenHash;
    std::string csrf;
    std::int64_t createdAt = 0, expiresAt = 0;
    std::int64_t idleExpiresAt = 0;  // last request + idle timeout (never after expiresAt)
    bool embed = false;              // a Media Library widget token (read + upload only)
};

class Sessions {
  public:
    using Clock = std::function<std::int64_t()>;  // unix seconds (tests pass their own)
    Sessions(std::shared_ptr<metadata::MetadataStore> meta, std::shared_ptr<Authenticator> auth, SessionOptions o = {},
             Clock clock = {});

    const SessionOptions &options() const { return opt_; }

    // throws express::HttpError: 400 (no key), 401 (wrong key), 403 (key may not log in), 429 (too many failures)
    NewSession login(const std::string &key, const std::string &ip, const std::string &userAgent);
    // nullopt: unknown, expired, idle too long, or its app was revoked / rotated. Counts as activity.
    std::optional<ActiveSession> check(const std::string &token);
    // a session for a key that already proved itself, at most maxSeconds (and SESSION_MAX_HOURS).
    // kind "embed" (the Media Library widget's iframe token, 0.21.1): its own limit of tokens per key, so
    // many page views never end the key's dashboard logins; no idle timeout (it lasts its ttl); and only
    // the key's read + upload permissions, whatever else the key may do
    NewSession issue(const Principal &p, const std::string &ip, const std::string &userAgent, int maxSeconds,
                     const std::string &kind = "login");
    // what an embed token may do with a key of these permissions
    static unsigned embedPermissions(unsigned keyPerms);
    void logout(const std::string &token);
    std::int64_t endAllOf(const std::string &actor);  // every session of a key (after rotate / revoke)
    std::int64_t prune();                             // forget expired sessions (janitor)

    static std::string hashToken(const std::string &token);
    // constant-time comparison of the X-CSRF-Token header with the session's token
    static bool csrfMatches(const ActiveSession &s, const std::string &header);

  private:
    std::int64_t now() const;
    void failed(const std::string &ip);
    bool blocked(const std::string &ip);

    std::shared_ptr<metadata::MetadataStore> meta_;
    std::shared_ptr<Authenticator> auth_;
    SessionOptions opt_;
    Clock clock_;

    std::mutex m_;
    struct Cached {
        metadata::SessionRecord rec;
        std::int64_t lastWrite = 0;  // last_seen_at written to the database (at most once a minute)
    };
    std::unordered_map<std::string, Cached> cache_;                 // by token hash
    std::unordered_map<std::string, std::deque<std::int64_t>> fails_;  // by IP: times of failed logins
};

}  // namespace imagepp::security
