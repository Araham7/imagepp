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
| **api-read** | 200 ms | 64 VUs | 571 | 41 ms | 571 | 512 VUs (p95 1130.7 ms) | 128 % / 83.1 MB |
| **api-write** | 300 ms | 512 VUs | 2,830 | 76 ms | 2,830 | not reached (max 512 VUs) | 138 % / 83 MB |
| **cache-hit** | 100 ms | 512 VUs | 6,608 | 44 ms | 6,608 | 2,048 VUs (p95 638.1 ms) | 164 % / 135 MB |
| **cache-miss** | 1.0 s | 8 VUs | 92.7 | 299 ms | 93 | 32 VUs (8.52 % errors) | 283 % / 226 MB |
| **embed-token** | 300 ms | 128 VUs | 764 | 104 ms | 764 | not reached (max 256 VUs) | 118 % / 82.9 MB |
| **health** | 50 ms | 256 VUs | 10,230 | 30 ms | 10,230 | 2,048 VUs (p95 353.9 ms) | 135 % / 88.6 MB |
| **hls-viewers** | 500 ms | 4,000 VUs | 985 | 43 ms | 4,000 (measured) | not reached (max 4,000 VUs) | 29.8 % / 99.9 MB |
| **mixed-users** | 500 ms | 1,500 VUs | 1,379 | 159 ms | 1,500 (measured) | not reached (max 8,000 VUs) | 241 % / 506 MB |
| **original** | 100 ms | 64 VUs | 2,719 | 10 ms | 2,719 | 1,024 VUs (p95 711.9 ms) | 88.3 % / 88.7 MB |
| **range** | 200 ms | 64 VUs | 1,178 | 6.1 ms | 1,178 | 512 VUs (p95 1503.2 ms) | 34.7 % / 88 MB |
| **signed-url** | 200 ms | 512 VUs | 7,504 | 49 ms | 7,504 | not reached (max 1,024 VUs) | 174 % / 112 MB |
| **tus-upload** | 10 s | 32 VUs | 4.4 | 2.3 s | 264 per min | not reached (max 64 VUs) | 46.8 % / 523 MB |
| **upload-image** | 1.0 s | 64 VUs | 143 | 70 ms | 8,556 per min | not reached (max 256 VUs) | 232 % / 394 MB |
| **upload-same-file** | 1.0 s | 16 VUs | 67.1 | 96 ms | 4,026 per min | not reached (max 16 VUs) | 141 % / 118 MB |
| **upload-video** | 3.0 s | 16 VUs | 7.1 | 640 ms | 426 per min | not reached (max 64 VUs) | 36.4 % / 713 MB |

<details><summary><b>api-read</b>: API reads with the key: GET /api/v1/images/<id> and GET /api/v1/images?folder=loadtest&limit=20 (half each)</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 379 | 3.7 ms | 4.8 ms | 5.2 ms | 13 ms | 0 % | 2.45 | 200: 7574 | 83.8 / 87 % | 73 MB | 12.5 % |
| 4 | 505 | 7.4 ms | 16 ms | 22 ms | 37 ms | 0 % | 3.29 | 200: 10094 | 118.7 / 121 % | 73.9 MB | 11.5 % |
| 16 | 571 | 23 ms | 41 ms | 183 ms | 919 ms | 0 % | 3.62 | 200: 11421 | 124.1 / 126.9 % | 74.6 MB | 12.3 % |
| 64 | 540 | 112 ms | 164 ms | 303 ms | 788 ms | 0 % | 3.48 | 200: 10796 | 124.4 / 126 % | 75.4 MB | 12 % |
| 128 | 525 | 235 ms | 307 ms | 430 ms | 1.5 s | 0 % | 3.4 | 200: 10502 | 125.3 / 128 % | 76.6 MB | 12.4 % |
| 256 | 536 | 469 ms | 569 ms | 683 ms | 1.9 s | 0 % | 3.39 | 200: 10723 | 127.5 / 130 % | 78.9 MB | 13 % |
| 512 | 538 | 933 ms | 1.1 s | 1.2 s | 2.2 s | 0 % | 3.47 | 200: 10762 | 128.3 / 131.1 % | 83.1 MB | 13.9 % |

```mermaid
xychart-beta
  title "api-read: op/s by VUs"
  x-axis "VUs" [1, 4, 16, 64, 128, 256, 512]
  y-axis "op/s"
  bar [378.7, 504.7, 571.1, 539.8, 525.1, 536.2, 538.1]
```

```mermaid
xychart-beta
  title "api-read: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 4, 16, 64, 128, 256, 512]
  y-axis "p95 ms"
  line [4.8, 16.1, 41.2, 164.4, 306.9, 568.8, 1130.7]
```

</details>

<details><summary><b>api-write</b>: API writes: PATCH /api/v1/images/<id> (tags + context), one database write each</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 830 | 1.1 ms | 1.4 ms | 1.9 ms | 14 ms | 0 % | 0.52 | 200: 16601 | 70.2 / 74.9 % | 72.2 MB | 26.8 % |
| 4 | 2,118 | 1.7 ms | 3.1 ms | 6.8 ms | 74 ms | 0 % | 1.33 | 200: 42398 | 145.8 / 150.2 % | 72.7 MB | 44.8 % |
| 16 | 2,510 | 5.6 ms | 13 ms | 17 ms | 77 ms | 0 % | 1.57 | 200: 50205 | 141.3 / 146 % | 73.3 MB | 41 % |
| 64 | 2,705 | 22 ms | 43 ms | 64 ms | 145 ms | 0 % | 1.7 | 200: 54103 | 136.4 / 140 % | 74.3 MB | 37.1 % |
| 128 | 2,830 | 43 ms | 76 ms | 108 ms | 179 ms | 0 % | 1.77 | 200: 56601 | 136.1 / 139.1 % | 75.6 MB | 37.1 % |
| 256 | 2,642 | 95 ms | 146 ms | 186 ms | 259 ms | 0 % | 1.66 | 200: 52836 | 138.7 / 141 % | 78.1 MB | 38.2 % |
| 512 | 2,749 | 184 ms | 250 ms | 344 ms | 3.0 s | 0 % | 1.72 | 200: 54977 | 138.3 / 140.1 % | 83 MB | 39.9 % |

```mermaid
xychart-beta
  title "api-write: op/s by VUs"
  x-axis "VUs" [1, 4, 16, 64, 128, 256, 512]
  y-axis "op/s"
  bar [830, 2117.5, 2510.3, 2705.2, 2829.9, 2641.7, 2748.7]
```

```mermaid
xychart-beta
  title "api-write: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 4, 16, 64, 128, 256, 512]
  y-axis "p95 ms"
  line [1.4, 3.1, 12.6, 42.7, 76, 145.6, 250]
```

</details>

<details><summary><b>cache-hit</b>: GET /img/w_400,f_webp/<id> that is already in the transform cache (X-Cache: HIT)</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 1,004 | 0.9 ms | 1.4 ms | 1.6 ms | 16 ms | 0 % | 5.39 | 200: 20083 | 54.4 / 59 % | 79.2 MB | 28.7 % |
| 4 | 3,937 | 0.9 ms | 1.5 ms | 2.2 ms | 200 ms | 0 % | 21.13 | 200: 79139 | 152.1 / 167.8 % | 79.5 MB | 61.6 % |
| 16 | 6,035 | 2 ms | 4.7 ms | 7.4 ms | 392 ms | 0 % | 32.39 | 200: 120714 | 160.1 / 183.9 % | 79.9 MB | 72.7 % |
| 64 | 6,160 | 8.6 ms | 14 ms | 21 ms | 482 ms | 0 % | 33.06 | 200: 124201 | 161.6 / 183 % | 81.4 MB | 78 % |
| 256 | 6,608 | 33 ms | 44 ms | 346 ms | 508 ms | 0 % | 35.47 | 200: 132157 | 159.9 / 185 % | 86.8 MB | 76.2 % |
| 512 | 6,304 | 68 ms | 95 ms | 610 ms | 876 ms | 0 % | 33.84 | 200: 126578 | 160.5 / 185 % | 93.8 MB | 81.8 % |
| 1,024 | 6,302 | 137 ms | 444 ms | 627 ms | 879 ms | 0 % | 33.82 | 200: 126037 | 159.6 / 187.5 % | 107.5 MB | 91.4 % (tool limit) |
| 2,048 | 6,517 | 273 ms | 638 ms | 844 ms | 940 ms | 0 % | 34.98 | 200: 130467 | 164.2 / 191.2 % | 135.3 MB | 93.2 % (tool limit) |

```mermaid
xychart-beta
  title "cache-hit: op/s by VUs"
  x-axis "VUs" [1, 4, 16, 64, 256, 512, 1024, 2048]
  y-axis "op/s"
  bar [1004.1, 3936.5, 6035.4, 6159.8, 6607.9, 6304.3, 6301.9, 6516.5]
```

