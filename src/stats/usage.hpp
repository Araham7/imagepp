#pragma once
/* Daily usage counters (Stage 9): GET /api/v1/stats/usage.

   Counted in memory (a few atomic-free adds under one mutex per request), written to SQLite once
   a minute and when imagepp stops. Kept USAGE_RETENTION_DAYS days (0 = forever).

     apiCall(actor)                   every /api/v1 request, by caller ("root", app id, "anonymous")
     upload(actor, bytes)             every new image
     delivery(bytes, rendered, hit)   every /img response that sent an image (actor "public")    */

#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "metadata/metadata_store.hpp"

namespace imagepp::stats {

std::string dayOf(std::int64_t unixSeconds);  // "YYYY-MM-DD", UTC

class Usage {
  public:
    Usage(std::shared_ptr<metadata::MetadataStore> meta, int retentionDays);
    ~Usage();  // stops the writer and writes what is left
    Usage(const Usage &) = delete;
    Usage &operator=(const Usage &) = delete;

    void apiCall(const std::string &actor);
    void upload(const std::string &actor, std::int64_t bytes);
    void delivery(std::int64_t bytes, bool rendered, bool cacheHit);

    void start(int intervalSeconds = 60);  // background writer
    void stop();
    void flush();  // write the counters now (blocking: SQLite)
    std::vector<metadata::UsageRow> since(const std::string &day);  // flushes first

  private:
    metadata::UsageRow &row(const std::string &actor);  // m_ held
    void loop(int intervalSeconds);

    std::shared_ptr<metadata::MetadataStore> meta_;
    int retentionDays_;
    std::mutex m_;
    std::map<std::pair<std::string, std::string>, metadata::UsageRow> pending_;  // (day, actor)
    std::mutex flushMutex_;
    std::string prunedDay_;
    std::condition_variable cv_;
    bool stopping_ = false;
    std::thread worker_;
};

}  // namespace imagepp::stats
