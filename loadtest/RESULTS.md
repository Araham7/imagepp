# imagepp load test results (December 25, 2026)

Every scenario started at 1 virtual user and went up until imagepp broke (or until the load tool
ran out of CPU). Full tables, per-step numbers and charts:

- [imagepp 0.24.1, all 17 scenarios + soak + PostgreSQL / Redis rounds](results/2026-12-25-cloud-4core-0.24.1/REPORT.md)
- [imagepp 0.25.0 (Express++ 0.6.0 worker pools), the scenarios the pools change](results/2026-12-25-cloud-4core-0.25.0/REPORT.md)

**Machine:** a cloud computer, Intel Xeon @ 2.10 GHz, 4 cores, 15.7 GB RAM, Ubuntu 24.04, local disk.
imagepp got 3 cores (`taskset 0-2`), the load tool 1 core, over localhost (no network limit).
**These are not the numbers of your server**: run [`loadtest/run-all.sh`](README.md) on the Oracle
Ampere A1 VM (4 cores, 24 GB) for README numbers.

## The short answer

| What | Smooth on 3 cores (p95 under target, < 1 % errors) | Where it ends |
|---|---|---|
| **Real users** (pause 0.5–1.5 s between clicks; 80 % thumbnails, 8 % originals, 5 % new transforms, 4 % API, 2 % uploads, 1 % video) | **1,000 users**: p95 50 ms (0.25.0) · 65 ms (0.24.1), 0 % errors; 1,500 users with 0.7 % errors | 2,000+ users: 2–5 % answered 503 "busy" (only new transforms); 8,000 users still served, p95 1.3–2.2 s |
| Cached thumbnails (`/img/w_400,f_webp/…`, cache HIT) | 6,600 req/s, p95 < 45 ms up to 512 clients | the load tool's CPU (imagepp at 165 %) |
| New transformations (a real libvips render each time) | ~90 renders/s, p95 300 ms at 8 clients | CPU (3 cores full); then 503 after 2 s in the queue, as designed |
| Original JPEG 0.4 MB | 2,700 req/s (~1 GB/s) | the load tool |
| Signed URLs (private images) | 7,500 req/s, p95 49 ms | the load tool |
| Image uploads (1920×1280 JPEG, each a new file) | ~140 /s (8,500 /min) on 0.24.1, ~120 /s on 0.25.0 | CPU (0.24.1); the 2-thread upload pool (0.25.0) |
| Video uploads (10 s 720p MP4) | ~7 /s (0.24.1), ~5 /s (0.25.0) | the worker pools, not CPU (25–35 %) |
| Resumable (tus) uploads, 16 MB in 1 MB pieces | 4.4 files/s ≈ 70 MB/s (0.24.1), 3.6 /s (0.25.0), 5.0 /s (0.27.0) | the last step (ffprobe / ffmpeg on the upload pool), not CPU |
| Video transcodes (new `w_…,f_mp4` of the 10 s clip) | ~1.1 /s ≈ 70 /min with `MEDIA_WORKERS=2` | CPU (3 workers are not faster than 2 on 3 cores) |
| HLS viewers (real-time playback) | **4,000 viewers**, p95 43 ms, CPU 30 % | not reached; on a real VM the network ends first |
| API writes (`PATCH` tags) | 2,800 /s SQLite · 1,160 /s PostgreSQL | PostgreSQL commits / SQLite lock |
| API reads (get + list) | 5,100 /s PostgreSQL · 200–570 /s SQLite (0.27.0: **6,196 /s** SQLite) | SQLite before 0.27.0: every list read the whole folder (7. below) |
| Media Library tokens | ~760 /s | one database write each |
| 10 minutes at 1,000 users (0.24.1) | 570,000 requests, RAM 248–254 MB, flat | — |
| Two servers on PostgreSQL + Redis (same 3 cores) | uploads 206 /s (one server: 138 /s), real users 1,500 | same CPU: renders do not get faster |

## 0.24.1 against 0.25.0 (Express++ 0.6.0 pools: render 4, upload 2, quick work 4 threads)