```mermaid
xychart-beta
  title "cache-hit: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 4, 16, 64, 256, 512, 1024, 2048]
  y-axis "p95 ms"
  line [1.4, 1.5, 4.7, 13.6, 43.5, 95.4, 443.6, 638.1]
```

</details>

<details><summary><b>cache-miss</b>: GET /img/w_<new>,h_<new>,c_fill,f_webp/<id>: a new transformation every time (libvips render, then stored)</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 27.5 | 42 ms | 51 ms | 56 ms | 73 ms | 0 % | 0.1 | 200: 549 | 96.6 / 99 % | 88.1 MB | 3 % |
| 2 | 55.3 | 37 ms | 53 ms | 60 ms | 68 ms | 0 % | 0.18 | 200: 1106 | 188.7 / 195 % | 153.1 MB | 4.7 % |
| 4 | 83 | 49 ms | 70 ms | 81 ms | 90 ms | 0 % | 0.26 | 200: 1660 | 277.4 / 283.7 % | 210 MB | 5.7 % |
| 8 | 92.7 | 53 ms | 299 ms | 654 ms | 1.7 s | 0 % | 0.29 | 200: 1854 | 279.7 / 288.7 % | 217.3 MB | 4.7 % |
| 16 | 88.5 | 66 ms | 943 ms | 2.0 s | 2.1 s | 1.19 % | 0.31 | 200: 1749, 503: 21 | 282.5 / 288.7 % | 222.9 MB | 4.2 % |
| 32 | 88.6 | 76 ms | 2.0 s | 2.1 s | 2.1 s | 8.52 % | 0.29 | 200: 1621, 503: 151 | 283.3 / 290.4 % | 226 MB | 4.3 % |

```mermaid
xychart-beta
  title "cache-miss: op/s by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32]
  y-axis "op/s"
  bar [27.5, 55.3, 83, 92.7, 88.5, 88.6]
```

```mermaid
xychart-beta
  title "cache-miss: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32]
  y-axis "p95 ms"
  line [50.8, 53, 69.8, 299.4, 943.3, 2025.3]
```

</details>

<details><summary><b>embed-token</b>: POST /api/v1/embed/token (Media Library widget session) with an app key</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 466 | 2 ms | 2.5 ms | 3.5 ms | 9.2 ms | 0 % | 0.1 | 200: 9318 | 75.9 / 80 % | 78.1 MB | 16 % |
| 4 | 657 | 4.6 ms | 15 ms | 29 ms | 83 ms | 0 % | 0.14 | 200: 13139 | 117.7 / 119 % | 78.4 MB | 20.2 % |
| 16 | 747 | 17 ms | 41 ms | 80 ms | 210 ms | 0 % | 0.16 | 200: 14935 | 118 / 119.1 % | 78.8 MB | 20.2 % |
| 64 | 764 | 81 ms | 104 ms | 147 ms | 326 ms | 0 % | 0.16 | 200: 15273 | 118.5 / 120 % | 79.6 MB | 21.2 % |
| 128 | 758 | 168 ms | 189 ms | 226 ms | 456 ms | 0 % | 0.16 | 200: 15158 | 118.5 / 120.1 % | 80.6 MB | 21 % |
| 256 | 751 | 341 ms | 363 ms | 388 ms | 615 ms | 0 % | 0.16 | 200: 15014 | 118.2 / 120 % | 82.9 MB | 21.7 % |

```mermaid
xychart-beta
  title "embed-token: op/s by VUs"
  x-axis "VUs" [1, 4, 16, 64, 128, 256]
  y-axis "op/s"
  bar [465.9, 656.9, 746.8, 763.7, 757.9, 750.7]
```

```mermaid
xychart-beta
  title "embed-token: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 4, 16, 64, 128, 256]
  y-axis "p95 ms"
  line [2.5, 14.7, 40.6, 104.3, 188.6, 362.7]
```

</details>

<details><summary><b>health</b>: GET /health (storage + database check): the server's own floor</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 1,510 | 0.6 ms | 0.9 ms | 1 ms | 15 ms | 0 % | 0.63 | 200: 30189 | 44.3 / 48 % | 68.3 MB | 37.9 % |
| 4 | 8,482 | 0.3 ms | 0.8 ms | 1.6 ms | 749 ms | 0 % | 3.57 | 200: 175687 | 118.3 / 149 % | 68.3 MB | 90.4 % (tool limit) |
| 16 | 9,658 | 1 ms | 2.5 ms | 3.6 ms | 1.4 s | 0 % | 4.06 | 200: 193150 | 150.9 / 198.2 % | 68.6 MB | 96.3 % (tool limit) |
| 64 | 10,136 | 3.8 ms | 7.7 ms | 11 ms | 1.6 s | 0 % | 4.26 | 200: 203496 | 151.8 / 207.2 % | 69.4 MB | 99.3 % (tool limit) |
| 256 | 10,230 | 16 ms | 30 ms | 47 ms | 2.9 s | 0 % | 4.31 | 200: 204758 | 149.9 / 199.4 % | 71.5 MB | 99.3 % (tool limit) |
| 512 | 8,417 | 38 ms | 62 ms | 920 ms | 1.5 s | 0 % | 3.55 | 200: 176221 | 138.8 / 196.7 % | 73.8 MB | 99.6 % (tool limit) |
| 1,024 | 8,654 | 81 ms | 150 ms | 1.1 s | 1.3 s | 0 % | 3.65 | 200: 175845 | 136.6 / 177 % | 78.9 MB | 99.3 % (tool limit) |
| 2,048 | 7,069 | 175 ms | 354 ms | 3.6 s | 3.6 s | 0 % | 2.98 | 200: 196512 | 134.6 / 162.2 % | 88.6 MB | 99.5 % (tool limit) |

```mermaid
xychart-beta
  title "health: op/s by VUs"
  x-axis "VUs" [1, 4, 16, 64, 256, 512, 1024, 2048]
  y-axis "op/s"
  bar [1509.5, 8482, 9658, 10135.8, 10229.7, 8416.7, 8653.8, 7068.5]
```

```mermaid
xychart-beta
  title "health: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 4, 16, 64, 256, 512, 1024, 2048]
  y-axis "p95 ms"
  line [0.9, 0.8, 2.5, 7.7, 29.5, 62.3, 150.1, 353.9]
```

</details>

<details><summary><b>hls-viewers</b>: HLS viewers: each VU plays the stream: master + variant playlist, then one segment per segment length (real-time playback)</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 0.2 | 3.2 ms | 3.8 ms | 3.8 ms | 3.8 ms | 0 % | 0.28 | 200: 5 | 0.2 / 1 % | 71.7 MB | 0.5 % |
| 10 | 2.5 | 2.1 ms | 3.4 ms | 4.1 ms | 4.1 ms | 0 % | 1.74 | 200: 50 | 0.2 / 1 % | 71.7 MB | 0.7 % |
| 50 | 12.5 | 1.7 ms | 2.7 ms | 3.8 ms | 3.9 ms | 0 % | 8.08 | 200: 250 | 1 / 4 % | 71.9 MB | 2 % |
| 100 | 25 | 1.7 ms | 2.9 ms | 3.7 ms | 43 ms | 0 % | 18.07 | 200: 500 | 1.9 / 8 % | 71.9 MB | 3.6 % |
| 250 | 62.5 | 1.4 ms | 3.3 ms | 44 ms | 46 ms | 0 % | 46.16 | 200: 1250 | 3.7 / 17 % | 72 MB | 7.2 % |
| 500 | 125 | 1.4 ms | 4.8 ms | 43 ms | 73 ms | 0 % | 88.18 | 200: 2500 | 7.2 / 32 % | 72 MB | 13.3 % |
| 1,000 | 250 | 2 ms | 15 ms | 22 ms | 59 ms | 0 % | 173.26 | 200: 5000 | 11.3 / 48.7 % | 72.5 MB | 34.2 % |
| 2,000 | 500 | 1.7 ms | 20 ms | 84 ms | 115 ms | 0 % | 352.12 | 200: 10000 | 17.5 / 42.6 % | 83 MB | 32.7 % |
| 4,000 | 985 | 1.7 ms | 43 ms | 102 ms | 983 ms | 0 % | 701.07 | 200: 19704 | 29.8 / 69.8 % | 99.9 MB | 56.3 % |

```mermaid
xychart-beta
  title "hls-viewers: op/s by VUs"
  x-axis "VUs" [1, 10, 50, 100, 250, 500, 1000, 2000, 4000]
  y-axis "op/s"
  bar [0.2, 2.5, 12.5, 25, 62.5, 125, 249.9, 500, 985.2]
```

```mermaid
xychart-beta
  title "hls-viewers: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 10, 50, 100, 250, 500, 1000, 2000, 4000]
  y-axis "p95 ms"
  line [3.8, 3.4, 2.7, 2.9, 3.3, 4.8, 14.5, 19.7, 43.2]
```

</details>

