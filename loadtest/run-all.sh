#!/usr/bin/env bash
# The whole imagepp load test with one command. Starts its own imagepp server(s) in a temp
# folder (never touches your real data), runs every scenario from 1 virtual user up to the point
# where the server breaks, and writes JSON results + a Markdown report.
#
#   loadtest/run-all.sh [--bin build/imagepp] [--out loadtest/results/<name>] [--duration 20]
#                       [--server-cores 0-2] [--loader-cores 3] [--pg postgres://u:p@host/db] [--redis redis://host:6379/0]
#                       [--only "cache-hit,upload-image"] [--quick]
#
# --server-cores / --loader-cores: taskset CPU lists, so the load tool does not take CPU from the
#   server. On a 4-core machine the default is server 0-2, load tool 3. Empty ("") = no pinning.
# --pg: also run the PostgreSQL rounds (one server, then two servers; with --redis the two servers
#   share the job queue and the cluster bus in Redis). The database is emptied: use a test database.
# --quick: 8 s per step and fewer scenarios (a check that everything works, ~10 minutes).
set -Eeuo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
LT=$ROOT/loadtest
BIN=$ROOT/build/imagepp
OUT=""
DURATION=20
NPROC=$(nproc)
if [ "$NPROC" -ge 4 ]; then SERVER_CORES="0-$((NPROC - 2))"; LOADER_CORES="$((NPROC - 1))"; else SERVER_CORES=""; LOADER_CORES=""; fi
PG=""
REDIS=""
ONLY=""
QUICK=0
while [ $# -gt 0 ]; do
    case "$1" in
        --bin) BIN=$2; shift 2 ;;
        --out) OUT=$2; shift 2 ;;
        --duration) DURATION=$2; shift 2 ;;
        --server-cores) SERVER_CORES=$2; shift 2 ;;
        --loader-cores) LOADER_CORES=$2; shift 2 ;;
        --pg) PG=$2; shift 2 ;;
        --redis) REDIS=$2; shift 2 ;;
        --only) ONLY=$2; shift 2 ;;
        --quick) QUICK=1; DURATION=8; shift ;;
        *) echo "unknown option $1"; exit 2 ;;
    esac
done
BIN=$(realpath "$BIN")
[ -x "$BIN" ] || { echo "no imagepp binary at $BIN (build it: cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j)"; exit 1; }
command -v node >/dev/null || { echo "needs Node.js 18+"; exit 1; }
[ -n "$OUT" ] || OUT=$LT/results/$(hostname -s)-$(date -u +%Y%m%d-%H%M)
mkdir -p "$OUT/raw"
OUT=$(realpath "$OUT")
"$LT/make-fixtures.sh" >/dev/null
WORK=$(mktemp -d /tmp/imagepp-load.XXXXXX)
PIDS=()
LIVE=$OUT/live.json
PROGRESS=$OUT/progress.txt
pin() { local c=$1; shift; if [ -n "$c" ] && command -v taskset >/dev/null; then taskset -c "$c" "$@"; else "$@"; fi; }
stop_servers() {
    for p in "${PIDS[@]:-}"; do [ -n "$p" ] && kill "$p" 2>/dev/null || true; done
    for p in "${PIDS[@]:-}"; do [ -n "$p" ] && wait "$p" 2>/dev/null || true; done
    PIDS=()
}
cleanup() { stop_servers; rm -rf "$WORK"; }
trap cleanup EXIT
KEY=$(openssl rand -hex 32)
SECRET=$(openssl rand -hex 32)

# start_server <name> <port> [ENV=value ...]: a fresh data folder per round (or a shared one: SHARED=dir)
start_server() {
    local name=$1 port=$2; shift 2
    local d=$WORK/$name
    mkdir -p "$d"
    local data=${SHARED:-$d}
    (cd "$d" && exec env NODE_ENV=production API_KEY="$KEY" MASTER_SECRET="$SECRET" PORT="$port" HOST=127.0.0.1 \
        STORAGE_ROOT="$data/storage" DB_PATH="$data/imagepp.db" TMP_DIR="$d/tmp" UPLOAD_SESSIONS_DIR="$data/uploads" \
        ADMIN_DIR="$ROOT/admin" EMBED_ORIGINS=https://shop.example.com \
        API_RATE_LIMIT="${API_RATE_LIMIT:-100000000}" UPLOAD_RATE_LIMIT="${UPLOAD_RATE_LIMIT:-100000000}" \
        "$@" taskset -c "${SERVER_CORES:-0-$((NPROC - 1))}" "$BIN" >> "$d/log" 2>&1) &
    PIDS+=($!)
    for _ in $(seq 1 120); do curl -fs "http://127.0.0.1:$port/health" >/dev/null 2>&1 && return 0; sleep 0.25; done
    echo "server $name did not start:"; tail -20 "$d/log"; exit 1
}
server_pids() { (IFS=,; echo "${PIDS[*]}"); }

TOTAL=0; DONE=0
progress() { echo "$(( DONE * 100 / (TOTAL > 0 ? TOTAL : 1) ))% $*" > "$PROGRESS"; echo "[$(date -u +%H:%M:%S)] $(cat "$PROGRESS")"; }
want() { [ -z "$ONLY" ] || [[ ",$ONLY," == *",$1,"* ]]; }
# load <round> <bases> <scenario> [extra loader options]
load() {
    local round=$1 bases=$2 sc=$3; shift 3
    want "$sc" || return 0
    progress "$round: $sc"
    mkdir -p "$OUT/raw/$round"
    pin "$LOADER_CORES" node "$LT/imagepp-load.mjs" "$sc" --base "$bases" --key "$KEY" --pids "$(server_pids)" \
        --duration "$DURATION" --out "$OUT/raw/$round" --live "$LIVE" --label "$round" \
        --server-cores "${SERVER_CORES:-all}" --loader-cores "${LOADER_CORES:-shared}" "$@" 2>&1 | grep --line-buffered -v '^\[\|^ *[{}"]\|^\]' | tee -a "$OUT/console.log" || true
    DONE=$((DONE + 1))
}

