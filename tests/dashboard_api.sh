#!/usr/bin/env bash
# Stage 9: the dashboard's API, end to end against a running server (CI runs this after the build).
#   tests/dashboard_api.sh [path/to/imagepp]
# Starts imagepp on a free port with a fresh data folder, then checks login + cookie + CSRF,
# /system, /stats, thumbnails, tags, bulk by query, validate, usage, live events and /admin.
set -Eeuo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=$(realpath "${1:-$ROOT/build/imagepp}")
FIX=$ROOT/tests/fixtures
WORK=$(mktemp -d)
PORT=${PORT:-4321}
B="http://localhost:$PORT"
KEY=$(openssl rand -hex 32)
JAR=$WORK/cookies
PASS=0
cleanup() {
    [ -n "${PID:-}" ] && kill "$PID" 2>/dev/null && wait "$PID" 2>/dev/null || true
    if [ "${OK:-}" != 1 ]; then echo "---- server log"; tail -40 "$WORK/log" || true; fi
    rm -rf "$WORK"
}
trap cleanup EXIT
ok() { PASS=$((PASS + 1)); echo "ok - $*"; }
fail() { echo "FAIL - $*"; exit 1; }
code() { curl -s -o /dev/null -w '%{http_code}' "$@"; }
J() { python3 -c "import sys,json;d=json.load(sys.stdin);print($1)"; }
H="Authorization: Bearer $KEY"

start() {
    (cd "$WORK" && exec env API_KEY="$KEY" MASTER_SECRET="$(openssl rand -hex 32)" PORT=$PORT HOST=127.0.0.1 \
        STORAGE_ROOT="$WORK/storage" DB_PATH="$WORK/imagepp.db" TMP_DIR="$WORK/tmp" ADMIN_DIR="$ROOT/admin" \
        MODERATION=manual MODERATION_FOLDERS=queue LOGIN_RATE_LIMIT=3 "$BIN" >"$WORK/log" 2>&1) &
    PID=$!
    for _ in $(seq 1 40); do curl -fs "$B/health" >/dev/null 2>&1 && return; sleep 0.25; done
    fail "server did not start"
}
start

# ---------------------------------------------------------------- login
test "$(code -X POST -H 'Content-Type: application/json' -d '{"key":"nope"}' "$B/api/v1/session")" = 401 && ok "wrong key: 401" || fail "wrong key: 401"
test "$(code -X POST -H 'Content-Type: application/json' -d '{}' "$B/api/v1/session")" = 400 && ok "no key: 400" || fail "no key: 400"
test "$(code "$B/api/v1/session")" = 401 && ok "GET /session without a login: 401" || fail "GET /session without a login: 401"

APP=$(curl -fs -H "$H" -H 'Content-Type: application/json' -d '{"name":"site","permissions":["upload","read"]}' "$B/api/v1/apps")
APPKEY=$(echo "$APP" | J "d['id']+':'+d['secret']")
test "$(code -X POST -H 'Content-Type: application/json' -d "{\"key\":\"$APPKEY\"}" "$B/api/v1/session")" = 403 && ok "upload/read key may not log in: 403" || fail "upload/read key may not log in: 403"
MOD=$(curl -fs -H "$H" -H 'Content-Type: application/json' -d '{"name":"mod","permissions":["moderate"]}' "$B/api/v1/apps")
MODKEY=$(echo "$MOD" | J "d['id']+':'+d['secret']")
MODID=$(echo "$MOD" | J "d['id']")

LOGIN=$(curl -fs -c "$JAR" -D "$WORK/h" -H 'Content-Type: application/json' -d "{\"key\":\"$KEY\"}" "$B/api/v1/session")
CSRF=$(echo "$LOGIN" | J "d['csrfToken']")
echo "$LOGIN" | J "d['app']['id']=='root' and 'admin' in d['app']['permissions']" | grep -q True && ok "root logs in" || fail "root logs in"
grep -i '^set-cookie:' "$WORK/h" | grep -qi 'ipp_session=' && grep -i '^set-cookie:' "$WORK/h" | grep -qi 'httponly' \
    && grep -i '^set-cookie:' "$WORK/h" | grep -qi 'samesite=strict' && grep -i '^set-cookie:' "$WORK/h" | grep -qi 'path=/api/v1' \
    && ok "cookie: HttpOnly, SameSite=Strict, Path=/api/v1" || fail "cookie: HttpOnly, SameSite=Strict, Path=/api/v1"
