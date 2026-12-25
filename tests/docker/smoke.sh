#!/usr/bin/env bash
# Smoke test of a built imagepp container image (used by .github/workflows/docker.yml).
#   tests/docker/smoke.sh imagepp:test
set -Eeuo pipefail
IMAGE=${1:?usage: smoke.sh IMAGE}
cd "$(dirname "$0")/../fixtures"
PORT=4100
NAME=imagepp-smoke-$$
KEY=$(openssl rand -hex 32)
cleanup() { docker logs "$NAME" 2>&1 | tail -30 || true; docker rm -f "$NAME" >/dev/null 2>&1 || true; docker volume rm -f "$NAME" >/dev/null 2>&1 || true; }
trap cleanup EXIT
ok() { echo "ok - $*"; }
code() { curl -s -o /dev/null -w '%{http_code}' "$@"; }
J() { python3 -c "import sys,json;d=json.load(sys.stdin);print($1)"; }
magic() { head -c "$2" "$1" | tail -c "$3"; }

start() {
    docker run -d --name "$NAME" -p "127.0.0.1:$PORT:4000" -v "$NAME:/data" \
        -e API_KEY="$KEY" -e MASTER_SECRET="$(openssl rand -hex 32)" -e ALLOW_PDF=true "$IMAGE" >/dev/null
    for _ in $(seq 1 60); do curl -fs "localhost:$PORT/health" >/dev/null && return; sleep 1; done
    echo "no /health after 60 s"; exit 1
}
start
B="http://localhost:$PORT"
H="Authorization: Bearer $KEY"
curl -fs "$B/health"; echo; ok "/health"
curl -fs "$B/admin/" | grep -q "imagepp dashboard" && ok "/admin: dashboard page from /opt/imagepp/admin"
curl -fs -c /tmp/smoke-jar -H 'Content-Type: application/json' -d "{\"key\":\"$KEY\"}" "$B/api/v1/session" | grep -q csrfToken \
    && curl -fs -b /tmp/smoke-jar "$B/api/v1/stats" | grep -q '"images"' && ok "dashboard login (cookie) + /api/v1/stats"

test "$(docker exec "$NAME" id -u)" = 10001 && ok "runs as non-root user 10001"
docker exec "$NAME" test -s /usr/share/doc/imagepp/THIRD-PARTY-NOTICES.md && ok "third-party notices in the image"
docker exec "$NAME" sh -c 'test -s "$FACE_CASCADE"' && ok "face cascade present"
docker exec "$NAME" sh -c 'command -v sqlite3 && command -v rclone && command -v imagepp-backup' >/dev/null && ok "backup tools present"
test "$(docker exec "$NAME" sh -c 'echo $NODE_ENV')" = production && ok "NODE_ENV=production"

test "$(code -F file=@photo.png "$B/api/v1/upload")" = 401 && ok "upload without key: 401"
ID=$(curl -fs -H "$H" -F file=@photo.png "$B/api/v1/upload" | J "d['id']")
curl -fs -o /tmp/got.png "$B/img/$ID" && cmp /tmp/got.png photo.png && ok "upload + original back byte-identical"
curl -fs -o /tmp/t.webp "$B/img/w_32,h_32,c_fill,f_webp/$ID"
test "$(magic /tmp/t.webp 12 4)" = WEBP && ok "transform to WebP"
curl -fs -o /tmp/t.avif "$B/img/w_32,f_avif/$ID"
test "$(magic /tmp/t.avif 8 4)" = ftyp && ok "AVIF encoding (libheif + aom)"
# 0.26.0: the image's libvips is the fixed one (Araham7/libvips), with several threads per image,
# and libheif 1.23.7, so libvips 8.19 still reads HEIC / AVIF uploads (older libheif = untrusted loader)
curl -fs -H "$H" "$B/api/v1/system" | J "d['libvipsThreadpoolFix'] is True and d['libvipsThreads'] > 1" | grep -q True \
    && ok "fixed libvips (threadpool fix), $(curl -fs -H "$H" "$B/api/v1/system" | J "d['libvipsThreads']") libvips threads per image"
A=$(curl -fs -H "$H" -F file=@/tmp/t.avif "$B/api/v1/upload" | J "d['id']")
curl -fs -o /tmp/a.png "$B/img/w_16,f_png/$A" && test "$(magic /tmp/a.png 4 3)" = PNG && ok "AVIF upload read back (libheif 1.23.7)"
# the fuzzer's GIF that crashed an unfixed libvips with several threads: 200 uploads, 8 at a time
seq 1 200 | xargs -P 8 -I{} curl -s -o /dev/null -H "$H" -F file=@fuzz-threadpool-race.gif "$B/api/v1/upload"
curl -fs "$B/health" >/dev/null && test "$(docker inspect -f '{{.RestartCount}} {{.State.Running}}' "$NAME")" = "0 true" \
    && ok "200 corrupt GIF uploads with several libvips threads: server still up"
