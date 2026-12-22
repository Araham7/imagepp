#!/usr/bin/env bash
# 0.17: editing an image that is already uploaded. A browser saves the edit as a new version
# with a signed "replace" upload (POST /sign/upload {"id","replace":true,"version"}), and
# PUT /images/:id?ifVersion= refuses a save over someone else's.
#   tests/replace_api.sh [path/to/imagepp]
set -Eeuo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=$(realpath "${1:-$ROOT/build/imagepp}")
FIX=$ROOT/tests/fixtures
WORK=$(mktemp -d)
PORT=${PORT:-4331}
B="http://localhost:$PORT"
KEY=$(openssl rand -hex 32)
PASS=0
cleanup() {
    [ -n "${PID:-}" ] && kill "$PID" 2>/dev/null && wait "$PID" 2>/dev/null || true
    if [ "${OK:-}" != 1 ]; then echo "---- server log"; tail -40 "$WORK/log" || true; fi
    rm -rf "$WORK"
}
trap cleanup EXIT
ok() { PASS=$((PASS + 1)); echo "ok - $*"; }
fail() { echo "FAIL - $*"; exit 1; }
J() { python3 -c "import sys,json;d=json.load(sys.stdin);print($1)"; }
H="Authorization: Bearer $KEY"
JS='Content-Type: application/json'

(cd "$WORK" && exec env API_KEY="$KEY" MASTER_SECRET="$(openssl rand -hex 32)" PORT=$PORT HOST=127.0.0.1 \
    STORAGE_ROOT="$WORK/storage" DB_PATH="$WORK/imagepp.db" TMP_DIR="$WORK/tmp" \
    MODERATION=manual MODERATION_FOLDERS=queue "$BIN" >"$WORK/log" 2>&1) &
PID=$!
for _ in $(seq 1 40); do curl -fs "$B/health" >/dev/null 2>&1 && break; sleep 0.25; done

# a signed POST: the fields from /sign/upload as -F, plus the file
post_signed() { # $1 = sign response, $2 = file, rest = extra curl args
    local sig=$1 file=$2; shift 2
    local args=()
    while IFS=$'\t' read -r k v; do args+=(--form-string "$k=$v"); done < <(echo "$sig" | J "'\n'.join(k+'\t'+v for k,v in d['fields'].items())")
    curl -s -o "$WORK/out" -w '%{http_code}' "${args[@]}" -F "file=@$file" "$@" "$B/api/v1/upload"
}

EDITOR=$(curl -fs -H "$H" -H "$JS" -d '{"name":"editor","permissions":["upload","read","write"]}' "$B/api/v1/apps")
EK=$(echo "$EDITOR" | J "d['id']+':'+d['secret']")
UPONLY=$(curl -fs -H "$H" -H "$JS" -d '{"name":"site","permissions":["upload","read"]}' "$B/api/v1/apps")
UK=$(echo "$UPONLY" | J "d['id']+':'+d['secret']")
EH="Authorization: Bearer $EK"

ID=$(curl -fs -H "$EH" -F "file=@$FIX/photo.jpg" -F folder=team -F tags=a,b "$B/api/v1/upload" | J "d['id']")
W1=$(curl -fs "$B/img/$ID" -o /dev/null -w '%{size_download}')

# ---- signing
test "$(curl -s -o /dev/null -w '%{http_code}' -H "Authorization: Bearer $UK" -H "$JS" -d "{\"id\":\"$ID\",\"replace\":true}" "$B/api/v1/sign/upload")" = 403 \
    && ok "upload-only app may not sign a replace: 403" || fail "upload-only app may not sign a replace"
test "$(curl -s -o /dev/null -w '%{http_code}' -H "$EH" -H "$JS" -d '{"replace":true}' "$B/api/v1/sign/upload")" = 400 \
    && ok "replace without id: 400" || fail "replace without id"
test "$(curl -s -o /dev/null -w '%{http_code}' -H "$EH" -H "$JS" -d '{"id":"nope-nope","replace":true}' "$B/api/v1/sign/upload")" = 404 \
    && ok "replace of an unknown image: 404" || fail "replace of an unknown image"
test "$(curl -s -o /dev/null -w '%{http_code}' -H "$EH" -H "$JS" -d "{\"id\":\"$ID\",\"replace\":true,\"access\":\"private\"}" "$B/api/v1/sign/upload")" = 400 \
    && ok "replace with access: 400" || fail "replace with access"
SIG=$(curl -fs -H "$EH" -H "$JS" -d "{\"id\":\"$ID\",\"replace\":true,\"version\":1}" "$B/api/v1/sign/upload")
echo "$SIG" | J "d['fields']['replace']=='true' and d['fields']['version']=='1' and d['fields']['id']=='$ID'" | grep -q True \
    && ok "signed fields carry id, replace, version" || fail "signed fields"

# ---- the browser's save
test "$(post_signed "$SIG" "$FIX/photo.png")" = 200 && ok "signed replace: 200" || fail "signed replace: $(cat "$WORK/out")"
J "d['id']=='$ID' and d['version']==2 and d['folder']=='team' and d['tags']==['a','b'] and d['format']=='png'" <"$WORK/out" | grep -q True \
    && ok "same id, version 2, folder and tags kept, new bytes" || fail "replace result: $(cat "$WORK/out")"
