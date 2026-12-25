# imagepp load test report

Machine: **Intel(R) Xeon(R) Processor @ 2.10GHz**, 4 cores, 15.7 GB RAM, Linux 6.18.44-fc-v5705 x64, Node v22.24.0.
Server pinned to cores `0-2`, load tool to `3` (both on the same machine, over localhost: no network limit).

How to read it:

- **VUs** (virtual users) are clients that send a request, wait for the answer and send the next one at once (no pause). 8 VUs can mean thousands of requests per second. **mixed-users** and **hls-viewers** are different: their VUs pause like people (0.5–1.5 s between clicks; one video segment per segment length), so there VUs ≈ real people.
- **Smooth** = the highest step with p95 under the scenario's target and under 1 % errors. **Broke at** = the step where errors went over 5 % or p95 over 5 × the target (the test stops there).
- **≈ people** for the closed-loop scenarios: requests per second at the smooth step, if one person causes about 1 such request per second while using a site. A page with 20 thumbnails viewed every 20 s is 1 request/s.
- **load tool CPU** near 100 % means the load tool (one Node.js process on one core), not imagepp, was the limit of that step: imagepp could do more.
- Server CPU is in % of one core (300 % = 3 cores busy). RAM is imagepp plus its ffmpeg child processes.
- Numbers come from this machine only. Other machines (an Oracle Ampere A1 VM, a NUC) give other numbers: run `loadtest/run-all.sh` there.

## sqlite

Servers: `http://127.0.0.1:4000`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **api-read** | 200 ms | 16 VUs | 211 | 105 ms | 211 | 256 VUs (p95 1553.8 ms) | 113 % / 78.8 MB |
| **cache-hit** | 100 ms | 512 VUs | 6,530 | 40 ms | 6,530 | 2,048 VUs (p95 650.5 ms) | 169 % / 145 MB |
| **mixed-users** | 500 ms | 1,500 VUs | 1,438 | 78 ms | 1,500 (measured) | not reached (max 8,000 VUs) | 251 % / 1,857 MB |
| **tus-upload** | 10 s | 32 VUs | 3.6 | 2.8 s | 216 per min | not reached (max 64 VUs) | 36.9 % / 340 MB |
| **upload-image** | 1.0 s | 64 VUs | 122 | 40 ms | 7,296 per min | not reached (max 256 VUs) | 190 % / 387 MB |
| **upload-video** | 3.0 s | 8 VUs | 5.4 | 1.6 s | 324 per min | not reached (max 64 VUs) | 29.5 % / 633 MB |

<details><summary><b>api-read</b>: API reads with the key: GET /api/v1/images/<id> and GET /api/v1/images?folder=loadtest&limit=20 (half each)</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 155 | 11 ms | 12 ms | 13 ms | 16 ms | 0 % | 1.01 | 200: 3101 | 88.5 / 91 % | 73.1 MB | 9.6 % |
| 4 | 192 | 20 ms | 43 ms | 56 ms | 111 ms | 0 % | 1.21 | 200: 3843 | 108.7 / 110.1 % | 74 MB | 7.8 % |
| 16 | 211 | 63 ms | 105 ms | 541 ms | 2.1 s | 0 % | 1.33 | 200: 4222 | 111 / 113 % | 74.7 MB | 6.7 % |
| 64 | 204 | 298 ms | 392 ms | 871 ms | 2.9 s | 0 % | 1.33 | 200: 4074 | 111.4 / 113 % | 75.5 MB | 6.8 % |
| 128 | 208 | 591 ms | 756 ms | 1.1 s | 2.7 s | 0 % | 1.34 | 200: 4166 | 112 / 113.1 % | 76.7 MB | 6.6 % |
| 256 | 201 | 1.2 s | 1.6 s | 1.8 s | 4.3 s | 0 % | 1.31 | 200: 4018 | 112.8 / 115.3 % | 78.8 MB | 7.5 % |

