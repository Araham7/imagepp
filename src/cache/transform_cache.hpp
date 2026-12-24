#pragma once
/* TransformCache (Stage 3): every transformation result is made once and kept in Storage.

     key = "derived/<image id>/<sha256(canonical transform | format), 32 hex>.<ext>"

   - The bytes go through the normal Storage interface (local disk now, S3 later), next to the
     originals, so a backup of the storage folder includes the cache.
   - The database keeps one row per result (size, last access) for the size limit: when the cache is
     over maxBytes, the sweeper deletes the least recently used results until it is under 90 %.
   - Last-access times are collected in memory and written in batches (no database write per hit).
   - A cached file whose first bytes don't look like its format is deleted and made again.
   - Deleting an image deletes its whole derived/<id>/ folder.

   All methods block (disk / database): call them inside express::offload().                      */

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>

#include "metadata/metadata_store.hpp"
#include "storage/storage.hpp"

namespace imagepp::cache {

struct CacheOptions {
    bool enabled = true;
    std::uint64_t maxBytes = 2ull * 1024 * 1024 * 1024;  // 2 GB
    int sweepIntervalSeconds = 300;
};

struct CacheStats {
    bool enabled = false;
    std::int64_t entries = 0;
    std::int64_t bytes = 0;
    std::uint64_t maxBytes = 0;
    std::uint64_t hits = 0;     // since start
    std::uint64_t misses = 0;
    std::uint64_t renders = 0;  // images actually made (misses that shared another request's work don't count)
    std::uint64_t shared = 0;   // requests that waited for an identical request instead of rendering
    double hitRate = 0;         // hits / (hits + misses)
};

class TransformCache {
  public:
    TransformCache(std::shared_ptr<storage::Storage> storage, std::shared_ptr<metadata::MetadataStore> meta,
                   CacheOptions options);
    ~TransformCache();  // stops the sweeper thread
    TransformCache(const TransformCache &) = delete;
    TransformCache &operator=(const TransformCache &) = delete;

    void startSweeper();  // background thread: flush access times + evict every sweepIntervalSeconds
    bool enabled() const { return opt_.enabled; }

    // stable id of (transform, output format): used for the cache key and the ETag
    static std::string fingerprint(const std::string &canonicalTransform, const std::string &format);
    static std::string keyFor(const std::string &imageId, const std::string &fingerprint, const std::string &ext);
    // what delivery and eager transforms both use: the version is part of it (v2 / v3 never mix)
    static std::string versionedFingerprint(const std::string &canonicalTransform, int version, const std::string &format) {
        return fingerprint(canonicalTransform + "|v" + std::to_string(version), format);
    }

    struct Hit {
        std::optional<std::string> path;  // local file (send with sendFile), or ...
        std::string bytes;                // ... the bytes, for storage without local files
        bool remote = false;              // lookupAny on a driver without files: read with getRange
        std::uint64_t size = 0;
    };
    // nullopt = not cached (or the cached file was broken and has been removed)
    std::optional<Hit> lookup(const std::string &key, const std::string &format);
    void store(const std::string &key, const std::string &imageId, const std::string &bytes);
    // Stage 11: a result that is a file (videos); kept even with CACHE_ENABLED=false (jobs need a place)
    void storeFile(const std::string &key, const std::string &imageId, const std::string &path);
    std::optional<Hit> lookupAny(const std::string &key);  // no format check (videos, playlists)

    std::int64_t purgeImage(const std::string &imageId);  // files removed
    std::int64_t purgeAll();

    void flushAccess();  // write collected last-access times
    void sweep();        // flushAccess + evict down to 90 % of maxBytes when over the limit

    void countMiss() { misses_++; }
    void countRender() { renders_++; }
    void countShared() { shared_++; }
    CacheStats stats() const;  // reads the database

  private:
    std::shared_ptr<storage::Storage> storage_;
    std::shared_ptr<metadata::MetadataStore> meta_;
    CacheOptions opt_;

    std::mutex accessMutex_;
    std::unordered_map<std::string, std::int64_t> pendingAccess_;  // key -> unix seconds

    std::mutex sweepMutex_;  // one sweep at a time
    std::atomic<std::uint64_t> hits_{0}, misses_{0}, renders_{0}, shared_{0}, storesSinceSweep_{0};

    std::thread sweeper_;
    std::mutex stopMutex_;
    std::condition_variable stopCv_;
    bool stopping_ = false;
    bool wakeUp_ = false;
};

// the HLS / DASH package folder a cache key is in ("derived/<id>/<token>"), or "" for a plain result
std::string streamFolderOf(const std::string &key);

// do the first bytes look like `format` ("jpeg" | "png" | "webp" | "avif")?
bool looksLike(const std::string &format, std::string_view head);

}  // namespace imagepp::cache
