#pragma once
/* Video work in the background (Stage 11), through bullmqpp: in memory for one server, or Redis
   (REDIS_URL) so several servers share the work and a restart loses nothing.

   A job turns one stored video / audio into one result (a transcode, or an HLS / DASH package) and
   keeps it in the transform cache under `key`. The same key is never worked on twice at once (the
   key is the job id). Requests ask with request(): Done (it is in the cache), Pending, or Failed
   (the error is remembered for a minute, so a broken file is not tried on every request).          */
#include <bullmq/bullmq.hpp>
#include <express/express.hpp>

#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "cache/transform_cache.hpp"
#include "storage/storage.hpp"

namespace imagepp::video {

struct JobSpec {
    std::string key;          // cache key of the result (the main file for streaming)
    std::string imageId;
    int version = 1;
    std::string storageKey;   // the original
    std::string format;       // the original's format (mp4 ...)
    std::string media;        // its Probe JSON
    std::string transformation;  // video transformation text
    std::string overlayKey;   // cache key of the layer picture ("" = none)
    std::string streamBase;   // streaming: URL path the playlists point at (/img/_s/<id>/<token>/)
    std::string streamPrefix; // streaming: storage folder of the package (derived/<id>/<token>)
    express::Json toJson() const;
    static JobSpec fromJson(const express::Json &j);
};

struct JobCounts {
    long long waiting = 0, active = 0, completed = 0, failed = 0;
    std::string backend;  // "memory" | "redis"
};

class MediaJobs {
  public:
    enum class State { Done, Pending, Failed };
    struct Status {
        State state = State::Pending;
        std::string error;
        int progress = 0;  // 0..100 while running
    };

    MediaJobs(std::shared_ptr<storage::Storage> storage, std::shared_ptr<cache::TransformCache> cache, const std::string &redisUrl,
              int workers, int maxDimension);
    ~MediaJobs();

    Status request(const JobSpec &spec);  // blocking (storage / Redis): call inside offload
    Status status(const std::string &key);
    JobCounts counts();
    const std::string &backend() const { return backend_; }

    // the work itself (also used by tests): render spec into the cache
    void process(const JobSpec &spec, const std::function<void(int)> &progress = {});

  private:
    std::shared_ptr<storage::Storage> storage_;
    std::shared_ptr<cache::TransformCache> cache_;
    int maxDim_;
    std::string backend_;
    std::unique_ptr<bullmq::Queue> queue_;
    std::unique_ptr<bullmq::Worker> worker_;
    std::mutex m_;
    struct Known {
        State state = State::Pending;
        std::string error;
        int progress = 0;
        std::chrono::steady_clock::time_point at;
    };
    std::map<std::string, Known> known_;  // what this server saw happen
};

bullmq::Connection connectionFromUrl(const std::string &redisUrl);

}  // namespace imagepp::video
