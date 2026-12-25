// 0.27.0: the parts of the load-test fixes that are checked without a server:
// memory::trimNow (memory back after a burst) and MediaJobs::whenSettled (a job wakes its waiters).
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <thread>
#include <vector>
#include <unistd.h>

#include "cache/transform_cache.hpp"
#include "check.hpp"
#include "config/memory.hpp"
#include "metadata/sqlite_metadata_store.hpp"
#include "storage/local_storage.hpp"
#include "video/jobs.hpp"

using namespace imagepp;
namespace fs = std::filesystem;

static void memoryChecks() {
    // 4 threads each make 64 MB in 16 KB pieces and free all but the newest (the top of their heap stays
    // in use, so free() cannot shrink it): glibc keeps the rest, as after a burst. trimNow gives it back.
    std::atomic<int> ready{0};
    std::atomic<bool> measured{false};
    std::vector<std::thread> ts;
    for (int t = 0; t < 4; t++)
        ts.emplace_back([&] {
            std::vector<char *> v;
            for (int i = 0; i < 4096; i++) {
                v.push_back(static_cast<char *>(std::malloc(16 * 1024)));
                for (int k = 0; k < 16 * 1024; k += 4096) v.back()[k] = 1;  // touch the pages
            }
            for (std::size_t i = 0; i + 1 < v.size(); i++) std::free(v[i]);
            ready++;
            while (!measured) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            std::free(v.back());
        });
    while (ready < 4) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    auto before = memory::rssBytes();
    auto freed = memory::trimNow();
    auto after = memory::rssBytes();
    measured = true;
    for (auto &t : ts) t.join();
    std::printf("memory: %zu MB -> %zu MB after trimNow (gave back %lld MB)\n", before >> 20, after >> 20, freed >> 20);
    test::check(before > 0 && after > 0, "RSS is readable");
    test::check(freed > 100ll * 1024 * 1024, "trimNow gives freed memory back (more than 100 of the 256 MB)");
}

static void wakeChecks() {
    fs::path dir = fs::temp_directory_path() / ("imagepp-fixes-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    auto store = std::make_shared<storage::LocalStorage>((dir / "storage").string());
    auto meta = std::make_shared<metadata::SqliteMetadataStore>((dir / "t.db").string());
    auto cache = std::make_shared<cache::TransformCache>(store, meta, cache::CacheOptions{});
    video::MediaJobs jobs(store, cache, "", 1, 4000);

    video::JobSpec spec;  // its original is missing: the job fails (2 attempts, 5 s apart)
    spec.key = "derived/AAAAAAAAAAAAAAAA/0123456789abcdef0123456789abcdef.mp4";
    spec.imageId = "AAAAAAAAAAAAAAAA";
    spec.storageKey = "originals/missing.mp4";
    spec.format = "mp4";
    spec.transformation = "w_100,f_mp4";
    auto st = jobs.request(spec);
    test::check(st.state == video::MediaJobs::State::Pending, "job queued");

    std::atomic<int> woken{0};
    std::atomic<long long> wokenAt{0};
    auto id = jobs.whenSettled(spec.key, [&] {
        woken++;
        wokenAt = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    });
    auto id2 = jobs.whenSettled(spec.key, [&] { woken += 100; });
    jobs.forget(spec.key, id2);  // stopped waiting: never called
    test::check(id != 0 && jobs.waiting() == 1, "one waiter registered, the forgotten one is gone");
    for (int i = 0; i < 200 && jobs.status(spec.key).state == video::MediaJobs::State::Pending; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    auto failedAt = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    test::check(jobs.status(spec.key).state == video::MediaJobs::State::Failed, "the job failed (after its second attempt)");
    test::check(woken == 1, "the waiter was woken once when the job ended");
    test::check(wokenAt > 0 && failedAt - wokenAt < 100, "woken when it ended, not later");
    test::check(jobs.waiting() == 0, "no waiters left behind");

    std::atomic<int> now{0};
    test::check(jobs.whenSettled(spec.key, [&] { now++; }) == 0 && now == 1, "a job that already ended calls at once");
    fs::remove_all(dir);
}

int main() {
    memoryChecks();
    wakeChecks();
    return test::report();
}
