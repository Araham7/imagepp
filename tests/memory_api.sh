#!/usr/bin/env bash
# 0.24.1: memory stays flat under many /img answers (0.24.0 kept ~5 KB of every answer for good:
# a hook in app.cc held the response it belonged to). 40 000 cached thumbnails + originals,
# then the server's memory may grow by at most 40 MB (with the leak: ~200 MB). Needs Node.js 18+.
#   tests/memory_api.sh [path/to/imagepp]
set -Eeuo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=$(realpath "${1:-$ROOT/build/imagepp}")
WORK=$(mktemp -d)
PORT=${PORT:-4361}
B="http://127.0.0.1:$PORT"
KEY=$(openssl rand -hex 32)
cleanup() {
    [ -n "${PID:-}" ] && kill "$PID" 2>/dev/null && wait "$PID" 2>/dev/null || true
    if [ "${OK:-}" != 1 ]; then echo "---- server log"; grep -v '"GET /img' "$WORK/log" | tail -20 || true; fi
    rm -rf "$WORK"
}
trap cleanup EXIT
fail() { echo "FAIL - $*"; exit 1; }
(cd "$WORK" && exec env API_KEY="$KEY" PORT=$PORT HOST=127.0.0.1 STORAGE_ROOT="$WORK/storage" DB_PATH="$WORK/imagepp.db" \
    TMP_DIR="$WORK/tmp" "$BIN" > "$WORK/log" 2>&1) &
PID=$!
for _ in $(seq 1 60); do curl -fs "$B/health" >/dev/null 2>&1 && break; sleep 0.25; done
curl -fs -H "Authorization: Bearer $KEY" -F file=@"$ROOT/tests/fixtures/photo.jpg" -F id=mem "$B/api/v1/upload" > /dev/null || fail "upload"
rss() { awk '/^VmRSS/{print $2}' /proc/$PID/status; }
hit() {
    node - "$B" "$1" <<'EOF'
const http = require('http');
const [base, total] = [process.argv[2], Number(process.argv[3])];
const agent = new http.Agent({ keepAlive: true, maxSockets: 32 });
const paths = ['/img/w_100,f_webp/mem', '/img/mem', '/img/w_64,h_64,c_fill/mem'];
let sent = 0, bad = 0, done = 0;
function one() {
  if (sent >= total) return;
  const p = paths[sent++ % paths.length];
  http.get(base + p, { agent }, (res) => {
    if (res.statusCode !== 200) bad++;
    res.resume();
    res.on('end', () => { done++; if (done === total) { agent.destroy(); if (bad) { console.error(bad + ' bad answers'); process.exit(1); } } else one(); });
  }).on('error', (e) => { console.error(e.message); process.exit(1); });
}
for (let i = 0; i < 32; i++) one();
EOF
}
hit 4000 || fail "warm-up requests"
sleep 1
BEFORE=$(rss)
hit 40000 || fail "requests"
sleep 1
AFTER=$(rss)
GROWTH=$(( (AFTER - BEFORE) / 1024 ))
echo "memory: ${BEFORE} kB -> ${AFTER} kB after 40000 answers (+${GROWTH} MB)"
[ "$GROWTH" -le 40 ] || fail "memory grew by $GROWTH MB over 40000 /img answers (a leak: 0.24.0 grew ~200 MB)"
echo "ok - memory stays flat over 40000 /img answers (+${GROWTH} MB)"
OK=1
