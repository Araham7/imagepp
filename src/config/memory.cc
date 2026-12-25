#include "config/memory.hpp"

#include <express/offload.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>

#if defined(__GLIBC__)
#include <malloc.h>
#endif
#include <unistd.h>

namespace imagepp::memory {

std::size_t rssBytes() {
    std::ifstream f("/proc/self/statm");
    std::size_t pages = 0, resident = 0;
    if (!(f >> pages >> resident)) return 0;
    return resident * static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
}

void limitArenas(int arenas) {
#if defined(__GLIBC__)
    if (std::getenv("MALLOC_ARENA_MAX")) return;  // glibc already read it
    if (arenas > 0) mallopt(M_ARENA_MAX, arenas);
#else
    (void)arenas;
#endif
}

long long trimNow() {
#if defined(__GLIBC__)
    auto before = static_cast<long long>(rssBytes());
    malloc_trim(0);
    return before - static_cast<long long>(rssBytes());
#else
    return 0;
#endif
}

void startTrimmer(int seconds) {
#if defined(__GLIBC__)
    if (seconds <= 0) return;
    std::thread([seconds] {
        std::size_t lastRss = 0;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(seconds));
            bool busy = false;
            for (const auto &p : express::poolStats())
                if (p.queued > 0) busy = true;
            if (busy) continue;  // a burst is still going on: trim when it is over
            auto rss = rssBytes();
            if (lastRss && rss <= lastRss + 8 * 1024 * 1024) continue;  // not grown since the last trim: nothing to give back
            auto t0 = std::chrono::steady_clock::now();
            auto freed = trimNow();
            lastRss = rssBytes();
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            if (freed > 16ll * 1024 * 1024)
                std::printf("🧹 memory: gave %lld MB back to the system in %lld ms (now %zu MB)\n", freed / (1024 * 1024),
                            static_cast<long long>(ms), lastRss / (1024 * 1024));
        }
    }).detach();
#else
    (void)seconds;
#endif
}

}  // namespace imagepp::memory