```mermaid
xychart-beta
  title "api-read: op/s by VUs"
  x-axis "VUs" [1, 4, 16, 64, 128, 256]
  y-axis "op/s"
  bar [155.1, 192.2, 211.1, 203.7, 208.3, 200.9]
```

```mermaid
xychart-beta
  title "api-read: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 4, 16, 64, 128, 256]
  y-axis "p95 ms"
  line [12.1, 43.1, 105.1, 391.5, 756.4, 1553.8]
```

</details>

<details><summary><b>cache-hit</b>: GET /img/w_400,f_webp/<id> that is already in the transform cache (X-Cache: HIT)</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 1,121 | 0.8 ms | 1.3 ms | 1.6 ms | 16 ms | 0 % | 6.02 | 200: 22427 | 53.9 / 57 % | 88.6 MB | 29.2 % |
| 4 | 4,799 | 0.7 ms | 1.2 ms | 1.7 ms | 254 ms | 0 % | 25.76 | 200: 96918 | 158.8 / 174 % | 88.6 MB | 56.7 % |
| 16 | 6,092 | 2 ms | 4.5 ms | 7.3 ms | 404 ms | 0 % | 32.7 | 200: 121842 | 158.4 / 181 % | 89.1 MB | 66.9 % |
| 64 | 6,253 | 8.6 ms | 12 ms | 19 ms | 461 ms | 0 % | 33.56 | 200: 125232 | 161.3 / 184 % | 90.4 MB | 71.8 % |
| 256 | 6,530 | 34 ms | 40 ms | 348 ms | 483 ms | 0 % | 35.05 | 200: 130589 | 162.9 / 186.2 % | 95.2 MB | 71.1 % |
| 512 | 6,475 | 69 ms | 80 ms | 460 ms | 544 ms | 0 % | 34.75 | 200: 129490 | 163.6 / 185.4 % | 102.5 MB | 74.5 % |
| 1,024 | 6,646 | 137 ms | 426 ms | 558 ms | 616 ms | 0 % | 35.67 | 200: 132985 | 166 / 185.6 % | 116.6 MB | 82.6 % |
| 2,048 | 6,771 | 272 ms | 651 ms | 717 ms | 752 ms | 0 % | 36.34 | 200: 135471 | 169.3 / 187.3 % | 144.7 MB | 85.3 % |

```mermaid
xychart-beta
  title "cache-hit: op/s by VUs"
  x-axis "VUs" [1, 4, 16, 64, 256, 512, 1024, 2048]
  y-axis "op/s"
  bar [1121.4, 4799.1, 6091.8, 6252.8, 6529.5, 6474.8, 6646.3, 6770.5]
```

```mermaid
xychart-beta
  title "cache-hit: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 4, 16, 64, 256, 512, 1024, 2048]
  y-axis "p95 ms"
  line [1.3, 1.2, 4.5, 12, 39.5, 80.1, 425.7, 650.5]
```

</details>

