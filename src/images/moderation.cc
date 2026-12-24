#include "cluster/cluster.hpp"
#include "images/moderation.hpp"

#include <express/express.hpp>

#include <chrono>
#include <cstdio>

#include "security/auth.hpp"

namespace imagepp::images {

namespace {
std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}
bool inFolder(const std::string &folder, const std::string &scope) {
    return folder == scope || (folder.size() > scope.size() && folder.compare(0, scope.size(), scope) == 0 &&
                               folder[scope.size()] == '/');
}
}  // namespace

std::string moderationMode(const ModerationOptions &o, const std::string &folder, const std::string &presetSetting) {
    if (presetSetting == "none") return "";
    if (presetSetting == "manual" || presetSetting == "auto") return presetSetting;
    if (o.mode != "manual" && o.mode != "auto") return "";
    if (o.folders.empty()) return o.mode;
    for (const auto &f : o.folders)
        if (inFolder(folder, f)) return o.mode;
    return "";
}

bool needsModeration(const ModerationOptions &o, const std::string &folder, const std::string &presetSetting) {
    return !moderationMode(o, folder, presetSetting).empty();
}

bool mayViewUnapproved(bool isSigned, unsigned perms) {
    return isSigned && (perms & (security::Admin | security::Moderate)) != 0;
}

bool validStatus(const std::string &s) { return s == "approved" || s == "pending" || s == "rejected"; }

Moderation::Moderation(std::shared_ptr<metadata::MetadataStore> meta, std::shared_ptr<cache::TransformCache> cache,
                       std::shared_ptr<ImageService> images, ModerationOptions options)
    : meta_(std::move(meta)), cache_(std::move(cache)), images_(std::move(images)), opt_(std::move(options)) {}

Moderation::~Moderation() {
    {
        std::lock_guard<std::mutex> lk(m_);
        stopping_ = true;
    }
    cv_.notify_all();
    if (sweeper_.joinable()) sweeper_.join();
}

Moderation::Decision Moderation::decide(const std::string &id, const std::string &status, const std::string &by,
                                        const std::string &reason) {
    if (status != "approved" && status != "rejected") throw express::HttpError(400, "status: approved or rejected");
    auto rec = meta_->find(id);  // live only: restore it from the trash first
    if (!rec) throw express::HttpError(404, "Image not found");
    Decision d;
    std::string r = status == "rejected" ? reason.substr(0, 500) : "";
    d.changed = rec->moderation != status || rec->moderationReason != r;
    if (d.changed) {
        auto at = nowSeconds();
        meta_->setModeration(id, status, by, at, r);
        rec->moderation = status;
        rec->moderatedBy = by;
        rec->moderatedAt = at;
        rec->moderationReason = r;
    }
    // a rejected image's resized copies must not linger anywhere
    if (status == "rejected" && cache_) cache_->purgeImage(id);
    d.image = *rec;
    return d;
}

void Moderation::markPending(const std::string &id) {
    meta_->setModeration(id, "pending", "", nowSeconds(), "");
    if (cache_) cache_->purgeImage(id);
}

std::vector<metadata::ImageRecord> Moderation::sweepRejected() {
    std::vector<metadata::ImageRecord> out;
    if (opt_.rejectedTrashDays <= 0 || !images_ || !cluster::isLeader()) return out;
    auto before = nowSeconds() - static_cast<std::int64_t>(opt_.rejectedTrashDays) * 86400;
    for (int round = 0; round < 50; round++) {
        auto batch = meta_->moderatedBefore("rejected", before, 100);
        if (batch.empty()) break;
        for (const auto &r : batch) {
            try {
                out.push_back(images_->remove(r.id, false));
            } catch (const std::exception &) {
            }
        }
    }
    return out;
}

void Moderation::startSweeper(int intervalSeconds, std::function<void(const metadata::ImageRecord &)> onTrashed) {
    if (opt_.rejectedTrashDays <= 0 || sweeper_.joinable()) return;
    sweeper_ = std::thread([this, intervalSeconds, onTrashed] {
        while (true) {
            try {
                for (const auto &r : sweepRejected())
                    if (onTrashed) onTrashed(r);
            } catch (const std::exception &e) {
                std::fprintf(stderr, "moderation sweeper: %s\n", e.what());
            }
            std::unique_lock<std::mutex> lk(m_);
            if (cv_.wait_for(lk, std::chrono::seconds(intervalSeconds), [this] { return stopping_; })) return;
        }
    });
}

}  // namespace imagepp::images