<details><summary><b>mixed-users</b>: Real users (think 0.5-1.5 s): 80 % cached thumbnails, 8 % originals, 5 % new transforms, 4 % API reads, 2 % image uploads, 1 % HLS segments</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 10 | 10 | 2.6 ms | 24 ms | 31 ms | 108 ms | 0 % | 0.49 | 200: 194, 201: 7 | 3.3 / 8 % | 89.1 MB | 2 % |
| 50 | 50.5 | 2.3 ms | 26 ms | 31 ms | 46 ms | 0 % | 2.09 | 200: 985, 201: 26 | 13.7 / 24 % | 95.2 MB | 6.1 % |
| 100 | 99.7 | 2.1 ms | 22 ms | 39 ms | 46 ms | 0 % | 4.27 | 200: 1963, 201: 30 | 25.2 / 37 % | 133.2 MB | 9.7 % |
| 250 | 249 | 1.6 ms | 34 ms | 47 ms | 67 ms | 0 % | 10.94 | 200: 4878, 201: 99 | 73.4 / 101.9 % | 162.6 MB | 14 % |
| 500 | 497 | 1.5 ms | 48 ms | 71 ms | 136 ms | 0 % | 20.42 | 200: 9760, 201: 189 | 158.5 / 199.8 % | 201.9 MB | 24.7 % |
| 1,000 | 980 | 7.6 ms | 65 ms | 111 ms | 461 ms | 0 % | 41.97 | 200: 19195, 201: 404 | 211.7 / 278 % | 219.1 MB | 35.8 % |
| 1,500 | 1,379 | 58 ms | 159 ms | 1.4 s | 2.2 s | 0.69 % | 59.15 | 200: 26839, 201: 549, 503: 190 | 262.6 / 284.6 % | 232.8 MB | 37.9 % |
| 2,000 | 1,722 | 100 ms | 209 ms | 2.1 s | 2.3 s | 2.11 % | 71.9 | 200: 33024, 201: 688, 503: 728 | 274.5 / 287.3 % | 251 MB | 43 % |
| 3,000 | 2,401 | 175 ms | 325 ms | 2.2 s | 2.5 s | 3.37 % | 100.35 | 200: 45471, 201: 924, 503: 1618 | 268.3 / 278.3 % | 281.2 MB | 54.3 % |
| 4,000 | 2,688 | 397 ms | 808 ms | 2.6 s | 2.9 s | 4.37 % | 115.64 | 200: 50345, 201: 1111, 503: 2354 | 256.4 / 277 % | 322.3 MB | 64.9 % |
| 6,000 | 3,196 | 805 ms | 1.3 s | 3.1 s | 3.6 s | 4.49 % | 139.13 | 200: 59759, 201: 1289, 503: 2873 | 249 / 279.3 % | 424.4 MB | 74.6 % |
| 8,000 | 3,237 | 1.4 s | 2.2 s | 3.7 s | 4.4 s | 4.92 % | 141.27 | 200: 60218, 201: 1338, 503: 3188 | 241.2 / 269 % | 506 MB | 77.3 % |

```mermaid
xychart-beta
  title "mixed-users: op/s by VUs"
  x-axis "VUs" [10, 50, 100, 250, 500, 1000, 1500, 2000, 3000, 4000, 6000, 8000]
  y-axis "op/s"
  bar [10, 50.5, 99.7, 248.9, 497.4, 979.9, 1378.9, 1721.9, 2400.8, 2688.3, 3195.7, 3237.2]
```

```mermaid
xychart-beta
  title "mixed-users: p95 latency (ms) by VUs"
  x-axis "VUs" [10, 50, 100, 250, 500, 1000, 1500, 2000, 3000, 4000, 6000, 8000]
  y-axis "p95 ms"
  line [24.3, 25.8, 22.2, 33.9, 48.4, 64.6, 159.3, 209, 325.2, 807.5, 1322.1, 2248.8]
```

</details>

<details><summary><b>original</b>: GET /img/<id>: the original 1920x1280 JPEG (~0.4 MB) from disk</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 606 | 1 ms | 1.7 ms | 42 ms | 46 ms | 0 % | 232.01 | 200: 12121 | 28.5 / 39 % | 75.9 MB | 35.6 % |
| 4 | 1,247 | 1.1 ms | 4.7 ms | 45 ms | 53 ms | 0 % | 477.23 | 200: 24934 | 59 / 78 % | 76 MB | 55.9 % |
| 16 | 2,719 | 4.9 ms | 10 ms | 15 ms | 117 ms | 0 % | 1040.68 | 200: 54370 | 94.6 / 112 % | 76.2 MB | 99.5 % (tool limit) |
| 64 | 2,172 | 24 ms | 54 ms | 77 ms | 393 ms | 0 % | 831.59 | 200: 43457 | 86.4 / 105.8 % | 76.7 MB | 99.3 % (tool limit) |
| 256 | 2,102 | 108 ms | 239 ms | 247 ms | 735 ms | 0 % | 804.78 | 200: 42264 | 78.5 / 95.7 % | 78.4 MB | 99.7 % (tool limit) |
| 512 | 2,360 | 202 ms | 300 ms | 387 ms | 1.1 s | 0 % | 903.46 | 200: 47970 | 83 / 92.3 % | 81.4 MB | 99.6 % (tool limit) |
| 1,024 | 2,254 | 345 ms | 712 ms | 937 ms | 1.5 s | 0 % | 862.95 | 200: 63296 | 88.3 / 91.7 % | 88.7 MB | 99.4 % (tool limit) |

```mermaid
xychart-beta
  title "original: op/s by VUs"
  x-axis "VUs" [1, 4, 16, 64, 256, 512, 1024]
  y-axis "op/s"
  bar [606.1, 1246.6, 2718.5, 2172.3, 2102.3, 2360, 2254.2]
```

```mermaid
xychart-beta
  title "original: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 4, 16, 64, 256, 512, 1024]
  y-axis "p95 ms"
  line [1.7, 4.7, 10.4, 53.6, 239.3, 299.5, 711.9]
```

</details>

<details><summary><b>range</b>: Video playback from the original: GET /img/<video> with Range: bytes=<1 MB piece> (206)</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 154 | 1.5 ms | 44 ms | 45 ms | 49 ms | 0 % | 154.35 | 206: 3087 | 13.1 / 26 % | 83 MB | 16.6 % |
| 4 | 1,178 | 2.5 ms | 6.1 ms | 43 ms | 51 ms | 0 % | 1178.44 | 206: 23570 | 65.8 / 77.8 % | 83.1 MB | 94.9 % (tool limit) |
| 16 | 1,095 | 13 ms | 24 ms | 34 ms | 65 ms | 0 % | 1094.6 | 206: 21903 | 62.5 / 80.4 % | 83.4 MB | 99.9 % (tool limit) |
| 64 | 845 | 75 ms | 93 ms | 148 ms | 245 ms | 0 % | 844.94 | 206: 16931 | 49.9 / 56 % | 84 MB | 99.7 % (tool limit) |
| 256 | 633 | 353 ms | 706 ms | 770 ms | 3.3 s | 0 % | 632.67 | 206: 12666 | 35.6 / 38.4 % | 85.7 MB | 99.5 % (tool limit) |
| 512 | 593 | 747 ms | 1.5 s | 3.8 s | 6.8 s | 0 % | 593.29 | 206: 11912 | 34.7 / 58.5 % | 88 MB | 99.5 % (tool limit) |

```mermaid
xychart-beta
  title "range: op/s by VUs"
  x-axis "VUs" [1, 4, 16, 64, 256, 512]
  y-axis "op/s"
  bar [154.4, 1178.4, 1094.6, 844.9, 632.7, 593.3]
```

```mermaid
xychart-beta
  title "range: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 4, 16, 64, 256, 512]
  y-axis "p95 ms"
  line [43.9, 6.1, 24.1, 93, 705.9, 1503.2]
```

</details>

<details><summary><b>signed-url</b>: Private images: POST /api/v1/sign/url (app key) and GET the signed /img/s--…--/w_300/<id> (half each)</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 1,009 | 0.9 ms | 1.5 ms | 1.8 ms | 15 ms | 0 % | 2.95 | 200: 20176 | 51.7 / 55.9 % | 88.8 MB | 30.3 % |
| 4 | 4,309 | 0.8 ms | 1.5 ms | 2 ms | 305 ms | 0 % | 12.68 | 200: 86754 | 158 / 172.2 % | 89 MB | 69 % |
| 16 | 6,741 | 1.7 ms | 4.8 ms | 7.8 ms | 648 ms | 0 % | 19.79 | 200: 134817 | 165 / 198.2 % | 89.4 MB | 84.6 % |
| 64 | 6,314 | 8.2 ms | 16 ms | 22 ms | 655 ms | 0 % | 18.4 | 200: 128055 | 163.3 / 201.6 % | 90.6 MB | 94.6 % (tool limit) |
| 256 | 7,504 | 28 ms | 49 ms | 415 ms | 771 ms | 0 % | 21.89 | 200: 150071 | 163 / 206.1 % | 94.2 MB | 92.8 % (tool limit) |
| 512 | 6,543 | 58 ms | 100 ms | 221 ms | 5.2 s | 0 % | 19.23 | 200: 130909 | 175.8 / 210.5 % | 99.8 MB | 95.4 % (tool limit) |
| 1,024 | 8,041 | 108 ms | 268 ms | 787 ms | 959 ms | 0 % | 23.63 | 200: 162972 | 174.4 / 211.2 % | 112.1 MB | 97.8 % (tool limit) |