| Test | 0.24.1 | 0.25.0 |
|---|---|---|
| Cached thumbnails, 1 client, while 16 clients ask for new renders | 61 req/s, p50 13 ms, p95 44 ms | **626 req/s, p50 0.8 ms, p95 5.6 ms** |
| … 64 clients | 1,836 req/s | **5,643 req/s** |
| API reads, 1 client, while 8 clients upload videos | 2.7 req/s, p50 407 ms (alone: 379 req/s) | **76 req/s, p50 14 ms** (alone: 155 req/s) |
| Real users, 1,000 | p50 7.6 ms, p95 65 ms | **p50 2.1 ms, p95 50 ms** |
| Real users, 1,500 | p50 58 ms, p95 159 ms | **p50 6.6 ms, p95 78 ms** |
| Image uploads, top | 142 /s (CPU 248 %) | 122 /s (CPU 190 %) |
| Video uploads, top | 7.1 /s | 5.3 /s |
| tus uploads, top | 4.4 files/s | 3.6 files/s |
| Real users at 6,000 (overload): RAM peak / 60 s later | 362 MB / 332 MB | 2.0–2.5 GB / 1.3–1.7 GB |

The pools did what they were for: heavy work no longer stalls light requests (16× and 150× slow-downs
are now ~1–2×). Uploads got slower because the upload pool is sized by CPU cores while upload
threads mostly wait for ffprobe / ffmpeg and the disk (see 2. below). API reads "alone" differ because
the 0.25.0 run had 19,000 photos in the listed folder against 7,500 (see 7.).

## Bugs fixed today (found by this load test)

1. **Memory leak on every image answer**: each `/img` answer with status 200 kept ~5 KB for good
   (a hook in `src/app.cc` held the response it belonged to: a `shared_ptr` cycle). Cached thumbnails
   took RAM from 70 MB to 6 GB in 4 minutes; at 100 images/s that is ~40 GB a day. Fixed in
   **imagepp 0.24.1** (`030abb1`, with `tests/memory_api.sh` in CI: 40,000 answers, 0.24.0 +191 MB,
   0.24.1 +0 MB) and **Express++ 0.5.2** (`8d57ca6`: hooks are freed after they run, with a test).
2. **One worker pool for all blocking work** (4 threads = cores): renders, cache lookups, the
   database, ffprobe and tus writes all waited in one queue, so 8 video uploads made API reads 150×
   slower and renders made cached thumbnails 16× slower. Fixed in **Express++ 0.6.0** (`e870fe0`, named
   pools) and **imagepp 0.25.0** (`72fe0ac`, render and upload pools); measured above.

## Fixed in 0.26.1 and 0.27.0 (the items that were still open)

1. **Uploads slower on 0.25.0** → 0.26.1: the upload pool has one thread per core (image uploads
   150 → 186 /s, video uploads 6.2 → 8.6 /s).
2. **Memory stayed at 1.3–1.7 GB after an overload** → 0.27.0: free memory goes back to the system
   (`MEMORY_TRIM_SECONDS`, 10). 6,000 real users, then 60 s idle: 1.04 GB → **224 MB**; in the hard test
   below **230 MB** after a 1.5 GB peak. The peak is the work in flight at 6,000 users and stays.
3. **`duplicateOf` without a limit** → 0.27.0: the oldest 10 copies plus `duplicateCount`. Same-file
   uploads: 28 /s after 3,000 copies → **216 /s after 8,600 copies**.
4. **Resumable uploads behind one global lock** → 0.27.0: no global lock; old sessions swept once a
   minute. 5,000 new sessions in a row: 62 → **7,452 /s**. The pieces were not the problem (1.3 GB/s
   before and after); a whole 16 MB tus upload is limited by its last step (ffprobe / ffmpeg):
   3.6 → **5.0 files/s**.
5. **tus sessions not in `UPLOAD_RATE_LIMIT`** → 0.27.0: after the 60th upload, 20 of 20 new sessions
   get 429 (before: 20 created). One tus upload counts once.
6. **~40 ms on big file answers** → Express++ 0.6.1 (`TCP_NODELAY`, the cause was Nagle): 0.4 MB
   original, one client: p95 42 → **1.4 ms**.