curl -fs -b "$JAR" "$B/api/v1/session" | J "d['csrfToken']=='$CSRF'" | grep -q True && ok "GET /session with the cookie" || fail "GET /session with the cookie"
curl -fs -b "$JAR" "$B/api/v1/images" | J "d['total']" | grep -q 0 && ok "cookie works on existing routes (GET /images)" || fail "cookie works on existing routes (GET /images)"

# CSRF + Origin
test "$(code -b "$JAR" -X DELETE "$B/api/v1/cache")" = 403 && ok "cookie + DELETE without X-CSRF-Token: 403" || fail "cookie + DELETE without X-CSRF-Token: 403"
test "$(code -b "$JAR" -X DELETE -H 'X-CSRF-Token: wrong' "$B/api/v1/cache")" = 403 && ok "wrong CSRF token: 403" || fail "wrong CSRF token: 403"
test "$(code -b "$JAR" -X DELETE -H "X-CSRF-Token: $CSRF" -H 'Origin: https://evil.example' "$B/api/v1/cache")" = 403 && ok "cross-site Origin: 403" || fail "cross-site Origin: 403"
test "$(code -b "$JAR" -X DELETE -H "X-CSRF-Token: $CSRF" -H "Origin: $B" "$B/api/v1/cache")" = 200 && ok "same Origin + CSRF token: 200" || fail "same Origin + CSRF token: 200"
test "$(code -X DELETE -H "$H" "$B/api/v1/cache")" = 200 && ok "a key needs no CSRF token" || fail "a key needs no CSRF token"

# ---------------------------------------------------------------- /system, uploads, /stats
curl -fs -b "$JAR" "$B/api/v1/system" | J "d['name']=='imagepp' and 'limits' in d and d['moderation']['mode']=='manual'" | grep -q True && ok "/system" || fail "/system"
! curl -fs -b "$JAR" "$B/api/v1/system" | grep -qi "$KEY" && ok "/system shows no secrets" || fail "/system shows no secrets"
curl -fs -b "$JAR" "$B/api/v1/system" | J "sorted(p['name'] for p in d['pools'])==['default','render','upload'] and all(p['threads']>=1 and 'queued' in p and 'done' in p for p in d['pools']) and d['pools'][0]['name']=='default'" | grep -q True && ok "/system: worker pools (default, render, upload)" || fail "/system: worker pools"

ID1=$(curl -fs -b "$JAR" -H "X-CSRF-Token: $CSRF" -F file=@"$FIX/photo.png" -F tags=old,keep -F folder=pets "$B/api/v1/upload" | J "d['id']")
ID2=$(curl -fs -H "$H" -F file=@"$FIX/photo.jpg" -F tags=old -F folder=pets -F access=private "$B/api/v1/upload" | J "d['id']")
ID3=$(curl -fs -H "$H" -F file=@"$FIX/anim.gif" -F folder=queue "$B/api/v1/upload" | J "d['id']")
test -n "$ID1" && test -n "$ID2" && test -n "$ID3" && ok "uploads with the cookie and with a key" || fail "uploads with the cookie and with a key"
ST=$(curl -fs -b "$JAR" "$B/api/v1/stats")
echo "$ST" | J "d['images']==3 and d['moderation']['pending']==1 and d['privateImages']==1 and len(d['uploadsPerDay'])==30 and d['uploadsPerDay'][-1]['count']==3" | grep -q True && ok "/stats: counts, pending, 30 days" || fail "/stats: counts, pending, 30 days"
echo "$ST" | J "sorted(f['format'] for f in d['byFormat'])==['gif','jpeg','png']" | grep -q True && ok "/stats: by format" || fail "/stats: by format"