```mermaid
xychart-beta
  title "signed-url: op/s by VUs"
  x-axis "VUs" [1, 4, 16, 64, 256, 512, 1024]
  y-axis "op/s"
  bar [1008.7, 4308.8, 6741.2, 6314, 7503.6, 6542.5, 8040.9]
```

```mermaid
xychart-beta
  title "signed-url: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 4, 16, 64, 256, 512, 1024]
  y-axis "p95 ms"
  line [1.5, 1.5, 4.8, 16, 49.3, 99.8, 267.9]
```

</details>

<details><summary><b>tus-upload</b>: Resumable (tus) upload of a 16 MB file in 1 MB pieces: POST /api/v1/uploads, 16 x PATCH, then POST /api/v1/upload {upload}; one operation = one whole file</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 1.8 | 553 ms | 603 ms | 619 ms | 619 ms | 0 % | 27.87 | 201: 36 | 16.8 / 46.8 % | 195.9 MB | 4 % |
| 2 | 3.1 | 649 ms | 709 ms | 767 ms | 767 ms | 0 % | 47.99 | 201: 62 | 31.3 / 75.9 % | 295.6 MB | 6.7 % |
| 4 | 4.2 | 938 ms | 1.1 s | 1.3 s | 1.3 s | 0 % | 64.25 | 201: 83 | 44 / 90.9 % | 443.8 MB | 9.9 % |
| 8 | 4.4 | 1.8 s | 2.3 s | 2.7 s | 2.7 s | 0 % | 68.89 | 201: 89 | 46 / 81.8 % | 423 MB | 8.4 % |
| 16 | 4.4 | 3.6 s | 4.3 s | 5.2 s | 5.2 s | 0 % | 68.12 | 201: 88 | 47.6 / 168.5 % | 515.9 MB | 8.3 % |
| 32 | 4.4 | 7.0 s | 7.9 s | 8.2 s | 8.2 s | 0 % | 68.9 | 201: 89 | 48.3 / 140.6 % | 552.5 MB | 7.2 % |
| 64 | 4 | 12 s | 16 s | 17 s | 17 s | 0 % | 62.7 | 201: 81 | 46.8 / 132.8 % | 523 MB | 6.7 % |

```mermaid
xychart-beta
  title "tus-upload: op/s by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64]
  y-axis "op/s"
  bar [1.8, 3.1, 4.2, 4.4, 4.4, 4.4, 4]
```

```mermaid
xychart-beta
  title "tus-upload: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64]
  y-axis "p95 ms"
  line [603, 709, 1085, 2288, 4316, 7903, 15671]
```

</details>

<details><summary><b>upload-image</b>: POST /api/v1/upload: a 1920x1280 JPEG (~0.4 MB), metadata stripped, stored, indexed</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 66 | 14 ms | 17 ms | 20 ms | 32 ms | 0 % | 0.04 | 201: 1320 | 91.4 / 93 % | 79.9 MB | 9.3 % |
| 2 | 104 | 18 ms | 24 ms | 28 ms | 74 ms | 0 % | 0.07 | 201: 2080 | 165.4 / 169 % | 84 MB | 11.9 % |
| 4 | 139 | 28 ms | 38 ms | 45 ms | 179 ms | 0 % | 0.09 | 201: 2779 | 237.1 / 246.5 % | 91.3 MB | 12.1 % |
| 8 | 143 | 55 ms | 70 ms | 79 ms | 181 ms | 0 % | 0.09 | 201: 2852 | 247.9 / 253 % | 97.2 MB | 11.7 % |
| 16 | 142 | 112 ms | 130 ms | 138 ms | 155 ms | 0 % | 0.09 | 201: 2838 | 248.6 / 254 % | 106.8 MB | 11.2 % |
| 32 | 136 | 233 ms | 257 ms | 373 ms | 424 ms | 0 % | 0.09 | 201: 2715 | 243.5 / 251 % | 126.7 MB | 10.9 % |
| 64 | 130 | 491 ms | 517 ms | 616 ms | 645 ms | 0 % | 0.08 | 201: 2591 | 242 / 247.8 % | 164.6 MB | 12.2 % |
| 128 | 124 | 1.0 s | 1.2 s | 1.3 s | 1.4 s | 0 % | 0.08 | 201: 2477 | 236.5 / 244.2 % | 241.2 MB | 12.3 % |
| 256 | 119 | 2.1 s | 2.2 s | 2.3 s | 2.3 s | 0 % | 0.08 | 201: 2387 | 231.8 / 241.8 % | 394.2 MB | 15 % |

```mermaid
xychart-beta
  title "upload-image: op/s by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64, 128, 256]
  y-axis "op/s"
  bar [66, 104, 139, 142.6, 141.9, 135.7, 129.6, 123.9, 119.4]
```

```mermaid
xychart-beta
  title "upload-image: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64, 128, 256]
  y-axis "p95 ms"
  line [17.2, 23.7, 38.1, 70.2, 129.7, 256.5, 517, 1249.4, 2236.4]
```

</details>

<details><summary><b>upload-same-file</b>: POST /api/v1/upload of the SAME JPEG again and again (ON_DUPLICATE=allow): every upload looks up all earlier copies</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 57.5 | 17 ms | 19 ms | 23 ms | 26 ms | 0 % | 0.84 | 201: 1150 | 92.8 / 95 % | 86.6 MB | 6.5 % |
| 4 | 67.1 | 49 ms | 96 ms | 101 ms | 115 ms | 0 % | 2.78 | 201: 1342 | 141.8 / 146.1 % | 104.1 MB | 5.8 % |
| 16 | 52.5 | 301 ms | 417 ms | 472 ms | 589 ms | 0 % | 3.48 | 201: 1050 | 140.8 / 143.1 % | 118.3 MB | 5.2 % |

```mermaid
xychart-beta
  title "upload-same-file: op/s by VUs"
  x-axis "VUs" [1, 4, 16]
  y-axis "op/s"
  bar [57.5, 67.1, 52.5]
```

```mermaid
xychart-beta
  title "upload-same-file: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 4, 16]
  y-axis "p95 ms"
  line [19.1, 96.2, 417]
```

</details>

<details><summary><b>upload-video</b>: POST /api/v1/upload of the 10 s 720p MP4 (~2 MB): ffprobe checks it, metadata removed, poster made</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 2.8 | 350 ms | 392 ms | 438 ms | 438 ms | 0 % | 0 | 201: 56 | 10.8 / 27 % | 169.6 MB | 1.2 % |
| 2 | 5.1 | 394 ms | 430 ms | 447 ms | 461 ms | 0 % | 0 | 201: 102 | 20.6 / 37.1 % | 255.5 MB | 1.8 % |
| 4 | 7.1 | 554 ms | 640 ms | 688 ms | 710 ms | 0 % | 0.01 | 201: 142 | 27.8 / 52.9 % | 409 MB | 2.4 % |
| 8 | 6.9 | 1.2 s | 1.3 s | 1.4 s | 1.4 s | 0 % | 0.01 | 201: 137 | 29.5 / 55.6 % | 399.1 MB | 2.3 % |
| 16 | 6.8 | 2.3 s | 2.6 s | 2.8 s | 2.8 s | 0 % | 0.01 | 201: 136 | 30.2 / 64.9 % | 449.5 MB | 2.6 % |
| 32 | 7.1 | 4.5 s | 4.8 s | 5.0 s | 5.0 s | 0 % | 0.01 | 201: 141 | 33.4 / 60.9 % | 547.2 MB | 2.6 % |
| 64 | 6.7 | 9.4 s | 9.8 s | 10.0 s | 10 s | 0 % | 0.01 | 201: 135 | 36.4 / 67.9 % | 713.3 MB | 2.6 % |

```mermaid
xychart-beta
  title "upload-video: op/s by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64]
  y-axis "op/s"
  bar [2.8, 5.1, 7.1, 6.9, 6.8, 7.1, 6.7]
```

```mermaid
xychart-beta
  title "upload-video: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64]
  y-axis "p95 ms"
  line [392.3, 429.7, 639.7, 1328.3, 2642.1, 4819.7, 9774.6]
```

</details>

## soak

Servers: `http://127.0.0.1:4000`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **mixed-users** | 500 ms | 1,000 VUs | 951 | 136 ms | 1,000 (measured) | not reached (max 1,000 VUs) | 250 % / 249 MB |

<details><summary><b>mixed-users</b>: Real users (think 0.5-1.5 s): 80 % cached thumbnails, 8 % originals, 5 % new transforms, 4 % API reads, 2 % image uploads, 1 % HLS segments</summary>

