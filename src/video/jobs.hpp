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
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "cache/transform_cache.hpp"
#include "storage/storage.hpp"
#include "video/hwenc.hpp"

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

    // 0.27.0: fn runs once when the job of `key` ends on this server (done or failed), at once when it
    // already has. A waiting request is woken by it instead of asking again every 0.4 s. Returns an id
    // for forget() (call it when you stop waiting; a job that ran on another server never wakes anyone).
    std::uint64_t whenSettled(const std::string &key, std::function<void()> fn);
    void forget(const std::string &key, std::uint64_t id);
    std::size_t waiting() const;  // waiters not woken yet (tests)
    JobCounts counts();

    // the dashboard's Video jobs page: what runs / waits now, and the last finished ones (this server)
    struct Entry {
        std::string key, imageId, transformation, state;  // state: waiting | active | done | failed
        std::string error;
        int progress = 0;
        std::int64_t queuedAt = 0, startedAt = 0, finishedAt = 0;  // unix ms
        express::Json spec;  // to try again
        std::string encoder;       // 0.23.0: who made the H.264 (cpu | nvenc | ...); "" = no H.264 in this job
        std::string fallbackFrom;  // the hardware encoder(s) that failed first, "nvenc" or "nvenc,vaapi"
    };
    std::vector<Entry> list(std::size_t recent = 50);
    bool retry(const std::string &key);   // a failed job: run it again
    bool cancel(const std::string &key);  // a waiting job: take it out of the queue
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
    mutable std::mutex m_;
    struct Known {
        State state = State::Pending;
        std::string error;
        int progress = 0;
        std::chrono::steady_clock::time_point at;
        std::chrono::steady_clock::time_point peekedAt{};  // Redis: when the queue was last asked for its progress
    };
    std::map<std::string, Known> known_;  // what this server saw happen
    std::deque<Entry> history_;           // finished jobs, newest first (at most 100)
    std::map<std::string, Entry> running_;  // started on this server
    std::map<std::string, std::vector<std::pair<std::uint64_t, std::function<void()>>>> waiters_;
    std::uint64_t nextWaiter_ = 1;
    void wake(const std::string &key);  // m_ NOT held
    void finished(Entry e);
    // a job's H.264 through withEncoder(): the encoders tried, kept with the job for the jobs page
    void encodeWith(const std::string &key, const std::function<void(Encoder)> &work);
};

bullmq::Connection connectionFromUrl(const std::string &redisUrl);

}  // namespace imagepp::video