# ---------------------------------------------------------------- thumbnails
LIST=$(curl -fs -b "$JAR" "$B/api/v1/images?thumb=w_64,h_64,c_fill&sort=id&order=asc")
echo "$LIST" | J "all(i['thumbnailUrl'] for i in d['images'])" | grep -q True && ok "thumb=: every image has a thumbnailUrl" || fail "thumb=: every image has a thumbnailUrl"
T1=$(echo "$LIST" | J "[i['thumbnailUrl'] for i in d['images'] if i['id']=='$ID1'][0]")
T2=$(echo "$LIST" | J "[i['thumbnailUrl'] for i in d['images'] if i['id']=='$ID2'][0]")
T3=$(echo "$LIST" | J "[i['thumbnailUrl'] for i in d['images'] if i['id']=='$ID3'][0]")
case "$T1" in */img/v1/w_64,h_64,c_fill/$ID1) ok "public image: plain versioned URL";; *) fail "public thumb $T1";; esac
case "$T2" in */img/s--_sys.*) ok "private image: signed URL";; *) fail "private thumb $T2";; esac
for t in "$T1" "$T2" "$T3"; do curl -fs -o "$WORK/t" "$t"; vipsheader "$WORK/t" | grep -q "64x64" || fail "thumb $t"; done
ok "all three thumbnails load at 64x64 (private + pending too)"
test "$(code "$B/img/$ID3")" != 200 && ok "pending image is still hidden without a signature" || fail "pending image is still hidden without a signature"
test "$(code -b "$JAR" "$B/api/v1/images?thumb=l_logo")" = 400 && ok "thumb= with a layer: 400" || fail "thumb= with a layer: 400"
curl -fs -b "$JAR" "$B/api/v1/moderation?thumb=w_32" | J "d['total']==1 and bool(d['images'][0]['thumbnailUrl'])" | grep -q True && ok "/moderation?thumb=" || fail "/moderation?thumb="
# root can sign through /sign/url now (playground previews)
SU=$(curl -fs -b "$JAR" -H "X-CSRF-Token: $CSRF" -H 'Content-Type: application/json' -d "{\"id\":\"$ID2\",\"transformation\":\"w_40,e_sepia\",\"expiresIn\":300}" "$B/api/v1/sign/url" | J "d['url']")
curl -fs -o "$WORK/s" "$SU" && vipsheader "$WORK/s" | grep -q "^.*: 40x" && ok "root /sign/url: preview of a private image" || fail "root /sign/url: preview of a private image"

# ---------------------------------------------------------------- tags
curl -fs -b "$JAR" -H "X-CSRF-Token: $CSRF" -H 'Content-Type: application/json' -d '{"from":"old","to":"archived"}' "$B/api/v1/tags/rename" | J "d['changed']" | grep -q 2 && ok "tags/rename: 2 images" || fail "tags/rename: 2 images"
curl -fs -b "$JAR" "$B/api/v1/tags" | J "sorted(t['tag'] for t in d['tags'])==['archived','keep']" | grep -q True && ok "tag renamed everywhere" || fail "tag renamed everywhere"
curl -fs -b "$JAR" -H "X-CSRF-Token: $CSRF" -X DELETE "$B/api/v1/tags/keep" | J "d['changed']" | grep -q 1 && ok "DELETE /tags/keep" || fail "DELETE /tags/keep"
test "$(code -b "$JAR" -H "X-CSRF-Token: $CSRF" -H 'Content-Type: application/json' -d '{"from":"a b","to":"c"}' "$B/api/v1/tags/rename")" = 400 && ok "bad tag: 400" || fail "bad tag: 400"

