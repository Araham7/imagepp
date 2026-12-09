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
    std::int64_t createdAt = 0;  // unix seconds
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
    virtual std::optional<ImageRecord> find(const std::string &id) const = 0;
    virtual bool remove(const std::string &id) = 0;  // false if it did not exist
    // newest first
    virtual std::vector<ImageRecord> list(int limit, int offset) const = 0;
    virtual std::int64_t count() const = 0;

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