curl -fs -H "$EH" "$B/api/v1/images/$ID/versions" | J "[v['version'] for v in d['versions']]" | grep -q "1" \
    && ok "version 1 is kept" || fail "version 1 kept"
test "$(curl -fs "$B/img/$ID" -o /dev/null -w '%{size_download}')" != "$W1" && ok "/img/<id> serves the edit" || fail "/img serves the edit"

# the same signature again: version 1 is no longer current -> 409, nothing changes
test "$(post_signed "$SIG" "$FIX/photo.jpg")" = 409 && ok "stale edit (version 1): 409" || fail "stale edit: $(cat "$WORK/out")"
grep -q "version 2" "$WORK/out" && ok "409 says which version is current" || fail "409 message"
curl -fs -H "$EH" "$B/api/v1/images/$ID" | J "d['version']" | grep -qx 2 && ok "still version 2" || fail "still version 2"

# tampering: change a signed field -> 401
BAD=$(echo "$SIG" | python3 -c "import sys,json;d=json.load(sys.stdin);d['fields']['id']='other';print(json.dumps(d))")
test "$(post_signed "$BAD" "$FIX/photo.jpg")" = 401 && ok "changed id: 401" || fail "changed id"
# a plain signed upload with replace added by hand -> 401 (not covered by the signature)
PLAIN=$(curl -fs -H "Authorization: Bearer $UK" -H "$JS" -d "{\"id\":\"$ID\"}" "$B/api/v1/sign/upload")
test "$(post_signed "$PLAIN" "$FIX/photo.jpg" --form-string replace=true)" = 401 && ok "replace added to a plain signature: 401" || fail "replace added by hand"
# extra fields on a replace -> 400
SIG2=$(curl -fs -H "$EH" -H "$JS" -d "{\"id\":\"$ID\",\"replace\":true}" "$B/api/v1/sign/upload")
test "$(post_signed "$SIG2" "$FIX/photo.jpg" --form-string folder=x)" = 401 && ok "folder added to a signed replace: 401" || fail "folder on replace"
# without version: always saves
test "$(post_signed "$SIG2" "$FIX/photo.jpg")" = 200 && J "d['version']" <"$WORK/out" | grep -qx 3 && ok "replace without version: version 3" || fail "replace without version"
# write permission taken away after signing -> 403
EID=$(echo "$EDITOR" | J "d['id']")
SIG3=$(curl -fs -H "$EH" -H "$JS" -d "{\"id\":\"$ID\",\"replace\":true}" "$B/api/v1/sign/upload")
curl -fs -X PATCH -H "$H" -H "$JS" -d '{"permissions":["upload","read"]}' "$B/api/v1/apps/$EID" >/dev/null
test "$(post_signed "$SIG3" "$FIX/photo.jpg")" = 403 && ok "write taken away after signing: 403" || fail "write taken away: $(cat "$WORK/out")"

# keyed replace through /upload, and PUT ?ifVersion
test "$(curl -s -o "$WORK/out" -w '%{http_code}' -H "$H" -F "file=@$FIX/photo.png" -F id=$ID -F replace=true -F version=3 "$B/api/v1/upload")" = 200 \
    && J "d['version']" <"$WORK/out" | grep -qx 4 && ok "root: /upload replace=true version=3 -> version 4" || fail "root replace: $(cat "$WORK/out")"
test "$(curl -s -o /dev/null -w '%{http_code}' -X PUT -H "$H" -F "file=@$FIX/photo.png" "$B/api/v1/images/$ID?ifVersion=3")" = 409 \
    && ok "PUT ?ifVersion=3 when it is 4: 409" || fail "PUT ifVersion"
test "$(curl -s -o /dev/null -w '%{http_code}' -X PUT -H "$H" -F "file=@$FIX/photo.png" "$B/api/v1/images/$ID?ifVersion=4")" = 200 \
    && ok "PUT ?ifVersion=4: 200" || fail "PUT ifVersion ok"
test "$(curl -s -o /dev/null -w '%{http_code}' -X PUT -H "$H" -F "file=@$FIX/photo.png" "$B/api/v1/images/$ID?ifVersion=x")" = 400 \
    && ok "PUT ?ifVersion=x: 400" || fail "PUT ifVersion bad"

# moderated folder: an edit goes back to the queue
QID=$(curl -fs -H "$H" -F "file=@$FIX/photo.jpg" -F folder=queue "$B/api/v1/upload" | J "d['id']")
curl -fs -X POST -H "$H" "$B/api/v1/images/$QID/approve" >/dev/null
test "$(curl -s -o "$WORK/out" -w '%{http_code}' -H "$H" -F "file=@$FIX/photo.png" -F id=$QID -F replace=true "$B/api/v1/upload")" = 200 \
    && J "d['moderation']['status']" <"$WORK/out" | grep -qx pending && ok "edit in a moderated folder: pending again" || fail "moderated edit: $(cat "$WORK/out")"
curl -fs -H "$H" "$B/api/v1/audit?action=image.replace" | J "d['total']>=5" | grep -q True && ok "audit: image.replace" || fail "audit"

OK=1
echo "replace API: $PASS checks passed"
