# imagepp load test report

Machine: **Intel(R) Xeon(R) Processor @ 2.10GHz**, 4 cores, 15.7 GB RAM, Linux 6.18.44-fc-v5705 x64, Node v22.24.0.
Server pinned to cores `null`, load tool to `null` (both on the same machine, over localhost: no network limit).

How to read it:

- **VUs** (virtual users) are clients that send a request, wait for the answer and send the next one at once (no pause). 8 VUs can mean thousands of requests per second. **mixed-users** and **hls-viewers** are different: their VUs pause like people (0.5–1.5 s between clicks; one video segment per segment length), so there VUs ≈ real people.
- **Smooth** = the highest step with p95 under the scenario's target and under 1 % errors. **Broke at** = the step where errors went over 5 % or p95 over 5 × the target (the test stops there).
- **≈ people** for the closed-loop scenarios: requests per second at the smooth step, if one person causes about 1 such request per second while using a site. A page with 20 thumbnails viewed every 20 s is 1 request/s.
- **load tool CPU** near 100 % means the load tool (one Node.js process on one core), not imagepp, was the limit of that step: imagepp could do more.
- Server CPU is in % of one core (300 % = 3 cores busy). RAM is imagepp plus its ffmpeg child processes.
- Numbers come from this machine only. Other machines (an Oracle Ampere A1 VM, a NUC) give other numbers: run `loadtest/run-all.sh` there.

## api-read

Servers: `http://127.0.0.1:4700`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **api-read** | 200 ms | 64 VUs | 6,196 | 15 ms | 6,196 | not reached (max 64 VUs) | 222 % / 158 MB |

<details><summary><b>api-read</b>: API reads with the key: GET /api/v1/images/<id> and GET /api/v1/images?folder=loadtest&limit=20 (half each)</summary>

40 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 64 | 6,196 | 8.2 ms | 15 ms | 25 ms | 484 ms | 0 % | 39.92 | 200: 249902 | 222.1 / 269.3 % | 157.7 MB | 72.5 % |

</details>

## api-write

Servers: `http://127.0.0.1:4700`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **api-write** | 300 ms | 64 VUs | 2,709 | 40 ms | 2,709 | not reached (max 64 VUs) | 136 % / 152 MB |

<details><summary><b>api-write</b>: API writes: PATCH /api/v1/images/<id> (tags + context), one database write each</summary>

30 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 64 | 2,709 | 22 ms | 40 ms | 60 ms | 118 ms | 0 % | 1.7 | 200: 81448 | 136 / 140.9 % | 151.6 MB | 36.3 % |

</details>

## cache-hit

Servers: `http://127.0.0.1:4700`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **cache-hit** | 100 ms | 512 VUs | 6,416 | 86 ms | 6,416 | not reached (max 512 VUs) | 151 % / 103 MB |

<details><summary><b>cache-hit</b>: GET /img/w_400,f_webp/<id> that is already in the transform cache (X-Cache: HIT)</summary>

40 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 512 | 6,416 | 67 ms | 86 ms | 453 ms | 737 ms | 0 % | 34.44 | 200: 258988 | 151.3 / 180 % | 103.2 MB | 79 % |

</details>

## cache-miss

Servers: `http://127.0.0.1:4700`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **cache-miss** | 1.0 s | 16 VUs | 81 | 931 ms | 81 | not reached (max 16 VUs) | 279 % / 210 MB |

<details><summary><b>cache-miss</b>: GET /img/w_<new>,h_<new>,c_fill,f_webp/<id>: a new transformation every time (libvips render, then stored)</summary>

40 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 16 | 81 | 60 ms | 931 ms | 1.9 s | 2.1 s | 0.77 % | 0.45 | 200: 3217, 503: 25 | 279.4 / 287.4 % | 209.7 MB | 4.5 % |

</details>

## embed-token

Servers: `http://127.0.0.1:4700`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **embed-token** | 300 ms | 32 VUs | 633 | 79 ms | 633 | not reached (max 32 VUs) | 114 % / 156 MB |