600 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1,000 | 951 | 34 ms | 136 ms | 282 ms | 2.3 s | 0.05 % | 40.58 | 200: 558722, 201: 11416, 503: 309 | 250.2 / 287.6 % | 248.9 MB | 30.2 % |

</details>

## interference

Servers: `http://127.0.0.1:4000`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **api-read** (with 8 VUs of upload-video beside it) | 200 ms | – | – | – | – | not reached (max 64 VUs) | 99.7 % / 492 MB |
| **cache-hit** (with 16 VUs of cache-miss beside it) | 100 ms | 64 VUs | 1,836 | 59 ms | 1,836 | not reached (max 64 VUs) | 281 % / 252 MB |

<details><summary><b>api-read</b>: API reads with the key: GET /api/v1/images/<id> and GET /api/v1/images?folder=loadtest&limit=20 (half each)</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 2.7 | 407 ms | 590 ms | 611 ms | 611 ms | 0 % | 0.02 | 200: 54 | 40.7 / 68.7 % | 526.3 MB | 2.8 % |
| 16 | 37.1 | 440 ms | 715 ms | 777 ms | 840 ms | 0 % | 0.26 | 200: 742 | 64.4 / 87.3 % | 483.9 MB | 4.9 % |
| 64 | 93.7 | 665 ms | 880 ms | 948 ms | 1.1 s | 0 % | 0.63 | 200: 1875 | 99.7 / 128.9 % | 491.6 MB | 7.8 % |

```mermaid
xychart-beta
  title "api-read: op/s by VUs"
  x-axis "VUs" [1, 16, 64]
  y-axis "op/s"
  bar [2.7, 37.1, 93.7]
```

```mermaid
xychart-beta
  title "api-read: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 16, 64]
  y-axis "p95 ms"
  line [590.1, 714.9, 880.2]
```

</details>

<details><summary><b>cache-hit</b>: GET /img/w_400,f_webp/<id> that is already in the transform cache (X-Cache: HIT)</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 61.4 | 13 ms | 44 ms | 54 ms | 69 ms | 0 % | 0.33 | 200: 1228 | 281.1 / 289 % | 251.6 MB | 8.7 % |
| 16 | 720 | 20 ms | 51 ms | 60 ms | 91 ms | 0 % | 3.86 | 200: 14392 | 283.5 / 287.4 % | 250.6 MB | 12.7 % |
| 64 | 1,836 | 34 ms | 59 ms | 70 ms | 120 ms | 0 % | 9.86 | 200: 36738 | 281 / 288 % | 251.6 MB | 24 % |

```mermaid
xychart-beta
  title "cache-hit: op/s by VUs"
  x-axis "VUs" [1, 16, 64]
  y-axis "op/s"
  bar [61.4, 719.6, 1836.3]
```

```mermaid
xychart-beta
  title "cache-hit: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 16, 64]
  y-axis "p95 ms"
  line [43.9, 50.6, 59.4]
```

</details>

## jobs-workers1

Servers: `http://127.0.0.1:4000`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **video-jobs** | 60 s | 8 VUs | 0.8 | 2.8 s | 48 per min | not reached (max 8 VUs) | 52.8 % / 211 MB |

<details><summary><b>video-jobs</b>: Video transcodes: each VU asks for a new w_<n>,f_mp4 of the 10 s 720p clip and waits until it is ready (202 -> 200); MEDIA_WORKERS decides how many run at once</summary>

60 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 0.7 | 1.6 s | 1.6 s | 1.6 s | 1.6 s | 0 % | 0.25 | 200: 42 | 46.3 / 179 % | 183.5 MB | 0.5 % |
| 2 | 0.8 | 2.4 s | 2.8 s | 2.8 s | 2.8 s | 0 % | 0.35 | 200: 47 | 40.5 / 181.8 % | 192.2 MB | 0.4 % |
| 4 | 0.8 | 5.2 s | 5.6 s | 5.7 s | 5.7 s | 0 % | 0.41 | 200: 46 | 43.3 / 188 % | 200.9 MB | 0.4 % |
| 8 | 0.7 | 11 s | 12 s | 12 s | 12 s | 0 % | 0.49 | 200: 43 | 52.8 / 196.8 % | 210.8 MB | 0.4 % |

```mermaid
xychart-beta
  title "video-jobs: op/s by VUs"
  x-axis "VUs" [1, 2, 4, 8]
  y-axis "op/s"
  bar [0.7, 0.8, 0.8, 0.7]
```

```mermaid
xychart-beta
  title "video-jobs: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 2, 4, 8]
  y-axis "p95 ms"
  line [1606.8, 2809.7, 5611.9, 11624.7]
```

</details>

## jobs-workers2

Servers: `http://127.0.0.1:4000`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **video-jobs** | 60 s | 8 VUs | 1.2 | 2.0 s | 72 per min | not reached (max 8 VUs) | 29.4 % / 372 MB |

<details><summary><b>video-jobs</b>: Video transcodes: each VU asks for a new w_<n>,f_mp4 of the 10 s 720p clip and waits until it is ready (202 -> 200); MEDIA_WORKERS decides how many run at once</summary>

60 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 0.8 | 1.2 s | 1.6 s | 1.6 s | 1.6 s | 0 % | 0.26 | 200: 48 | 30.3 / 168.8 % | 180.9 MB | 0.4 % |
| 2 | 1.2 | 1.6 s | 2.0 s | 2.0 s | 2.0 s | 0 % | 0.51 | 200: 70 | 68.4 / 248.8 % | 301.6 MB | 0.4 % |
| 4 | 1.1 | 3.6 s | 4.0 s | 4.1 s | 4.1 s | 0 % | 0.62 | 200: 64 | 68.4 / 249.8 % | 327.8 MB | 0.5 % |
| 8 | 1 | 8.0 s | 8.4 s | 8.4 s | 8.4 s | 0 % | 0.77 | 200: 60 | 29.4 / 280.4 % | 371.6 MB | 0.5 % |

```mermaid
xychart-beta
  title "video-jobs: op/s by VUs"
  x-axis "VUs" [1, 2, 4, 8]
  y-axis "op/s"
  bar [0.8, 1.2, 1.1, 1]
```

```mermaid
xychart-beta
  title "video-jobs: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 2, 4, 8]
  y-axis "p95 ms"
  line [1604.7, 2008.7, 4023.7, 8423.8]
```

</details>

## jobs-workers3

Servers: `http://127.0.0.1:4000`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **video-jobs** | 60 s | 8 VUs | 1.1 | 5.2 s | 66 per min | not reached (max 8 VUs) | 147 % / 531 MB |

<details><summary><b>video-jobs</b>: Video transcodes: each VU asks for a new w_<n>,f_mp4 of the 10 s 720p clip and waits until it is ready (202 -> 200); MEDIA_WORKERS decides how many run at once</summary>

60 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 0.7 | 1.2 s | 1.6 s | 1.6 s | 1.6 s | 0 % | 0.31 | 200: 44 | 43.4 / 180.8 % | 189.3 MB | 0.4 % |
| 2 | 1 | 2.0 s | 2.0 s | 2.0 s | 2.0 s | 0 % | 0.54 | 200: 62 | 87.8 / 267.2 % | 321.8 MB | 0.4 % |
| 4 | 1.1 | 3.2 s | 5.2 s | 5.6 s | 5.6 s | 0 % | 0.76 | 200: 64 | 124.6 / 296.7 % | 478 MB | 0.5 % |
| 8 | 1 | 8.8 s | 10 s | 10 s | 10 s | 0 % | 0.89 | 200: 57 | 146.7 / 297 % | 531.1 MB | 0.5 % |

```mermaid
xychart-beta
  title "video-jobs: op/s by VUs"
  x-axis "VUs" [1, 2, 4, 8]
  y-axis "op/s"
  bar [0.7, 1, 1.1, 1]
```

```mermaid
xychart-beta
  title "video-jobs: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 2, 4, 8]
  y-axis "p95 ms"
  line [1607.6, 2012.3, 5227.5, 10041.4]
```

</details>

## postgres-1server

Servers: `http://127.0.0.1:4000`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **api-read** | 200 ms | 512 VUs | 5,106 | 160 ms | 5,106 | not reached (max 1,024 VUs) | 157 % / 301 MB |
| **api-write** | 300 ms | 256 VUs | 1,163 | 142 ms | 1,163 | not reached (max 512 VUs) | 81.2 % / 291 MB |
| **cache-miss** | 1.0 s | 16 VUs | 81.7 | 78 ms | 82 | 32 VUs (5.1 % errors) | 277 % / 419 MB |
| **mixed-users** | 500 ms | 1,000 VUs | 916 | 181 ms | 1,000 (measured) | 8,000 VUs (p95 2668.3 ms) | 171 % / 533 MB |
| **upload-image** | 1.0 s | 64 VUs | 141 | 489 ms | 8,472 per min | not reached (max 256 VUs) | 221 % / 394 MB |