if [ "$QUICK" = 1 ]; then
    MAIN=(health cache-hit cache-miss upload-image api-read range hls-viewers tus-upload mixed-users)
else
    MAIN=(health original cache-hit cache-miss upload-image upload-same-file api-read api-write signed-url embed-token range hls-viewers upload-video tus-upload mixed-users)
fi
JOB_WORKERS=(1 2 3)
[ "$QUICK" = 1 ] && JOB_WORKERS=(1)
PGSC=(upload-image api-read api-write cache-miss mixed-users)
TOTAL=$(( ${#MAIN[@]} + ${#JOB_WORKERS[@]} + 4 ))
[ -n "$PG" ] && TOTAL=$(( TOTAL + 2 * ${#PGSC[@]} ))
echo "imagepp load test -> $OUT ($(nproc) cores, $(free -g | awk '/Mem:/{print $2}') GB RAM; server cores: ${SERVER_CORES:-all}, load tool: ${LOADER_CORES:-shared})"

# ---- round 1: one server, SQLite + local disk (the default setup)
# a restart before each scenario (same data folder): the memory numbers belong to that scenario alone
# (0.24.0 leaks ~5 KB per /img answer: without restarts one scenario's memory piles onto the next)
for sc in "${MAIN[@]}"; do
    want "$sc" || continue
    start_server sqlite 4000
    load sqlite http://127.0.0.1:4000 "$sc"
    stop_servers
done
start_server sqlite 4000
# a long run at a steady load: does memory keep growing?
if want soak; then
    progress "sqlite: soak (10 min of mixed users)"
    SOAK_SEC=600; [ "$QUICK" = 1 ] && SOAK_SEC=60
    pin "$LOADER_CORES" node "$LT/imagepp-load.mjs" mixed-users --base http://127.0.0.1:4000 --key "$KEY" --pids "$(server_pids)" \
        --steps "${SOAK_VUS:-1000}" --duration "$SOAK_SEC" --out "$OUT/raw/soak" --live "$LIVE" --label soak 2>&1 | grep --line-buffered -v '^\[\|^ *[{}"]\|^\]' | tee -a "$OUT/console.log" || true
fi
DONE=$((DONE + 1))
# does heavy work slow down light requests? the light scenario alone is above; here with heavy traffic beside it
if want interference; then
    load interference http://127.0.0.1:4000 cache-hit --steps 1,16,64 --background cache-miss:16
    load interference http://127.0.0.1:4000 api-read --steps 1,16,64 --background upload-video:8
    DONE=$((DONE - 1))
fi
DONE=$((DONE + 1))
stop_servers

# ---- round 2: video jobs with 1, 2, 3 at once (MEDIA_WORKERS)
for w in "${JOB_WORKERS[@]}"; do
    start_server "jobs$w" 4000 MEDIA_WORKERS="$w"
    load "jobs-workers$w" http://127.0.0.1:4000 video-jobs --steps 1,2,4,8 --duration 60
    stop_servers
done

# ---- round 3: the rate limits with their default values
if want rate-limits; then
    API_RATE_LIMIT=600 UPLOAD_RATE_LIMIT=60 start_server limits 4000
    load limits http://127.0.0.1:4000 rate-limits
    stop_servers
else DONE=$((DONE + 1)); fi

# ---- round 4: PostgreSQL (one server), then two servers on PostgreSQL (+ Redis)
if [ -n "$PG" ]; then
    reset_pg() { psql "$PG" -q -c "DROP SCHEMA public CASCADE; CREATE SCHEMA public;" >/dev/null; }
    reset_pg
    start_server pg1 4000 METADATA_DRIVER=postgres DATABASE_URL="$PG"
    for sc in "${PGSC[@]}"; do load postgres-1server http://127.0.0.1:4000 "$sc"; done
    stop_servers
    reset_pg
    [ -n "$REDIS" ] && redis-cli -u "$REDIS" FLUSHDB >/dev/null 2>&1 || true
    EXTRA=(METADATA_DRIVER=postgres DATABASE_URL="$PG")
    [ -n "$REDIS" ] && EXTRA+=(REDIS_URL="$REDIS" CLUSTER_BUS=redis)
    mkdir -p "$WORK/shared"
    SHARED=$WORK/shared start_server pgA 4000 "${EXTRA[@]}"
    SHARED=$WORK/shared start_server pgB 4001 "${EXTRA[@]}"
    R=postgres-2servers; [ -n "$REDIS" ] && R=postgres-redis-2servers
    for sc in "${PGSC[@]}"; do load "$R" http://127.0.0.1:4000,http://127.0.0.1:4001 "$sc"; done
    stop_servers
fi

DONE=$TOTAL; progress "report"
for d in "$WORK"/*/; do n=$(basename "$d"); [ -f "$d/log" ] && grep --line-buffered -v '^127.0.0.1 - -' "$d/log" | tail -200 > "$OUT/raw/server-$n.log" || true; done
node "$LT/report.mjs" "$OUT" > "$OUT/REPORT.md"
echo "done: $OUT/REPORT.md"
