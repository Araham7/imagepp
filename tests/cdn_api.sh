#!/usr/bin/env bash
# Stage 8b: CDN mode. Tags on /img answers, CDN_URL in API answers, purges sent to Cloudflare /
# Fastly / Bunny (0.30.0) / a webhook (a small local server stands in for them and records each call).
#   tests/cdn_api.sh [path/to/imagepp]
set -Eeuo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=$(realpath "${1:-$ROOT/build/imagepp}")
FIX=$ROOT/tests/fixtures
WORK=$(mktemp -d)
PORT=${PORT:-4351}
APIPORT=$((PORT + 1))
B="http://localhost:$PORT"
KEY=$(openssl rand -hex 32)
PASS=0
cleanup() {
    [ -n "${PID:-}" ] && kill "$PID" 2>/dev/null && wait "$PID" 2>/dev/null || true
    [ -n "${API:-}" ] && kill "$API" 2>/dev/null || true
    if [ "${OK:-}" != 1 ]; then echo "---- server log"; tail -30 "$WORK/log" || true; echo "---- calls"; cat "$WORK/calls" || true; fi
    rm -rf "$WORK"
}
trap cleanup EXIT
ok() { PASS=$((PASS + 1)); echo "ok - $*"; }
fail() { echo "FAIL - $*"; exit 1; }
J() { python3 -c "import sys,json;d=json.load(sys.stdin);print($1)"; }
H="Authorization: Bearer $KEY"
JS='Content-Type: application/json'

