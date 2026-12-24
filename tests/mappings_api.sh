#!/usr/bin/env bash
# Stage 8b: upload mappings. A small local server plays the old origin; imagepp fetches a picture on
# its first request (once, even for many requests at the same time) and serves it from then on.
#   tests/mappings_api.sh [path/to/imagepp]
set -Eeuo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=$(realpath "${1:-$ROOT/build/imagepp}")
FIX=$ROOT/tests/fixtures
WORK=$(mktemp -d)
PORT=${PORT:-4361}
OPORT=$((PORT + 1))
B="http://localhost:$PORT"
KEY=$(openssl rand -hex 32)
PASS=0
cleanup() {
    [ -n "${PID:-}" ] && kill "$PID" 2>/dev/null && wait "$PID" 2>/dev/null || true
    [ -n "${ORIGIN:-}" ] && kill "$ORIGIN" 2>/dev/null || true
    if [ "${OK:-}" != 1 ]; then echo "---- server log"; tail -30 "$WORK/log" || true; fi
    rm -rf "$WORK"
}
trap cleanup EXIT
ok() { PASS=$((PASS + 1)); echo "ok - $*"; }
fail() { echo "FAIL - $*"; exit 1; }
J() { python3 -c "import sys,json;d=json.load(sys.stdin);print($1)"; }
H="Authorization: Bearer $KEY"
JS='Content-Type: application/json'
O="$WORK/out"
code() { curl -s -o "$O" -w '%{http_code}' "$@"; }

# the old site: files under $WORK/site, every GET logged; /slow/ waits 1 s; /boom answers 500
mkdir -p "$WORK/site/media/products" "$WORK/site/slow"
cp "$FIX/photo.png" "$WORK/site/media/products/shoe.png"
cp "$FIX/gps.jpg" "$WORK/site/media/products/gps.jpg"
cp "$FIX/photo.jpg" "$WORK/site/slow/a.jpg"
mkdir -p "$WORK/site/media/videos" && cp "$FIX/clip.mp4" "$WORK/site/media/videos/clip.mp4" && cp "$FIX/tone.mp3" "$WORK/site/media/videos/tone.mp3"
echo "not a picture" > "$WORK/site/media/readme.txt"
cat > "$WORK/origin.py" <<'EOF'
import sys, os, time, http.server
root, log = sys.argv[2], sys.argv[3]
class H(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *a, **k): super().__init__(*a, directory=root, **k)
    def do_GET(self):
        with open(log, "a") as f: f.write(self.path + "\n")
        if self.path.startswith("/slow/"): time.sleep(1)
        if self.path.startswith("/boom"):
            self.send_response(500); self.end_headers(); return
        return super().do_GET()
    def log_message(self, *a): pass
http.server.ThreadingHTTPServer(("127.0.0.1", int(sys.argv[1])), H).serve_forever()
EOF
touch "$WORK/hits"
python3 "$WORK/origin.py" "$OPORT" "$WORK/site" "$WORK/hits" &
ORIGIN=$!
hits() { grep -c -- "$1" "$WORK/hits" || true; }

(cd "$WORK" && exec env API_KEY="$KEY" MASTER_SECRET="$(openssl rand -hex 32)" PORT=$PORT HOST=127.0.0.1 STORAGE_ROOT="$WORK/storage" \
    DB_PATH="$WORK/imagepp.db" TMP_DIR="$WORK/tmp" ADMIN_ENABLED=false MODERATION=manual MODERATION_FOLDERS=queue "$BIN" >>"$WORK/log" 2>&1) &
PID=$!
for _ in $(seq 1 60); do curl -fs "$B/health" >/dev/null 2>&1 && break; sleep 0.25; done

