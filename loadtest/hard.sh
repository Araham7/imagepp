#!/usr/bin/env bash
# The ~20-minute hard test (0.27.0): every feature once at a heavy load, all on ONE server that runs
# the whole time (memory and errors add up as they would in production), then 60 s idle (does the
# memory go back?), then the rate limits with their default values on a second server.
#   loadtest/hard.sh --bin build-release/imagepp [--out dir]
# imagepp gets cores 0..n-2, the load tool the last core (as in run-all.sh). Report: <out>/REPORT.md
set -u
LT=$(cd "$(dirname "$0")" && pwd)
BIN=""; OUT=""
while [ $# -gt 0 ]; do
    case $1 in
        --bin) BIN=$2; shift 2 ;;
        --out) OUT=$2; shift 2 ;;
        *) echo "unknown option $1"; exit 1 ;;
    esac
done
[ -x "$BIN" ] || { echo "usage: loadtest/hard.sh --bin path/to/imagepp (a Release build)"; exit 1; }
BIN=$(realpath "$BIN")
NPROC=$(nproc)
SERVER_CORES=0-$((NPROC - 2)); TOOL_CORE=$((NPROC - 1))
[ -n "$OUT" ] || OUT=$LT/results/$(hostname -s)-hard-$(date -u +%Y%m%d-%H%M)
mkdir -p "$OUT/raw"; OUT=$(realpath "$OUT")
"$LT/make-fixtures.sh" > /dev/null
WORK=$(mktemp -d /tmp/imagepp-hard.XXXXXX)
KEY=$(openssl rand -hex 32)
trap '[ -n "${P:-}" ] && kill $P 2>/dev/null; rm -rf "$WORK"' EXIT
start() {  # start <port> [ENV=value ...]
    local port=$1; shift
    local d=$WORK/$port; mkdir -p "$d"
    (cd "$d" && exec env NODE_ENV=production API_KEY="$KEY" MASTER_SECRET="$(openssl rand -hex 32)" PORT="$port" HOST=127.0.0.1 \
        STORAGE_ROOT="$d/storage" DB_PATH="$d/imagepp.db" TMP_DIR="$d/tmp" UPLOAD_SESSIONS_DIR="$d/uploads" ADMIN_DIR="$LT/../admin" \
        EMBED_ORIGINS=https://shop.example.com API_RATE_LIMIT="${API_RATE_LIMIT:-100000000}" UPLOAD_RATE_LIMIT="${UPLOAD_RATE_LIMIT:-100000000}" \
        "$@" taskset -c "$SERVER_CORES" "$BIN" >> "$d/log" 2>&1) &
    for _ in $(seq 1 120); do curl -fs "http://127.0.0.1:$port/health" >/dev/null 2>&1 && break; sleep 0.25; done
    P=$(pgrep -n -f "^$BIN")
}
start 4700 MEDIA_WORKERS=2
( while kill -0 $P 2>/dev/null; do echo "$(date +%s) $(awk '/VmRSS/{print $2}' /proc/$P/status) $(ps -o %cpu= -p $P)"; sleep 2; done > "$OUT/rss.log" ) &
run() {  # run <name> <scenario> <VUs> <seconds> [extra loader options]
    local n=$1 sc=$2 v=$3 d=$4; shift 4
    echo "[$(date -u +%H:%M:%S)] $n: $sc, $v VUs, ${d} s" | tee -a "$OUT/console.log" > "$OUT/progress.txt"
    taskset -c "$TOOL_CORE" node "$LT/imagepp-load.mjs" "$sc" --base http://127.0.0.1:4700 --key "$KEY" --pids "$P" --steps "$v" --duration "$d" \
        --warmup 2 --stop-errors 100 --stop-p95 999999 --out "$OUT/raw/$n" --live "$OUT/live.json" --label "$n" "$@" 2>&1 \
        | grep --line-buffered "VUs" | tee -a "$OUT/console.log"
}
run cache-hit cache-hit 512 40
run original original 256 30
run cache-miss cache-miss 16 40
run upload-image upload-image 32 40
run upload-same-file upload-same-file 32 40
run api-read api-read 64 40
run api-write api-write 64 30
run signed-url signed-url 128 30
run embed-token embed-token 32 20
run range range 128 30
run hls-viewers hls-viewers 2000 40
run upload-video upload-video 16 40
run tus-upload tus-upload 32 60
run video-jobs video-jobs 8 60
run interference cache-hit 64 40 --background cache-miss:16
run mixed-3000 mixed-users 3000 120
run mixed-6000 mixed-users 6000 60
echo "[$(date -u +%H:%M:%S)] idle 60 s (memory after the overload)" | tee -a "$OUT/console.log" > "$OUT/progress.txt"
sleep 60
echo "idle RSS $(awk '/VmRSS/{print $2}' /proc/$P/status) kB, peak $(awk '{if($2>m)m=$2} END{print m}' "$OUT/rss.log") kB" | tee -a "$OUT/console.log"
echo "server answers with status 500: $(grep -c '\[31m500\| 500 ' "$WORK/4700/log")" | tee -a "$OUT/console.log"
kill $P; sleep 2
API_RATE_LIMIT=600 UPLOAD_RATE_LIMIT=60 start 4701
echo "[$(date -u +%H:%M:%S)] rate-limits" | tee -a "$OUT/console.log" > "$OUT/progress.txt"
taskset -c "$TOOL_CORE" node "$LT/imagepp-load.mjs" rate-limits --base http://127.0.0.1:4701 --key "$KEY" --out "$OUT/raw/rate-limits" 2>&1 \
    | grep "429" | tee -a "$OUT/console.log"
kill $P; P=""
node "$LT/report.mjs" "$OUT" > "$OUT/REPORT.md"
echo "[$(date -u +%H:%M:%S)] done: $OUT/REPORT.md" | tee -a "$OUT/console.log" > "$OUT/progress.txt"