# the "CDN API": records every call as one JSON line; /fail/... answers 500
cat > "$WORK/api.py" <<'EOF'
import json, sys, http.server
out = sys.argv[2]
class H(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        n = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(n).decode()
        with open(out, "a") as f:
            f.write(json.dumps({"path": self.path, "headers": {k.lower(): v for k, v in self.headers.items()}, "body": body}) + "\n")
        code = 500 if self.path.startswith("/fail") else 200
        self.send_response(code); self.send_header("Content-Type", "application/json"); self.end_headers()
        self.wfile.write(b'{"success": true}' if code == 200 else b'{"success": false}')
    def log_message(self, *a): pass
http.server.ThreadingHTTPServer(("127.0.0.1", int(sys.argv[1])), H).serve_forever()
EOF
touch "$WORK/calls"
python3 "$WORK/api.py" "$APIPORT" "$WORK/calls" &
API=$!

start() {
    (cd "$WORK" && exec env API_KEY="$KEY" MASTER_SECRET="$(openssl rand -hex 32)" PORT=$PORT HOST=127.0.0.1 STORAGE_ROOT="$WORK/storage" \
        DB_PATH="$WORK/imagepp.db" TMP_DIR="$WORK/tmp" ADMIN_ENABLED=false CDN_PURGE_DELAY=150 "$@" "$BIN" >>"$WORK/log" 2>&1) &
    PID=$!
    for _ in $(seq 1 60); do curl -fs "$B/health" >/dev/null 2>&1 && return; sleep 0.25; done
    fail "server did not start"
}
stop() { kill "$PID"; wait "$PID" 2>/dev/null || true; PID=; }
# wait until a call whose JSON line matches the python condition arrives
call() {
    for _ in $(seq 1 40); do
        python3 - "$WORK/calls" "$1" <<'EOF' && return 0
import json, sys
c = [json.loads(l) for l in open(sys.argv[1]) if l.strip()]
sys.exit(0 if any(eval(sys.argv[2], {}, {"c": x, "j": json.loads(x["body"]) if x["body"].startswith("{") else {}}) for x in c) else 1)
EOF
        sleep 0.1
    done
    return 1
}

# ---- Cloudflare
start CDN_PROVIDER=cloudflare CDN_API_BASE="http://127.0.0.1:$APIPORT" CDN_ZONE_ID=zone1 CDN_API_TOKEN=cf-token CDN_URL=https://cdn.example.com
grep -q "🌍 CDN: purges through cloudflare" "$WORK/log" || fail "startup line"
ID=$(curl -fs -H "$H" -F file=@"$FIX/photo.png" -F id=cdnpic "$B/api/v1/upload" | J "d['url']")
[ "$ID" = "https://cdn.example.com/img/cdnpic" ] || fail "CDN_URL in answers: $ID"
ok "CDN_URL: url / versionUrl in API answers point at the CDN"
HD=$(curl -fs -D - -o /dev/null "$B/img/w_40/cdnpic")
echo "$HD" | grep -qi "^cache-tag: ipp-cdnpic,ipp-all" && echo "$HD" | grep -qi "^surrogate-key: ipp-cdnpic ipp-all" || fail "tags: $HD"
curl -fs -D - -o /dev/null "$B/img/w_40/initials:Ada" | grep -qi "^cache-tag: ipp-all" || fail "initials tag"
ok "/img answers carry Cache-Tag and Surrogate-Key (initials: only ipp-all)"
HD=$(curl -s -D - -o /dev/null "$B/img/w_40/not-uploaded-yet")
echo "$HD" | grep -q " 404" && echo "$HD" | grep -qi "^cache-control: no-store" || fail "404 must not be cached: $HD"
curl -s -D - -o /dev/null "$B/api/v1/nothing-here" | grep -qi "^cache-control: no-store" || fail "route 404 no-store"
ok "0.30.0: errors (a missing image, an unknown route) are Cache-Control: no-store, so a CDN never keeps them"
curl -fs -X PUT -H "$H" -F file=@"$FIX/photo.jpg" "$B/api/v1/images/cdnpic" >/dev/null
call "c['path'] == '/zones/zone1/purge_cache' and c['headers']['authorization'] == 'Bearer cf-token' and j['tags'] == ['ipp-cdnpic']" \
    || fail "purge after replace"
ok "a new version purges ipp-cdnpic at Cloudflare (zone, Bearer token)"
curl -fs -X POST -H "$H" -H "$JS" -d '{"id":"cdnpic2"}' "$B/api/v1/images/cdnpic/rename" >/dev/null
call "sorted(j.get('tags', [])) == ['ipp-cdnpic', 'ipp-cdnpic2']" || fail "rename purge"
ok "rename purges the old and the new id"
curl -fs -X POST -H "$H" -H "$JS" -d '{"access":"private"}' "$B/api/v1/images/cdnpic2/access" >/dev/null
call "j.get('tags') == ['ipp-cdnpic2']" || fail "access purge"
curl -fs -H "$H" -F file=@"$FIX/logo.png" -F id=logo "$B/api/v1/upload" >/dev/null
curl -fs -X PUT -H "$H" -H "$JS" -d '{"layer":"l_logo,g_south_east","folders":["shop"]}' "$B/api/v1/watermarks/shop" >/dev/null
call "j.get('tags') == ['ipp-all']" || fail "watermark purge-all"
ok "made private: purged; a watermark change purges ipp-all"
R=$(curl -fs -X POST -H "$H" -H "$JS" -d '{"ids":["logo","cdnpic2"],"wait":true}' "$B/api/v1/cdn/purge")
[ "$(echo "$R" | J "d['purged'],d['ids']")" = "True 2" ] || fail "purge api: $R"
call "sorted(j.get('tags', [])) == ['ipp-cdnpic2', 'ipp-logo']" || fail "purge api call"
ok "POST /api/v1/cdn/purge {ids, wait}: sent at once"
[ "$(curl -fs -H "$H" "$B/api/v1/cdn" | J "d['provider'],d['sent']>0,d['failed'],d['lastError']")" = "cloudflare True 0 " ] || fail "status"
[ "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H "$H" -H "$JS" -d '{}' "$B/api/v1/cdn/purge")" = 400 ] || fail "empty purge"
APP=$(curl -fs -H "$H" -H "$JS" -d '{"name":"site","permissions":["upload","read"]}' "$B/api/v1/apps")
AK="Authorization: Bearer $(echo "$APP" | J "d['id']+':'+d['secret']")"
[ "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H "$AK" -H "$JS" -d '{"all":true}' "$B/api/v1/cdn/purge")" = 403 ] || fail "non-admin"
SURL=$(curl -fs -H "$AK" -H "$JS" -d '{"id":"cdnpic2","transformation":"w_20"}' "$B/api/v1/sign/url" | J "d['url']")
case "$SURL" in https://cdn.example.com/img/s--*) ;; *) fail "signed url host: $SURL" ;; esac
ok "GET /api/v1/cdn status; bad body 400; only admin keys purge (403); signed URLs on the CDN host"
# 0.21.1: an upload mapping's URLs carry the fetched image's tag (the origin is this server itself)
curl -fs -H "$H" -F file=@"$FIX/photo.png" -F id=mapsrc "$B/api/v1/upload" >/dev/null
curl -fs -X PUT -H "$H" -H "$JS" -d "{\"origin\":\"http://127.0.0.1:$PORT/img/\",\"allowPrivate\":true}" "$B/api/v1/mappings/self" >/dev/null ||
    fail "mapping"
HD=$(curl -fs -D - -o /dev/null "$B/img/w_20/@self/mapsrc") || fail "mapped image"
MID=$(curl -fs -H "$H" "$B/api/v1/images?folder=self" | J "d['images'][0]['id']")
echo "$HD" | grep -qi "^cache-tag: ipp-$MID,ipp-all" && echo "$HD" | grep -qi "^surrogate-key: ipp-$MID ipp-all" || fail "mapping tags ($MID): $HD"
curl -fs -D - -o /dev/null "$B/img/@self/mapsrc" | grep -qi "^cache-tag: ipp-$MID,ipp-all" || fail "mapping tags, cached original"
ok "upload mapping URLs (/img/w_20/@self/...) carry the image's own tag, so purging the image purges them"
stop

# ---- Fastly, and a CDN that fails
: > "$WORK/calls"
start CDN_PROVIDER=fastly CDN_API_BASE="http://127.0.0.1:$APIPORT" CDN_SERVICE_ID=svc9 CDN_API_TOKEN=fk
curl -fs -X DELETE -H "$H" "$B/api/v1/images/logo" -o /dev/null
call "c['path'] == '/service/svc9/purge' and c['headers']['fastly-key'] == 'fk' and c['headers']['surrogate-key'] == 'ipp-logo'" \
    || fail "fastly purge"
ok "Fastly: deleting an image purges its surrogate key"
stop
start CDN_PROVIDER=fastly CDN_API_BASE="http://127.0.0.1:$APIPORT/fail" CDN_SERVICE_ID=svc9 CDN_API_TOKEN=fk
[ "$(curl -s -o "$WORK/out" -w '%{http_code}' -X POST -H "$H" -H "$JS" -d '{"all":true,"wait":true}' "$B/api/v1/cdn/purge")" = 502 ] \
    || fail "failing CDN: $(cat "$WORK/out")"
[ "$(curl -fs -H "$H" "$B/api/v1/cdn" | J "d['failed'],d['lastError'][:8]")" = "1 HTTP 500" ] || fail "failed status"
ok "a CDN that answers 500: tried 3 times, 502, the error in /api/v1/cdn"
stop

# ---- Bunny (0.30.0): CDN-Tag with the image's own tag, one purge call per tag, AccessKey
: > "$WORK/calls"
start CDN_PROVIDER=bunny CDN_API_BASE="http://127.0.0.1:$APIPORT" CDN_ZONE_ID=77 CDN_API_TOKEN=bk
grep -q "CDN-Tag headers" "$WORK/log" || fail "bunny startup line"
curl -fs -H "$H" -F file=@"$FIX/photo.png" -F id=bunnypic "$B/api/v1/upload" >/dev/null
HD=$(curl -fs -D - -o /dev/null "$B/img/w_40/bunnypic")
echo "$HD" | grep -qi "^cdn-tag: ipp-bunnypic" && echo "$HD" | grep -qi "^cache-tag: ipp-bunnypic,ipp-all" || fail "bunny tags: $HD"
! curl -fs -D - -o /dev/null "$B/img/w_40/initials:Ada" | grep -qi "^cdn-tag" || fail "initials: no CDN-Tag"
ok "Bunny: /img answers carry CDN-Tag: ipp-<id> (initials none)"
curl -fs -X PUT -H "$H" -F file=@"$FIX/photo.jpg" "$B/api/v1/images/bunnypic" >/dev/null
call "c['path'] == '/pullzone/77/purgeCache' and c['headers']['accesskey'] == 'bk' and j == {'CacheTag': 'ipp-bunnypic'}" \
    || fail "bunny purge after replace"
curl -fs -X POST -H "$H" -H "$JS" -d '{"id":"bunnypic2"}' "$B/api/v1/images/bunnypic/rename" >/dev/null
call "j == {'CacheTag': 'ipp-bunnypic2'}" && call "j == {'CacheTag': 'ipp-bunnypic'}" || fail "bunny rename: one call per tag"
ok "Bunny: a new version / rename purges each tag in its own call (pull zone, AccessKey)"
curl -fs -X POST -H "$H" -H "$JS" -d '{"all":true,"wait":true}' "$B/api/v1/cdn/purge" >/dev/null
call "c['path'] == '/pullzone/77/purgeCache' and c['body'] == '{}'" || fail "bunny purge all"
ok "Bunny: purging everything empties the whole pull zone (no CacheTag)"
curl -fs -X DELETE -H "$H" "$B/api/v1/images/bunnypic2?permanent=true" -o /dev/null
stop
start_err=$(env CDN_PROVIDER=bunny API_KEY="$KEY" PORT=$((PORT + 2)) DB_PATH="$WORK/x.db" STORAGE_ROOT="$WORK/x" "$BIN" 2>&1 | head -5 || true)
echo "$start_err" | grep -q "CDN_PROVIDER=bunny needs CDN_ZONE_ID" || fail "bunny config check: $start_err"
ok "CDN_PROVIDER=bunny without a pull zone: refuses to start"

# ---- webhook (any CDN / your own script), signed
: > "$WORK/calls"
TOKEN=$(openssl rand -hex 16)
start CDN_PROVIDER=webhook CDN_PURGE_URL="http://127.0.0.1:$APIPORT/purge" CDN_API_TOKEN="$TOKEN"
curl -fs -X POST -H "$H" -H "$JS" -d '{"id":"cdnpic3"}' "$B/api/v1/images/cdnpic2/rename" >/dev/null
call "c['path'] == '/purge' and sorted(j['ids']) == ['cdnpic2', 'cdnpic3'] and j['all'] == False" || fail "webhook purge"
python3 - "$WORK/calls" "$TOKEN" <<'EOF' || fail "webhook signature"
import json, sys, hmac, hashlib
c = [json.loads(l) for l in open(sys.argv[1]) if l.strip()][-1]
want = "sha256=" + hmac.new(sys.argv[2].encode(), c["body"].encode(), hashlib.sha256).hexdigest()
sys.exit(0 if c["headers"]["x-imagepp-signature"] == want else 1)
EOF
ok "webhook purges: ids + tags, signed with CDN_API_TOKEN (HMAC-SHA256)"
stop

# ---- no CDN: no headers, nothing sent
start
! curl -fs -D - -o /dev/null "$B/img/cdnpic3" | grep -qi "^cache-tag" || fail "tags without a CDN"
[ "$(curl -s -o /dev/null -w '%{http_code}' -X POST -H "$H" -H "$JS" -d '{"all":true}' "$B/api/v1/cdn/purge")" = 501 ] || fail "501"
ok "without CDN settings: no tag headers, purge API 501"
start_err=$(env CDN_PROVIDER=cloudflare API_KEY="$KEY" PORT=$((PORT + 2)) DB_PATH="$WORK/x.db" STORAGE_ROOT="$WORK/x" "$BIN" 2>&1 | head -5 || true)
echo "$start_err" | grep -q "CDN_ZONE_ID" || fail "config check: $start_err"
ok "CDN_PROVIDER=cloudflare without a zone: refuses to start"

OK=1
echo "CDN API: $PASS checks passed"
