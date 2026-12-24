#include "cluster/cluster.hpp"
#include "cache/transform_cache.hpp"

#include <express/crypto.hpp>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <vector>

namespace imagepp::cache {

namespace {

std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string readHead(const std::string &path, std::size_t n) {
    std::ifstream in(path, std::ios::binary);
    std::string head(n, '\0');
    in.read(head.data(), static_cast<std::streamsize>(n));
    head.resize(static_cast<std::size_t>(in.gcount()));
    return head;
}

}  // namespace

std::string streamFolderOf(const std::string &key) {
    // "derived/<id>/<token>/..." -> "derived/<id>/<token>"; plain results ("derived/<id>/<fp>.<ext>") -> ""
    if (key.rfind("derived/", 0) != 0) return "";
    auto idEnd = key.find('/', 8);
    if (idEnd == std::string::npos) return "";
    auto tokenEnd = key.find('/', idEnd + 1);
    if (tokenEnd == std::string::npos || tokenEnd == idEnd + 1) return "";
    return key.substr(0, tokenEnd);
}

bool looksLike(const std::string &format, std::string_view h) {
    auto starts = [&](std::string_view p) { return h.size() >= p.size() && h.substr(0, p.size()) == p; };
    if (format == "jpeg") return starts("\xFF\xD8\xFF");
    if (format == "png") return starts("\x89PNG\r\n\x1a\n");
    if (format == "webp") return h.size() >= 12 && starts("RIFF") && h.substr(8, 4) == "WEBP";
    if (format == "gif") return starts("GIF87a") || starts("GIF89a");
    if (format == "tiff") return starts("II*") || starts("MM\0*");
    if (format == "avif") return h.size() >= 12 && h.substr(4, 4) == "ftyp" && (h.substr(8, 4) == "avif" || h.substr(8, 4) == "avis");
    return false;
}

TransformCache::TransformCache(std::shared_ptr<storage::Storage> storage, std::shared_ptr<metadata::MetadataStore> meta,
                               CacheOptions options)
    : storage_(std::move(storage)), meta_(std::move(meta)), opt_(options) {}

TransformCache::~TransformCache() {
    {
        std::lock_guard<std::mutex> lk(stopMutex_);
        stopping_ = true;
    }
    stopCv_.notify_all();
    if (sweeper_.joinable()) sweeper_.join();
    try {
        flushAccess();
    } catch (...) {
    }
}

void TransformCache::startSweeper() {
    if (!opt_.enabled || sweeper_.joinable()) return;
    sweeper_ = std::thread([this] {
        for (;;) {
            {
                std::unique_lock<std::mutex> lk(stopMutex_);
                stopCv_.wait_for(lk, std::chrono::seconds(opt_.sweepIntervalSeconds), [this] { return stopping_ || wakeUp_; });
                if (stopping_) return;
                wakeUp_ = false;
            }
            try {
                sweep();
            } catch (const std::exception &e) {
                std::fprintf(stderr, "⚠️  cache sweep failed: %s\n", e.what());
            }
        }
    });
}

std::string TransformCache::fingerprint(const std::string &canonicalTransform, const std::string &format) {
    return express::crypto::createHash("sha256").update(canonicalTransform + "|" + format).digest("hex").substr(0, 32);
}

std::string TransformCache::keyFor(const std::string &imageId, const std::string &fp, const std::string &ext) {
    return "derived/" + imageId + "/" + fp + "." + ext;
}

std::optional<TransformCache::Hit> TransformCache::lookup(const std::string &key, const std::string &format) {
    if (!opt_.enabled) return std::nullopt;
    Hit hit;
    if (auto path = storage_->localPath(key)) {
        if (!looksLike(format, readHead(*path, 12))) {
            storage_->remove(key);  // broken (or not ours): make it again
            meta_->removeDerived({key});
            return std::nullopt;
        }
        hit.path = std::move(path);
    } else {
        auto bytes = storage_->get(key);
        if (!bytes) return std::nullopt;
        if (!looksLike(format, std::string_view(*bytes).substr(0, 12))) {
            storage_->remove(key);
            meta_->removeDerived({key});
            return std::nullopt;
        }
        hit.bytes = std::move(*bytes);
    }
    hits_++;
    std::size_t pending;
    {
        std::lock_guard<std::mutex> lk(accessMutex_);
        pendingAccess_[key] = nowSeconds();
        pending = pendingAccess_.size();
    }
    if (pending >= 1000) flushAccess();
    return hit;
}

void TransformCache::store(const std::string &key, const std::string &imageId, const std::string &bytes) {
    if (!opt_.enabled) return;
    storage_->put(key, bytes);  // atomic: readers see the whole file or none
    std::int64_t now = nowSeconds();
    meta_->upsertDerived({key, imageId, bytes.size(), now, now});
    // lots of new results: don't wait for the timer to check the size limit
    if (++storesSinceSweep_ % 100 == 0) {
        std::lock_guard<std::mutex> lk(stopMutex_);
        wakeUp_ = true;
        stopCv_.notify_all();
    }
}

void TransformCache::storeFile(const std::string &key, const std::string &imageId, const std::string &path) {
    storage_->putFile(key, path);
    std::error_code ec;
    auto size = std::filesystem::file_size(path, ec);
    std::int64_t now = nowSeconds();
    meta_->upsertDerived({key, imageId, ec ? 0 : size, now, now});
    if (++storesSinceSweep_ % 100 == 0) {
        std::lock_guard<std::mutex> lk(stopMutex_);
        wakeUp_ = true;
        stopCv_.notify_all();
    }
}

std::optional<TransformCache::Hit> TransformCache::lookupAny(const std::string &key) {
    Hit hit;
    if (auto path = storage_->localPath(key)) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(*path, ec)) return std::nullopt;
        hit.path = std::move(path);
    } else {
        auto st = storage_->stat(key);
        if (!st) return std::nullopt;
        hit.size = st->size;  // the bytes are read in ranges by the caller
        hit.remote = true;
    }
    std::lock_guard<std::mutex> lk(accessMutex_);
    pendingAccess_[key] = nowSeconds();
    return hit;
}

