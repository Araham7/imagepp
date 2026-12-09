#pragma once
/* AuditLog (Stage 4): who did what, when, from where. Every change through /api/v1 (upload,
   replace, delete, restore, rename, access, versions, trash, cache purges, apps) is recorded.

   record() never blocks a request: entries go to a queue that a background thread writes in
   batches. Entries older than AUDIT_RETENTION_DAYS are pruned once an hour.
   Read it with GET /api/v1/audit (admin).                                                         */

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "metadata/metadata_store.hpp"

namespace imagepp::security {

class AuditLog {
  public:
    AuditLog(std::shared_ptr<metadata::MetadataStore> meta, bool enabled, int retentionDays);
    ~AuditLog();  // writes what is queued, then stops
    AuditLog(const AuditLog &) = delete;
    AuditLog &operator=(const AuditLog &) = delete;

    bool enabled() const { return enabled_; }
    void record(std::string actor, std::string action, std::string target, std::string ip, std::string detail = "");
    void flush();  // write the queue now (tests, shutdown)

  private:
    void loop();

    std::shared_ptr<metadata::MetadataStore> meta_;
    bool enabled_;
    int retentionDays_;
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<metadata::AuditEntry> queue_;
    bool stopping_ = false;
    std::thread worker_;
};

}  // namespace imagepp::security
