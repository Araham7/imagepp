#pragma once
/* Manual moderation (Stage 10c): new uploads wait for a person to approve them.

   Which uploads:  MODERATION=manual                 -> every new upload
                   MODERATION=auto                   -> every new upload gets an AI score (Stage 10d,
                                                        images/analysis.hpp): approved / pending / rejected
                   MODERATION=manual + MODERATION_FOLDERS=ugc,users  -> only uploads into those folders (and below)
                   preset {"moderation": "manual"}  -> uploads with that preset (even when MODERATION=off)
                   preset {"moderation": "auto"}    -> the AI decides for that preset's uploads
                   preset {"moderation": "none"}    -> never (trusted presets)
   Images that existed before 0.13.0 count as approved.

   pending / rejected images are not delivered: /img answers 404, from the cache too, unless the URL
   is signed by an app with the "moderate" or "admin" permission (so a review screen can show them).
   approve -> delivered normally. reject -> hidden, its derived cache files deleted; with
   MODERATION_REJECTED_TRASH_DAYS=N it moves to the trash N days later.                           */

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <condition_variable>
#include <vector>

#include "cache/transform_cache.hpp"
#include "images/image_service.hpp"
#include "metadata/metadata_store.hpp"

namespace imagepp::images {

struct ModerationOptions {
    std::string mode = "off";          // off | manual | auto
    std::vector<std::string> folders;  // empty = every folder (with manual)
    int rejectedTrashDays = 0;         // 0 = rejected images stay hidden (not trashed)
};

// should a new upload into `folder` (with the preset's "moderation" setting, "" if none) wait for approval?
bool needsModeration(const ModerationOptions &o, const std::string &folder, const std::string &presetSetting);
// how: "" (not moderated), "manual" (a person) or "auto" (the AI score decides)
std::string moderationMode(const ModerationOptions &o, const std::string &folder, const std::string &presetSetting);
// may this caller see pending / rejected images? (a signed URL of an app with moderate or admin)
bool mayViewUnapproved(bool isSigned, unsigned perms);
bool validStatus(const std::string &s);  // approved | pending | rejected

class Moderation {
  public:
    Moderation(std::shared_ptr<metadata::MetadataStore> meta, std::shared_ptr<cache::TransformCache> cache,
               std::shared_ptr<ImageService> images, ModerationOptions options);
    ~Moderation();
    Moderation(const Moderation &) = delete;
    Moderation &operator=(const Moderation &) = delete;

    const ModerationOptions &options() const { return opt_; }
    bool needs(const std::string &folder, const std::string &presetSetting) const {
        return needsModeration(opt_, folder, presetSetting);
    }
    std::string mode(const std::string &folder, const std::string &presetSetting) const {
        return moderationMode(opt_, folder, presetSetting);
    }

    // approve / reject one image. 404 unknown or trashed. Returns the updated record and whether the
    // status changed (a second approve is a no-op, no webhook).
    struct Decision {
        metadata::ImageRecord image;
        bool changed = false;
    };
    Decision decide(const std::string &id, const std::string &status, const std::string &by, const std::string &reason);
    // back to pending (a replaced image in a moderated scope)
    void markPending(const std::string &id);

    // rejected images older than rejectedTrashDays go to the trash; returns them
    std::vector<metadata::ImageRecord> sweepRejected();
    void startSweeper(int intervalSeconds, std::function<void(const metadata::ImageRecord &)> onTrashed);

  private:
    std::shared_ptr<metadata::MetadataStore> meta_;
    std::shared_ptr<cache::TransformCache> cache_;
    std::shared_ptr<ImageService> images_;
    ModerationOptions opt_;

    std::thread sweeper_;
    std::mutex m_;
    std::condition_variable cv_;
    bool stopping_ = false;
};

}  // namespace imagepp::images