std::int64_t TransformCache::purgeImage(const std::string &imageId) {
    auto files = static_cast<std::int64_t>(storage_->removePrefix("derived/" + imageId));
    meta_->removeDerivedOf(imageId);
    std::lock_guard<std::mutex> lk(accessMutex_);
    std::string prefix = "derived/" + imageId + "/";
    for (auto it = pendingAccess_.begin(); it != pendingAccess_.end();)
        it = it->first.rfind(prefix, 0) == 0 ? pendingAccess_.erase(it) : std::next(it);
    return files;
}

std::int64_t TransformCache::purgeAll() {
    auto files = static_cast<std::int64_t>(storage_->removePrefix("derived"));
    meta_->removeAllDerived();
    std::lock_guard<std::mutex> lk(accessMutex_);
    pendingAccess_.clear();
    return files;
}

void TransformCache::flushAccess() {
    std::unordered_map<std::string, std::int64_t> batch;
    {
        std::lock_guard<std::mutex> lk(accessMutex_);
        batch.swap(pendingAccess_);
    }
    if (batch.empty()) return;
    // one UPDATE per distinct time; in practice a batch has few distinct seconds
    std::unordered_map<std::int64_t, std::vector<std::string>> byTime;
    for (auto &[k, t] : batch) byTime[t].push_back(k);
    for (auto &[t, keys] : byTime) meta_->touchDerived(keys, t);
}

void TransformCache::sweep() {
    if (!opt_.enabled) return;
    std::lock_guard<std::mutex> lk(sweepMutex_);
    flushAccess();
    if (!cluster::isLeader()) return;  // several servers share the cache: the leader keeps it in size
    auto s = meta_->derivedStats();
    if (static_cast<std::uint64_t>(s.bytes) <= opt_.maxBytes) return;
    auto target = static_cast<std::int64_t>(opt_.maxBytes / 10 * 9);
    std::int64_t bytes = s.bytes, removed = 0;
    while (bytes > target) {
        auto oldest = meta_->leastRecentlyUsed(200);
        if (oldest.empty()) break;
        std::vector<std::string> keys;
        std::set<std::string> folders;  // HLS / DASH packages done in this batch
        for (const auto &d : oldest) {
            if (bytes <= target) break;
            // a part of a stream package goes with its whole package (playlist + every segment): a playlist
            // whose segments are gone would be served as a hit, and the stream would break for good
            if (auto folder = streamFolderOf(d.key); !folder.empty()) {
                if (!folders.insert(folder).second) continue;
                try {
                    storage_->removePrefix(folder);
                } catch (const std::exception &) {
                }
                bytes -= meta_->removeDerivedPrefix(folder + "/");
                removed++;
                continue;
            }
            try {
                storage_->remove(d.key);
            } catch (const std::exception &) {
                // a file we can't delete is still dropped from the index: it will be overwritten if needed
            }
            keys.push_back(d.key);
            bytes -= static_cast<std::int64_t>(d.bytes);
            removed++;
        }
        meta_->removeDerived(keys);
    }
    std::printf("🧹 cache: evicted %lld results, %lld bytes left (limit %llu)\n", static_cast<long long>(removed),
                static_cast<long long>(bytes), static_cast<unsigned long long>(opt_.maxBytes));
}

CacheStats TransformCache::stats() const {
    CacheStats s;
    s.enabled = opt_.enabled;
    s.maxBytes = opt_.maxBytes;
    s.hits = hits_.load();
    s.misses = misses_.load();
    s.renders = renders_.load();
    s.shared = shared_.load();
    s.hitRate = s.hits + s.misses ? static_cast<double>(s.hits) / static_cast<double>(s.hits + s.misses) : 0.0;
    if (opt_.enabled) {
        auto d = meta_->derivedStats();
        s.entries = d.entries;
        s.bytes = d.bytes;
    }
    return s;
}

}  // namespace imagepp::cache