<details><summary><b>mixed-users</b>: Real users (think 0.5-1.5 s): 80 % cached thumbnails, 8 % originals, 5 % new transforms, 4 % API reads, 2 % image uploads, 1 % HLS segments</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 10 | 9.7 | 2.3 ms | 26 ms | 47 ms | 47 ms | 0 % | 0.56 | 200: 190, 201: 4 | 2.8 / 7 % | 100.1 MB | 1.7 % |
| 50 | 48.6 | 2.1 ms | 25 ms | 31 ms | 46 ms | 0 % | 1.89 | 200: 949, 201: 22 | 12.7 / 18.9 % | 116.8 MB | 5.4 % |
| 100 | 99.1 | 1.7 ms | 25 ms | 35 ms | 54 ms | 0 % | 4.38 | 200: 1937, 201: 45 | 26 / 46 % | 137.4 MB | 8.3 % |
| 250 | 249 | 1.4 ms | 31 ms | 42 ms | 68 ms | 0 % | 10.69 | 200: 4896, 201: 89 | 63.4 / 85.7 % | 169.9 MB | 14.4 % |
| 500 | 495 | 1.2 ms | 39 ms | 59 ms | 143 ms | 0 % | 21.59 | 200: 9704, 201: 201 | 139.3 / 177.8 % | 206.4 MB | 21.3 % |
| 1,000 | 986 | 2.1 ms | 50 ms | 205 ms | 1.5 s | 0 % | 41.79 | 200: 19311, 201: 399 | 243.7 / 291 % | 232.5 MB | 34.4 % |
| 1,500 | 1,438 | 6.6 ms | 78 ms | 1.5 s | 2.1 s | 0.73 % | 61.22 | 200: 27948, 201: 598, 503: 210 | 272.3 / 292 % | 242 MB | 46.7 % |
| 2,000 | 1,852 | 15 ms | 151 ms | 2.0 s | 2.2 s | 2.1 % | 79.62 | 200: 35537, 201: 731, 503: 778 | 287.4 / 295.3 % | 268.2 MB | 56.6 % |
| 3,000 | 2,488 | 25 ms | 482 ms | 3.6 s | 6.9 s | 3.1 % | 107.17 | 200: 47495, 201: 752, 503: 1546 | 279.5 / 294.8 % | 674.5 MB | 61.5 % |
| 4,000 | 3,094 | 47 ms | 890 ms | 2.9 s | 12 s | 3.71 % | 132.32 | 200: 59159, 201: 684, 503: 2307 | 268.5 / 297 % | 1080.1 MB | 65.5 % |
| 6,000 | 4,053 | 184 ms | 534 ms | 2.5 s | 15 s | 3.95 % | 171.18 | 200: 77251, 201: 598, 503: 3202 | 252 / 299.2 % | 1672.5 MB | 80.6 % |
| 8,000 | 4,073 | 624 ms | 1.3 s | 3.3 s | 15 s | 3.88 % | 174.51 | 200: 77759, 201: 577, 503: 3161 | 250.8 / 293 % | 1857.2 MB | 88.1 % |

```mermaid
xychart-beta
  title "mixed-users: op/s by VUs"
  x-axis "VUs" [10, 50, 100, 250, 500, 1000, 1500, 2000, 3000, 4000, 6000, 8000]
  y-axis "op/s"
  bar [9.7, 48.6, 99.1, 249.3, 495.3, 985.5, 1437.7, 1852.3, 2488.3, 3093.7, 4052.6, 4073]
```

```mermaid
xychart-beta
  title "mixed-users: p95 latency (ms) by VUs"
  x-axis "VUs" [10, 50, 100, 250, 500, 1000, 1500, 2000, 3000, 4000, 6000, 8000]
  y-axis "p95 ms"
  line [25.6, 24.9, 25, 31.1, 39.3, 50, 77.9, 151.2, 481.7, 889.7, 534.2, 1327.7]
```

</details>

<details><summary><b>tus-upload</b>: Resumable (tus) upload of a 16 MB file in 1 MB pieces: POST /api/v1/uploads, 16 x PATCH, then POST /api/v1/upload {upload}; one operation = one whole file</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 2 | 516 ms | 558 ms | 587 ms | 587 ms | 0 % | 30.19 | 201: 39 | 17.1 / 46 % | 197.9 MB | 3.9 % |
| 2 | 3.4 | 597 ms | 655 ms | 678 ms | 678 ms | 0 % | 51.87 | 201: 67 | 31.5 / 79.8 % | 315.7 MB | 6.5 % |
| 4 | 3.5 | 1.1 s | 1.2 s | 1.2 s | 1.2 s | 0 % | 54.96 | 201: 71 | 34.7 / 83.8 % | 313.4 MB | 7.3 % |
| 8 | 3.6 | 2.2 s | 2.8 s | 3.4 s | 3.4 s | 0 % | 55.74 | 201: 72 | 35.6 / 84.1 % | 318 MB | 6.4 % |
| 16 | 3.6 | 4.4 s | 5.5 s | 5.5 s | 5.5 s | 0 % | 55.74 | 201: 72 | 35.3 / 88.9 % | 328 MB | 7.2 % |
| 32 | 3.5 | 9.1 s | 9.8 s | 12 s | 12 s | 0 % | 54.19 | 201: 70 | 36 / 144.6 % | 335.4 MB | 6 % |
| 64 | 3.6 | 13 s | 19 s | 19 s | 19 s | 0 % | 55.74 | 201: 72 | 36.9 / 133 % | 339.5 MB | 6.2 % |