# ---------------------------------------------------------------- bulk by query
BJ='Content-Type: application/json'
curl -fs -b "$JAR" -H "X-CSRF-Token: $CSRF" -H "$BJ" -d '{"query":{"folder":"pets"},"dryRun":true}' "$B/api/v1/images/bulk" | J "d['matched']==2 and len(d['ids'])==2" | grep -q True && ok "bulk dryRun: 2 match" || fail "bulk dryRun: 2 match"
curl -fs -b "$JAR" -H "X-CSRF-Token: $CSRF" -H "$BJ" -d '{"query":{"folder":"pets","tag":["archived"]},"folder":"animals","addTags":["moved"]}' "$B/api/v1/images/bulk" | J "d['updated']==2 and d['matched']==2" | grep -q True && ok "bulk by query: moved + tagged" || fail "bulk by query: moved + tagged"
curl -fs -b "$JAR" "$B/api/v1/images?folder=animals" | J "d['total']" | grep -q 2 && ok "both now in animals/" || fail "both now in animals/"
curl -fs -H "$H" -H "$BJ" -d "{\"ids\":[\"$ID1\"],\"addTags\":[\"x\"]}" "$B/api/v1/images/bulk" | J "d['updated']" | grep -q 1 && ok "bulk by ids still works" || fail "bulk by ids still works"
test "$(code -H "$H" -H "$BJ" -d '{"ids":["a"],"query":{}}' "$B/api/v1/images/bulk")" = 400 && ok "ids + query together: 400" || fail "ids + query together: 400"
test "$(code -H "$H" -H "$BJ" -d '{"query":{"color":"red"},"dryRun":true}' "$B/api/v1/images/bulk")" = 400 && ok "unknown filter: 400" || fail "unknown filter: 400"
curl -fs -H "$H" -H "$BJ" -d "{\"ids\":[\"$ID1\",\"nope\"],\"delete\":true}" "$B/api/v1/images/bulk" | J "d['deleted']==1 and d['missing']==['nope']" | grep -q True && ok "bulk delete into the trash" || fail "bulk delete into the trash"
curl -fs -H "$H" -X POST "$B/api/v1/images/$ID1/restore" >/dev/null && ok "restored again" || fail "restored again"

# ---------------------------------------------------------------- validate
curl -fs -b "$JAR" -H "X-CSRF-Token: $CSRF" -H "$BJ" -d '{"transformation":"h_200,w_300,c_fill/e_sepia"}' "$B/api/v1/transforms/validate" | J "d['ok'] and d['canonical']" | grep -qv False && ok "validate: good transformation" || fail "validate: good transformation"
curl -fs -b "$JAR" -H "X-CSRF-Token: $CSRF" -H "$BJ" -d '{"transformation":"w_abc"}' "$B/api/v1/transforms/validate" | J "d['ok']==False and len(d['errors'])==1" | grep -q True && ok "validate: bad one explained" || fail "validate: bad one explained"

# ---------------------------------------------------------------- live events
LAST=$(curl -fs -b "$JAR" "$B/api/v1/events?format=json&wait=0" | J "d['lastId']")
test "$LAST" -ge 0 && ok "events: lastId $LAST" || fail "events: lastId $LAST"
( sleep 1; curl -fs -H "$H" -F file=@"$FIX/lossy.webp" "$B/api/v1/upload" >/dev/null ) &
EV=$(curl -fs -m 10 -b "$JAR" "$B/api/v1/events?format=json&after=$LAST&wait=8")
echo "$EV" | J "any(e['type']=='image.uploaded' for e in d['events'])" | grep -q True && ok "events (JSON long-poll): image.uploaded arrives" || fail "events (JSON long-poll): image.uploaded arrives"
NEXT=$(echo "$EV" | J "d['lastId']")
SSE=$(curl -fs -m 10 -b "$JAR" -H 'Accept: text/event-stream' -H "Last-Event-ID: $LAST" "$B/api/v1/events")
echo "$SSE" | grep -q '^event: image.uploaded' && echo "$SSE" | grep -q '^retry: ' && ok "events (SSE + Last-Event-ID): replayed" || fail "events (SSE + Last-Event-ID): replayed"
SSE2=$(curl -fs -m 10 -b "$JAR" -H "Last-Event-ID: $NEXT" "$B/api/v1/events?wait=1")
echo "$SSE2" | grep -q '^event: ping' && echo "$SSE2" | grep -q "^id: $NEXT" && ok "events: nothing new -> ping with the same id" || fail "events: nothing new -> ping with the same id"
curl -s -D - -o /dev/null -b "$JAR" "$B/api/v1/events?wait=0.5" | grep -qi '^content-type: text/event-stream' && ok "SSE content type" || fail "SSE content type"
# a moderate-only key sees only moderation events
MJAR=$WORK/mod
curl -fs -c "$MJAR" -H "$BJ" -d "{\"key\":\"$MODKEY\"}" "$B/api/v1/session" >/dev/null && ok "moderate key logs in" || fail "moderate key logs in"
test "$(code -b "$MJAR" "$B/api/v1/images")" = 403 && ok "moderate session can't list the library" || fail "moderate session can't list the library"
curl -fs -b "$MJAR" "$B/api/v1/events?format=json&after=0&wait=0" | J "all(e['type'].startswith('moderation.') for e in d['events']) and len(d['events'])>=1" | grep -q True && ok "moderate session: moderation events only" || fail "moderate session: moderation events only"
# rotating the moderator's key ends its session at once
curl -fs -H "$H" -X POST "$B/api/v1/apps/$MODID/rotate" >/dev/null
test "$(code -b "$MJAR" "$B/api/v1/moderation")" = 401 && ok "rotated key: its session has ended" || fail "rotated key: its session has ended"