<details><summary><b>embed-token</b>: POST /api/v1/embed/token (Media Library widget session) with an app key</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 32 | 633 | 46 ms | 79 ms | 132 ms | 359 ms | 0 % | 0.13 | 200: 12657 | 113.6 / 115.2 % | 155.7 MB | 19 % |

</details>

## hls-viewers

Servers: `http://127.0.0.1:4700`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **hls-viewers** | 500 ms | 2,000 VUs | 500 | 15 ms | 2,000 (measured) | not reached (max 2,000 VUs) | 18.5 % / 158 MB |

<details><summary><b>hls-viewers</b>: HLS viewers: each VU plays the stream: master + variant playlist, then one segment per segment length (real-time playback)</summary>

40 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 2,000 | 500 | 1.6 ms | 15 ms | 59 ms | 96 ms | 0 % | 379.06 | 200: 19995 | 18.5 / 55.9 % | 157.9 MB | 29.5 % |

</details>

## mixed-3000

Servers: `http://127.0.0.1:4700`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **mixed-users** | 500 ms | – | – | – | – | not reached (max 3,000 VUs) | 293 % / 357 MB |

<details><summary><b>mixed-users</b>: Real users (think 0.5-1.5 s): 80 % cached thumbnails, 8 % originals, 5 % new transforms, 4 % API reads, 2 % image uploads, 1 % HLS segments</summary>

120 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 3,000 | 2,770 | 5.4 ms | 101 ms | 2.0 s | 2.2 s | 3.2 % | 117.9 | 200: 314932, 201: 6779, 503: 10625 | 293.4 / 297.7 % | 356.7 MB | 46.1 % |

</details>

## mixed-6000

Servers: `http://127.0.0.1:4700`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **mixed-users** | 500 ms | – | – | – | – | not reached (max 6,000 VUs) | 292 % / 1,493 MB |

<details><summary><b>mixed-users</b>: Real users (think 0.5-1.5 s): 80 % cached thumbnails, 8 % originals, 5 % new transforms, 4 % API reads, 2 % image uploads, 1 % HLS segments</summary>

60 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 6,000 | 4,378 | 74 ms | 2.0 s | 4.9 s | 11 s | 4.06 % | 185.55 | 200: 247931, 201: 4419, 503: 10670 | 291.5 / 298.3 % | 1493.4 MB | 74.4 % |

</details>

## original

Servers: `http://127.0.0.1:4700`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **original** | 100 ms | – | – | – | – | not reached (max 256 VUs) | 71.5 % / 77.3 MB |

<details><summary><b>original</b>: GET /img/<id>: the original 1920x1280 JPEG (~0.4 MB) from disk</summary>

30 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 256 | 3,018 | 79 ms | 103 ms | 183 ms | 527 ms | 0 % | 1155.44 | 200: 90729 | 71.5 / 86.6 % | 77.3 MB | 99.7 % (tool limit) |

</details>

## range

Servers: `http://127.0.0.1:4700`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **range** | 200 ms | 128 VUs | 1,673 | 102 ms | 1,673 | not reached (max 128 VUs) | 81.9 % / 163 MB |

<details><summary><b>range</b>: Video playback from the original: GET /img/<video> with Range: bytes=<1 MB piece> (206)</summary>

30 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 128 | 1,673 | 71 ms | 102 ms | 162 ms | 407 ms | 0 % | 1672.62 | 206: 50227 | 81.9 / 99.5 % | 163 MB | 99.7 % (tool limit) |

</details>

## rate-limits

Rate limits (defaults: 60 uploads, 600 API calls per IP per 15 min): 70 uploads sent, the first **429** came at upload **#61** ({"201":60,"429":10}). Resumable upload sessions created after that: {"429":20}.

## signed-url

Servers: `http://127.0.0.1:4700`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **signed-url** | 200 ms | 128 VUs | 7,013 | 27 ms | 7,013 | not reached (max 128 VUs) | 155 % / 159 MB |

<details><summary><b>signed-url</b>: Private images: POST /api/v1/sign/url (app key) and GET the signed /img/s--…--/w_300/<id> (half each)</summary>

