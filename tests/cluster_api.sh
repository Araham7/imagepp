#!/usr/bin/env bash
# Stage 8b: two imagepp servers sharing one PostgreSQL database and one storage folder.
#   DATABASE_URL=postgres://user:pass@127.0.0.1:5432/emptydb tests/cluster_api.sh [path/to/imagepp]
# One leader (advisory lock), live events and watermark changes reach the other server, webhooks are
# sent once, the leader's job moves when it stops.
set -Eeuo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=$(realpath "${1:-$ROOT/build/imagepp}")
FIX=$ROOT/tests/fixtures
: "${DATABASE_URL:?set DATABASE_URL to an empty PostgreSQL database}"
WORK=$(mktemp -d)
PA=${PORT:-4371}
PB=$((PA + 1))
HOOKPORT=$((PA + 2))
KEY=$(openssl rand -hex 32)
SECRET=$(openssl rand -hex 32)
PASS=0
cleanup() {
    for p in ${PIDA:-} ${PIDB:-} ${HOOK:-}; do kill "$p" 2>/dev/null || true; done
    wait 2>/dev/null || true
    if [ "${OK:-}" != 1 ]; then echo "---- A"; tail -20 "$WORK/a.log" || true; echo "---- B"; tail -20 "$WORK/b.log" || true; fi
    rm -rf "$WORK"
}
trap cleanup EXIT
ok() { PASS=$((PASS + 1)); echo "ok - $*"; }
fail() { echo "FAIL - $*"; exit 1; }
J() { python3 -c "import sys,json;d=json.load(sys.stdin);print($1)"; }
H="Authorization: Bearer $KEY"
JS='Content-Type: application/json'
A="http://localhost:$PA"
B="http://localhost:$PB"