# ---------------------------------------------------------------- usage
U=$(curl -fs -b "$JAR" "$B/api/v1/stats/usage?days=7")
echo "$U" | J "len(d['perDay'])==7 and d['total']['uploads']>=4 and d['total']['apiCalls']>0 and d['total']['deliveries']>=3" | grep -q True && ok "/stats/usage: uploads, API calls, deliveries" || fail "/stats/usage: uploads, API calls, deliveries"
echo "$U" | J "any(a['actor']=='root' for a in d['perActor'])" | grep -q True && ok "/stats/usage: per key" || fail "/stats/usage: per key"
test "$(code -H "Authorization: Bearer $APPKEY" "$B/api/v1/stats/usage")" = 403 && ok "/stats/usage needs admin" || fail "/stats/usage needs admin"

# ---------------------------------------------------------------- /admin
test "$(code "$B/admin")" = 301 && ok "/admin -> /admin/" || fail "/admin -> /admin/"
curl -fs -D "$WORK/ah" -o "$WORK/a.html" "$B/admin/" && grep -q '<title>imagepp dashboard' "$WORK/a.html" && ok "/admin/ serves index.html" || fail "/admin/ serves index.html"
grep -qi "^content-security-policy: default-src 'self'" "$WORK/ah" && grep -qi '^x-frame-options: DENY' "$WORK/ah" && ok "/admin: CSP + no framing" || fail "/admin: CSP + no framing"
curl -fs -o /dev/null -H "Accept: text/html" "$B/admin/library/some/page" && ok "/admin/<any page>: SPA fallback" || fail "/admin/<any page>: SPA fallback"
test "$(code "$B/admin/assets/missing.js")" = 404 && ok "/admin/assets: a missing file is 404" || fail "/admin/assets: a missing file is 404"
JS=$(grep -o '/admin/assets/[^"]*\.js' "$WORK/a.html" | head -1)
curl -fs -D "$WORK/jh" -o "$WORK/app.js" "$B$JS" && grep -q EventSource "$WORK/app.js" && grep -qi 'immutable' "$WORK/jh" && ok "/admin/assets: the app's script, cached as immutable" || fail "/admin/assets served"

# ---------------------------------------------------------------- logout + rate limit
test "$(code -b "$JAR" -X DELETE "$B/api/v1/session")" = 403 && ok "logout needs the CSRF token" || fail "logout needs the CSRF token"
test "$(code -b "$JAR" -c "$JAR" -X DELETE -H "X-CSRF-Token: $CSRF" "$B/api/v1/session")" = 204 && ok "logout: 204" || fail "logout: 204"
test "$(code -b "$JAR" "$B/api/v1/images")" = 401 && ok "after logout: 401" || fail "after logout: 401"
for _ in 1 2 3; do code -H "$BJ" -d '{"key":"wrong"}' "$B/api/v1/session" >/dev/null; done
test "$(code -H "$BJ" -d "{\"key\":\"$KEY\"}" "$B/api/v1/session")" = 429 && ok "LOGIN_RATE_LIMIT failed logins: 429, even with the right key" || fail "LOGIN_RATE_LIMIT failed logins: 429, even with the right key"

OK=1
echo "dashboard API: $PASS checks passed"
