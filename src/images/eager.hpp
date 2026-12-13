#pragma once
/* EagerRenderer (Stage 5): make listed transformations right after an upload, in the background,
   so the first visitor already gets a cache HIT. One worker thread; the upload doesn't wait.

   Keys are computed exactly like delivery does (canonical text + version + format), so
   /img/t_avatar/<id> finds them. f_auto makes the AVIF (if supported), WebP and fallback variants.
   Transformations needing client hints (w_auto, dpr_auto) can't be made ahead and are skipped.     */

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "cache/transform_cache.hpp"
#include "image/transform.hpp"
#include "images/layers.hpp"
#include "images/watermarks.hpp"
#include "metadata/metadata_store.hpp"
#include "storage/storage.hpp"

namespace imagepp::images {

class EagerRenderer {
  public:
    EagerRenderer(std::shared_ptr<storage::Storage> storage, std::shared_ptr<cache::TransformCache> cache,
                  image::NamedLookup named, int maxDimension);
    ~EagerRenderer();  // finishes the queue, then stops
    EagerRenderer(const EagerRenderer &) = delete;
    EagerRenderer &operator=(const EagerRenderer &) = delete;

    // layer images (l_<id>) and automatic watermarks, so eager results match delivery exactly
    void setLayerSources(RecordLookup lookup, std::shared_ptr<Watermarks> watermarks);

    // check now (throws image::TransformError), render later
    void validate(const std::string &transformation) const;
    void enqueue(const metadata::ImageRecord &image, const std::vector<std::string> &transformations);
    void drain();  // wait until the queue is empty (tests)
    std::uint64_t made() const { return made_; }

    // what one eager transformation turns into: (cache key, format) pairs (exposed for tests)
    std::vector<std::pair<std::string, std::string>> keysFor(const metadata::ImageRecord &image,
                                                             const std::string &transformation) const;

  private:
    struct Prepared {
        image::Transform t;
        std::vector<metadata::ImageRecord> layers;
    };
    Prepared prepare(const metadata::ImageRecord &image, const std::string &transformation) const;
    struct Job {
        metadata::ImageRecord image;
        std::vector<std::string> transformations;
    };
    void loop();
    void run(const Job &job);

    std::shared_ptr<storage::Storage> storage_;
    std::shared_ptr<cache::TransformCache> cache_;
    image::NamedLookup named_;
    int maxDim_;
    RecordLookup lookup_;
    std::shared_ptr<Watermarks> watermarks_;
    std::mutex m_;
    std::condition_variable cv_, idle_;
    std::deque<Job> queue_;
    bool busy_ = false, stopping_ = false;
    std::atomic<std::uint64_t> made_{0};
    std::thread worker_;
};

}  // namespace imagepp::images