```mermaid
xychart-beta
  title "tus-upload: op/s by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64]
  y-axis "op/s"
  bar [2, 3.4, 3.5, 3.6, 3.6, 3.5, 3.6]
```

```mermaid
xychart-beta
  title "tus-upload: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64]
  y-axis "p95 ms"
  line [558, 655, 1214, 2751, 5454, 9799, 18523]
```

</details>

<details><summary><b>upload-image</b>: POST /api/v1/upload: a 1920x1280 JPEG (~0.4 MB), metadata stripped, stored, indexed</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 66.2 | 14 ms | 17 ms | 20 ms | 31 ms | 0 % | 0.04 | 201: 1325 | 91.3 / 93 % | 77.6 MB | 9.3 % |
| 2 | 107 | 18 ms | 23 ms | 26 ms | 86 ms | 0 % | 0.07 | 201: 2143 | 165.5 / 177 % | 82.8 MB | 11.6 % |
| 4 | 122 | 32 ms | 40 ms | 45 ms | 70 ms | 0 % | 0.08 | 201: 2432 | 188.9 / 195 % | 85.4 MB | 11.7 % |
| 8 | 119 | 65 ms | 78 ms | 90 ms | 152 ms | 0 % | 0.08 | 201: 2371 | 190.3 / 197 % | 91.1 MB | 10.6 % |
| 16 | 115 | 137 ms | 151 ms | 180 ms | 239 ms | 0 % | 0.07 | 201: 2308 | 190.7 / 196.2 % | 100.2 MB | 10.2 % |
| 32 | 112 | 283 ms | 304 ms | 364 ms | 382 ms | 0 % | 0.07 | 201: 2243 | 190.7 / 196 % | 119.6 MB | 10.4 % |
| 64 | 108 | 593 ms | 618 ms | 632 ms | 644 ms | 0 % | 0.07 | 201: 2163 | 191.5 / 197 % | 158.5 MB | 11.3 % |
| 128 | 104 | 1.2 s | 1.3 s | 1.3 s | 1.3 s | 0 % | 0.07 | 201: 2073 | 191.1 / 198 % | 234.8 MB | 11.5 % |
| 256 | 98.5 | 2.6 s | 2.7 s | 2.7 s | 2.7 s | 0 % | 0.06 | 201: 1970 | 189.9 / 195 % | 387.4 MB | 14.3 % |

```mermaid
xychart-beta
  title "upload-image: op/s by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64, 128, 256]
  y-axis "op/s"
  bar [66.2, 107.2, 121.6, 118.5, 115.4, 112.2, 108.2, 103.7, 98.5]
```

```mermaid
xychart-beta
  title "upload-image: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64, 128, 256]
  y-axis "p95 ms"
  line [16.5, 23.3, 40.1, 78, 150.6, 303.6, 618, 1291.3, 2679.4]
```

</details>