30 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 128 | 7,013 | 14 ms | 27 ms | 37 ms | 825 ms | 0 % | 20.58 | 200: 214111 | 154.8 / 195 % | 158.5 MB | 91.7 % (tool limit) |

</details>

## tus-upload

Servers: `http://127.0.0.1:4700`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **tus-upload** | 10 s | 32 VUs | 5 | 8.0 s | 300 per min | not reached (max 32 VUs) | 45.9 % / 578 MB |

<details><summary><b>tus-upload</b>: Resumable (tus) upload of a 16 MB file in 1 MB pieces: POST /api/v1/uploads, 16 x PATCH, then POST /api/v1/upload {upload}; one operation = one whole file</summary>

60 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 32 | 5 | 6.8 s | 8.0 s | 8.5 s | 9.0 s | 0 % | 77.9 | 201: 302 | 45.9 / 124.8 % | 577.5 MB | 8.4 % |

</details>

## upload-image

Servers: `http://127.0.0.1:4700`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **upload-image** | 1.0 s | 32 VUs | 178 | 198 ms | 10,674 per min | not reached (max 32 VUs) | 251 % / 180 MB |

<details><summary><b>upload-image</b>: POST /api/v1/upload: a 1920x1280 JPEG (~0.4 MB), metadata stripped, stored, indexed</summary>

40 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 32 | 178 | 179 ms | 198 ms | 212 ms | 309 ms | 0 % | 0.12 | 201: 7117 | 251.4 / 257 % | 180.3 MB | 11.9 % |

</details>

## upload-same-file

Servers: `http://127.0.0.1:4700`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **upload-same-file** | 1.0 s | 32 VUs | 216 | 188 ms | 12,942 per min | not reached (max 32 VUs) | 232 % / 155 MB |

<details><summary><b>upload-same-file</b>: POST /api/v1/upload of the SAME JPEG again and again (ON_DUPLICATE=allow): every upload looks up all earlier copies</summary>

40 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 32 | 216 | 144 ms | 188 ms | 204 ms | 240 ms | 0 % | 0.18 | 201: 8629 | 232 / 247.2 % | 154.6 MB | 8.7 % |

</details>

## upload-video

Servers: `http://127.0.0.1:4700`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **upload-video** | 3.0 s | 16 VUs | 7.5 | 2.4 s | 450 per min | not reached (max 16 VUs) | 30.5 % / 542 MB |

<details><summary><b>upload-video</b>: POST /api/v1/upload of the 10 s 720p MP4 (~2 MB): ffprobe checks it, metadata removed, poster made</summary>

40 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 16 | 7.5 | 2.1 s | 2.4 s | 2.5 s | 2.8 s | 0 % | 0.01 | 201: 300 | 30.5 / 64.9 % | 542.2 MB | 2.6 % |

</details>

## video-jobs

Servers: `http://127.0.0.1:4700`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **video-jobs** | 60 s | 8 VUs | 1.2 | 6.9 s | 72 per min | not reached (max 8 VUs) | 86.4 % / 429 MB |

<details><summary><b>video-jobs</b>: Video transcodes: each VU asks for a new w_<n>,f_mp4 of the 10 s 720p clip and waits until it is ready (202 -> 200); MEDIA_WORKERS decides how many run at once</summary>

60 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 8 | 1.2 | 6.5 s | 6.9 s | 7.1 s | 7.1 s | 0 % | 0.78 | 200: 72 | 86.4 / 276.7 % | 428.6 MB | 0.5 % |

</details>

## interference

Servers: `http://127.0.0.1:4700`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **cache-hit** (with 16 VUs of cache-miss beside it) | 100 ms | 64 VUs | 6,195 | 17 ms | 6,195 | not reached (max 64 VUs) | 271 % / 247 MB |

<details><summary><b>cache-hit</b>: GET /img/w_400,f_webp/<id> that is already in the transform cache (X-Cache: HIT)</summary>

40 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 64 | 6,195 | 8 ms | 17 ms | 25 ms | 447 ms | 0 % | 33.25 | 200: 249818 | 271.3 / 296 % | 246.9 MB | 64.7 % |

</details>

