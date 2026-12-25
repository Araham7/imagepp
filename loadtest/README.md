# Load testing imagepp

`loadtest/` holds a load test for every part of imagepp: image delivery, the transform cache,
uploads, the API, signed URLs, the Media Library widget, video Range requests, HLS viewers, video
jobs, resumable (tus) uploads, a mix of real users, the rate limits, and PostgreSQL + Redis with two
servers. Each scenario starts with 1 virtual user and goes up until imagepp breaks.

Results of the first runs (a 4-core cloud computer, imagepp 0.24.1 and 0.25.0), with the problems they found: [RESULTS.md](RESULTS.md).

| File | What it is |
|---|---|
| `imagepp-load.mjs` | the load tool: Node.js 18+, no npm packages. `node loadtest/imagepp-load.mjs list` shows the scenarios |
| `hard.sh` | 0.27.0: the ~20-minute hard test: every feature once at a heavy load on one server that runs the whole time, 60 s idle (memory), the rate limits |
| `run-all.sh` | the whole test with one command: starts its own imagepp in a temp folder, runs every round, writes the report |
| `make-fixtures.sh` | makes the test files (a 1920x1280 JPEG, a 10 s 720p MP4, a 16 MB MP4) with ffmpeg |
| `report.mjs` | JSON results → `REPORT.md` (tables + Mermaid charts) |
| `RESULTS.md` | the summary of the December 25 runs: numbers, 0.24.1 vs 0.25.0, bugs fixed, and the 0.27.0 hard test |
| `results/<run>/` | `REPORT.md`, `console.log` and `raw/<round>/<scenario>.json` of one run |

```mermaid
flowchart LR
    A[run-all.sh] --> B[make-fixtures.sh]
    A --> C[imagepp in a temp folder<br/>cores 0-2]
    A --> D[imagepp-load.mjs<br/>core 3]
    D -- "1, 2, 4 ... VUs<br/>until it breaks" --> C
    D --> E[raw/*.json]
    E --> F[report.mjs] --> G[REPORT.md]
```

## Run it on the Oracle Always Free VM (Ampere A1, 4 cores, 24 GB)

The numbers in the README should come from the machine that serves the images, so run this there.
It uses its own data folder in `/tmp` and its own port 4000: if your real imagepp (Docker) listens
on 4000, stop it for the test (`cd /opt/imagepp && sudo docker compose stop imagepp`) or give the test
another machine. It takes about 2 hours, 10 minutes with `--quick`.

```bash
# 1. build tools and libraries (once): the apt + Express++ / vipspp / bullmqpp steps in CONTRIBUTING.md
sudo apt install -y nodejs postgresql redis-server   # Node 18+ is enough; PostgreSQL + Redis only for round 4

# 2. a Release build (the default build type is Debug, which is much slower)
git clone https://github.com/Araham7/imagepp && cd imagepp
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release && cmake --build build-release -j"$(nproc)"

# 3. the test: SQLite rounds only ...
loadtest/run-all.sh --bin build-release/imagepp

# ... or with the PostgreSQL + Redis rounds (a database just for the test: it is emptied)
sudo -u postgres psql -c "CREATE USER imagepp PASSWORD 'imagepp' SUPERUSER;"
sudo -u postgres createdb -O imagepp loadtest
loadtest/run-all.sh --bin build-release/imagepp \
    --pg postgres://imagepp:imagepp@127.0.0.1:5432/loadtest --redis redis://127.0.0.1:6379/0
```

The report is written to `loadtest/results/<hostname>-<date>/REPORT.md`. While it runs,
`progress.txt` and `live.json` in that folder show the round, the VUs and the last 5 seconds
(req/s, p50 / p95 / p99, errors, server CPU and RAM):

```bash
watch -n 5 'cat loadtest/results/*/progress.txt; cat loadtest/results/*/live.json'
```

Options: `--quick` (8 s steps, fewer scenarios), `--duration 30` (seconds per step), `--only
"cache-hit,upload-image"`, `--server-cores 0-2 --loader-cores 3` (taskset CPU lists; `""` = no pinning).

## What the numbers mean

- **VUs** in most scenarios are clients that send the next request as soon as the answer
  arrives: 8 VUs can be thousands of requests per second. They measure the most the server can do.
- **mixed-users** and **hls-viewers** pause like people (0.5–1.5 s between clicks; one video
  segment per segment length), so their VUs are about the number of people using it at once.
- **Smooth** = the highest step with p95 under the scenario's target and under 1 % errors.
  **Broke at** = more than 5 % errors or p95 over 5 × the target; the scenario stops there.
- The load tool runs on the same machine (one core). When its own CPU is near 100 % (the
  report says "tool limit"), imagepp could do more than the number shown.
- Over localhost there is no network limit. On a real server the network often ends first: check
  the MB/s column against your VM's bandwidth.
- The rate limits are raised for the test (`API_RATE_LIMIT` / `UPLOAD_RATE_LIMIT`), except in the
  `limits` round, which checks that the default limits give 429 at the right count.

One scenario on its own, against a server you started yourself:

```bash
node loadtest/imagepp-load.mjs cache-miss --base http://127.0.0.1:4000 --key "$API_KEY" \
    --steps 1,4,16 --duration 20 --pids "$(pgrep -f build-release/imagepp)"
# does one kind of traffic slow down another? (e.g. renders slowing cached thumbnails)
node loadtest/imagepp-load.mjs cache-hit --background cache-miss:8 --base http://127.0.0.1:4000 --key "$API_KEY"
```

It uploads into the folder `loadtest/` and creates apps named `loadtest-…`: use a test server,
not the one with your real images.