<details><summary><b>upload-video</b>: POST /api/v1/upload of the 10 s 720p MP4 (~2 MB): ffprobe checks it, metadata removed, poster made</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 2.8 | 349 ms | 365 ms | 368 ms | 368 ms | 0 % | 0 | 201: 57 | 11.2 / 24 % | 166.2 MB | 1.2 % |
| 2 | 5.3 | 379 ms | 403 ms | 417 ms | 420 ms | 0 % | 0 | 201: 106 | 21.7 / 45 % | 278.5 MB | 1.8 % |
| 4 | 5.2 | 766 ms | 840 ms | 875 ms | 906 ms | 0 % | 0 | 201: 104 | 22.7 / 47 % | 292.3 MB | 1.7 % |
| 8 | 5.4 | 1.5 s | 1.6 s | 1.7 s | 1.8 s | 0 % | 0 | 201: 107 | 23.5 / 38 % | 303.3 MB | 1.8 % |
| 16 | 5.1 | 3.1 s | 3.2 s | 3.3 s | 3.9 s | 0 % | 0 | 201: 102 | 24.1 / 42 % | 359.8 MB | 2 % |
| 32 | 4.8 | 6.4 s | 6.9 s | 6.9 s | 6.9 s | 0 % | 0 | 201: 96 | 25.6 / 49 % | 460.3 MB | 1.8 % |
| 64 | 4.6 | 13 s | 14 s | 15 s | 15 s | 0 % | 0 | 201: 92 | 29.5 / 76.9 % | 633.3 MB | 1.8 % |

```mermaid
xychart-beta
  title "upload-video: op/s by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64]
  y-axis "op/s"
  bar [2.8, 5.3, 5.2, 5.4, 5.1, 4.8, 4.6]
```

```mermaid
xychart-beta
  title "upload-video: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64]
  y-axis "p95 ms"
  line [365.4, 403.4, 839.9, 1588.9, 3186.9, 6854.4, 14201.7]
```

</details>

## interference

Servers: `http://127.0.0.1:4000`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **api-read** (with 8 VUs of upload-video beside it) | 200 ms | 16 VUs | 133 | 185 ms | 133 | not reached (max 64 VUs) | 109 % / 354 MB |
| **cache-hit** (with 16 VUs of cache-miss beside it) | 100 ms | 64 VUs | 5,643 | 19 ms | 5,643 | not reached (max 64 VUs) | 277 % / 217 MB |

<details><summary><b>api-read</b>: API reads with the key: GET /api/v1/images/<id> and GET /api/v1/images?folder=loadtest&limit=20 (half each)</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 76.3 | 14 ms | 32 ms | 37 ms | 48 ms | 0 % | 0.5 | 200: 1525 | 91.2 / 110.1 % | 399 MB | 7.5 % |
| 16 | 133 | 100 ms | 185 ms | 875 ms | 3.5 s | 0 % | 0.88 | 200: 2649 | 109 / 122.1 % | 371.2 MB | 7.5 % |
| 64 | 138 | 435 ms | 652 ms | 1.1 s | 3.5 s | 0 % | 0.89 | 200: 2767 | 109.1 / 124.9 % | 353.5 MB | 5.2 % |

```mermaid
xychart-beta
  title "api-read: op/s by VUs"
  x-axis "VUs" [1, 16, 64]
  y-axis "op/s"
  bar [76.3, 132.5, 138.4]
```

```mermaid
xychart-beta
  title "api-read: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 16, 64]
  y-axis "p95 ms"
  line [31.5, 184.8, 652]
```

</details>

<details><summary><b>cache-hit</b>: GET /img/w_400,f_webp/<id> that is already in the transform cache (X-Cache: HIT)</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 626 | 0.8 ms | 5.6 ms | 9.7 ms | 85 ms | 0 % | 3.36 | 200: 12512 | 282.4 / 289.7 % | 205.3 MB | 19.6 % |
| 16 | 4,712 | 2.4 ms | 8 ms | 13 ms | 238 ms | 0 % | 25.29 | 200: 95106 | 285.2 / 292.3 % | 213.1 MB | 52.5 % |
| 64 | 5,643 | 9 ms | 19 ms | 30 ms | 734 ms | 0 % | 30.29 | 200: 112865 | 277.2 / 295.4 % | 216.5 MB | 69.1 % |

```mermaid
xychart-beta
  title "cache-hit: op/s by VUs"
  x-axis "VUs" [1, 16, 64]
  y-axis "op/s"
  bar [625.6, 4712, 5643]
```

```mermaid
xychart-beta
  title "cache-hit: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 16, 64]
  y-axis "p95 ms"
  line [5.6, 8, 19.1]
```

</details>

