#pragma once
/* MetadataStore: what imagepp knows about each image (id, format, size, where the bytes are).
   The bytes themselves live in Storage; this is the "database" half.

   Routes only talk to this interface, so the backend can change without touching them:
     METADATA_DRIVER=sqlite   (now: one file, nothing to install)
     later: MySQL / Postgres / nevla (MongoDB) / your own database, as one more driver.

   Like Storage, the methods block: inside a handler run them with express::offload().               */

#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace imagepp::config {
struct Config;
}

namespace imagepp::metadata {

class MetadataError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

struct ImageRecord {
    std::string id;            // public id, used in URLs: /img/<id>
    std::string format;        // "jpeg" | "png" | "webp"
    std::string mime;          // "image/jpeg" ...
    int width = 0;
    int height = 0;
    std::uint64_t bytes = 0;
    std::string storageKey;    // where Storage keeps the original: "originals/<id>.jpg"
    std::string originalName;  // file name on the uploader's computer (display only, never used as a path)
    std::int64_t createdAt = 0;  // unix seconds (first upload)
    // Stage 3.5
    int version = 1;              // goes up by one on every replace: /img/v<version>/<id>
    std::int64_t updatedAt = 0;   // unix seconds of the current version (= createdAt until replaced)
    std::int64_t deletedAt = 0;   // 0 = live; otherwise in the trash since then (unix seconds)
    // Stage 4
    std::string access = "public";  // "private": delivered only through signed URLs

    bool trashed() const { return deletedAt != 0; }
};

// an app that talks to imagepp (Stage 4). Its secret is never stored: it is derived from
// MASTER_SECRET + id + salt (see security/signing.hpp), so a stolen database reveals no secrets.
struct AppRecord {
    std::string id;           // public key id, "ak_..."
    std::string name;
    std::string permissions;  // "upload,read,write,admin" (any subset)
    std::string salt;         // random; changed by rotate -> new secret
    std::int64_t createdAt = 0;
    std::int64_t lastUsedAt = 0;
    std::int64_t revokedAt = 0;  // 0 = active
};

// one line of the audit log (Stage 4)
struct AuditEntry {
    std::int64_t id = 0;   // set by the store
    std::int64_t at = 0;   // unix seconds
    std::string actor;     // "root" (API_KEY), an app id, or "signed-upload:<app id>"
    std::string action;    // "image.upload", "image.delete", "app.create", ...
    std::string target;    // image id / app id / ""
    std::string ip;
    std::string detail;    // small JSON text
};

struct AuditQuery {
    int limit = 50;
    int offset = 0;
    std::string action;  // exact match, "" = any
    std::string actor;   // exact match, "" = any
};

// an older version of an image, kept after a replace (Stage 3.5). The current one is the ImageRecord.
struct VersionRecord {
    std::string imageId;
    int version = 0;
    std::string format;
    std::string mime;
    int width = 0;
    int height = 0;
    std::uint64_t bytes = 0;
    std::string storageKey;
    std::string originalName;
    std::int64_t createdAt = 0;  // when this version was uploaded
};

// one cached transformation result (Stage 3): the bytes live in Storage under `key`
struct DerivedRecord {
    std::string key;      // "derived/<image id>/<hash>.webp"
    std::string imageId;
    std::uint64_t bytes = 0;
    std::int64_t createdAt = 0;   // unix seconds
    std::int64_t lastAccess = 0;  // unix seconds, updated in batches
};

struct DerivedStats {
    std::int64_t entries = 0;
    std::int64_t bytes = 0;
};

class MetadataStore {
  public:
    virtual ~MetadataStore() = default;
    virtual std::string driver() const = 0;

    virtual void insert(const ImageRecord &r) = 0;  // throws MetadataError if the id exists
    // live images only (not in the trash)
    virtual std::optional<ImageRecord> find(const std::string &id) const = 0;
    // live or in the trash
    virtual std::optional<ImageRecord> findAny(const std::string &id) const = 0;
    // deletes the row for good, with its versions and derived rows; false if it did not exist
    virtual bool remove(const std::string &id) = 0;
    // live images, newest first
    virtual std::vector<ImageRecord> list(int limit, int offset) const = 0;
    virtual std::int64_t count() const = 0;

    // ---- trash (Stage 3.5)
    // deletedAt = when (0 = take it out of the trash); false if the id does not exist
    virtual bool setDeleted(const std::string &id, std::int64_t when) = 0;
    // trashed images, most recently deleted first
    virtual std::vector<ImageRecord> listTrash(int limit, int offset) const = 0;
    virtual std::int64_t countTrash() const = 0;
    // trashed before `before` (unix seconds), oldest first
    virtual std::vector<ImageRecord> trashedBefore(std::int64_t before, int limit) const = 0;

    // ---- versions (Stage 3.5)
    // one transaction: `previous` goes to the version history, `current` replaces the images row
    virtual void replaceCurrent(const ImageRecord &current, const VersionRecord &previous) = 0;
    // older versions of an image, newest first
    virtual std::vector<VersionRecord> versions(const std::string &id) const = 0;
    virtual std::optional<VersionRecord> findVersion(const std::string &id, int version) const = 0;
    virtual bool removeVersion(const std::string &id, int version) = 0;

    // ---- access (Stage 4): "public" | "private"
    virtual bool setAccess(const std::string &id, const std::string &access) = 0;

    // ---- apps (Stage 4)
    virtual void insertApp(const AppRecord &a) = 0;  // throws MetadataError if the id exists
    virtual std::optional<AppRecord> findApp(const std::string &id) const = 0;
    virtual std::vector<AppRecord> listApps() const = 0;  // newest first, revoked included
    virtual bool updateApp(const AppRecord &a) = 0;        // name, permissions, salt, revokedAt
    virtual void touchApp(const std::string &id, std::int64_t when) = 0;

    // ---- audit log (Stage 4)
    virtual void appendAudit(const std::vector<AuditEntry> &entries) = 0;
    virtual std::vector<AuditEntry> listAudit(const AuditQuery &q) const = 0;  // newest first
    virtual std::int64_t countAudit(const AuditQuery &q) const = 0;
    virtual std::int64_t pruneAudit(std::int64_t before) = 0;  // returns rows removed

    // ---- rename (Stage 3.5): the row, its versions and its trash state move to `to`.
    // Its derived (cached) rows are dropped: purge their files first. Throws MetadataError if `to` exists.
    virtual bool rename(const std::string &from, const std::string &to) = 0;

    // ---- transform cache bookkeeping. Removing an image also removes its derived rows.
    virtual void upsertDerived(const DerivedRecord &r) = 0;
    // last_access = `when` for each key that exists (one transaction)
    virtual void touchDerived(const std::vector<std::string> &keys, std::int64_t when) = 0;
    virtual DerivedStats derivedStats() const = 0;
    virtual std::vector<DerivedRecord> leastRecentlyUsed(int limit) const = 0;  // oldest last_access first
    virtual void removeDerived(const std::vector<std::string> &keys) = 0;
    virtual std::int64_t removeDerivedOf(const std::string &imageId) = 0;  // rows removed
    virtual std::int64_t removeAllDerived() = 0;

    virtual void healthCheck() const = 0;  // throws MetadataError if the database cannot be used
};

// the driver chosen by METADATA_DRIVER
std::shared_ptr<MetadataStore> make(const config::Config &c);

}  // namespace imagepp::metadata