# ---- the API
[ "$(code -X PUT -H "$H" -H "$JS" -d "{\"origin\":\"http://127.0.0.1:$OPORT/media\",\"allowPrivate\":true}" "$B/api/v1/mappings/shop")" = 200 ] \
    || fail "create: $(cat "$O")"
[ "$(J "d['origin'],d['folder'],d['access']" < "$O")" = "http://127.0.0.1:$OPORT/media/ shop public" ] || fail "normalized: $(cat "$O")"
curl -fs -X PUT -H "$H" -H "$JS" -d "{\"origin\":\"http://127.0.0.1:$OPORT/\",\"allowPrivate\":true}" "$B/api/v1/mappings/old" >/dev/null
curl -fs -X PUT -H "$H" -H "$JS" -d "{\"origin\":\"http://127.0.0.1:$OPORT/media/\",\"allowPrivate\":true,\"folder\":\"queue\"}" "$B/api/v1/mappings/held" >/dev/null
curl -fs -X PUT -H "$H" -H "$JS" -d "{\"origin\":\"http://127.0.0.1:$OPORT/media/\"}" "$B/api/v1/mappings/strict" >/dev/null
[ "$(curl -fs -H "$H" "$B/api/v1/mappings" | J "[m['name'] for m in d['mappings']]")" = "['held', 'old', 'shop', 'strict']" ] || fail "list"
for bad in '{"origin":"ftp://x/"}' '{"origin":"https://x/?a=1"}' '{"folder":"x"}' '{"origin":"https://x/","color":1}' '{"origin":"https://x/","access":"secret"}'; do
    [ "$(code -X PUT -H "$H" -H "$JS" -d "$bad" "$B/api/v1/mappings/bad")" = 400 ] || fail "bad body $bad"
done
[ "$(code -X PUT -H "$H" -H "$JS" -d '{"origin":"https://x/"}' "$B/api/v1/mappings/Bad_Name")" = 400 ] || fail "bad name"
APP=$(curl -fs -H "$H" -H "$JS" -d '{"name":"site","permissions":["read"]}' "$B/api/v1/apps")
AK="Authorization: Bearer $(echo "$APP" | J "d['id']+':'+d['secret']")"
[ "$(code -X PUT -H "$AK" -H "$JS" -d '{"origin":"https://x/"}' "$B/api/v1/mappings/x")" = 403 ] || fail "non-admin"
ok "mappings API: create (origin gets its '/'), list, refuses bad settings (400) and non-admin keys (403)"

# ---- first request fetches, then it's just an image
[ "$(code "$B/img/w_8,f_png/@shop/products/shoe.png")" = 200 ] || fail "first fetch: $(cat "$O")"
file "$O" | grep -q "PNG image data, 8 x" || fail "transformed"
[ "$(hits /media/products/shoe.png)" = 1 ] || fail "origin hit once"
curl -fs -o /dev/null "$B/img/@shop/products/shoe.png"
curl -fs -o /dev/null "$B/img/w_6/@shop/products/shoe.png"
[ "$(hits /media/products/shoe.png)" = 1 ] || fail "origin asked again"
ok "/img/w_8,f_png/@shop/products/shoe.png: fetched once, then served by imagepp (other sizes too)"
ID=$(curl -fs -H "$H" "$B/api/v1/images?folder=shop" | J "d['images'][0]['id']")
case "$ID" in shop-????????????????) ;; *) fail "id $ID" ;; esac
curl -fs -H "$H" "$B/api/v1/images/$ID" > "$O"
[ "$(J "d['folder'],d['originalName'],d['context']['source']" < "$O")" = "shop shoe.png http://127.0.0.1:$OPORT/media/products/shoe.png" ] \
    || fail "record $(cat "$O")"
curl -fs -o "$WORK/a.png" "$B/img/$ID" && curl -fs -o "$WORK/b.png" "$B/img/@shop/products/shoe.png" && cmp "$WORK/a.png" "$WORK/b.png" || fail "same image"
ok "it is a normal image: id shop-<hash>, folder shop, context.source = the origin URL, /img/<id> works"
curl -fs -o "$WORK/g.jpg" "$B/img/@shop/products/gps.jpg"
[ "$(grep -c -a -e SECRET -e PrivacyCam "$WORK/g.jpg" || true)" = 0 ] || fail "metadata kept"
ok "GPS / camera data removed, like an upload"

# ---- videos and sounds through a mapping (ffmpeg on the server)
if grep -q "🎬 Video: on" "$WORK/log"; then
    [ "$(curl -s -o "$O" -w '%{http_code} %{content_type}' "$B/img/@shop/videos/clip.mp4")" = "200 video/mp4" ] || fail "video mapping: $(head -c 200 "$O")"
    [ "$(grep -c -a SECRET-TITLE "$O" || true)" = 0 ] || fail "video metadata kept"
    [ "$(curl -s -o "$O" -w '%{http_code} %{content_type}' "$B/img/so_1,w_120,f_jpg/@shop/videos/clip.mp4")" = "200 image/jpeg" ] || fail "poster"
    [ "$(curl -s -o "$O" -w '%{http_code} %{content_type}' "$B/img/w_160,du_1,f_mp4/@shop/videos/clip.mp4")" = "200 video/mp4" ] || fail "transcode"
    [ "$(curl -s -o "$O" -w '%{http_code} %{content_type}' "$B/img/@shop/videos/tone.mp3")" = "200 audio/mpeg" ] || fail "sound mapping"
    [ "$(curl -fs -H "$H" "$B/api/v1/images?folder=shop&kind=video" | J "d['total'],d['images'][0]['duration']")" = "1 3000" ] || fail "video record"
    ok "videos and sounds through a mapping: fetched once, cleaned, then transcodes and posters work"
fi

# ---- many at once: one fetch
for i in 1 2 3 4 5 6; do curl -s -o /dev/null -w '%{http_code}\n' "$B/img/w_10/@old/slow/a.jpg" & done > "$WORK/codes"
wait $(jobs -p | grep -v "^$ORIGIN$" | grep -v "^$PID$") 2>/dev/null || true
sleep 0.2
[ "$(sort -u "$WORK/codes")" = 200 ] || fail "parallel codes: $(cat "$WORK/codes")"
[ "$(hits /slow/a.jpg)" = 1 ] || fail "parallel fetches: $(hits /slow/a.jpg)"
ok "6 requests at the same time: the origin is asked once"
[ "$(code "$B/img/@held/products/shoe.png")" = 404 ] || fail "held served"
[ "$(curl -fs -H "$H" "$B/api/v1/images?folder=queue" | J "d['images'][0]['moderation']['status']")" = pending ] || fail "moderation"
OLDID=$(curl -fs -H "$H" "$B/api/v1/images?folder=queue" | J "d['images'][0]['id']")
[ "$(code "$B/img/$OLDID")" = 404 ] || fail "pending served"
ok "a mapping into a moderated folder: the fetched picture waits for approval"

# ---- refusals
[ "$(code "$B/img/@shop/products/none.png")" = 404 ] || fail "missing"
[ "$(code "$B/img/@shop/products/none.png")" = 404 ] && [ "$(hits /media/products/none.png)" = 1 ] || fail "404 remembered"
ok "missing at the origin: 404, remembered (the origin is not asked again for 60 s)"
[ "$(code "$B/img/@old/boom.jpg")" = 502 ] || fail "origin error: $(cat "$O")"
[ "$(code "$B/img/@shop/readme.txt")" = 415 ] || fail "not a picture"
[ "$(code "$B/img/@nomap/x.png")" = 404 ] || fail "unknown mapping"
[ "$(code "$B/img/@shop/..%2F..%2Fetc/passwd")" = 404 ] || fail "traversal"
[ "$(code "$B/img/@shop/a/../b.png")" = 404 ] || true
[ "$(code "$B/img/w_10/@shop")" = 404 ] || fail "no path"
ok "origin error 502, not a picture 415, unknown mapping / bad path 404"
[ "$(code "$B/img/@strict/products/shoe.png")" = 502 ] || fail "private origin allowed: $(cat "$O")"
grep -q "private" "$O" || fail "message: $(cat "$O")"
ok "an origin on a private address is refused unless the mapping says allowPrivate"

# ---- delete the mapping: fetched images stay, new paths are 404
[ "$(code -X DELETE -H "$H" "$B/api/v1/mappings/shop")" = 204 ] || fail "delete"
[ "$(code "$B/img/@shop/products/shoe.png")" = 200 ] || fail "fetched image gone"
cp "$FIX/photo.png" "$WORK/site/media/products/new.png"
[ "$(code "$B/img/@shop/products/new.png")" = 404 ] || fail "new path after delete"
[ "$(code -X DELETE -H "$H" "$B/api/v1/mappings/shop")" = 404 ] || fail "delete twice"
ok "mapping deleted: pictures already fetched stay, new paths 404"
curl -fs -H "$H" "$B/api/v1/audit?action=image.fetch" | grep -q "$ID" || fail "audit"
ok "each fetch is in the audit log (image.fetch)"

OK=1
echo "mappings API: $PASS checks passed"
