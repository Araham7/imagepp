#include "cluster/cluster.hpp"
#include "images/image_service.hpp"
#include "video/ingest.hpp"

#include <express/crypto.hpp>
#include <express/express.hpp>

#include <chrono>
#include <cstdio>

#include "image/render.hpp"
#include "image/media.hpp"
#include "routes/ids.hpp"

namespace imagepp::images {

namespace {

std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

express::HttpError notFound() { return express::HttpError(404, "Image not found"); }

// best effort: a file we cannot delete must not stop the rest (it is unreachable without its row anyway)
void removeQuietly(storage::Storage &s, const std::string &key) {
    try {
        s.remove(key);
    } catch (const std::exception &e) {
        std::fprintf(stderr, "⚠️  could not delete %s: %s\n", key.c_str(), e.what());
    }
}

metadata::ImageRecord fromVersion(const metadata::ImageRecord &cur, const metadata::VersionRecord &v) {
    metadata::ImageRecord r = cur;
    r.format = v.format;
    r.mime = v.mime;
    r.width = v.width;
    r.height = v.height;
    r.bytes = v.bytes;
    r.storageKey = v.storageKey;
    r.originalName = v.originalName;
    r.version = v.version;
    r.updatedAt = v.createdAt;
    r.media = v.media;
    return r;
}

}  // namespace

ImageService::ImageService(std::shared_ptr<storage::Storage> storage, std::shared_ptr<metadata::MetadataStore> meta,
                           std::shared_ptr<cache::TransformCache> cache, Options options)
    : storage_(std::move(storage)), meta_(std::move(meta)), cache_(std::move(cache)), opt_(options) {}

ImageService::~ImageService() {
    {
        std::lock_guard<std::mutex> lk(stopMutex_);
        stopping_ = true;
    }
    stopCv_.notify_all();
    if (janitor_.joinable()) janitor_.join();
}

std::int64_t ImageService::purgeAt(const metadata::ImageRecord &r) const {
    return r.deletedAt + static_cast<std::int64_t>(opt_.trashRetentionDays) * 86400;
}

std::string ImageService::newOriginalKey(const std::string &ext) {
    return "originals/" + express::crypto::randomBytes(12).toString("base64url") + "." + ext;
}

std::string ImageService::contentHash(const std::string &bytes) {
    return express::crypto::createHash("sha256").update(bytes, "binary").digest("hex");
}

std::string ImageService::placeholderFor(const std::string &bytes) {
    try {
        return image::placeholderDataUri(bytes);
    } catch (const std::exception &) {
        return "";
    }
}

// ---------------------------------------------------------------- trash

void ImageService::deleteForGood(const metadata::ImageRecord &r) {
    auto old = meta_->versions(r.id);
    meta_->remove(r.id);  // row first (versions + derived rows go with it): nobody gets a link any more
    removeQuietly(*storage_, r.storageKey);
    for (const auto &v : old) removeQuietly(*storage_, v.storageKey);
    if (cache_) cache_->purgeImage(r.id);
    if (onPurged_) onPurged_(r.id);
}

metadata::ImageRecord ImageService::remove(const std::string &id, bool permanent) {
    std::lock_guard<std::mutex> lk(writeMutex_);
    auto rec = meta_->findAny(id);
    if (!rec) throw notFound();
    if (permanent || !trashEnabled()) {
        deleteForGood(*rec);
        return *rec;
    }
    if (rec->trashed()) return *rec;
    rec->deletedAt = nowSeconds();
    meta_->setDeleted(id, rec->deletedAt);
    // resized copies are cheap to make again: free the space now, keep only the original(s)
    if (cache_) cache_->purgeImage(id);
    return *rec;
}

metadata::ImageRecord ImageService::restore(const std::string &id) {
    std::lock_guard<std::mutex> lk(writeMutex_);
    auto rec = meta_->findAny(id);
    if (!rec) throw express::HttpError(404, "Image not found in the trash");
    if (!rec->trashed()) return *rec;
    meta_->setDeleted(id, 0);
    rec->deletedAt = 0;
    return *rec;
}

std::int64_t ImageService::emptyTrash() {
    std::int64_t n = 0;
    for (;;) {
        std::lock_guard<std::mutex> lk(writeMutex_);
        auto batch = meta_->listTrash(200, 0);
        if (batch.empty()) break;
        for (const auto &r : batch) deleteForGood(r);
        n += static_cast<std::int64_t>(batch.size());
    }
    return n;
}

std::int64_t ImageService::purgeExpiredTrash() {
    if (!trashEnabled()) return 0;
    std::int64_t n = 0;
    std::int64_t before = nowSeconds() - static_cast<std::int64_t>(opt_.trashRetentionDays) * 86400;
    for (;;) {
        std::lock_guard<std::mutex> lk(writeMutex_);
        auto batch = meta_->trashedBefore(before, 200);
        if (batch.empty()) break;
        for (const auto &r : batch) deleteForGood(r);
        n += static_cast<std::int64_t>(batch.size());
    }
    if (n) std::printf("🗑️  trash: deleted %lld images older than %d days for good\n", static_cast<long long>(n),
                       opt_.trashRetentionDays);
    return n;
}

void ImageService::startJanitor(int intervalSeconds) {
    if (!trashEnabled() || janitor_.joinable()) return;
    janitor_ = std::thread([this, intervalSeconds] {
        for (;;) {
            try {
                if (cluster::isLeader()) purgeExpiredTrash();
            } catch (const std::exception &e) {
                std::fprintf(stderr, "⚠️  trash cleanup failed: %s\n", e.what());
            }
            std::unique_lock<std::mutex> lk(stopMutex_);
            stopCv_.wait_for(lk, std::chrono::seconds(intervalSeconds), [this] { return stopping_; });
            if (stopping_) return;
        }
    });
}

// ---------------------------------------------------------------- versions

void ImageService::pruneVersions(const std::string &id) {
    auto old = meta_->versions(id);  // newest first
    for (std::size_t i = static_cast<std::size_t>(opt_.maxVersions); i < old.size(); i++) {
        meta_->removeVersion(id, old[i].version);
        removeQuietly(*storage_, old[i].storageKey);
    }
}

metadata::ImageRecord ImageService::replaceLocked(const metadata::ImageRecord &cur, const NewVersion &v) {
    metadata::VersionRecord previous{cur.id,     cur.version,     cur.format,       cur.mime,      cur.width,
                                     cur.height, cur.bytes,       cur.storageKey,   cur.originalName,
                                     cur.updatedAt ? cur.updatedAt : cur.createdAt, cur.media};
    metadata::ImageRecord next = cur;
    next.format = v.info.name;
    next.mime = v.info.mime;
    next.width = v.info.width;
    next.height = v.info.height;
    next.storageKey = newOriginalKey(v.info.ext);
    next.originalName = v.originalName;
    next.version = cur.version + 1;
    next.updatedAt = nowSeconds();
    if (v.isMedia()) {  // Stage 11: a file
        next.bytes = v.size;
        next.contentHash = v.hash;
        next.placeholder = v.poster.empty() ? "" : placeholderFor(v.poster);
        next.pages = 1;
        next.durationMs = v.durationMs;
        next.loop = 0;
        next.media = v.media;
    } else {
        next.bytes = v.bytes.size();
        next.contentHash = contentHash(v.bytes);
        next.placeholder = placeholderFor(v.bytes);
        auto media = image::mediaOf(v.bytes);
        next.pages = media.pages;
        next.durationMs = media.durationMs;
        next.loop = media.loop;
        next.media.clear();
    }
    next.analysis.clear();  // Stage 10d: what the AI found was about the old picture
    next.ocrText.clear();

    if (v.isMedia()) storage_->putFile(next.storageKey, v.path);
    else storage_->put(next.storageKey, v.bytes);  // bytes first, then the rows
    try {
        meta_->replaceCurrent(next, previous);
    } catch (...) {
        removeQuietly(*storage_, next.storageKey);
        throw;
    }
    pruneVersions(cur.id);  // MAX_VERSIONS=0: the previous one goes at once
    return next;
}

metadata::ImageRecord ImageService::replace(const std::string &id, const NewVersion &v) {
    std::lock_guard<std::mutex> lk(writeMutex_);
    auto cur = meta_->find(id);
    if (!cur) throw notFound();
    return replaceLocked(*cur, v);
}

metadata::ImageRecord ImageService::restoreVersion(const std::string &id, int version) {
    std::lock_guard<std::mutex> lk(writeMutex_);
    auto cur = meta_->find(id);
    if (!cur) throw notFound();
    if (version == cur->version) return *cur;
    auto old = meta_->findVersion(id, version);
    if (!old) throw express::HttpError(404, "Version " + std::to_string(version) + " not found");
    if (!old->media.empty()) {  // Stage 11: a video / audio version, copied through a file
        auto tmp = std::make_shared<video::TempFile>(video::extOf(old->format));
        if (!storage_->getToFile(old->storageKey, tmp->path()))
            throw express::HttpError(404, "The file of version " + std::to_string(version) + " is missing");
        NewVersion v;
        v.info.name = old->format;
        v.info.mime = old->mime;
        v.info.width = old->width;
        v.info.height = old->height;
        v.info.ext = video::extOf(old->format);
        v.originalName = old->originalName;
        v.path = tmp->path();
        v.keep = tmp;
        v.media = old->media;
        v.hash = video::sha256File(v.path, &v.size);
        v.durationMs = video::Probe::fromJson(old->media, old->format).durationMs;
        return replaceLocked(*cur, v);
    }
    auto bytes = storage_->get(old->storageKey);
    if (!bytes) throw express::HttpError(404, "The file of version " + std::to_string(version) + " is missing");
    // a copy: the old version stays in the history, the restored one becomes a new version on top
    image::Info info{};
    info.name = old->format;
    info.mime = old->mime;
    info.width = old->width;
    info.height = old->height;
    info.ext = old->format == "jpeg" ? "jpg" : old->format;
    return replaceLocked(*cur, NewVersion{std::move(*bytes), info, old->originalName});
}

void ImageService::removeVersion(const std::string &id, int version) {
    std::lock_guard<std::mutex> lk(writeMutex_);
    auto cur = meta_->findAny(id);
    if (!cur) throw notFound();
    if (version == cur->version)
        throw express::HttpError(409, "Version " + std::to_string(version) + " is the current one; delete the image instead");
    auto old = meta_->findVersion(id, version);
    if (!old) throw express::HttpError(404, "Version " + std::to_string(version) + " not found");
    meta_->removeVersion(id, version);
    removeQuietly(*storage_, old->storageKey);
}

// ---------------------------------------------------------------- rename

metadata::ImageRecord ImageService::rename(const std::string &id, const std::string &to) {
    if (!routes::isImageId(to))
        throw express::HttpError(422, "New id must be 1-64 letters, digits, '-' or '_' (and not v + digits)");
    std::lock_guard<std::mutex> lk(writeMutex_);
    auto rec = meta_->find(id);
    if (!rec) throw notFound();
    if (to == id) return *rec;
    if (meta_->findAny(to)) throw express::HttpError(409, "An image with id '" + to + "' already exists");
    if (cache_) cache_->purgeImage(id);  // cached copies live under derived/<old id>/
    meta_->rename(id, to);               // storage keys don't contain the id: no file moves
    if (cache_) cache_->purgeImage(id);  // anything a request cached in between
    rec->id = to;
    return *rec;
}

// ---------------------------------------------------------------- delivery

std::optional<metadata::ImageRecord> ImageService::resolve(const std::string &id, std::optional<int> version) const {
    auto cur = meta_->find(id);
    if (!cur) return std::nullopt;
    if (!version || *version == cur->version) return cur;
    auto old = meta_->findVersion(id, *version);
    if (!old) return std::nullopt;
    return fromVersion(*cur, *old);
}

}  // namespace imagepp::images
