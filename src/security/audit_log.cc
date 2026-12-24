#include "cluster/cluster.hpp"
#include "security/audit_log.hpp"

#include <chrono>
#include <cstdio>
#include <vector>

namespace imagepp::security {

namespace {
std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}
}  // namespace

AuditLog::AuditLog(std::shared_ptr<metadata::MetadataStore> meta, bool enabled, int retentionDays)
    : meta_(std::move(meta)), enabled_(enabled), retentionDays_(retentionDays) {
    if (enabled_) worker_ = std::thread([this] { loop(); });
}

AuditLog::~AuditLog() {
    {
        std::lock_guard<std::mutex> lk(m_);
        stopping_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void AuditLog::record(std::string actor, std::string action, std::string target, std::string ip, std::string detail) {
    if (!enabled_) return;
    std::lock_guard<std::mutex> lk(m_);
    if (queue_.size() >= 100000) queue_.pop_front();  // database stuck: drop the oldest, never eat all memory
    queue_.push_back(metadata::AuditEntry{0, nowSeconds(), std::move(actor), std::move(action), std::move(target),
                                          std::move(ip), std::move(detail)});
    cv_.notify_one();
}

void AuditLog::flush() {
    std::vector<metadata::AuditEntry> batch;
    {
        std::lock_guard<std::mutex> lk(m_);
        batch.assign(std::make_move_iterator(queue_.begin()), std::make_move_iterator(queue_.end()));
        queue_.clear();
    }
    if (batch.empty()) return;
    try {
        meta_->appendAudit(batch);
    } catch (const std::exception &e) {
        std::fprintf(stderr, "⚠️  audit log: could not write %zu entries: %s\n", batch.size(), e.what());
    }
}

void AuditLog::loop() {
    auto lastPrune = std::chrono::steady_clock::now() - std::chrono::hours(2);
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(m_);
            cv_.wait_for(lk, std::chrono::seconds(1), [this] { return stopping_ || queue_.size() >= 100; });
        }
        flush();
        if (retentionDays_ > 0 && cluster::isLeader() && std::chrono::steady_clock::now() - lastPrune > std::chrono::hours(1)) {
            lastPrune = std::chrono::steady_clock::now();
            try {
                meta_->pruneAudit(nowSeconds() - static_cast<std::int64_t>(retentionDays_) * 86400);
            } catch (const std::exception &e) {
                std::fprintf(stderr, "⚠️  audit log: prune failed: %s\n", e.what());
            }
        }
        std::lock_guard<std::mutex> lk(m_);
        if (stopping_ && queue_.empty()) return;
    }
}

}  // namespace imagepp::security