<details><summary><b>api-read</b>: API reads with the key: GET /api/v1/images/<id> and GET /api/v1/images?folder=loadtest&limit=20 (half each)</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 639 | 1.5 ms | 2.4 ms | 2.8 ms | 13 ms | 0 % | 4.07 | 200: 12770 | 39.8 / 42 % | 295.2 MB | 20.4 % |
| 4 | 2,553 | 1.5 ms | 2.5 ms | 3.1 ms | 80 ms | 0 % | 16.48 | 200: 51194 | 116.8 / 122.1 % | 295.2 MB | 42.2 % |
| 16 | 3,886 | 3.6 ms | 7.1 ms | 10 ms | 161 ms | 0 % | 24.98 | 200: 77719 | 140.6 / 150 % | 295.2 MB | 50.8 % |
| 64 | 4,349 | 12 ms | 26 ms | 39 ms | 514 ms | 0 % | 27.98 | 200: 87478 | 143.4 / 157.8 % | 295.2 MB | 56.9 % |
| 128 | 4,866 | 24 ms | 43 ms | 66 ms | 274 ms | 0 % | 31.26 | 200: 97328 | 148.9 / 160.4 % | 295.2 MB | 55.1 % |
| 256 | 4,967 | 47 ms | 79 ms | 264 ms | 425 ms | 0 % | 31.85 | 200: 99366 | 151.7 / 164.3 % | 295.2 MB | 56.7 % |
| 512 | 5,106 | 92 ms | 160 ms | 331 ms | 488 ms | 0 % | 32.83 | 200: 102141 | 155.2 / 167.7 % | 295.8 MB | 58.7 % |
| 1,024 | 5,124 | 186 ms | 405 ms | 520 ms | 770 ms | 0 % | 33.03 | 200: 102486 | 157.2 / 167.8 % | 300.7 MB | 65.3 % |

```mermaid
xychart-beta
  title "api-read: op/s by VUs"
  x-axis "VUs" [1, 4, 16, 64, 128, 256, 512, 1024]
  y-axis "op/s"
  bar [638.5, 2553.3, 3885.6, 4348.9, 4866.4, 4966.8, 5106.3, 5123.5]
```

```mermaid
xychart-beta
  title "api-read: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 4, 16, 64, 128, 256, 512, 1024]
  y-axis "p95 ms"
  line [2.4, 2.5, 7.1, 25.5, 42.9, 79.3, 159.9, 405]
```

</details>

<details><summary><b>api-write</b>: API writes: PATCH /api/v1/images/<id> (tags + context), one database write each</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 186 | 5.1 ms | 6.9 ms | 8.6 ms | 39 ms | 0 % | 0.12 | 200: 3713 | 27.5 / 29 % | 300.7 MB | 11.6 % |
| 4 | 889 | 4.3 ms | 6.6 ms | 7.9 ms | 38 ms | 0 % | 0.56 | 200: 17775 | 70 / 72 % | 300.7 MB | 24 % |
| 16 | 1,034 | 15 ms | 24 ms | 30 ms | 67 ms | 0 % | 0.65 | 200: 20690 | 81.6 / 85.2 % | 300.7 MB | 25.8 % |
| 64 | 1,155 | 56 ms | 75 ms | 85 ms | 131 ms | 0 % | 0.72 | 200: 23090 | 82.4 / 84.1 % | 291.1 MB | 26.6 % |
| 128 | 1,163 | 110 ms | 142 ms | 158 ms | 271 ms | 0 % | 0.73 | 200: 23257 | 81.6 / 85.1 % | 291.1 MB | 26.8 % |
| 256 | 1,156 | 220 ms | 262 ms | 293 ms | 486 ms | 0 % | 0.72 | 200: 23113 | 81.7 / 84.2 % | 291.1 MB | 27.3 % |
| 512 | 1,106 | 455 ms | 542 ms | 573 ms | 831 ms | 0 % | 0.69 | 200: 22120 | 81.2 / 84.1 % | 291.1 MB | 28.2 % |

```mermaid
xychart-beta
  title "api-write: op/s by VUs"
  x-axis "VUs" [1, 4, 16, 64, 128, 256, 512]
  y-axis "op/s"
  bar [185.7, 888.8, 1034.4, 1154.5, 1162.9, 1155.6, 1106]
```

```mermaid
xychart-beta
  title "api-write: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 4, 16, 64, 128, 256, 512]
  y-axis "p95 ms"
  line [6.9, 6.6, 24.4, 74.8, 141.8, 262.3, 542.3]
```

</details>

<details><summary><b>cache-miss</b>: GET /img/w_<new>,h_<new>,c_fill,f_webp/<id>: a new transformation every time (libvips render, then stored)</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 22.4 | 44 ms | 51 ms | 55 ms | 58 ms | 0 % | 0.07 | 200: 449 | 91.2 / 93.1 % | 303.5 MB | 2.8 % |
| 2 | 50 | 41 ms | 57 ms | 66 ms | 95 ms | 0 % | 0.17 | 200: 1001 | 176.3 / 185.6 % | 363.2 MB | 4.8 % |
| 4 | 81.7 | 47 ms | 78 ms | 89 ms | 108 ms | 0 % | 0.29 | 200: 1634 | 268 / 278.3 % | 410.3 MB | 6.9 % |
| 8 | 76.5 | 72 ms | 305 ms | 584 ms | 2.0 s | 0 % | 0.27 | 200: 1530 | 273 / 281.4 % | 415.1 MB | 4.8 % |
| 16 | 81.3 | 90 ms | 733 ms | 1.6 s | 2.1 s | 0.49 % | 0.29 | 200: 1617, 503: 8 | 274.1 / 285 % | 418.1 MB | 4.7 % |
| 32 | 77.4 | 123 ms | 2.0 s | 2.1 s | 2.1 s | 5.1 % | 0.26 | 200: 1469, 503: 79 | 277.3 / 284.7 % | 418.5 MB | 4.6 % |

```mermaid
xychart-beta
  title "cache-miss: op/s by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32]
  y-axis "op/s"
  bar [22.4, 50, 81.7, 76.5, 81.3, 77.4]
```

```mermaid
xychart-beta
  title "cache-miss: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32]
  y-axis "p95 ms"
  line [51, 57.4, 77.6, 305, 733.2, 2024.6]
```

</details>

<details><summary><b>mixed-users</b>: Real users (think 0.5-1.5 s): 80 % cached thumbnails, 8 % originals, 5 % new transforms, 4 % API reads, 2 % image uploads, 1 % HLS segments</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 10 | 9.9 | 3.7 ms | 10 ms | 33 ms | 35 ms | 0 % | 0.39 | 200: 193, 201: 5 | 2.3 / 6 % | 353.7 MB | 1.8 % |
| 50 | 50.2 | 3.1 ms | 25 ms | 30 ms | 46 ms | 0 % | 1.82 | 200: 988, 201: 15 | 11.1 / 17.9 % | 353.8 MB | 5.5 % |
| 100 | 99.2 | 2.6 ms | 26 ms | 35 ms | 49 ms | 0 % | 4.44 | 200: 1948, 201: 35 | 22.4 / 34 % | 367.2 MB | 8.5 % |
| 250 | 248 | 2.4 ms | 40 ms | 50 ms | 122 ms | 0 % | 11.68 | 200: 4863, 201: 102 | 68.6 / 102 % | 384.3 MB | 14.6 % |
| 500 | 495 | 2.4 ms | 54 ms | 80 ms | 219 ms | 0 % | 20.3 | 200: 9696, 201: 200 | 151.7 / 190.2 % | 406.1 MB | 22.8 % |
| 1,000 | 916 | 65 ms | 181 ms | 388 ms | 2.2 s | 0.1 % | 38.38 | 200: 17924, 201: 370, 503: 19 | 214.9 / 248 % | 410.9 MB | 35 % |
| 1,500 | 1,271 | 133 ms | 242 ms | 2.2 s | 2.4 s | 1.45 % | 53.58 | 200: 24530, 201: 537, 503: 370 | 224.7 / 245.1 % | 412.9 MB | 44 % |
| 2,000 | 1,584 | 187 ms | 472 ms | 2.2 s | 2.6 s | 2.7 % | 67.42 | 200: 30188, 201: 641, 503: 857 | 214.9 / 265.5 % | 421.7 MB | 45.4 % |
| 3,000 | 2,124 | 335 ms | 638 ms | 2.4 s | 2.7 s | 3.8 % | 88.6 | 200: 40152, 201: 799, 503: 1619 | 198.6 / 267.7 % | 434.1 MB | 45.4 % |
| 4,000 | 2,434 | 595 ms | 945 ms | 2.7 s | 3.2 s | 4.21 % | 102.79 | 200: 45662, 201: 972, 503: 2051 | 191.4 / 275 % | 442.9 MB | 51.2 % |
| 6,000 | 2,643 | 1.2 s | 1.8 s | 3.5 s | 4.1 s | 4.8 % | 114.4 | 200: 49238, 201: 1093, 503: 2535 | 178.1 / 276 % | 449.9 MB | 58 % |
| 8,000 | 2,858 | 2.0 s | 2.7 s | 4.4 s | 5.7 s | 4.6 % | 116.1 | 200: 53438, 201: 1084, 503: 2630 | 171.2 / 261 % | 533.2 MB | 63.3 % |