F=$(curl -fs -H "$H" -F file=@face.jpg "$B/api/v1/upload" | J "d['id']")
curl -fs -o /tmp/f.png "$B/img/w_48,h_48,c_thumb,g_face,f_png/$F"
test "$(magic /tmp/f.png 4 3)" = PNG && ok "face crop (OpenCV)"
curl -fs -o /dev/null "$B/img/w_120,e_pixelate_faces/$F" && ok "face pixelate"
curl -fs -o /dev/null "$B/img/w_200/l_text:arial_30_bold:Hello,co_white,g_south/$F" && ok "text layer (fonts)"
P=$(curl -fs -H "$H" -F file=@pages.pdf "$B/api/v1/upload" | J "d['id'] if d['pages']>1 else ''")
test -n "$P" && ok "PDF upload (ALLOW_PDF=true)"
curl -fs -o /tmp/p.png "$B/img/pg_2,w_100,f_png/$P"
test "$(magic /tmp/p.png 4 3)" = PNG && ok "PDF page 2 rendered"
G=$(curl -fs -H "$H" -F file=@anim.gif "$B/api/v1/upload" | J "d['id'] if d['animated'] else ''")
curl -fs -o /tmp/a.gif "$B/img/w_24,f_gif/$G" && test "$(magic /tmp/a.gif 3 3)" = GIF && ok "animated GIF"
# Stage 10d: the models and Tesseract are in the image
curl -fs -H "$H" "$B/api/v1/ai" | J "all(d['features'][k]['available'] for k in ['tagging','ocr','moderation','backgroundRemoval','enhance','objectRemoval'])" | grep -q True \
    && ok "AI: every model in /opt/imagepp/models, Tesseract with English"
C=$(curl -fs -H "$H" -F file=@cat.jpg "$B/api/v1/upload" | J "d['id']")
curl -fs -H "$H" -X POST "$B/api/v1/images/$C/analyze" | J "'cat' in [t['tag'] for t in d['analysis']['tags']]" | grep -q True && ok "AI tags (cat)"
curl -fs -o /tmp/bg.png "$B/img/w_120,e_background_removal/$C" && test "$(magic /tmp/bg.png 4 3)" = PNG && ok "AI background removal"

# Stage 11: ffmpeg in the image: a video in pieces (resumable), a transcode, a poster, HLS
docker exec "$NAME" sh -c 'command -v ffmpeg && command -v ffprobe' >/dev/null || { echo "FAIL - no ffmpeg in the image"; exit 1; }
ok "ffmpeg + ffprobe present"
LOC=$(curl -fs -D - -o /dev/null -X POST -H "$H" -H "Upload-Length: $(stat -c %s clip.mp4)" "$B/api/v1/uploads" | tr -d '\r' | sed -n 's/^[Ll]ocation: //p')
curl -fs -X PATCH -H 'Upload-Offset: 0' -H 'Content-Type: application/offset+octet-stream' --data-binary @clip.mp4 "$B$LOC" >/dev/null
V=$(curl -fs -H "$H" -F "upload=${LOC##*/}" -F id=smoke-clip "$B/api/v1/upload" | J "d['id'] if d['kind']=='video' else ''")
test "$V" = smoke-clip && ok "video upload (resumable)"
test "$(curl -s -o /tmp/v.mp4 -w '%{http_code} %{content_type}' "$B/img/w_160,du_1,f_mp4/$V")" = "200 video/mp4" \
    && test "$(magic /tmp/v.mp4 8 4)" = ftyp && ok "video transcode (H.264)"
curl -fs -o /tmp/v.jpg "$B/img/w_160,f_jpg/$V" && test "$(magic /tmp/v.jpg 3 3 | od -An -tx1 | tr -d ' ')" = ffd8ff && ok "video poster"
curl -fs "$B/img/sp_hls/$V" | grep -q EXT-X-STREAM-INF && ok "HLS playlist"

for _ in $(seq 1 45); do
    s=$(docker inspect -f '{{.State.Health.Status}}' "$NAME"); [[ "$s" == healthy ]] && break; sleep 1
done
test "$s" = healthy && ok "Docker HEALTHCHECK: healthy"

docker restart "$NAME" >/dev/null
for _ in $(seq 1 60); do curl -fs "$B/health" >/dev/null && break; sleep 1; done
curl -fs -o /tmp/got2.png "$B/img/$ID" && cmp /tmp/got2.png photo.png && ok "data kept across a restart (volume /data)"
echo "all smoke tests passed"
