#pragma once
/* 0.27.0: giving memory back after a burst.

   glibc malloc keeps freed memory in its arenas (one per busy thread, up to 8 x cores of them) for
   the next allocation, so after an overload imagepp stayed at 1-1.7 GB although it was idle again
   (load test: 6,000 real users on 4 cores, peak 1.7 GB, 60 s later 1.0 GB; 0.24 had fewer threads).
   Two things fix that:
   - fewer arenas (MALLOC_ARENAS, default 2 x cores): the threads share them, so less memory sits idle
   - a trimmer: every MEMORY_TRIM_SECONDS (10) it hands free memory back (malloc_trim), but only when
     nothing waits in the render / upload queues, so it never adds work to a busy moment            */
#include <cstddef>

namespace imagepp::memory {

// before any thread starts (pools, the server): sets glibc's arena limit (0 = 2 x cores). A
// MALLOC_ARENA_MAX environment variable (glibc's own) wins.
void limitArenas(int arenas);
// starts the trimmer thread (seconds 0 = no trimmer)
void startTrimmer(int seconds);
// one trim now; returns the bytes the process gave back (RSS before - after)
long long trimNow();
std::size_t rssBytes();

}  // namespace imagepp::memory