```mermaid
xychart-beta
  title "mixed-users: op/s by VUs"
  x-axis "VUs" [10, 50, 100, 250, 500, 1000, 1500, 2000, 3000, 4000, 6000, 8000]
  y-axis "op/s"
  bar [9.9, 50.2, 99.2, 248.2, 494.8, 915.7, 1271.3, 1584.4, 2123.8, 2434.1, 2643, 2857.6]
```

```mermaid
xychart-beta
  title "mixed-users: p95 latency (ms) by VUs"
  x-axis "VUs" [10, 50, 100, 250, 500, 1000, 1500, 2000, 3000, 4000, 6000, 8000]
  y-axis "p95 ms"
  line [10, 24.7, 26.2, 39.7, 54, 180.8, 242.4, 472.1, 637.8, 945.1, 1834.2, 2668.3]
```

</details>

<details><summary><b>upload-image</b>: POST /api/v1/upload: a 1920x1280 JPEG (~0.4 MB), metadata stripped, stored, indexed</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 42.9 | 23 ms | 27 ms | 29 ms | 86 ms | 0 % | 0.03 | 201: 857 | 71.4 / 74 % | 79.2 MB | 7.1 % |
| 2 | 76.5 | 25 ms | 31 ms | 34 ms | 117 ms | 0 % | 0.05 | 201: 1530 | 136.4 / 141.9 % | 84.2 MB | 9.5 % |
| 4 | 129 | 30 ms | 40 ms | 48 ms | 142 ms | 0 % | 0.08 | 201: 2573 | 212.1 / 217.4 % | 91.1 MB | 11.9 % |
| 8 | 138 | 57 ms | 71 ms | 109 ms | 164 ms | 0 % | 0.09 | 201: 2754 | 221.9 / 230.2 % | 96 MB | 11.2 % |
| 16 | 135 | 116 ms | 139 ms | 196 ms | 232 ms | 0 % | 0.09 | 201: 2702 | 221.7 / 230.8 % | 106.7 MB | 11.4 % |
| 32 | 138 | 229 ms | 259 ms | 286 ms | 312 ms | 0 % | 0.09 | 201: 2765 | 223.9 / 229 % | 125.7 MB | 11.8 % |
| 64 | 141 | 451 ms | 489 ms | 513 ms | 535 ms | 0 % | 0.09 | 201: 2824 | 225.5 / 231.2 % | 164.5 MB | 13.6 % |
| 128 | 139 | 901 ms | 1.0 s | 1.3 s | 1.3 s | 0 % | 0.09 | 201: 2784 | 220.8 / 232 % | 240.9 MB | 14.4 % |
| 256 | 142 | 1.8 s | 2.2 s | 2.2 s | 2.2 s | 0 % | 0.09 | 201: 2837 | 221.1 / 233.2 % | 393.7 MB | 18.1 % |

```mermaid
xychart-beta
  title "upload-image: op/s by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64, 128, 256]
  y-axis "op/s"
  bar [42.9, 76.5, 128.6, 137.7, 135.1, 138.3, 141.2, 139.2, 141.9]
```

```mermaid
xychart-beta
  title "upload-image: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64, 128, 256]
  y-axis "p95 ms"
  line [27.2, 30.7, 39.5, 71, 138.6, 259, 488.8, 1020.5, 2177.1]
```

</details>

## postgres-redis-2servers

Servers: `http://127.0.0.1:4000`, `http://127.0.0.1:4001`

| Scenario | Target p95 | Smooth up to | Best op/s (smooth) | p95 there | ≈ people | Broke at | Server CPU / RAM at the top step |
|---|---|---|---|---|---|---|---|
| **api-read** | 200 ms | 256 VUs | 4,853 | 102 ms | 4,853 | not reached (max 1,024 VUs) | 160 % / 384 MB |
| **api-write** | 300 ms | 128 VUs | 1,498 | 172 ms | 1,498 | not reached (max 512 VUs) | 102 % / 375 MB |
| **cache-miss** | 1.0 s | 16 VUs | 91.5 | 507 ms | 92 | 64 VUs (14.03 % errors) | 299 % / 612 MB |
| **mixed-users** | 500 ms | 1,500 VUs | 1,258 | 330 ms | 1,500 (measured) | not reached (max 8,000 VUs) | 208 % / 755 MB |
| **upload-image** | 1.0 s | 128 VUs | 206 | 53 ms | 12,366 per min | not reached (max 256 VUs) | 256 % / 495 MB |

<details><summary><b>api-read</b>: API reads with the key: GET /api/v1/images/<id> and GET /api/v1/images?folder=loadtest&limit=20 (half each)</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 482 | 1.9 ms | 3.2 ms | 4.1 ms | 33 ms | 0 % | 3.08 | 200: 9638 | 39.8 / 43 % | 388.6 MB | 17.9 % |
| 4 | 2,261 | 1.6 ms | 2.9 ms | 3.9 ms | 64 ms | 0 % | 14.61 | 200: 45313 | 120.5 / 128 % | 388.6 MB | 41.5 % |
| 16 | 3,431 | 3.9 ms | 9 ms | 13 ms | 582 ms | 0 % | 22.18 | 200: 68628 | 145 / 154 % | 378.5 MB | 46.8 % |
| 64 | 4,268 | 13 ms | 31 ms | 46 ms | 224 ms | 0 % | 27.4 | 200: 85563 | 151.9 / 163.7 % | 378.5 MB | 49.4 % |
| 128 | 4,780 | 23 ms | 52 ms | 83 ms | 282 ms | 0 % | 30.58 | 200: 95610 | 154.4 / 168 % | 378.5 MB | 49.2 % |
| 256 | 4,853 | 46 ms | 102 ms | 251 ms | 365 ms | 0 % | 31.43 | 200: 97056 | 156.8 / 168.8 % | 378.5 MB | 53.2 % |
| 512 | 5,087 | 90 ms | 201 ms | 358 ms | 586 ms | 0 % | 32.84 | 200: 101738 | 158 / 170.8 % | 379.4 MB | 56.3 % |
| 1,024 | 5,198 | 175 ms | 409 ms | 545 ms | 1.0 s | 0 % | 33.62 | 200: 104237 | 159.5 / 171.3 % | 383.7 MB | 63.9 % |

```mermaid
xychart-beta
  title "api-read: op/s by VUs"
  x-axis "VUs" [1, 4, 16, 64, 128, 256, 512, 1024]
  y-axis "op/s"
  bar [481.9, 2260.7, 3431.4, 4267.5, 4780.3, 4852.8, 5087.2, 5197.6]
```

```mermaid
xychart-beta
  title "api-read: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 4, 16, 64, 128, 256, 512, 1024]
  y-axis "p95 ms"
  line [3.2, 2.9, 9, 31, 51.7, 102.4, 201.2, 409.4]
```

</details>

<details><summary><b>api-write</b>: API writes: PATCH /api/v1/images/<id> (tags + context), one database write each</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 274 | 3.5 ms | 4.6 ms | 5.8 ms | 32 ms | 0 % | 0.17 | 200: 5484 | 31.8 / 34 % | 383.7 MB | 11.6 % |
| 4 | 1,110 | 3.4 ms | 5.2 ms | 6.2 ms | 17 ms | 0 % | 0.7 | 200: 22195 | 84.5 / 88 % | 383.7 MB | 23.7 % |
| 16 | 1,458 | 10 ms | 20 ms | 25 ms | 43 ms | 0 % | 0.91 | 200: 29151 | 104.1 / 108.1 % | 375 MB | 26.7 % |
| 64 | 1,464 | 40 ms | 92 ms | 106 ms | 151 ms | 0 % | 0.92 | 200: 29286 | 103 / 104.2 % | 375 MB | 27.5 % |
| 128 | 1,498 | 84 ms | 172 ms | 190 ms | 306 ms | 0 % | 0.94 | 200: 29965 | 103 / 105.8 % | 375 MB | 28 % |
| 256 | 1,489 | 100 ms | 352 ms | 381 ms | 888 ms | 0 % | 0.93 | 200: 29787 | 103.8 / 106.1 % | 375 MB | 28.7 % |
| 512 | 1,447 | 348 ms | 656 ms | 713 ms | 1.5 s | 0 % | 0.91 | 200: 28954 | 102.2 / 104.7 % | 375 MB | 30.7 % |

```mermaid
xychart-beta
  title "api-write: op/s by VUs"
  x-axis "VUs" [1, 4, 16, 64, 128, 256, 512]
  y-axis "op/s"
  bar [274.2, 1109.6, 1457.5, 1464.3, 1498.3, 1489.3, 1447.1]
```

```mermaid
xychart-beta
  title "api-write: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 4, 16, 64, 128, 256, 512]
  y-axis "p95 ms"
  line [4.6, 5.2, 19.6, 91.6, 172.4, 351.6, 655.6]
```

