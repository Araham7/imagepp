#include "cdn/cdn.hpp"

#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <chrono>
#include <ctime>

#include "net/remote_fetch.hpp"

namespace imagepp::cdn {

namespace {
std::int64_t now() { return static_cast<std::int64_t>(std::time(nullptr)); }

std::string hmacHex(const std::string &key, const std::string &data) {
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()), reinterpret_cast<const unsigned char *>(data.data()), data.size(), out,
         &len);
    static const char *hex = "0123456789abcdef";
    std::string s;
    for (unsigned i = 0; i < len; i++) {
        s += hex[out[i] >> 4];
        s += hex[out[i] & 15];
    }
    return s;
}
}  // namespace

Cdn::Cdn(Options o) : o_(std::move(o)) {
    st_.provider = o_.provider;
    st_.tags = o_.tags;
    st_.url = o_.url;
    if (purging()) worker_ = std::thread([this] { run(); });
}

Cdn::~Cdn() {
    {
        std::lock_guard<std::mutex> g(m_);
        stop_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

std::string Cdn::cacheTag(const std::string &id) const {
    return id.empty() ? o_.tagPrefix + "all" : o_.tagPrefix + id + "," + o_.tagPrefix + "all";
}
std::string Cdn::surrogateKey(const std::string &id) const {
    return id.empty() ? o_.tagPrefix + "all" : o_.tagPrefix + id + " " + o_.tagPrefix + "all";
}

void Cdn::purgeImage(const std::string &id) {
    if (!purging() || id.empty()) return;
    {
        std::lock_guard<std::mutex> g(m_);
        ids_.insert(id);
        st_.queued++;
    }
    cv_.notify_all();
}

void Cdn::purgeAll() {
    if (!purging()) return;
    {
        std::lock_guard<std::mutex> g(m_);
        all_ = true;
        st_.queued++;
    }
    cv_.notify_all();
}

void Cdn::onAction(const std::string &action, const std::string &target, const std::string &detail) {
    if (!purging()) return;
    static const char *everything[] = {"cache.purge_all", "watermark.save", "watermark.delete", "transform.save", "transform.delete",
                                       "folder.move",     "tag.rename",     "tag.delete",       "image.bulk_update", "image.bulk_delete",
                                       "trash.empty"};
    for (auto *a : everything)
        if (action == a) return purgeAll();
    if (action == "image.upload" || action == "image.upload_reused" || action == "image.analyze") return;
    if (action.rfind("image.", 0) == 0 || action.rfind("version.", 0) == 0 || action == "cache.purge_image") {
        purgeImage(target);
        if (action == "image.rename") {
            try {
                auto d = express::parseJson(detail);
                if (d.isObject() && d["from"].isString()) purgeImage(d["from"].asString());
            } catch (const std::exception &) {
            }
        }
    }
}

void Cdn::onEvent(const std::string &type, const std::string &id) {
    if (type == "image.uploaded" || type == "image.analyzed" || type == "moderation.pending") return;
    if (type.rfind("image.", 0) == 0 || type.rfind("moderation.", 0) == 0) purgeImage(id);
}

Status Cdn::status() const {
    std::lock_guard<std::mutex> g(m_);
    Status s = st_;
    s.pending = static_cast<std::int64_t>(ids_.size()) + (all_ ? 1 : 0);
    return s;
}

void Cdn::flush() {
    std::vector<std::string> ids;
    bool all;
    {
        std::lock_guard<std::mutex> g(m_);
        ids.assign(ids_.begin(), ids_.end());
        all = all_;
        ids_.clear();
        all_ = false;
    }
    if (ids.empty() && !all) return;
    std::string error;
    bool ok = false;
    for (int attempt = 0; attempt < 3 && !ok; attempt++) {
        if (attempt) std::this_thread::sleep_for(std::chrono::milliseconds(500 << attempt));
        ok = send(ids, all, error);
    }
    std::lock_guard<std::mutex> g(m_);
    st_.lastPurgeAt = now();
    if (ok) {
        st_.sent++;
        st_.lastError.clear();
    } else {
        st_.failed++;
        st_.lastError = error;
    }
}

void Cdn::run() {
    std::unique_lock<std::mutex> lk(m_);
    while (!stop_) {
        cv_.wait(lk, [this] { return stop_ || all_ || !ids_.empty(); });
        if (stop_) break;
        // gather a burst, then send it in one go
        cv_.wait_for(lk, std::chrono::milliseconds(o_.delayMs), [this] { return stop_; });
        lk.unlock();
        flush();
        lk.lock();
    }
}

bool Cdn::send(const std::vector<std::string> &ids, bool all, std::string &error) {
    std::vector<std::string> tags;
    if (all) tags.push_back(o_.tagPrefix + "all");
    else
        for (const auto &id : ids) tags.push_back(o_.tagPrefix + id);
    net::PostOptions po;
    po.allowPrivate = true;  // set by the admin in .env
    po.timeoutMs = 15000;
    auto check = [&](const net::PostResult &r) {
        if (r.status >= 200 && r.status < 300) return true;
        error = r.status ? "HTTP " + std::to_string(r.status) + ": " + r.body.substr(0, 300) : r.error;
        return false;
    };
    if (o_.provider == "cloudflare") {
        std::string base = o_.apiBase.empty() ? "https://api.cloudflare.com/client/v4" : o_.apiBase;
        for (std::size_t i = 0; i < tags.size(); i += 30) {  // Cloudflare: 30 tags per call
            express::Json list(::Json::arrayValue);
            for (std::size_t k = i; k < tags.size() && k < i + 30; k++) list.append(tags[k]);
            auto r = net::postJson(base + "/zones/" + o_.zoneId + "/purge_cache", express::stringify(express::obj("tags", list)),
                                   {"Authorization: Bearer " + o_.apiToken}, po);
            if (!check(r)) return false;
        }
        return true;
    }
    if (o_.provider == "fastly") {
        std::string base = o_.apiBase.empty() ? "https://api.fastly.com" : o_.apiBase;
        for (std::size_t i = 0; i < tags.size(); i += 256) {  // Fastly: 256 keys per call
            std::string keys;
            for (std::size_t k = i; k < tags.size() && k < i + 256; k++) keys += (keys.empty() ? "" : " ") + tags[k];
            auto r = net::postJson(base + "/service/" + o_.serviceId + "/purge", "", {"Fastly-Key: " + o_.apiToken, "Surrogate-Key: " + keys}, po);
            if (!check(r)) return false;
        }
        return true;
    }
    if (o_.provider == "bunny") {
        std::string base = o_.apiBase.empty() ? "https://api.bunny.net" : o_.apiBase;
        std::string url = base + "/pullzone/" + o_.zoneId + "/purgeCache";
        std::vector<std::string> one;  // Bunny: one tag per call; no tag = the whole pull zone
        if (all) one.push_back("{}");
        else
            for (const auto &t : tags) one.push_back(express::stringify(express::obj("CacheTag", t)));
        for (const auto &body : one)
            if (!check(net::postJson(url, body, {"AccessKey: " + o_.apiToken}, po))) return false;
        return true;
    }
    if (o_.provider == "webhook") {
        express::Json t(::Json::arrayValue), i(::Json::arrayValue);
        for (const auto &x : tags) t.append(x);
        for (const auto &x : ids) i.append(x);
        std::string body = express::stringify(express::obj("tags", t, "ids", i, "all", all, "at", static_cast<int64_t>(now())));
        auto r = net::postJson(o_.purgeUrl, body, {"X-Imagepp-Signature: sha256=" + hmacHex(o_.apiToken, body)}, po);
        return check(r);
    }
    return true;
}

}  // namespace imagepp::cdn