cat > "$WORK/hook.py" <<'EOF'
import sys, http.server
class H(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        n = int(self.headers.get("Content-Length") or 0); body = self.rfile.read(n).decode()
        with open(sys.argv[2], "a") as f: f.write(self.headers.get("X-Imagepp-Event", "") + " " + body.replace("\n", " ") + "\n")
        self.send_response(200); self.end_headers()
    def log_message(self, *a): pass
http.server.ThreadingHTTPServer(("127.0.0.1", int(sys.argv[1])), H).serve_forever()
EOF
touch "$WORK/hooks"
python3 "$WORK/hook.py" "$HOOKPORT" "$WORK/hooks" &
HOOK=$!

run() {  # run <port> <log>
    (cd "$WORK" && exec env API_KEY="$KEY" MASTER_SECRET="$SECRET" PORT=$1 HOST=127.0.0.1 STORAGE_ROOT="$WORK/storage" TMP_DIR="$WORK/tmp-$1" \
        METADATA_DRIVER=postgres DATABASE_URL="$DATABASE_URL" ADMIN_ENABLED=false WEBHOOK_ALLOW_PRIVATE=true "$BIN" >>"$WORK/$2" 2>&1) &
}
up() { for _ in $(seq 1 60); do curl -fs "$1/health" >/dev/null 2>&1 && return; sleep 0.25; done; fail "$1 did not start"; }
run "$PA" a.log; PIDA=$!
up "$A"
run "$PB" b.log; PIDB=$!
up "$B"
grep -q "🧩 Cluster" "$WORK/a.log" && grep -q "🧩 Cluster" "$WORK/b.log" || fail "cluster line"
for _ in $(seq 1 40); do [ "$(cat "$WORK/a.log" "$WORK/b.log" | grep -c "👑")" -ge 1 ] && break; sleep 0.25; done
[ "$(cat "$WORK/a.log" "$WORK/b.log" | grep -c "👑")" = 1 ] || fail "leaders: $(grep -h "👑" "$WORK"/*.log)"
LEADER=$(grep -l "👑" "$WORK/a.log" >/dev/null && echo A || echo B)
ok "two servers on one database: exactly one leader ($LEADER)"
if grep -q "🎬 Video: on" "$WORK/a.log"; then
    if [ -z "${REDIS_URL:-}" ]; then
        grep -q "Video jobs: METADATA_DRIVER=postgres (several servers?) but no REDIS_URL" "$WORK/a.log" || fail "no warning about the job queue"
        ok "video jobs without REDIS_URL on a shared database: the server warns (each server has its own queue)"
    else
        ! grep -q "but no REDIS_URL" "$WORK/a.log" || fail "warning with REDIS_URL set"
        ok "video jobs with REDIS_URL: one shared queue, no warning"
    fi
fi

# ---- the same library from both
ID=$(curl -fs -H "$H" -F file=@"$FIX/scene.jpg" -F folder=shop "$A/api/v1/upload" | J "d['id']")
curl -fs -o "$WORK/b.jpg" "$B/img/$ID" && cmp "$WORK/b.jpg" "$FIX/scene.jpg" || fail "B serves A's upload"
curl -fs -o /dev/null "$B/img/w_100/$ID"
ok "an upload on A is served by B"

# ---- live events: B's dashboard sees A's upload
LAST=$(curl -fs -H "$H" "$B/api/v1/events?format=json&wait=0" | J "d['lastId']")
(curl -fs -m 10 -H "$H" "$B/api/v1/events?format=json&after=$LAST&wait=8" > "$WORK/ev") &
EVP=$!
sleep 0.5
ID2=$(curl -fs -H "$H" -F file=@"$FIX/photo.png" "$A/api/v1/upload" | J "d['id']")
wait $EVP || true
grep -q "$ID2" "$WORK/ev" || fail "event on B: $(cat "$WORK/ev")"
ok "a live event raised on A reaches B's dashboard (LISTEN / NOTIFY)"

# ---- a watermark saved on A is drawn by B at once
curl -fs -H "$H" -F file=@"$FIX/logo.png" -F id=logo "$A/api/v1/upload" >/dev/null
curl -fs -X PUT -H "$H" -H "$JS" -d '{"layer":"l_logo,g_south_east","folders":["shop"]}' "$A/api/v1/watermarks/shop" >/dev/null
for _ in $(seq 1 30); do curl -fs -o "$WORK/w.jpg" "$B/img/$ID"; cmp -s "$WORK/w.jpg" "$FIX/scene.jpg" || break; sleep 0.1; done
! cmp -s "$WORK/w.jpg" "$FIX/scene.jpg" || fail "B ignores the new watermark"
ok "a watermark saved on A is drawn by B straight away"

# ---- webhooks: sent once (by the leader), whichever server raised them
curl -fs -X POST -H "$H" -H "$JS" -d "{\"url\":\"http://127.0.0.1:$HOOKPORT/h\",\"events\":[\"image.uploaded\"]}" "$A/api/v1/webhooks" >/dev/null
U1=$(curl -fs -H "$H" -F file=@"$FIX/photo.jpg" -F onDuplicate=allow "$A/api/v1/upload" | J "d['id']")
U2=$(curl -fs -H "$H" -F file=@"$FIX/face.jpg" "$B/api/v1/upload" | J "d['id']")
for _ in $(seq 1 60); do [ "$(grep -c -e "$U1" -e "$U2" "$WORK/hooks")" -ge 2 ] && break; sleep 0.25; done
sleep 2
[ "$(grep -c -- "$U1" "$WORK/hooks")" = 1 ] && [ "$(grep -c -- "$U2" "$WORK/hooks")" = 1 ] || fail "webhook counts: $(cat "$WORK/hooks")"
ok "webhooks from both servers delivered exactly once"

# ---- the leader stops: the other takes over
if [ "$LEADER" = A ]; then kill "$PIDA"; wait "$PIDA" 2>/dev/null || true; PIDA=; OTHER=b.log; S=$B; else kill "$PIDB"; wait "$PIDB" 2>/dev/null || true; PIDB=; OTHER=a.log; S=$A; fi
for _ in $(seq 1 60); do grep -q "👑" "$WORK/$OTHER" && break; sleep 0.25; done
grep -q "👑" "$WORK/$OTHER" || fail "no new leader"
curl -fs -o /dev/null "$S/img/$ID2" || fail "the other still serves"
ok "the leader stops: the other server takes over its work within seconds"

OK=1
echo "cluster: $PASS checks passed"