</details>

<details><summary><b>cache-miss</b>: GET /img/w_<new>,h_<new>,c_fill,f_webp/<id>: a new transformation every time (libvips render, then stored)</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 26.7 | 38 ms | 44 ms | 48 ms | 55 ms | 0 % | 0.11 | 200: 534 | 91 / 94.2 % | 375.2 MB | 3 % |
| 2 | 54 | 38 ms | 52 ms | 55 ms | 59 ms | 0 % | 0.22 | 200: 1081 | 181.4 / 188.8 % | 422.7 MB | 3.9 % |
| 4 | 85 | 48 ms | 74 ms | 84 ms | 102 ms | 0 % | 0.35 | 200: 1701 | 276.1 / 285 % | 524.8 MB | 5.8 % |
| 8 | 83.3 | 98 ms | 145 ms | 170 ms | 206 ms | 0 % | 0.34 | 200: 1666 | 296.4 / 300 % | 593.2 MB | 4.3 % |
| 16 | 91.5 | 116 ms | 507 ms | 1.2 s | 2.1 s | 0.16 % | 0.37 | 200: 1828, 503: 3 | 297.9 / 301 % | 608 MB | 4.3 % |
| 32 | 91.2 | 165 ms | 1.5 s | 2.1 s | 2.2 s | 2.47 % | 0.36 | 200: 1779, 503: 45 | 298.3 / 302 % | 610.7 MB | 4.4 % |
| 64 | 97.3 | 257 ms | 2.1 s | 2.1 s | 2.2 s | 14.03 % | 0.37 | 200: 1673, 503: 273 | 298.7 / 301 % | 611.8 MB | 4.6 % |

```mermaid
xychart-beta
  title "cache-miss: op/s by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64]
  y-axis "op/s"
  bar [26.7, 54, 85, 83.3, 91.5, 91.2, 97.3]
```

```mermaid
xychart-beta
  title "cache-miss: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64]
  y-axis "p95 ms"
  line [44.2, 51.6, 74.2, 145.3, 507.4, 1517.2, 2087.3]
```

</details>

<details><summary><b>mixed-users</b>: Real users (think 0.5-1.5 s): 80 % cached thumbnails, 8 % originals, 5 % new transforms, 4 % API reads, 2 % image uploads, 1 % HLS segments</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 10 | 9.9 | 3.5 ms | 23 ms | 44 ms | 46 ms | 0 % | 0.54 | 200: 191, 201: 6 | 3.1 / 7 % | 513.6 MB | 1.7 % |
| 50 | 49.8 | 3.1 ms | 37 ms | 43 ms | 46 ms | 0 % | 2.39 | 200: 978, 201: 18 | 14.4 / 24 % | 505.7 MB | 5.3 % |
| 100 | 99 | 2.7 ms | 40 ms | 46 ms | 57 ms | 0 % | 4.44 | 200: 1956, 201: 25 | 33.8 / 53.9 % | 510.2 MB | 8.1 % |
| 250 | 247 | 2.2 ms | 41 ms | 51 ms | 71 ms | 0 % | 10.41 | 200: 4840, 201: 101 | 71.3 / 115.8 % | 533.6 MB | 11 % |
| 500 | 499 | 2.1 ms | 26 ms | 57 ms | 151 ms | 0 % | 21.8 | 200: 9778, 201: 197 | 115.4 / 196.4 % | 565.6 MB | 21.9 % |
| 1,000 | 970 | 9.2 ms | 122 ms | 205 ms | 744 ms | 0 % | 41.01 | 200: 19014, 201: 385 | 220.6 / 278 % | 599.8 MB | 33.9 % |
| 1,500 | 1,258 | 171 ms | 330 ms | 1.2 s | 2.5 s | 0.42 % | 53.09 | 200: 24573, 201: 481, 503: 106 | 253.9 / 273.4 % | 612.5 MB | 43.8 % |
| 2,000 | 1,527 | 257 ms | 479 ms | 2.3 s | 2.6 s | 1.83 % | 63.17 | 200: 29363, 201: 618, 503: 558 | 253.9 / 290.9 % | 623.1 MB | 45.3 % |
| 3,000 | 2,027 | 410 ms | 714 ms | 2.5 s | 2.9 s | 3.25 % | 86.91 | 200: 38406, 201: 813, 503: 1317 | 237.5 / 294.3 % | 624.3 MB | 45.7 % |
| 4,000 | 2,377 | 644 ms | 1.0 s | 2.8 s | 3.3 s | 3.95 % | 100.97 | 200: 44706, 201: 956, 503: 1879 | 225.4 / 291.4 % | 637.2 MB | 50.8 % |
| 6,000 | 2,741 | 1.1 s | 1.8 s | 3.4 s | 3.8 s | 4.24 % | 117.65 | 200: 51432, 201: 1101, 503: 2327 | 211.8 / 297.6 % | 660.8 MB | 60 % |
| 8,000 | 2,913 | 1.7 s | 2.5 s | 4.1 s | 5.2 s | 4.63 % | 121.39 | 200: 54507, 201: 1109, 503: 2703 | 207.6 / 298.4 % | 755.1 MB | 66.6 % |

```mermaid
xychart-beta
  title "mixed-users: op/s by VUs"
  x-axis "VUs" [10, 50, 100, 250, 500, 1000, 1500, 2000, 3000, 4000, 6000, 8000]
  y-axis "op/s"
  bar [9.9, 49.8, 99, 247.1, 498.8, 970, 1258, 1527, 2026.8, 2376.9, 2741.1, 2913.2]
```

```mermaid
xychart-beta
  title "mixed-users: p95 latency (ms) by VUs"
  x-axis "VUs" [10, 50, 100, 250, 500, 1000, 1500, 2000, 3000, 4000, 6000, 8000]
  y-axis "p95 ms"
  line [22.8, 37.4, 39.8, 41.1, 25.7, 122.1, 330.3, 478.9, 714.1, 1024.4, 1842.5, 2474.6]
```

</details>

<details><summary><b>upload-image</b>: POST /api/v1/upload: a 1920x1280 JPEG (~0.4 MB), metadata stripped, stored, indexed</summary>

20 s per step. op = one operation (for tus-upload: one whole 16 MB file; for video-jobs: one finished transcode).

| VUs | op/s | p50 | p95 | p99 | max | errors | MB/s | answers | server CPU avg / max | RAM max | load tool CPU |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 56.3 | 17 ms | 20 ms | 22 ms | 31 ms | 0 % | 0.04 | 201: 1126 | 75.8 / 79 % | 157.2 MB | 7.4 % |
| 2 | 121 | 16 ms | 20 ms | 22 ms | 61 ms | 0 % | 0.08 | 201: 2414 | 150.8 / 153 % | 161 MB | 11.4 % |
| 4 | 180 | 21 ms | 30 ms | 53 ms | 95 ms | 0 % | 0.12 | 201: 3607 | 224.5 / 235.8 % | 172.7 MB | 11.9 % |
| 8 | 206 | 37 ms | 53 ms | 72 ms | 168 ms | 0 % | 0.13 | 201: 4122 | 260.3 / 268.3 % | 183.4 MB | 12.5 % |
| 16 | 204 | 77 ms | 114 ms | 139 ms | 414 ms | 0 % | 0.13 | 201: 4071 | 261.9 / 272.3 % | 199.1 MB | 12.8 % |
| 32 | 201 | 154 ms | 269 ms | 320 ms | 470 ms | 0 % | 0.13 | 201: 4026 | 264.1 / 273.5 % | 222.5 MB | 14.3 % |
| 64 | 200 | 319 ms | 432 ms | 550 ms | 635 ms | 0 % | 0.13 | 201: 3996 | 258.3 / 269.3 % | 265.3 MB | 15.8 % |
| 128 | 202 | 637 ms | 736 ms | 939 ms | 990 ms | 0 % | 0.13 | 201: 4039 | 259.7 / 268.5 % | 334.7 MB | 17.7 % |
| 256 | 199 | 1.3 s | 1.5 s | 1.5 s | 1.6 s | 0 % | 0.13 | 201: 3988 | 256.3 / 270 % | 494.7 MB | 22 % |

```mermaid
xychart-beta
  title "upload-image: op/s by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64, 128, 256]
  y-axis "op/s"
  bar [56.3, 120.7, 180.4, 206.1, 203.5, 201.3, 199.8, 202, 199.4]
```

```mermaid
xychart-beta
  title "upload-image: p95 latency (ms) by VUs"
  x-axis "VUs" [1, 2, 4, 8, 16, 32, 64, 128, 256]
  y-axis "p95 ms"
  line [19.5, 19.5, 29.6, 53.4, 114.2, 269, 431.7, 735.5, 1454.5]
```

</details>

## limits

Rate limits (defaults: 60 uploads, 600 API calls per IP per 15 min): 70 uploads sent, the first **429** came at upload **#61** ({"201":60,"429":10}). Resumable upload sessions created after that: {"201":20}.

