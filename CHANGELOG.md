# Changelog

All notable changes to imagepp are listed here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses
[Semantic Versioning](https://semver.org/) (0.x: the API may still change between minor versions).

## [Unreleased]

## [0.30.0] - 2026-12-26 — Bunny CDN and a CDN guide

### Added
- `CDN_PROVIDER=bunny`: `/img` answers carry `CDN-Tag: ipp-<id>`, and a changed image is purged with
  `POST https://api.bunny.net/pullzone/<CDN_ZONE_ID>/purgeCache {"CacheTag": "ipp-<id>"}` (`AccessKey:
  CDN_API_TOKEN`, one call per tag, as Bunny takes one tag per call). Purging everything empties the
  pull zone. `CDN_ZONE_ID` and `CDN_API_TOKEN` are required (imagepp refuses to start without them).
- README: "Behind Cloudflare or Bunny CDN (step by step)": DNS / pull zone, the cache rule for `/img`
  (both CDNs cache by file extension by default, and imagepp's URLs have none), which URLs a CDN keeps and
  for how long (from the headers imagepp sends), purges, and `f_auto` / `w_auto` behind a CDN (one URL,
  several pictures: use the CDN's Accept vary, or name the format in the URL).

### Fixed
- Errors (404, 503 busy, 400 …) are sent `Cache-Control: no-store`. Before they had no `Cache-Control`,
  and a CDN may keep such an answer (Cloudflare keeps a 404 for 3 minutes by default), so a picture
  uploaded right after someone asked for its id, or a 503 under load, went on failing at the CDN.
  `tests/cdn_api.sh` checks it, and the Bunny calls (5 new checks).

## [0.29.1] - 2026-12-25 — fl_accurate faster

### Changed
- `fl_accurate` is about 25% faster under load (71 -> 88 renders a second, 16 connections, the same
  random fill crops) and about 1.7x faster for one picture (64 -> 35 ms for a 300x200 crop of a
  1920x1280 photo), with vipspp 0.7.1: the JPEG is decoded at a smaller size where at least 2x of
  scaling is left, and linear light is kept as 16-bit numbers instead of floats. Accuracy stays the
  same (against a linear-light reference: SSIM 0.960, colour error 3.17 dE; Thumbor 0.946 / 3.94,
  imaginary 0.944 / 3.97, imgproxy 0.935 / 4.21). The default path doesn't change.
- Needs vipspp 0.7.1 (`find_package(vipspp 0.7.1)`; the Docker image pins vipspp `a34cb09`).

## [0.29.0] - 2026-12-25 — fl_accurate: more accurate than imgproxy, imaginary and Thumbor

### Added
- `fl_accurate`: scales in linear light (vipspp `ResizeOptions::linear`) and, for WebP, uses sharp
  RGB -> YUV colour (vipspp `WebpOptions::smartSubsample`). Against a linear-light Lanczos reference
  (q 80, 12 fill crops, each server scored with the crop geometry that suits it best) it scores SSIM
  0.959 and colour error 3.12 dE; Thumbor 0.946 / 3.94, imaginary 0.944 / 3.97, imgproxy 0.935 / 4.21,
  imagepp's default 0.947 / 3.92. WebPs are ~5% bigger; renders per second drop from 124 to 70, so
  the default stays the fast path. Joins the other flags: `fl_accurate.animated`.
- README: "More accurate than the others" table.

### Changed
- Needs vipspp 0.7.0 (`find_package(vipspp 0.7.0)`; the Docker image pins vipspp `ce784b3`).
- The canonical flag order is now accurate, animated, no_watermark (old cache keys don't change).

## [0.28.1] - 2026-12-25 — Fill crops keep the exact aspect ratio

### Fixed
- A fill crop (`c_fill`, also `c_lfill`, every `g_` position and a face focus point) stretched
  the picture by up to a pixel on one side before cutting the box: a 1000x872 picture for
  `w_300,h_300,c_fill` was scaled to 345x300 (0.3% wider) and then cut. Not visible to the eye, but
  every pixel moved a little against what libvips, imgproxy and imaginary make (fine detail like a
  star field differed most). Now both sides use one scale and the centre box sits where libvips puts
  it, so a centre fill crop gives the same pixels as `vips_thumbnail(crop=centre)` again (vipspp 0.6.1).

### Checked (no change)
- WebP quality: imagepp's WebPs are the same size and quality as imgproxy's, imaginary's and
  Thumbor's at the same `q_` (README, "WebP quality next to the same servers"). The earlier test that
  showed them ~40% smaller had asked each server for different sizes.

### Changed
- Needs vipspp 0.6.1 (`find_package(vipspp 0.6.1)`; the Docker image pins vipspp `cf47552`).

## [0.28.0] - 2026-12-25 — New transformations about 70% faster

A request for a picture that was never made before (a cache miss) went from 70 to **118 renders a
second**, p95 from 918 to **186 ms**, and its 503s ("Server busy") are gone. Measured on the 4-core
cloud computer, one server at a time, 16 connections, a fill crop of a new random size as WebP every
request, 40 s, the same sizes for every server; imagepp is now the fastest of the self-hosted servers
we compared:

| server | renders / s | p95 | p99 | 503 |
|---|---|---|---|---|
| **imagepp 0.28.0** | **118** | **186 ms** | 207 ms | 0 |
| imgproxy 4 (official image, its defaults) | 103 | 225 ms | 252 ms | 0 |
| imaginary 1.2.4 (official image) | 93 | 275 ms | 330 ms | 0 |
| imagepp 0.27.0 | 70 | 918 ms | 1,676 ms | 13 |
| Thumbor 7.7.7 (pip, 4 processes, no result storage) | 65 | 409 ms | 455 ms | 0 |

Cached pictures stay where they were (6,100–6,500 req/s, p95 17 ms; the two runs differ by noise).
Memory after the test: 256 MB (0.27.0: 184 MB), because twice as many renders run at once.

### Changed
- **Render slots are a first-come, first-served line.** A waiting request used to look for a free slot
  every 20 ms: a slot that came free sat unused for up to 20 ms, and an unlucky request could lose
  every look to newer ones until `TRANSFORM_QUEUE_TIMEOUT` gave it a 503. Now the slot goes straight to
  the oldest waiting request the moment a render ends (and before its answer is sent).
- **`TRANSFORM_CONCURRENCY` default: two renders per CPU core** (was one per core, at least 2). A
  render waits now and then (for its file, the encoder's own thread); a second render per core keeps
  the cores busy. Set it to your old value to keep the old memory use.
- **libvips threads are shared out per image** (vipspp 0.6.0 `Image::threads`): each image gets
  CPU cores / renders running, at least 1 and at most `LIBVIPS_THREADS`. One request alone still uses
  every core (fast single renders, as in 0.26.0); a busy server gives each render one thread, so the
  threads no longer fight over the cores (4 renders x 4 threads on 4 cores before).
- **Keeping a new result in the cache runs on the quick-work pool**, not on the render thread (a file
  and a database row; about 6% more renders a second). The finished render stays shared until it is
  kept, so an identical request that comes in meanwhile gets the same bytes instead of a second render.
- vipspp 0.6.0: a centre fill crop (`c_fill` without `g_`) scales to cover the box and cuts the box out
  first. libvips' own centre crop made the whole scaled picture in memory and then cut it, up to 6x the
  pixels for a box with another shape than the photo. Same size and centre (the cut may sit one pixel
  off where the overhang is odd).
- Needs vipspp 0.6.0 (`find_package(vipspp 0.6.0)`; the Docker image pins vipspp `4c6cb43`).

### How it was found
Stack samples of the render threads under the load test (gdb on the running server) showed them
waiting in `vips_image_copy_memory` from `vips_thumbnail_build`: the centre crop. The rest came from
the slot code and short test runs with `TRANSFORM_CONCURRENCY`, `LIBVIPS_THREADS` and `CACHE_ENABLED`.

## [0.27.0] - 2026-12-25 — The last seven load-test problems fixed

All seven items still open in `loadtest/RESULTS.md` after 0.26.1. Measured on the 4-core cloud computer
(imagepp on 3 cores, the load tool on the 4th, Release build). New tests: `tests/fixes_api.sh` (11
checks, also on PostgreSQL in CI) and `tests/fixes.test.cc`.

### Fixed
- **Memory stayed high after an overload** (open item 2): glibc keeps freed memory in its arenas, so
  after 6,000 real users imagepp sat at ~1 GB although idle. A trimmer now gives free memory back
  (`malloc_trim`) every `MEMORY_TRIM_SECONDS` (10) when nothing waits in the worker pools. 6,000 real
  users for 40 s, then 60 s idle: **1.04 GB → 224 MB** (peak unchanged, ~1.6 GB: that is the work in
  flight; throughput unchanged, 4,664 vs 4,612 op/s). `MALLOC_ARENAS` (new, default glibc's own) can
  cap the arenas too, but 2 arenas halved the throughput, so it is off by default.
- **`duplicateOf` grew without a limit** (open item 3): an upload of bytes that already exist lists
  the oldest 10 copies, plus `duplicateCount` (all of them). Uploads of one file again and again:
  28 /s after 3,000 copies → **216 /s after 8,600 copies**. `GET /api/v1/images/:id/duplicates` pages
  (`limit` 100 by default, 500 at most, `offset`; `count` is still all of them).
- **One global lock in resumable (tus) uploads** (open item 4): `gMutex` is gone. Each piece takes the
  per-session file lock only (since 0.22.0), and the folder of old sessions is swept at most once a
  minute by one thread instead of on every new session (each one read the whole folder). 5,000 new
  sessions in a row: **62 → 7,452 /s**. Pieces themselves were not slowed by the lock on a local disk (~1.3 GB/s both); a
  whole 16 MB tus upload is limited by its last step (ffprobe / ffmpeg on the upload pool): 3.6 (0.25.0)
  → 5.0 files/s with 32 at once.
- **Starting a resumable upload ignored `UPLOAD_RATE_LIMIT`** (open item 5): `POST /api/v1/uploads`
  now counts as an upload; its last step (`POST /api/v1/upload` with only `upload=<id>`) is not
  counted again, so one tus upload is one upload. After the 60th upload: 20 of 20 new sessions get 429
  (before: all 20 were created).
- **~40 ms extra on big file answers** (open item 6): Nagle + delayed ACK, confirmed (`LD_PRELOAD`
  with `TCP_NODELAY` made it go away). Fixed in **Express++ 0.6.1** (`TCP_NODELAY` on the listeners;
  Linux copies it to every connection). 0.4 MB original, one kept-alive client: p95 **42 → 1.4 ms**,
  answers over 30 ms 31–65 of 500 → 0. imagepp now needs Express++ 0.6.1.
- **SQLite listed big folders slowly** (open item 7): the cause was the index over `deleted_at` (every
  live image has 0, but SQLite chose it), so each list and its total read every row. Now: an index
  only for the trash, `images_folder_live (folder, deleted_at, created_at, id)` and `images_live`
  for everything; a recursive folder is a range (`x/ <= folder < x0`) instead of `LIKE`; a page reads
  its 20 ids from the index first. 49,000 images, 19,000 in the folder, 8 clients: exact folder
  **31 → 1,288 lists/s**, with sub-folders 23 → 136 /s, all images (offset 500) 15 → 1,258 /s. The
  load test's API reads: 200–570 → **6,196 /s**. PostgreSQL keeps `LIKE` (a locale collation does not
  sort `/` bytewise). Note: on SQLite a recursive folder now matches case-sensitively, as on PostgreSQL.
- **Video job results were noticed every 0.4 s** (open item 8): a finished (or failed) job now wakes
  the requests waiting for it at once (`MediaJobs::whenSettled`); they still look again every 2 s for a
  job that runs on another server of a cluster. A finished transcode reaches its request **~2 ms**
  after the job ends (before: up to 400 ms, ~200 ms on average).

### Hard test (about 23 minutes, every feature on one server that ran the whole time)
`loadtest/hard.sh`, results in `loadtest/results/2026-12-25-cloud-4core-0.27.0-hard/`. No crash, **no
500**, no dropped connection; the only errors were the planned 503 "busy" answers to new renders over
capacity. Numbers in `loadtest/RESULTS.md`.

## [0.26.1] - 2026-12-25 — Uploads as fast as before the worker pools

### Fixed
- **Uploads were slower since 0.25.0** (load test, `loadtest/RESULTS.md`, open item 1): the `upload`
  pool had `cores / 2` threads (2 on a 4-core server), but upload work mostly waits for ffprobe /
  ffmpeg, the disk or a URL. `UPLOAD_CONCURRENCY=0` (the default) now means one thread per CPU core
  (at least 2), as many as uploads had on the shared pool in 0.24. The `render` pool is unchanged, so
  quick work (cache hits, database, API) still never waits behind renders or uploads.

### Measured (4-core cloud computer, imagepp 0.26.0 Release on 3 cores, 25 s per test)
| | upload threads 2 (0.26.0) | 4 (0.26.1 here) | 8 |
|---|---|---|---|
| Image uploads, 32 clients | 150 /s, p95 235 ms | **186 /s, p95 188 ms** | 190 /s, p95 195 ms |
| Video uploads, 16 clients | 6.2 /s, p95 2.9 s | **8.6 /s, p95 2.1 s** | 7.1 /s, p95 2.6 s |
| New renders, 4 clients, while 32 clients upload images | 63 /s, p95 97 ms | 50 /s, p95 125 ms | 30 /s, p95 180 ms |

0 errors in every test. New renders alone: 91 /s, p95 66 ms. Renders give up some CPU to uploads
that now get it (the same 3 cores do 36 % more upload work beside them); 8 threads were not faster
for uploads and took more from renders, so the default stays at one per core.

## [0.26.0] - 2026-12-25 — Several libvips threads per image (fixed libvips)

### Added
- **`LIBVIPS_THREADS`** (needs vipspp 0.5.0): libvips threads per image. `1` (default) is safe with any
  libvips. `auto` = one per CPU core, but only when vipspp was built on the fixed libvips from
  https://github.com/Araham7/libvips/tree/fix-threadpool-stop-race (libvips/libvips#5430, PR #5431);
  on any other libvips `auto` means 1. A number above 1 on an unfixed libvips prints a warning at
  startup (a corrupt upload can crash the server there). `VIPS_CONCURRENCY` is the fallback.
- Startup log: `threadpool fix yes|no`, libvips threads per transform. `GET /api/v1/system`:
  `libvipsThreads`, `libvipsThreadpoolFix`.
- README "Multi-threaded libvips": why the fork is needed, how to build on it, measured numbers.

### Changed
- **Docker image:** libvips is built from the fork (pinned commit `08f17c3`, libvips 8.19.1 + the fix)
  with vipspp's `scripts/build-fixed-libvips.sh`, instead of Ubuntu's libvips 8.15.1, and the image
  sets `LIBVIPS_THREADS=auto`. The script builds libheif 1.23.7 too (with libde265 and libaom; AVIF
  output). Build arguments `LIBVIPS_REPO`, `LIBVIPS_REF`, `LIBHEIF_REF`. The image's libvips is 8.19.1.
- Docker smoke test: checks the fix and the thread count in `/api/v1/system`, and sends 200 uploads of the fuzzer's corrupt GIF (`tests/fixtures/fuzz-threadpool-race.gif`),
  8 at a time: the container must still be up, not restarted.

### Measured (4-core cloud computer, imagepp on 3 cores)
- A new transformation with one user: 23 → 36 /s (p50 42 → 29 ms) with 2 threads, 33 /s with 4.
  At full load the same (~80 renders/s). Uploads unchanged (~120-125 /s). Memory at 16 rendering
  users: 242 MB (1 thread), 310 MB (4 threads).
- The race in imagepp (8 libvips threads, the fuzzer's GIF uploaded 8 at a time, debug builds of
  libvips): unfixed libvips master crashed after about 15,500 uploads; the fork was still up after 20,000.
- Every unit test and the dashboard, replace, memory, CDN and mappings API tests pass on the fork
  (libvips 8.19.1) with `LIBVIPS_THREADS=auto`; CI keeps Ubuntu's libvips 8.15.1 with 1 thread.

### Also in this release (load test)
- `loadtest/`: a load test for every feature (Node.js, no packages): `run-all.sh` starts its own server,
  goes from 1 virtual user up to where imagepp breaks, and writes a report; results of December 25
  (0.24.1 and 0.25.0) and the problems they showed in `loadtest/RESULTS.md`. README: "Load testing".

## [0.25.0] - 2026-12-25 — Renders and uploads get their own threads

### Changed
- **Worker pools (needs Express++ 0.6.0):** image transforms, watermark overlays and AI edits now run
  on a `render` pool, and upload work (checks, saving, video / audio ingest with ffprobe, resumable
  pieces, upload from URL) on an `upload` pool. Cache hits, database reads, the API and the dashboard
  keep the default pool to themselves, so they no longer wait in line behind slow work. Before, one
  `max(2, cores)` pool did everything: the load test measured a cached thumbnail at 1,004 req/s alone
  but 61 req/s while 16 renders ran, and an API read at 379 req/s alone but 2.7 req/s while 8 videos
  were uploaded.
- New setting `UPLOAD_CONCURRENCY` (default `0` = half the CPU cores, at least 2). The `render` pool
  has `TRANSFORM_CONCURRENCY` threads, the same number as the transform slots. Express++'s
  `EXPRESS_POOL_RENDER_THREADS`, `EXPRESS_POOL_UPLOAD_THREADS` and `EXPRESS_POOL_THREADS` (default
  pool) win over them.
- `GET /api/v1/system` lists the pools (`pools`: name, threads, queued, running, done); the startup
  log prints their sizes.
- No API, URL or file format change.

## [0.24.1] - 2026-12-25 — Memory leak on every image answer fixed

### Fixed
- **Memory leak (found by the new load test):** every `/img` answer with status 200 stayed in memory
  for good, about 5 KB each (the response, its headers, the request). The hook that counts deliveries
  for `/api/v1/stats/usage` captured the response it was attached to, and the response owns its hooks:
  a cycle that was never freed. At 100 images per second that is about 40 GB a day, so a busy server
  ran out of memory within hours or days. The hook now lets go of the response when it runs. Measured
  with the same 60 s of cached thumbnails (445 000 answers): 0.24.0 grew to 2.3 GB, 0.24.1 stays at 81 MB.
  Express++ 0.5.2 also frees `onFinish` hooks once they ran, so the same mistake cannot leak there
  again; imagepp 0.24.1 does not need it (the Docker image uses it).

### Added
- `tests/memory_api.sh`: 40 000 `/img` answers, memory may grow by at most 40 MB (0.24.0: ~190 MB); in CI.

## [0.24.0] - 2026-12-25 — Waveform data, subtitles and chapters

### Added
- **The waveform as data**: `/img/fl_waveform,f_json[,w_<points>]/<id>` decodes the sound once (a
  media job, cached) to mono 8000 Hz and answers BBC audiowaveform's JSON (version 2, 8 bits: min /
  max of each of `w_` parts, 16..4000, default 800, plus `duration_ms`), the format wavesurfer.js and
  peaks.js read. For sounds and for videos with sound; only `w_` goes with it.
- **Subtitles and chapters** (text tracks) for videos and sounds: `PUT /api/v1/images/:id/tracks/:track`
  takes WebVTT or SubRip (JSON `text`, or the file as the body with `?kind=&lang=&label=&default=`),
  chapters also as JSON (`[{"start": 0, "title": "Intro"}, {"start": "1:30", ...}]`, missing ends
  filled in). Kept as clean WebVTT in a new table `media_tracks` (cues sorted, `NOTE` / `STYLE` /
  `REGION` dropped, only standard cue settings, no `-->` in cue text, SubRip `<font>` / `{\an8}`
  removed). Kinds `subtitles`, `captions`, `chapters`; up to 20 tracks per file, 512 KB each, one
  chapter list; the first subtitle track is the default one, `default: true` moves the mark.
  `GET /api/v1/images/:id/tracks`, `GET /api/v1/images/:id/tracks/:track` (with `text`, chapters also
  as `chapters`), `DELETE /api/v1/images/:id/tracks/:track`; `GET /api/v1/images/:id` lists `tracks`
  for videos and sounds. Audit actions `track.save`, `track.delete`.
- **Delivery**: `/img/fl_subtitles/<id>` (the default track), `/img/fl_subtitles:<track>/<id>`
  (WebVTT, `Content-Language`), `/img/fl_chapters/<id>` (WebVTT for `<track kind="chapters">`),
  `/img/fl_chapters,f_json/<id>` (`{"chapters": [{start, end, title}]}`). Tracks are not part of a
  version: `max-age=60` (at most `DELIVERY_MAX_AGE`) and an ETag of the text, also on `/img/v<n>/`
  URLs; a private or unapproved file's tracks need a signed URL and are `Cache-Control: private`.
- Tracks follow their file: a rename moves them, a permanent delete removes them (the trash keeps
  them), on SQLite and PostgreSQL.
- **Dashboard**: an **audio player** on a sound's page with the waveform data as its scrub bar
  (click / drag, hover time + chapter name), chapters as gaps in the wave and a list, the current
  subtitle line, ±10 s, speed, volume, loop, keys; "Play as MP3" when the browser can't play the file.
  The **video player** shows subtitles (a CC menu, the C key, drawn by the player so they look the
  same in full screen) and chapters (marks on the timeline, the name over the preview picture and
  next to the time, a list to jump). A **Subtitles and chapters** card on media pages adds `.vtt` /
  `.srt` files (language, name, captions, default), marks the default, deletes, and edits chapters
  as lines like `1:30 The second part`.
- **Media Library widget**: a picked video / sound also brings `subtitles` (`[{id, kind, lang, label,
  default, url}]`), `chaptersUrl`, `chaptersJsonUrl` and `waveformUrl` (signed like the rest when the
  file needs it).
- Postman: the new requests (140 in all).

### Changed
- The dashboard's sound page uses its own audio player instead of the PNG waveform above a plain
  `<audio>` (the PNG waveform URL itself, `fl_waveform` without `f_json`, is unchanged).

## [0.23.0] - 2026-12-24 — Video on the GPU, the CPU always behind it

### Added
- **GPU / hardware H.264 encoding** for MP4 transcodes (`f_mp4`) and the HLS / DASH ladders
  (`sp_hls`, `sp_dash`): NVIDIA **NVENC** (`h264_nvenc`), Intel / AMD **VAAPI** (`h264_vaapi`),
  Intel **Quick Sync** (`h264_qsv`) and board encoders through **V4L2 M2M** (`h264_v4l2m2m`,
  Raspberry Pi 4). Decoding and every filter (sizes, crops, `g_face`, watermarks) stay on the CPU;
  the finished frames go to the encoder. H.265, VP9, AV1, sound, posters and sprites stay on the CPU.
- `VIDEO_ENCODER` (default `auto`): at startup imagepp tests NVENC, VAAPI, QSV and V4L2 in this
  order with a small encode (only where the device exists: `/dev/nvidiactl`, `VAAPI_DEVICE`,
  `/dev/video*`) and keeps every one that works; the CPU (libx264) is always last. `cpu` switches the
  hardware off; `nvenc` / `vaapi` / `qsv` / `v4l2m2m` name one (tested too: if it fails, the log says
  ffmpeg's reason and the CPU is used). `VAAPI_DEVICE` (`/dev/dri/renderD128`), `VIDEO_ENCODER_CHECK`
  (`false`: a named encoder without the test).
- **Fallback per job**: a job that fails on the hardware is made again with the next encoder, the
  CPU last, so it still finishes (the jobs list keeps `encoder` and `fallbackFrom`). An encoder that
  failed `VIDEO_ENCODER_FAILS` (3) jobs in a row, where a later encoder then worked, is left out for
  `VIDEO_ENCODER_PAUSE` (600) seconds. A file that fails on every encoder is not blamed on the GPU.
- `/health` `media.encoder`; `/api/v1/system` `media.encoder` (`mode`, `active`, `chain`, `tried`
  with each error, `jobs` per encoder, `failures`, `fallbacks`, `paused`); `/api/v1/media/jobs`
  `encoder`. The dashboard's **Video jobs** page shows the encoder and which one made each job.
- Docker image: Intel VAAPI drivers on amd64 (`intel-media-va-driver`, `i965-va-driver`) and
  `NVIDIA_DRIVER_CAPABILITIES=compute,video,utility` for the NVIDIA Container Toolkit
  (`--gpus all`); compose has the GPU lines, commented. New guide: `docs/deploy/gpu.md`.

### Changed
- An ffmpeg run that uses a hardware encoder is limited by `FFMPEG_MEMORY` through `RLIMIT_DATA`
  (memory really written) instead of the address space: GPU drivers reserve huge address ranges
  (CUDA more than the RAM) and would not start under `RLIMIT_AS`. CPU runs are limited as before.
- Without GPU / hardware encoders (and with `VIDEO_ENCODER=cpu`) the ffmpeg commands are exactly
  the ones of 0.22.0.

## [0.22.0] - 2026-12-24 — The limits left in 0.21.1, now done

### Added
- **Timeline pictures** for videos: `fl_sprite` makes one sheet of small pictures of the whole video
  in one ffmpeg run (a picture every second, longer steps for long videos, at most 100; 10 per row;
  `w_` 40..480 is the width of one picture, `q_`, `f_webp` / `f_png`). Its `X-Sprite` header gives the
  layout. `fl_sprite,f_vtt` is a WebVTT file with one cue per picture
  (`…/img/v3/fl_sprite/<id>#xywh=x,y,w,h`), the format players use for hover previews; asking for it
  also starts making the sheet. A signed VTT (private videos, `SIGNED_DELIVERY`) carries sheet URLs
  signed by the server that expire with the link. Automatic watermarks are drawn on every picture.
- **The dashboard's video player** takes its timeline preview from that sheet (loaded once, quietly):
  a picture for every position at once, without one ffmpeg run per new time on long videos. Single
  frames are used only until the sheet is there.
- `PG_POOL_SIZE` (default 4, 1..64): PostgreSQL connections one server keeps.

### Changed
- **Job progress is real**: ffmpeg runs with `-progress`, and the output time against the result's
  length moves a job from 5 % to 95 % (transcodes, HLS / DASH packages, sprite sheets); 100 % when it
  is kept. The progress is kept with the job, so with `REDIS_URL` other servers (their jobs page and
  their 202 answers) see the progress of a job that runs elsewhere. Before: only 5 / 95 / 100.
- **`g_face` / `g_faces` / `g_auto` on a video crop** (`c_fill`) find the crop's centre in 5 frames of
  the part that is kept: the biggest face / all faces (OpenCV), else libvips' attention point; the
  middle (median) of the frames decides, and the crop stays in one place for the whole clip. Before,
  they acted as `g_center`.
- **PostgreSQL metadata uses a pool of connections** (`PG_POOL_SIZE`): every call of the store leases
  one for its whole length (transactions included), so calls from several threads run at the same
  time. Before, one connection behind one mutex ran everything one after the other. A connection left
  broken or inside a transaction is closed, not reused. SQLite is unchanged.
- **Resumable uploads: one request at a time per upload, on every server** that shares
  `UPLOAD_SESSIONS_DIR`: a file lock per upload (`<id>.lock`, an open-file-description `fcntl` lock
  that also works on NFS). A piece sent while another one is written waits up to 2 s, then gets
  **423 Locked** with `Retry-After: 1` (tus clients try again). Finishing an upload and cancelling it
  hold the lock too, so no piece lands while the file is made into an image. Before, two servers could
  both append the same piece.

## [0.21.1] - 2026-12-24 — Bug fixes for video, streams, embed tokens and scale out

### Fixed
- **Video jobs page**: a running job never showed its progress bar or "started …" line (the page
  looked for the state `running`, the server sends `active`). It now shows as "running" with its bar.
- **HLS / DASH and a full cache**: the cache sweep could delete some segments of a stream package and
  keep its playlist, which then answered as a hit while the parts were 404 (the stream broke for
  good). A package is now evicted as a whole.
- **Videos on S3 read whole into memory**: a range bigger than `REMOTE_RANGE_SIZE` (new, 8 MB;
  browsers start a `<video>` with `bytes=0-`) is answered with its first 8 MB as 206, and a request
  without `Range` goes through a temporary file (also `HEAD` reads nothing). Local storage is unchanged.
- **Embed tokens** (`POST /api/v1/embed/token`): each token counted as one of the key's 20 dashboard
  sessions, so a shop page asking for a token per page view logged out that key's dashboard logins.
  Tokens now have their own limit (1000 per key), last their `ttl` (no 30-minute idle timeout), and
  may only **read** and **upload**, whatever else the key may do (an admin key's token could do every
  admin call). A key with only `read` (+ `upload`) now gets a working token (it was refused at once).
- **Streams with a trim or layers**: `sp_hls` / `sp_dash` refused every other option, while the SDK
  (`streamUrl()`, `<Video streaming>`) sends a trim and overlays. `so_ eo_ du_` and `l_` layers now
  work on streams (a trimmed or layered stream is its own package); sizes and codecs are still refused.
- **A job that fails once** was shown as failed (422, "failed" on the jobs page) for a minute although
  it was tried again 5 s later and could work: it now stays pending (202, "waiting") until its second
  try is over.
- **Several servers sharing a Redis queue**: a job that failed on another server stayed "pending" on
  this one for up to 2 hours. A minute on, the server checks whether the job is still in the queue
  and adds it again if it is gone. A server on PostgreSQL without `REDIS_URL` now warns at start that
  each server has its own job queue.
- **CDN tags on upload mapping URLs** (`/img/…/@shop/products/shoe.jpg`): they carried only
  `ipp-all`, so purging the image left its mapping URLs at the CDN. They now carry the image's tag.
- **New versions of videos and sounds under `MODERATION=auto`** were judged on the poster only (a
  sound always waited): they are now judged like an upload (`AI_MODERATION_FRAMES` frames over the
  whole video, `AI_MODERATION_AUDIO` for sounds).
- **Eager video URLs** in an upload answer were relative (`/img/…`) without `PUBLIC_URL`; they now
  start like picture eager URLs (`CDN_URL`, `PUBLIC_URL` or the request's host). `/prepare` uses
  `CDN_URL` too now, like every other URL imagepp hands out.
- A video URL with a picture-only option next to `fl_no_watermark` (`r_20,fl_no_watermark,f_mp4`)
  ignored the option (`fl_` was taken for a layer `l_`); it is now refused (400) like without the flag.
- "Save frame" in the dashboard player failed when the video came from `CDN_URL` (a cross-origin
  canvas): the server makes the still then (`so_<time>,f_png`, opens in a new tab).
- PostgreSQL: each statement was translated (with a regex) every time it ran; translations are kept now.
- Cluster messages over PostgreSQL's 8000-byte NOTIFY limit were dropped silently; they now go with
  their type and image id, and the server logs it.

### Removed
- 20 Python wheel files (`*.whl`, 32 MB, test tools) that were committed at the repository's root by
  mistake in 0.19. They stay in the git history.

### Docs
- README: what `sp_` takes, the retry of failed jobs, coarse job progress, `REMOTE_RANGE_SIZE`,
  `REDIS_URL` on every server, one PostgreSQL connection per server, sequential pieces of one resumable
  upload, `g_face` on a video acting as center, embed token permissions.

## [0.21.0] - 2026-12-24 — Video player, video jobs, Media Library inline, Redis bus

### Added
- **The dashboard's own video player**: Original / 360p…1080p (MP4s made by the server) / Auto
  (adaptive HLS, hls.js light loaded only when picked); waits while the server makes a version (202)
  and keeps the position and play state; buffered timeline with preview pictures; ±10 s, speed,
  volume, loop, picture in picture, full screen, save a frame; keys; double tap on phones.
- Dashboard page **Video jobs** (waiting, running with progress, done, failed with the error; retry,
  cancel; refreshes itself); `GET /api/v1/media/jobs?list=true`, `POST /api/v1/media/jobs/retry` and
  `.../cancel`.
- **Media Library inside another site's page** (iframe): `POST /api/v1/embed/token {origin, ttl}`
  gives a session for the key, sent as `X-Imagepp-Session`; the embed page may be framed only by
  `EMBED_ORIGINS` (`frame-ancestors`); the loader's `container` + `getToken` options; `open()` returns
  a Promise.
- **Video and sound through upload mappings** (`MAPPING_MAX_MEDIA_SIZE`, 100 MB), cleaned and probed
  like uploads.
- **S3 multipart uploads** for files over 64 MB (16 MB parts; aborted on any failure).
- **`CLUSTER_BUS=redis`**: the leader lock and the messages between servers through Redis.
- Video moderation looks at `AI_MODERATION_FRAMES` (8) frames, the worst decides;
  `AI_MODERATION_AUDIO=pending|approve` for sounds.
- Dashboard pages **Upload mappings** (add / change / delete, "try a path" fetches and shows the
  picture, a link to the fetched pictures) and **CDN** (provider, purges sent / failed / waiting, the
  last error, purge ids or everything by hand). `GET /api/v1/cdn` also says how many purges wait.
- `tests/dashboard_scale_e2e.py` (phone + laptop) in CI.
- Tests: the player and the Video jobs page (phone + laptop), the inline widget, jobs list / retry /
  cancel, embed tokens, video mappings, S3 multipart, DASH of a 16:9 video, the cluster test again
  with `CLUSTER_BUS=redis` in CI.

### Fixed
- `sp_dash` failed on 16:9 videos tall enough for a 480-row size (854×480 is not quite 16:9 and DASH
  wants one shape per set): every size now carries the source's display ratio.
- `GET /api/v1/media/jobs` said `"failed": 0` after a job failed (failed jobs leave the queue).

## [0.20.0] - 2026-12-24 — Scale out (Stage 8b)

### Added
- **S3-compatible storage** (`STORAGE_DRIVER=s3`, `S3_*`): AWS S3, MinIO, Cloudflare R2, Backblaze B2 …
  AWS Signature V4 over libcurl + OpenSSL (checked against AWS's published example), files streamed
  up and down, ranged reads for video seeking, batch deletes, retries on network errors and 5xx.
- **PostgreSQL metadata** (`METADATA_DRIVER=postgres`, `DATABASE_URL`): the same SQL as SQLite,
  translated (parameters, upserts, case-insensitive search, JSON context search); the tables are made
  at the first start under an advisory lock.
- **Several servers** on one PostgreSQL: a leader (advisory lock) runs webhook sending, trash and
  rejected-image clean-up, the cache size limit and pruning; another server takes over when it stops.
  Live events and watermark / named-transformation changes reach every server (LISTEN / NOTIFY).
  `UPLOAD_SESSIONS_DIR` for resumable uploads on a shared folder.
- **CDN mode**: `Cache-Tag` / `Surrogate-Key` on `/img`; changed images are purged by tag at
  Cloudflare, Fastly or a signed webhook (`CDN_PROVIDER`, `CDN_*`); `CDN_URL` in every URL handed out;
  `GET /api/v1/cdn`, `POST /api/v1/cdn/purge`.
- **Upload mappings**: `/img/[tx/]@<mapping>/<path>` fetches a picture from the mapping's origin the
  first time (SSRF-safe, cleaned, moderated, one fetch for many requests, misses remembered 60 s);
  `GET/PUT/DELETE /api/v1/mappings`.
- Tests: `cdn_api.sh`, `mappings_api.sh`, `cluster_api.sh` (two servers), and CI runs the API tests
  again on PostgreSQL and on S3 (moto).

### Changed
- Watermarks and named transformations can be read again at run time (`reload()`).
- The Docker image has `libpq5`.

## [0.19.0] - 2026-12-24 — Video and sound (Stage 11)

Needs `ffmpeg` (+ `ffprobe`) on the server for videos and sounds (the Docker image has it), and
[bullmqpp](https://github.com/Araham7/bullmqpp) 0.2.1 to build. Without ffmpeg everything else works
as before and videos / sounds are refused (415).

### Added
- **Video and sound uploads**: MP4 / MOV / WebM / MKV and MP3 / M4A / WAV / Ogg / FLAC / WebA. The
  container is read from the magic bytes and forced (`-f`), codecs are on an allow-list, size,
  length and width / height are limited (`MAX_MEDIA_SIZE`, `MAX_MEDIA_DURATION`,
  `MAX_VIDEO_DIMENSION`). The stored copy has **no metadata** (GPS, titles, comments, cover art,
  chapters; no re-encode) and its MP4 index at the front. Turned phone videos keep their turn
  (`media.rotation`, `width` / `height` as shown). JSON: `kind`, `duration`, `media`; a blurred
  `placeholder` from a frame; duplicates by hash; moderation (auto: the worst of 3 frames; sounds
  wait for a person).
- **Resumable uploads** (tus 1.0: creation + termination) at `/api/v1/uploads`: pieces of up to
  `UPLOAD_CHUNK_SIZE` written straight to disk, `HEAD` to resume, finished with
  `POST /api/v1/upload` + `upload=<sid>` (every usual field). Signed browser uploads: the signature's
  fields go in `Upload-Metadata`, are checked at creation and used at the end. Unfinished uploads go
  after `UPLOAD_SESSION_HOURS`.
- **URL transformations for video and sound**: `w_ h_ c_ g_ b_`, `f_mp4` / `f_webm`, `vc_h264|h265|vp9|av1`,
  `q_`, `br_`, `fps_`, trims `so_ eo_ du_`, `a_90/180/270`, `e_grayscale`, `e_volume`, `ac_none`,
  `f_mp3|m4a|ogg|opus|wav|flac`, layers `l_` and automatic watermarks (on the original, posters and
  streams too), `fl_no_watermark` (admin-signed).
- **Posters** (`so_2,w_800,f_jpg`) and **waveforms** (`fl_waveform,w_800,h_120,co_…`): pictures made
  by the picture pipeline, so every picture option works on them.
- **HLS and DASH** (`sp_hls`, `sp_dash`): up to 4 sizes no bigger than the source, parts under
  `/img/_s/<id>/<token>/` (the token can't be guessed).
- **Range requests** (206, 416, `If-Range`) for originals and results.
- **Job queue** for slow work (bullmqpp; in memory, or Redis with `REDIS_URL`), `MEDIA_WORKERS` at
  once; a request waits `MEDIA_WAIT` seconds, then `202 {"status": "processing"}` + `Retry-After`.
  `POST /api/v1/images/:id/prepare` and upload-preset `eager` lists queue results ahead;
  `GET /api/v1/media/jobs`.
- ffmpeg runs with `MEDIA_TIMEOUT`, `FFMPEG_MEMORY` (address space), `FFMPEG_THREADS`, no core files,
  only local files (`-protocol_whitelist file`), and is killed with its children on timeout.
- `GET /api/v1/images?kind=image|video|audio` (and `"kind"` in bulk queries); `/api/v1/system` and
  `/health` tell what video / sound support the server has.
- **Dashboard**: video / sound player on the image page (poster, waveform, length, codecs, video URL
  examples), posters and waveforms as thumbnails with the length, "Kind" filter, video / sound
  uploads (big ones in resumable pieces), Settings rows.
- **Media Library widget**: `/admin/media-library.js` opens the library in a popup from another site;
  editors pick (or upload) files and the site gets their URLs (signed for private files), only for
  sites in `EMBED_ORIGINS`.
- Tests: `tests/media_api.sh` (56 checks), `tests/dashboard_media_e2e.py` (phone + laptop, the widget
  on another origin), the Docker smoke test uploads, transcodes and streams a video.

### Changed
- Upload presets accept video transformations (`sp_hls`, `so_2,f_jpg` …) in `eager`.
- AI editing and object removal refuse videos and sounds (415).
- The Docker image has ffmpeg and hiredis.

## [0.18.0] - 2026-12-24 — AI on the CPU (Stage 10d)

No outside service, no paid API, no GPU. Models (~43 MB) come from `tools/fetch-models.sh` (SHA-256
checked) into `AI_MODELS_DIR`; the Docker image has them in `/opt/imagepp/models`.

### Added
- **Auto-tagging** (`AI_TAGGING=true`): MobileNetV2 (ImageNet) tags each new upload in the
  background, the class name plus broader groups from WordNet (`egyptian-cat`, `cat`, `mammal`,
  `animal`); `AI_TAG_MIN_SCORE` (0.3), `AI_TAG_LIMIT` (5), never over the 30-tag limit.
- **OCR** (`AI_OCR=true`, `OCR_LANGUAGES=eng`): Tesseract reads the text in each new picture; only
  words it is sure about are kept, lines kept. Search: `GET /api/v1/images?ocr=sale` (and `"ocr"` in
  bulk `query`).
- **Automatic moderation** (`MODERATION=auto`, presets `"moderation": "auto"`): the open_nsfw score is
  worked out during the upload (and again on a replace): below `AI_MODERATION_REVIEW` (0.4) approved
  by `ai`, from `AI_MODERATION_REJECT` (0.85) rejected by `ai` with the score as reason, between them
  pending for a person. Without a score (model missing, error) the image stays pending.
- **`e_background_removal`** (U²-Net-p + an edge-following guided filter) and **`e_improve[:1..100]`**
  (white balance, levels, CLAHE, a little colour) as URL effects; a background-removed JPEG without
  `f_` is delivered as PNG.
- **Object removal**: `POST /api/v1/images/:id/remove-object` with boxes or a mask image, preview or
  `save=true` (+ `ifVersion`) as a new version. Multi-scale PatchMatch fills from the picture around
  the hole; at most 40% at once.
- `POST /api/v1/images/:id/analyze` (tags / ocr / moderation now, `apply`), `POST /images/:id/ai-edit`
  (the editor's steps in order, nothing kept), `GET /api/v1/ai` (what is available, what is missing),
  `"ai"` in `/api/v1/system`, `"analysis"` in the image JSON, webhook / live event `image.analyzed`.
- Dashboard: an **AI** card on the image page (tags with scores, the text with Copy, the safety
  score, Analyse now); the editor gets **Auto enhance**, **Remove background** and **Remove object**
  (paint with a finger or the mouse), applied in order and saved at full size (PNG when the
  background is gone); Library filter "Text in the picture"; Moderation shows AI scores and the auto
  mode; Playground and Settings list the AI parts.
- Tests: `tests/ai.test.cc` (ctest; the model parts with `IMAGEPP_MODELS`), `tests/ai_api.sh`
  (63 checks against the real models, plus a server without them), `tests/dashboard_ai_e2e.py`
  (20 checks, phone + laptop); CI downloads and caches the models. CC0 test pictures from
  scikit-image (`tests/fixtures/make_ai_fixtures.py`).

### Changed
- `MODERATION` accepts `auto`; `MODERATION_FOLDERS` applies to it too. A switched-on AI part whose
  model is missing stops the server from starting (instead of skipping it).
- A replace clears the previous version's analysis.
- Build: OpenCV `dnn` + `photo` and Tesseract are used when found (`-DIMAGEPP_WITH_AI=OFF` to leave
  them out); pictures go in and out through libvips (no OpenCV codecs).

## [0.17.0] - 2026-12-22 — edit an image that is already uploaded

### Added
- `PUT /api/v1/images/:id?ifVersion=N`: the new version is saved only if N is still the current one;
  otherwise **409** ("the image changed since you opened it"), so an editor never throws away someone
  else's newer version.
- Signed *replace* uploads for browsers: `POST /api/v1/sign/upload {"id", "replace": true, "version"?}`
  (the app needs `upload` + `write`; the image must exist) gives fields that make `POST /api/v1/upload`
  save the file as that image's next version. The signature covers id, replace and version; extra
  fields are refused; losing `write` before the upload means 403. Keys can do the same on
  `/api/v1/upload` with `replace=true` (+ `id`, `version`).
- Dashboard: **Edit image** on the image page: turn left / right, flip, crop to a shape (square, 4:3,
  3:4, 16:9, 9:16, moved with sliders), brightness, contrast, saturation; saved as a new version with
  `ifVersion`. If another version is saved while the editor is open (live events), it says so and
  Save is off. The old version stays in Versions.
- `tests/replace_api.sh` (23 checks, in CI); the dashboard browser test edits an image (35 checks).

### Changed
- An edit (any replace) of an image in a moderated folder puts it back in the queue, as before;
  now shared by `PUT` and the signed replace.
- Dashboard: the image page's metadata button is now "Edit details" (next to "Edit image").

## [0.16.0] - 2026-12-20 — Stage 9: the dashboard

### Added
- **The dashboard at `/admin`** (replaces the placeholder page): React in plain JavaScript,
  phone-first (bottom tabs on phones and portrait tablets, sidebar from 900 px), light and dark
  mode, live updates through `GET /api/v1/events`.
  - 9a: login, Home (numbers, uploads per day, formats, latest images, live activity), Library
    (thumbnails, search, filters, sort, paging), image page (preview with pages / frames, details,
    URLs, edit, public / private, rename, versions, duplicates, cache, delete), Upload (several
    files with progress, options, presets, from a URL).
  - 9b: Folders & tags (tree, move / rename; tag rename / remove everywhere), bulk changes (selected
    images or everything matching the filters), Trash, versions, transform Playground (controls,
    live preview, plain and signed URLs, save as a named transform).
  - 9c: Moderation (approve / reject with a reason, many at once), Watermarks (with a live
    preview), Webhooks (events, test, deliveries, send again, new secret), API keys (permissions,
    new secret, revoke; secrets shown once), Presets & named transforms, Usage, Audit log, Settings.
  - Only what the logged-in key may do is shown; a `moderate`-only key sees Moderation and Settings.
- Source in `dashboard/` (Vite); the built files are committed in `admin/`. The Docker image builds
  them in a Node stage. CI checks that `admin/` matches the source and runs the dashboard in Chrome
  (`tests/dashboard_e2e.py`: 32 checks on phone and laptop sizes).
- README: screenshots of the dashboard on a phone, a tablet and a laptop.

## [0.15.0] - 2026-12-20 — Stage 9: dashboard backend

### Added
- **Dashboard logins**: `POST /api/v1/session` with `API_KEY` or an app key (`admin` or
  `moderate`) sets an `ipp_session` cookie (HttpOnly, SameSite=Strict, Path=/api/v1, Secure on
  HTTPS) and returns a `csrfToken`; `GET` / `DELETE /api/v1/session`. Every `/api/v1` route
  accepts the cookie instead of a key; changing requests need `X-CSRF-Token`, cross-site `Origin`
  is refused. Sessions end after `SESSION_IDLE_MINUTES` / `SESSION_MAX_HOURS`, on logout, and at
  once when the app is rotated, revoked or loses its permission (or `API_KEY` changes). Only a
  SHA-256 of the token is stored (new `sessions` table); `LOGIN_RATE_LIMIT` failed logins per IP
  per 15 minutes; logins, logouts and failures are audited.
- **`/admin`**: the dashboard is served from `ADMIN_DIR` (single-page fallback, strict CSP, no
  framing, immutable `assets/`). A placeholder page (login, numbers, live events) until 9a. The
  Docker image has it in `/opt/imagepp/admin`.
- **`GET /api/v1/system`** (features, limits, moderation mode; no secrets), **`GET /api/v1/stats`**
  (images, bytes, private, pending / rejected, trash, versions, folders, tags, by format, uploads
  per day for 30 days, cache), **`GET /api/v1/stats/usage`** (admin: API calls, uploads, deliveries,
  renders, cache hits, bytes served per day and per key; new `usage_daily` table, written once a
  minute, `USAGE_RETENTION_DAYS`).
- **Live events** `GET /api/v1/events`: Server-Sent Events with the webhook event names plus
  `webhook.delivered` / `webhook.failed`, replay from `Last-Event-ID` (last 500 kept), `resync`
  when some were missed, `ping` every 25 s, `?format=json` long polling, filtered by permission,
  `MAX_EVENT_STREAMS`. Works on Drogon 1.8 and through any proxy.
- **Thumbnails in lists**: `?thumb=w_320,h_320,c_fill` on `/images`, `/search`, `/moderation` adds
  `thumbnailUrl` (plain versioned URL for public approved images; signed by the server's `_sys`
  signer for private / pending ones).
- **`POST /api/v1/tags/rename`**, **`DELETE /api/v1/tags/:tag`** (every image; rename merges),
  **`POST /api/v1/transforms/validate`** (`{ok, canonical, errors}`, nothing rendered).
- **Bulk by query**: `POST /api/v1/images/bulk` takes `query` (folder, recursive, tag, anyTag,
  format, access, moderation, q; up to 1000 images) instead of `ids`, `dryRun: true` (count + first
  100 ids) and `delete: true` (to the trash).
- **Postman collection** `docs/postman/imagepp.postman_collection.json` + environment: every route,
  with the login flow storing the CSRF token for the next requests.
- Tests: `tests/dashboard.test.cc` (sessions, system signer, event bus, usage, new queries) and
  `tests/dashboard_api.sh` (62 end-to-end checks, run in CI).

### Changed
- `POST /api/v1/sign/url` also works with the root `API_KEY` (signed by the server's `_sys`
  signer, valid while `MASTER_SECRET` and `API_KEY` stay the same). App keys sign as before.
- Rotating or revoking an app ends its dashboard logins.

## [0.14.0] - 2026-12-20 — Stage 8a: Docker image, installer, backups

### Added
- **Container image** `ghcr.io/araham7/imagepp` for linux/amd64 and linux/arm64 (Oracle Cloud Ampere,
  Raspberry Pi, Apple Silicon): multi-stage `Dockerfile` on Ubuntu 24.04 with pinned Express++ and
  vipspp commits, Release build, runtime libraries only, non-root user (uid 10001), everything in
  the `/data` volume, `HEALTHCHECK` on `/health`, OpenCV face cascade, AVIF / HEIC encoder, fonts,
  `LICENSE` and `THIRD-PARTY-NOTICES.md` in `/usr/share/doc/imagepp/`.
- **GitHub Actions `docker.yml`**: native amd64 and arm64 builds, a smoke test of each image (health,
  upload with the API key, WebP / AVIF transforms, face crop, text layer, PDF pages, animated GIF,
  non-root user, healthcheck, data kept across restarts), an end-to-end deploy test, then
  `:latest`, `:<version>`, `:sha-<commit>` (and `:<x.y.z>`, `:<x.y>` for `v*` tags).
- **`deploy/`**: `docker-compose.yml` (imagepp + Caddy with automatic HTTPS + backup service; local
  mode without Caddy on `localhost:4000`), `Caddyfile` (security headers, request body limit),
  `.env.example`.
- **`deploy/install.sh`**: one line on a fresh Ubuntu / Debian server — Docker from the official
  repository, ports 80/443 opened in iptables before Oracle's REJECT rule and saved with
  netfilter-persistent (ufw too), domain + email (HTTPS), `--ip-only` (HTTP, with a warning) or
  `--local`, new random `API_KEY` + `MASTER_SECRET` in `/opt/imagepp/.env` (mode 600), image pull,
  start, wait for `/health`, URL and key printed once. Running it again (`update.sh`, `--update`)
  upgrades and keeps keys, settings and data. `--dry-run` shows the steps.
- **Backups to Cloudflare R2** (any S3 service): `imagepp-backup` in the image, run nightly by the
  compose `backup` service at `BACKUP_TIME` — consistent SQLite snapshot checked with
  `integrity_check` and gzipped (`BACKUP_KEEP_DAYS`), incremental originals without the cache,
  deleted files kept under `deleted/<date>/` (`DELETED_KEEP_DAYS`). Off when `R2_*` is empty; an
  empty server refuses to back up over existing snapshots (`BACKUP_FORCE`). `deploy/restore.sh`
  brings the newest (or a named) snapshot and exactly the originals it refers to onto a new server.
- Guides for phones and beginners: `docs/deploy/oracle.md`, `docs/deploy/local.md` (Docker Desktop,
  Linux, Raspberry Pi, Cloudflare Tunnel), `docs/deploy/backup.md`; README "Deploy" section.

## [0.13.0] - 2026-12-15 — Stage 10c: webhooks and moderation

### Added
- **Webhooks**: `/api/v1/webhooks` (admin) creates, lists, changes, deletes endpoints with an event
  filter, `enabled` and a description; each has its own secret (derived from `MASTER_SECRET`, shown once,
  `POST …/rotate`), and `POST …/test` sends a `webhook.ping`. Events: `image.uploaded`,
  `image.updated` (metadata, tags, folder, access, rename with `previousId`, one per image in bulk
  edits), `image.deleted`, `image.restored`, `image.purged` (permanent delete, empty trash, trash
  expiry), `image.version_created`, `moderation.pending` / `approved` / `rejected`.
  - JSON `{id, type, created, data: {image}}` signed with `Imagepp-Signature: t=<unix>,v1=<hex HMAC-SHA256(secret, "t.body")>`.
  - Queued in SQLite and sent by a background thread: requests never wait, restarts lose nothing.
    Retries after 1 min … 12 h, 8 attempts (`WEBHOOK_RETRY_DELAYS`, `WEBHOOK_MAX_ATTEMPTS`,
    `WEBHOOK_TIMEOUT`), then `failed`; delivery log with every attempt and manual redeliver.
  - SSRF-safe like upload-from-URL: private addresses refused (`WEBHOOK_ALLOW_PRIVATE`), pinned DNS,
    no proxy, no redirects, 64 KB answer limit, `https://` only in production (`WEBHOOK_ALLOW_HTTP`).
  - Every endpoint change is in the audit log; webhooks work with the audit log off too.
- **Manual moderation**: `MODERATION=manual` (optionally only `MODERATION_FOLDERS`) or a preset's
  `"moderation": "manual" | "none"`. Waiting (`pending`) and `rejected` images answer 404 on every
  `/img` URL, from the cache too, and as overlays; a URL signed by an app with the new **`moderate`**
  permission (or `admin`) shows them. `GET /api/v1/moderation`, `POST /api/v1/images/:id/approve`,
  `…/reject` (with a reason; deletes the image's cached files), `POST /api/v1/moderation/bulk`,
  `?moderation=` search filter, `moderation {status, by, at, reason}` in the image JSON. Decisions are
  audit-logged and send webhooks. `MODERATION_REJECTED_TRASH_DAYS` moves rejected images to the trash.
  Replacing an image in a moderated folder sends it back to `pending`.

### Changed
- Images from before 0.13.0 are `approved` (database columns added on start).

## [0.12.0] - 2026-12-15

### Added
- **PDF metadata removal on upload** (with `STRIP_METADATA=true`, the default): PDFs are rewritten with
  [qpdf](https://qpdf.sourceforge.io) (new build dependency `libqpdf-dev`) and lose the document info
  dictionary (Author, Creator, Producer, Title, Subject, Keywords, dates), every XMP `/Metadata`
  stream, `/PieceInfo`, page thumbnails, actions that run by themselves (`/OpenAction`, `/AA`,
  JavaScript / Launch / SubmitForm links), the JavaScript name tree, embedded files and FileAttachment
  annotations, XFA forms. Pages, fonts, images and ordinary links stay; the result must have the same
  page count and page size or the upload is refused. Broken or password-protected PDFs → 422, never
  stored uncleaned. Only objects still used by the document are written, so the data is really gone.

### Changed
- Requires vipspp 0.4.1, which runs one libvips worker thread per image operation by default
  (works around a libvips threadpool abort on corrupt images). Throughput is unchanged:
  TRANSFORM_CONCURRENCY renders run in parallel.

## [0.11.0] - 2026-12-15 — Stage 10b: animated images and PDF

### Added
- **Animated GIF / WebP**: uploads keep every frame, delay and the loop count; GIF uploads (static
  too) are accepted. `f_gif`. Transforms, effects, layers and automatic watermarks apply to every
  frame; GIF / WebP output stays animated, `f_auto` picks animated WebP, else GIF; JPEG / PNG / AVIF
  give the first frame or the `pg_<n>` frame. `fl_animated` (flags join with `.`).
- Face effects on animations look for faces in every frame and hide all of them in every frame.
- **PDF** behind `ALLOW_PDF` (off by default; only the PDF loader is unblocked): `pg_<n>`,
  `dn_<dpi>` (36–600, default `PDF_DENSITY`). The original is served as `application/pdf`, inline,
  `nosniff`, `Content-Security-Policy: sandbox`.
- API JSON: `pages`, and for animations `animated`, `duration`, `loop`. Stored in SQLite.
- Limits: `MAX_FRAMES`, `MAX_ANIMATION_PIXELS`, `MAX_PDF_PAGES`, `MAX_PDF_PIXELS`, and
  `RENDER_TIMEOUT` (→ 503) for every render.
- GIF metadata strip: comments and application blocks other than the loop block are removed losslessly.

### Changed
- Requires vipspp 0.4.0 (pages, frame delays, PDF loader switch).
- `b_blurred` on an animation is refused (400).

## [0.10.0] - 2026-12-15 — Stage 10a: effects

### Added
- **Effects** (`e_`): `sharpen`, `brightness`, `contrast`, `saturation`, `hue`, `gamma`, `negate`,
  `sepia`, `tint:<amount>:<color>`, `auto_contrast`, `vignette`, `pixelate`, `median`, `trim`, next to
  `blur` and `grayscale`. Up to 5 per URL, each once, applied in URL order (one component or several).
  Defaults are written out in the cache key (`e_pixelate` = `e_pixelate:20`).
- **Face privacy**: `e_pixelate_faces[:block]` and `e_blur_faces[:strength]` on the faces found in the
  resized picture. Without a face detector → **501** (never delivered with the faces visible).
- **Geometry**: `a_<degrees>` any angle (90 / 180 / 270 exact, corners `b_` or transparent),
  `c_limit`, `c_mfit`, `c_lfill`, and `c_pad,b_blurred[:n]` (blurred padding).
- **Logo colour**: `co_` on an image layer recolours it (every visible pixel, transparency kept).
- Effects work in named transformations, presets and eager renders; a URL's own `e_` replace a `t_`'s.

### Changed
- Requires vipspp 0.3.2 (masked pixelate / blur read freed memory when the mask was gone; found here).
- `e_` may appear more than once per URL (different effects); before, one `e_` was allowed.

## [0.9.0] - 2026-12-13 — Stage 10 (part): watermarks and overlays

### Added
- **Layers in URLs**: `l_<imageId>` (another image, e.g. a transparent logo) and
  `l_text:<font>_<size>[_bold][_italic]:<text>`, with `g_ x_ y_ o_ w_ a_ fl_tiled e_multiply e_screen`
  and, for text, `co_ e_shadow bo_`. Fractions for `x_ y_ w_` (`w_0.2` = a fifth of the width).
  Up to 5 layers, in their own `/`-separated components; also in named transformations, presets and
  eager renders. A private image is a layer only in a signed URL.
- **Several components per URL**: `/img/w_800/l_logo,g_south_east/<id>` (up to 8).
- **Automatic watermarks**: `GET/PUT/DELETE /api/v1/watermarks[/:name]` with `layer` + `folders` /
  `tags` / `all` / `enabled`. Matching images are watermarked on every delivery, `/img/<id>` included;
  only `fl_no_watermark` in a URL signed by an admin app gets the clean picture. Audit-logged.
- The layer images (with their versions) and the watermarks are part of the cache key: a changed
  watermark or a new logo version never serves an old picture from the disk cache.
- `POST /api/v1/sign/url` accepts several components and returns the path percent-encoded.

### Changed
- Needs vipspp 0.3.1 (overlay / text / watermark; 0.3.1 fixes a use-after-free when the layer image
  was gone before encoding, and text that should grow to a width).
- The transformation text may be up to 1500 characters (text layers).

## [0.8.0] - 2026-12-09 — Stages 5 + 6: organize and avatars

### Added
- **Folders, tags, context**: upload fields `folder`, `tags`, `context` (JSON or `k=v|k=v`);
  `PATCH /api/v1/images/:id`, `POST /api/v1/images/bulk`, `GET /api/v1/folders`,
  `POST /api/v1/folders/move`, `GET /api/v1/tags`.
- **Search** on `GET /api/v1/images` (and `/search`): folder (+recursive), all / any tags, format,
  access, `context.<key>`, text, hash, sizes, dates, sort, order.
- **Duplicates**: SHA-256 `hash` per image, `duplicateOf` in upload responses, `onDuplicate=allow|reject|reuse`
  (`ON_DUPLICATE`), `GET /api/v1/images/:id/duplicates`.
- **Upload presets** (`/api/v1/presets`): folder, tags, context, access, incoming transformation,
  eager list, duplicate policy, allowed formats, size limit, unsigned uploads.
- **Named transformations** (`/api/v1/transforms`, `t_<name>`), open without a signature under
  `SIGNED_DELIVERY=transforms` unless disabled.
- **Eager transformations**: rendered into the cache right after upload (background worker).
- **Upload from URL** (`url` field): http(s) only, 3 redirects, size cap, private / local addresses
  refused (`REMOTE_UPLOAD`, `REMOTE_UPLOAD_ALLOW_PRIVATE`), DNS pinned to the checked addresses
  (no rebinding; IPv6 and IPv4 both tried), no proxies.
- **Avatar transforms**: `g_face` / `g_faces` (OpenCV, optional; attention crop fallback),
  `c_thumb` face zoom, `g_auto` / `g_center` / edge and corner gravity, `c_pad`, `c_crop`, `r_<n>` /
  `r_max`, `bo_<n>_<color>`, `b_<color>`, `co_<color>`, `e_blur[:n]`, `e_grayscale`, `dpr_<x>`,
  `dpr_auto`, `w_auto[:n]` (client hints, with `Vary`), `d_<id>` default images.
- **Initials avatars**: `/img/[tx/]initials:<name>`, colour from the name.
- **Placeholders**: tiny blurred `placeholder` data URI on every image (lazily for older ones).
- Tests: transform parser (67 checks), rendering incl. faces (32), organize / presets / eager / SSRF (71).

### Changed
- Needs vipspp 0.2.0 and libcurl; OpenCV is optional.
- Rendering moved to `image/render.*` (shared by delivery, eager and preset transformations).

## [0.7.0] - 2026-12-09 — Stage 4: security

### Added
- **Apps**: `POST/GET/PATCH/DELETE /api/v1/apps`, `POST /api/v1/apps/:id/rotate`, `GET /api/v1/apps/me`.
  Keys `appId:secret` via Bearer, Basic or `X-API-Key`; permissions `upload`, `read`, `write`, `admin`
  on every route (401 without a key, 403 without the permission). Secrets are derived from
  `MASTER_SECRET` and never stored. App creation returns an `IMAGEPP_URL` connection string.
- **Signed URLs**: `/img/s--<appId>[.<expires>].<mac>--/...`, `POST /api/v1/sign/url`.
  `SIGNED_DELIVERY=off|transforms|all`. Expiring links are never cached past their expiry.
- **Private images**: `access=private` on upload or `POST /api/v1/images/:id/access`; served only
  through signed URLs with `Cache-Control: private`.
- **Signed uploads**: `POST /api/v1/sign/upload` → fields a browser posts straight to `/api/v1/upload`
  (`UPLOAD_SIGNATURE_TTL`). Uploads may choose their `id`.
- **Metadata stripping** (`STRIP_METADATA=true`): GPS, camera details, XMP, IPTC, comments and data
  after the image end are removed from originals on upload and replace, losslessly; ICC profile and
  orientation are kept. Unparseable files are re-encoded instead.
- **Audit log**: every change through `/api/v1` with actor, action, target, IP;
  `GET /api/v1/audit` (`AUDIT_LOG`, `AUDIT_RETENTION_DAYS`).
- `/health` shows the security settings.
- Tests: auth/signing/audit (68 checks), metadata stripping incl. truncated and corrupted files (50).

### Changed
- The single `API_KEY` is now the root key; app keys sit next to it.
- `DELETE /api/v1/cache` and `DELETE /api/v1/trash` need the `admin` permission.
- Needs vipspp 0.1.1 (outputs no longer leak PNG comments / XMP).

## [0.6.0] - 2026-12-09 — Stage 3.5: trash, versions, rename

### Added
- **Trash**: `DELETE /api/v1/images/:id` moves the image to the trash (URLs answer 404, cached copies
  freed, original kept). `POST /api/v1/images/:id/restore`, `GET /api/v1/trash` (with `deletedAt`,
  `purgeAt`), `DELETE /api/v1/trash`. `?permanent=true` deletes for good.
- `TRASH_RETENTION_DAYS` (30; `0` = no trash) and a background job every `TRASH_SWEEP_INTERVAL` seconds
  that deletes expired trash for good.
- **Versions**: `PUT /api/v1/images/:id` replaces an image and keeps the old one (`MAX_VERSIONS`, 10).
  `GET /api/v1/images/:id/versions`, `POST .../versions/:v/restore` (copy as a new version),
  `DELETE .../versions/:v`.
- **Versioned URLs**: `/img/v<n>/<id>` and `/img/v<n>/<transformation>/<id>` serve one exact version,
  cached for a year (`immutable`). API responses have `versionUrl`, `version` and `updatedAt`.
- **Rename**: `POST /api/v1/images/:id/rename` `{"id": "..."}`. Ids may now be chosen: 1–64 letters,
  digits, `-`, `_` (not `v` + digits).
- `ImageService`: one place that keeps files, rows and cached copies in step; writes are serialized.
- SQLite: `version`, `updated_at`, `deleted_at` columns and an `image_versions` table. Existing
  databases are upgraded in place on start.
- Tests for trash, expiry, versions, pruning, rename and the database upgrade (57 checks).

### Changed
- `/img/<id>` (and its transformations) now means "the latest version", so it is cached for
  `DELIVERY_MAX_AGE` seconds (300) instead of a year; its ETag contains the version, so revalidation
  is a cheap 304. Use `versionUrl` for year-long caching.
- New originals are stored under random keys (`originals/<random>.<ext>`), not under the id, so
  renames never move files. Existing files keep their keys.
- Cached transform keys include the version (the cache refills once after upgrading).
- Built and tested with Express++ 0.5.1.

## [0.5.0] - 2026-12-09 — Stage 3: transform cache

### Added
- Transform cache: results stored under `derived/<id>/` through the Storage interface and served
  with `X-Cache: HIT` (first request `MISS`); key = SHA-256 of canonical transform + format.
- `derived` table (size, last access) with `ON DELETE CASCADE`; last-access times written in batches.
- LRU eviction above `CACHE_MAX_SIZE` down to 90 %, background sweeper every `CACHE_SWEEP_INTERVAL`
  seconds and after every 100 new results.
- Single-flight: identical concurrent requests share one render (non-blocking coroutine wait).
- `TRANSFORM_QUEUE_TIMEOUT`: wait for a free transform slot before answering 503.
- Broken cached files (wrong magic bytes) are deleted and rendered again; a failing cache write
  doesn't fail the request.
- `DELETE /api/v1/images/:id/cache`, `DELETE /api/v1/cache`, `GET /api/v1/cache/stats`; cache
  numbers in `/health`; `CACHE_ENABLED=false` to turn it off.
- Deleting an image deletes its cached results.
- `Storage::removePrefix`.
- Tests for the cache (hit/miss, broken files, eviction order, purge, cascade, disabled mode).

### Changed
- ETags of transformed images now come from the same SHA-256 fingerprint as the cache key.

### Fixed
- Error responses on `/img` (400 / 404 / 503) no longer carry `Cache-Control: immutable`, `ETag` or an
  image `Content-Type`.

## [0.4.0] - 2026-12-09 — Stage 2: on-the-fly transforms

### Added
- `GET /img/<transformation>/<id>` with Cloudinary-style parameters: `w_`, `h_`, `c_scale|fill|fit|thumb`,
  `f_jpg|png|webp|avif|auto`, `q_<1..100>|q_auto`, powered by the new
  [vipspp](https://github.com/Araham7/vipspp) package (libvips).
- `f_auto` picks AVIF / WebP from the `Accept` header (`Vary: Accept`).
- Transformed images: EXIF orientation applied, metadata (incl. GPS) removed.
- Strict parsing (400 for unknown / repeated / out-of-range parameters), `MAX_TRANSFORM_DIMENSION`
  for requested and resulting sizes, `TRANSFORM_CONCURRENCY` cap (503 + `Retry-After`).
- Immutable caching with an ETag that ignores parameter order; 304 support.
- `/health` reports the libvips version and AVIF support; startup log too.
- Tests for transformation parsing.

### Fixed
- Deliberate HTTP errors with status ≥ 500 (like 503) keep their headers and are no longer logged as crashes.

## [0.3.0] - 2026-12-09 — Stage 1.5: admin API key

### Added
- `API_KEY`: every `/api/v1` request needs `Authorization: Bearer <key>` (or `X-API-Key`); 401 with
  `WWW-Authenticate` otherwise. Keys are compared in constant time.
- Per-IP rate limits: `API_RATE_LIMIT` (all `/api/v1`, default 600 / 15 min) and `UPLOAD_RATE_LIMIT`
  (uploads, default 60 / 15 min); 429 with `Retry-After`.
- Startup refuses to run with `NODE_ENV=production` and a missing, short (< 32 chars) or `change-me` key;
  keys shorter than 16 characters are refused in every mode.
- Startup log says whether the API is protected; stdout is line-buffered so the lines reach logs at once.
- Tests for the key check and the production rules.

### Unchanged
- `/img/:id` and `/health` stay public.

## [0.2.0] - 2026-12-08 — Stage 1: upload + serve originals

### Added
- `POST /api/v1/upload` (multipart field `file`): JPEG, PNG and WebP, detected from magic bytes.
- Width/height read from the image header without decoding; `MAX_DIMENSION` limit (422).
- `MAX_UPLOAD_SIZE` limit (413); unsupported files rejected with 415.
- `GET /api/v1/images` (newest first, `limit`/`offset`), `GET /api/v1/images/:id`, `DELETE /api/v1/images/:id`.
- `GET /img/:id`: serves the original with `Cache-Control: immutable` and `ETag` / 304.
- `MetadataStore` interface with a SQLite driver (WAL mode); `METADATA_DRIVER`, `DB_PATH`.
- Random 16-character base64url image ids.
- `/health` now checks the database too.
- `PUBLIC_URL` for the `url` field in API responses.
- Tests: image detection (with fixtures) and the SQLite store.

## 0.1.0 - 2026-12-08 — Stage 0: foundation (not tagged; first published version is 0.2.0)

### Added
- Express++ app skeleton: helmet, logger, CORS, JSON errors, 404 handler.
- Typed configuration from `.env`.
- `Storage` interface with a local-disk driver: safe keys, atomic writes.
- `GET /` and `GET /health` (503 when storage is not writable).
- Storage tests.

[Unreleased]: https://github.com/Araham7/imagepp/compare/v0.5.0...HEAD
[0.5.0]: https://github.com/Araham7/imagepp/releases/tag/v0.5.0
[0.4.0]: https://github.com/Araham7/imagepp/releases/tag/v0.4.0
[0.3.0]: https://github.com/Araham7/imagepp/releases/tag/v0.3.0
[0.2.0]: https://github.com/Araham7/imagepp/releases/tag/v0.2.0