7. **SQLite listing a big folder** → 0.27.0: the planner used an index over `deleted_at` and read every
   row; new indexes for live images. Folder of 19,000 (49,000 images): 31 → **1,288 lists/s**; API
   reads in the hard test: **6,196 /s** (was 200–570 /s).
8. **Video job results noticed every 0.4 s** → 0.27.0: a finished job wakes its requests: ~2 ms after
   the job ends.

## Hard test, imagepp 0.27.0 (December 25, ~23 minutes)

Every feature once at a heavy load, **on one server that ran the whole time** (3 cores, the load tool
on the 4th), then 60 s idle, then the rate limits with their default values:
[`loadtest/hard.sh`](hard.sh), full report: [results/2026-12-25-cloud-4core-0.27.0-hard](results/2026-12-25-cloud-4core-0.27.0-hard/REPORT.md).

| What | Load | Result | p50 / p95 / p99 | Errors |
|---|---|---|---|---|
| Cached thumbnails | 512 clients | 6,416 req/s | 67 / 86 / 453 ms | 0 % |
| Originals (0.4 MB) | 256 clients | 3,018 req/s (load tool limit) | 79 / 103 / 183 ms | 0 % |
| New renders | 16 clients | 81 /s (CPU full) | 60 / 931 / 1,896 ms | 0.8 % (503 busy) |
| Image uploads | 32 clients | 178 /s | 179 / 198 / 212 ms | 0 % |
| The same file again and again | 32 clients, 8,600 copies | 216 /s | 144 / 188 / 204 ms | 0 % |
| API reads (get + list) | 64 clients | 6,196 /s | 8 / 15 / 25 ms | 0 % |
| API writes | 64 clients | 2,709 /s | 22 / 40 / 60 ms | 0 % |
| Signed URLs | 128 clients | 7,013 /s | 14 / 27 / 37 ms | 0 % |
| Media Library tokens | 32 clients | 633 /s | 46 / 79 / 132 ms | 0 % |
| Video Range (1 MB pieces) | 128 clients | 1,673 /s (load tool limit) | 71 / 102 / 162 ms | 0 % |
| HLS viewers | 2,000 viewers | 500 segments/s | 1.6 / 15 / 59 ms | 0 % |
| Video uploads (10 s 720p) | 16 clients | 7.5 /s | 2.1 / 2.4 / 2.5 s | 0 % |
| tus uploads (16 MB) | 32 at once | 5.0 files/s (80 MB/s) | 6.8 / 8.0 / 8.5 s | 0 % |
| Video transcodes (`MEDIA_WORKERS=2`) | 8 clients | 1.2 /s | 6.5 / 6.9 / 7.1 s | 0 % |
| Cached thumbnails while 16 clients render | 64 clients | 6,195 req/s | 8 / 17 / 25 ms | 0 % |
| Real users | 3,000 | 2,770 req/s | 5 / 101 / 2,024 ms | 3.2 % (503 busy) |
| Real users (overload) | 6,000 | 4,378 req/s | 74 / 2,034 / 4,865 ms | 4.1 % (503 busy) |
| Memory | whole run | peak 1.5 GB (at 6,000 users), **230 MB** 60 s later | | |
| Rate limits (60 / 600) | | first 429 at upload #61; 20 of 20 tus sessions after it: 429 | | |

**0 answers with status 500, no crash, no dropped connection** in 23 minutes; the only errors were
503 "busy" answers to new renders over capacity (`TRANSFORM_QUEUE_TIMEOUT`), as designed.

What was fine: 8.6 million requests in all rounds, no crash, no 500 and no dropped connection (the only errors were 42,000 planned 503 "busy" answers to renders over capacity); the rate limits gave 429 exactly at
upload #61; renders over capacity answer 503 after `TRANSFORM_QUEUE_TIMEOUT` as designed; two servers
on one PostgreSQL + Redis worked together without one error; RAM stayed flat for 10 minutes at
1,000 users on 0.24.1.

## Settings this suggests for a 4-core server

- `MEDIA_WORKERS=2` (3 was not faster than 2 on 3 cores).
- On 0.25.0 / 0.26.0: `UPLOAD_CONCURRENCY=4` (one per core, the default since 0.26.1).
- PostgreSQL if you list big folders through the API a lot; SQLite is faster for writes on one server.
