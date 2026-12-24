#include "cluster/cluster.hpp"
#include "stats/usage.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>

namespace imagepp::stats {

namespace {
std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}
}  // namespace

std::string dayOf(std::int64_t unixSeconds) {
    std::time_t t = static_cast<std::time_t>(unixSeconds);
    std::tm tm{};
    gmtime_r(&t, &tm);
    char buf[32];
    std::snprintf(buf, sizeof buf, "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    return buf;
}

Usage::Usage(std::shared_ptr<metadata::MetadataStore> meta, int retentionDays)
    : meta_(std::move(meta)), retentionDays_(retentionDays) {}

Usage::~Usage() {
    stop();
    try {
        flush();
    } catch (const std::exception &e) {
        std::fprintf(stderr, "usage: could not write the last counters: %s\n", e.what());
    }
}

metadata::UsageRow &Usage::row(const std::string &actor) {
    std::string day = dayOf(nowSeconds());
    auto &r = pending_[{day, actor}];
    if (r.day.empty()) {
        r.day = day;
        r.actor = actor;
    }
    return r;
}

void Usage::apiCall(const std::string &actor) {
    std::lock_guard<std::mutex> lk(m_);
    if (pending_.size() > 5000) return;  // the writer is far behind: drop rather than eat the memory
    row(actor.empty() ? "anonymous" : actor).apiCalls++;
}

void Usage::upload(const std::string &actor, std::int64_t bytes) {
    std::lock_guard<std::mutex> lk(m_);
    if (pending_.size() > 5000) return;
    auto &r = row(actor.empty() ? "anonymous" : actor);
    r.uploads++;
    r.uploadBytes += bytes;
}

void Usage::delivery(std::int64_t bytes, bool rendered, bool cacheHit) {
    std::lock_guard<std::mutex> lk(m_);
    if (pending_.size() > 5000) return;
    auto &r = row("public");
    r.deliveries++;
    r.bytesServed += bytes;
    if (rendered) r.renders++;
    if (cacheHit) r.cacheHits++;
}

void Usage::flush() {
    std::lock_guard<std::mutex> one(flushMutex_);
    std::vector<metadata::UsageRow> rows;
    {
        std::lock_guard<std::mutex> lk(m_);
        rows.reserve(pending_.size());
        for (auto &[k, r] : pending_) rows.push_back(r);
        pending_.clear();
    }
    try {
        meta_->addUsage(rows);
    } catch (...) {
        // keep the counters for the next try
        std::lock_guard<std::mutex> lk(m_);
        for (const auto &r : rows) {
            auto &p = pending_[{r.day, r.actor}];
            if (p.day.empty()) {
                p.day = r.day;
                p.actor = r.actor;
            }
            p.apiCalls += r.apiCalls;
            p.uploads += r.uploads;
            p.uploadBytes += r.uploadBytes;
            p.deliveries += r.deliveries;
            p.renders += r.renders;
            p.cacheHits += r.cacheHits;
            p.bytesServed += r.bytesServed;
        }
        throw;
    }
    if (retentionDays_ > 0 && cluster::isLeader()) {
        std::string today = dayOf(nowSeconds());
        if (today != prunedDay_) {
            meta_->pruneUsage(dayOf(nowSeconds() - static_cast<std::int64_t>(retentionDays_) * 86400));
            prunedDay_ = today;
        }
    }
}

std::vector<metadata::UsageRow> Usage::since(const std::string &day) {
    flush();
    return meta_->usageSince(day);
}

void Usage::start(int intervalSeconds) {
    if (worker_.joinable()) return;
    stopping_ = false;
    worker_ = std::thread([this, intervalSeconds] { loop(intervalSeconds); });
}

void Usage::stop() {
    {
        std::lock_guard<std::mutex> lk(m_);
        stopping_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void Usage::loop(int intervalSeconds) {
    std::unique_lock<std::mutex> lk(m_);
    while (!stopping_) {
        cv_.wait_for(lk, std::chrono::seconds(intervalSeconds), [this] { return stopping_; });
        if (stopping_) break;
        lk.unlock();
        try {
            flush();
        } catch (const std::exception &e) {
            std::fprintf(stderr, "usage: %s\n", e.what());
        }
        lk.lock();
    }
}

}  // namespace imagepp::stats
