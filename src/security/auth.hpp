#pragma once
/* Authenticator (Stage 4): who is calling, and may they do this?

   Credentials (management API, /api/v1):
     Authorization: Bearer <API_KEY>                 root: every permission (the bootstrap key)
     Authorization: Bearer <appId>:<secret>          an app
     Authorization: Basic base64(<appId>:<secret>)   an app (Cloudinary-style)
     X-API-Key: <API_KEY> | <appId>:<secret>         either, for clients that can't set Authorization

   Permissions of an app: any of
     upload  POST /upload, POST /sign/upload
     read    list / info / versions / trash / cache stats, POST /sign/url
     write   replace, delete, restore, rename, versions, access, purge one image's cache
     admin   everything, incl. apps, audit log, emptying the trash / whole cache, webhooks
     moderate  list pending images, approve / reject, see them through signed URLs (Stage 10c)

   App secrets are derived from MASTER_SECRET (security/signing.hpp). Lookups of apps are cached
   for 30 s; revoke / rotate / update clear the cache at once (same process).                     */

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "metadata/metadata_store.hpp"
#include "security/signing.hpp"

namespace imagepp::security {

enum Permission : unsigned { Upload = 1, Read = 2, Write = 4, Admin = 8, Moderate = 16 };

// "upload,read" -> Upload|Read; throws std::invalid_argument on an unknown name
unsigned parsePermissions(const std::string &csv);
std::string permissionsString(unsigned perms);  // canonical order: upload,read,write,admin,moderate
std::vector<std::string> permissionsList(unsigned perms);

struct Principal {
    std::string actor;    // "root" or the app id
    std::string name;     // app name ("root" for API_KEY)
    unsigned perms = 0;
    bool isRoot() const { return actor == "root"; }
    bool can(Permission p) const { return (perms & Admin) || (perms & p); }
};

enum class UrlCheck { Ok, Malformed, UnknownApp, NoPermission, BadSignature, Expired };

struct NewApp {
    metadata::AppRecord app;
    std::string secret;  // shown once
};

class Authenticator {
  public:
    Authenticator(std::shared_ptr<metadata::MetadataStore> meta, std::string rootKey, std::string masterSecret);

    bool signingEnabled() const { return !master_.empty(); }
    bool open() const { return root_.empty(); }  // development without API_KEY

    // nullopt when no credentials were sent; throws express::HttpError(401) when they are wrong.
    std::optional<Principal> fromHeaders(const std::string &authorization, const std::string &xApiKey);

    // signed upload form fields (key, timestamp, signature, ...): the app's principal, or 401
    Principal verifyUpload(const std::map<std::string, std::string> &fields, std::int64_t now, int ttlSeconds);

    // perms (optional): the signing app's permissions when the check is Ok
    UrlCheck verifyUrl(const UrlToken &token, const std::string &rest, std::int64_t now, unsigned *perms = nullptr);

    // apps (need MASTER_SECRET; 503 otherwise)
    NewApp createApp(const std::string &name, unsigned perms);
    NewApp rotate(const std::string &appId);   // 404 / 409 if revoked
    metadata::AppRecord revoke(const std::string &appId);
    metadata::AppRecord update(const std::string &appId, std::optional<std::string> name, std::optional<unsigned> perms);
    std::string secretOf(const metadata::AppRecord &a) const { return deriveSecret(master_, a.id, a.salt); }

    // ---- Stage 9: dashboard sessions + the system URL signer
    // What a session remembers about its caller: the app's salt (rotate changes it) or, for root, a
    // fingerprint of API_KEY. "" = unknown / revoked app.
    std::string sessionSalt(const std::string &actor);
    // the caller as it is now (current permissions); nullopt once the app is revoked or rotated,
    // or API_KEY changed since `salt` was taken
    std::optional<Principal> current(const std::string &actor, const std::string &salt);
    // Signed preview URLs made by the server itself (dashboard thumbnails, root's /sign/url):
    // app id "_sys", may read + see pending images. Its secret depends on MASTER_SECRET and API_KEY.
    static constexpr const char *kSystemSigner = "_sys";
    std::optional<std::string> systemSecret() const;

  private:
    // active app + its secret, from cache or the store
    std::optional<std::pair<metadata::AppRecord, std::string>> app(const std::string &appId);
    void forget(const std::string &appId);
    void touch(const std::string &appId);
    Principal principalOf(const metadata::AppRecord &a) const;
    void needSigning() const;

    std::shared_ptr<metadata::MetadataStore> meta_;
    std::string root_;
    std::string master_;

    struct Cached {
        metadata::AppRecord app;
        std::string secret;
        std::chrono::steady_clock::time_point loaded;
        std::chrono::steady_clock::time_point touched;
    };
    std::mutex m_;
    std::unordered_map<std::string, Cached> cache_;
    std::unordered_map<std::string, std::chrono::steady_clock::time_point> missing_;  // unknown ids, briefly
};

}  // namespace imagepp::security
