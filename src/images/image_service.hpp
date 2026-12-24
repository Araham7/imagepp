#pragma once
/* ImageService (Stage 3.5): everything that changes an image's life after upload, in one place, so
   the bytes (Storage), the rows (MetadataStore) and the resized copies (TransformCache) stay in step.

     remove(id)              -> into the trash (or for good with permanent=true / TRASH_RETENTION_DAYS=0)
     restore(id)             -> out of the trash, same id, same URLs
     replace(id, bytes)      -> new current version; the old one goes to the version history
     restoreVersion(id, 3)   -> version 3 becomes the current one again (as a new version)
     rename(id, "user-42")   -> new id; /img/<old id> stops working
     purgeExpiredTrash()     -> trash older than TRASH_RETENTION_DAYS is deleted for good (janitor thread)

   Errors that a client caused are express::HttpError (404 / 409 / 422), so routes just let them through.
   All methods block (disk + SQLite): call them inside express::offload().
   Writes to one image are serialized with a mutex, so two replaces at once can't both become "v2". */

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "cache/transform_cache.hpp"
#include "image/image_info.hpp"
#include "metadata/metadata_store.hpp"
#include "storage/storage.hpp"

namespace imagepp::images {

struct Options {
    int trashRetentionDays = 30;  // 0 = no trash: remove() deletes for good
    int maxVersions = 10;         // older versions kept per image; 0 = none
};

struct NewVersion {
    std::string bytes;
    image::Info info;
    std::string originalName;
    // Stage 11: a video / audio lives in a file (`bytes` stays empty); the routes fill these
    std::string path;          // the file to store
    std::shared_ptr<void> keep;  // keeps that file (a temporary) alive
    std::string media;         // probe JSON
    std::string hash, placeholder, poster;
    std::uint64_t size = 0;
    std::int64_t durationMs = 0;
    bool isMedia() const { return !media.empty(); }
};

class ImageService {
  public:
    ImageService(std::shared_ptr<storage::Storage> storage, std::shared_ptr<metadata::MetadataStore> meta,
                 std::shared_ptr<cache::TransformCache> cache, Options options);
    ~ImageService();  // stops the janitor
    ImageService(const ImageService &) = delete;
    ImageService &operator=(const ImageService &) = delete;

    const Options &options() const { return opt_; }
    bool trashEnabled() const { return opt_.trashRetentionDays > 0; }
    // when a trashed record will be deleted for good (unix seconds)
    std::int64_t purgeAt(const metadata::ImageRecord &r) const;

    // a fresh storage key for an original: "originals/<random>.<ext>" (never reused, even after a rename)
    static std::string newOriginalKey(const std::string &ext);
    static std::string contentHash(const std::string &bytes);    // sha256 hex
    static std::string placeholderFor(const std::string &bytes);  // "" if it can't be made

    // trash (soft) or delete for good. 404 if unknown. Removing something already in the trash
    // without `permanent` is a no-op. Returns the record (with deletedAt set when it went to the trash).
    metadata::ImageRecord remove(const std::string &id, bool permanent);
    // 404 if not in the trash (a live image is returned as is)
    metadata::ImageRecord restore(const std::string &id);
    // deletes every trashed image now; returns how many
    std::int64_t emptyTrash();
    // deletes trashed images older than the retention; returns how many
    std::int64_t purgeExpiredTrash();

    // 404 if unknown or trashed
    metadata::ImageRecord replace(const std::string &id, const NewVersion &v);
    metadata::ImageRecord restoreVersion(const std::string &id, int version);
    // deletes one older version (404 if missing; 409 for the current one)
    void removeVersion(const std::string &id, int version);

    // 404 if unknown, 409 if `to` is taken (live or trashed), 422 if `to` is not a valid id
    metadata::ImageRecord rename(const std::string &id, const std::string &to);

    // live image, or one of its older versions, as a record (for delivery). nullopt if missing.
    std::optional<metadata::ImageRecord> resolve(const std::string &id, std::optional<int> version) const;

    void startJanitor(int intervalSeconds);  // background purgeExpiredTrash

    // called on the deleting thread after an image is deleted for good (webhooks: image.purged)
    void setOnPurged(std::function<void(const std::string &id)> fn) { onPurged_ = std::move(fn); }

  private:
    void deleteForGood(const metadata::ImageRecord &r);
    void pruneVersions(const std::string &id);
    metadata::ImageRecord replaceLocked(const metadata::ImageRecord &cur, const NewVersion &v);

    std::shared_ptr<storage::Storage> storage_;
    std::shared_ptr<metadata::MetadataStore> meta_;
    std::shared_ptr<cache::TransformCache> cache_;
    Options opt_;
    std::mutex writeMutex_;
    std::function<void(const std::string &)> onPurged_;

    std::thread janitor_;
    std::mutex stopMutex_;
    std::condition_variable stopCv_;
    bool stopping_ = false;
};

}  // namespace imagepp::images
