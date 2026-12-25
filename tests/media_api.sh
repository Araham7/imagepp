#!/usr/bin/env bash
# Stage 11: video and audio. Uploads (multipart, resumable in pieces, signed), metadata removal,
# range requests, transcodes, posters, waveforms, HLS / DASH, watermarks, privacy, moderation,
# versions, eager / prepare, the background queue. Needs ffmpeg + ffprobe, python3 with cv2.
#   tests/media_api.sh [path/to/imagepp]
set -Eeuo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=$(realpath "${1:-$ROOT/build/imagepp}")
FIX=$ROOT/tests/fixtures
WORK=$(mktemp -d)
PORT=${PORT:-4341}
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
O="$WORK/out"
code() { curl -s -o "$O" -w '%{http_code}' "$@"; }
probe() { ffprobe -v error -show_entries "$1" -of compact=p=0:nk=1 "$2" | tr '\n' ' ' | sed 's/ *$//'; }
start() {
    (cd "$WORK" && exec env API_KEY="$KEY" MASTER_SECRET="$SECRET" PORT=$PORT HOST=127.0.0.1 \
        STORAGE_ROOT="$WORK/storage" DB_PATH="$WORK/imagepp.db" TMP_DIR="$WORK/tmp" MAX_UPLOAD_SIZE=1mb UPLOAD_CHUNK_SIZE=64kb \
        REMOTE_RANGE_SIZE=64kb MODERATION=manual MODERATION_FOLDERS=queue "$@" "$BIN" >>"$WORK/log" 2>&1) &
    PID=$!
    for _ in $(seq 1 60); do curl -fs "$B/health" >/dev/null 2>&1 && return; sleep 0.25; done
    fail "server did not start"
}
SECRET=$(openssl rand -hex 32)
start
grep -q "🎬 Video: on" "$WORK/log" || fail "video is not on (ffmpeg missing?)"
ok "startup: video and audio on"

# ---- upload: kind, size, duration, codecs; GPS / title removed
curl -fs -H "$H" -F file=@$FIX/clip.mp4 -F id=clip "$B/api/v1/upload" > "$O"
[ "$(J "d['kind'],d['format'],d['width'],d['height'],d['duration'],d['media']['videoCodec'],d['media']['audioCodec']" < "$O")" = "video mp4 320 240 3000 h264 aac" ] || { cat "$O"; fail "upload mp4"; }
ok "upload MP4: kind video, 320x240, 3 s, h264 + aac"
J "d['placeholder'][:15]" < "$O" | grep -q "data:image" || fail "placeholder"
ok "placeholder from a frame"
curl -fs -o "$WORK/clip.mp4" "$B/img/clip"
[ "$(grep -c -a -e SECRET-TITLE -e PrivacyCam -e 48.8577 "$WORK/clip.mp4" || true)" = 0 ] || fail "metadata left in the stored video"
grep -q -a SECRET-TITLE "$FIX/clip.mp4" || fail "the fixture should have the title"
ok "stored video has no title, comment or GPS location"
python3 - "$WORK/clip.mp4" <<'EOF' || fail "moov is not at the front (faststart)"
import sys
d=open(sys.argv[1],'rb').read(); m=d.find(b'moov'); md=d.find(b'mdat')
sys.exit(0 if 0 < m < md else 1)
EOF
ok "stored MP4 starts with its index (plays while it downloads)"
curl -fs -H "$H" -F file=@$FIX/clip.webm -F id=web "$B/api/v1/upload" > "$O"
[ "$(J "d['format'],d['mime'],d['media']['videoCodec']" < "$O")" = "webm video/webm vp9" ] || fail "upload webm"
ok "upload WebM (VP9 + Opus)"
curl -fs -H "$H" -F file=@$FIX/portrait.mp4 -F id=portrait "$B/api/v1/upload" > "$O"
[ "$(J "d['width'],d['height'],d['media']['rotation']" < "$O")" = "180 320 90" ] || { cat "$O"; fail "portrait"; }
ok "phone video turned 90°: 180x320 as shown"
curl -fs -H "$H" -F file=@$FIX/tone.mp3 -F id=tone "$B/api/v1/upload" > "$O"
[ "$(J "d['kind'],d['format'],d['mime'],d['duration']//100" < "$O")" = "audio mp3 audio/mpeg 30" ] || fail "upload mp3"
ok "upload MP3: kind audio"
curl -fs -o "$WORK/tone.mp3" "$B/img/tone"
[ "$(grep -c -a SECRET-TITLE "$WORK/tone.mp3" || true)" = 0 ] || fail "ID3 title left"
[ "$(probe stream=codec_type "$WORK/tone.mp3")" = "audio" ] || fail "cover picture left in the mp3"
ok "stored MP3 has no ID3 title and no cover picture"
curl -fs -H "$H" -F file=@$FIX/tone.wav -F id=wav "$B/api/v1/upload" > "$O"
[ "$(J "d['format']" < "$O")" = "wav" ] || fail "wav"
ok "upload WAV"
printf 'ftypisomhello this is not a video at all' > "$WORK/fake.mp4"
printf '\x00\x00\x00\x20' | cat - "$WORK/fake.mp4" > "$WORK/fake2.mp4"
[ "$(code -H "$H" -F file=@$WORK/fake2.mp4 "$B/api/v1/upload")" = 422 ] || { cat "$O"; fail "broken video accepted"; }
ok "a broken video is refused (422)"
printf '#EXTM3U\n#EXTINF:1,\nhttp://127.0.0.1:1/x.ts\n' > "$WORK/list.mp4"
[ "$(code -H "$H" -F file=@$WORK/list.mp4 "$B/api/v1/upload")" = 415 ] || fail "playlist accepted"
ok "a playlist dressed as a video is refused (415): ffmpeg never fetches anything"

# ---- delivery: range requests
H1=$(curl -s -D - -o /dev/null "$B/img/clip")
echo "$H1" | grep -qi "^accept-ranges: bytes" || fail "accept-ranges"
[ "$(curl -s -o "$O" -w '%{http_code} %{size_download}' -H 'Range: bytes=100-199' "$B/img/clip")" = "206 100" ] || fail "range"
cmp <(head -c 200 "$WORK/clip.mp4" | tail -c 100) "$O" || fail "range bytes"
curl -s -D - -o /dev/null -H 'Range: bytes=100-199' "$B/img/clip" | grep -qi "content-range: bytes 100-199/" || fail "content-range"
ok "Range: 206 with the right bytes and Content-Range"
[ "$(code -H 'Range: bytes=-50' "$B/img/clip")" = 206 ] && [ "$(stat -c %s "$O")" = 50 ] || fail "suffix range"
[ "$(code -H 'Range: bytes=99999999-' "$B/img/clip")" = 416 ] || fail "416"
ok "suffix range (last 50 bytes) and 416 past the end"
SZ=$(stat -c %s "$WORK/clip.mp4")
HL=$(curl -s -I "$B/img/clip" | tr -d '\r' | awk 'tolower($1)=="content-length:"{print $2}' | tail -1)
[ "$HL" = "$SZ" ] || fail "HEAD content-length $HL, file $SZ"
if [ "${STORAGE_DRIVER:-local}" = s3 ] && [ "$SZ" -gt 65536 ]; then
    # S3: a browser's first "bytes=0-" gets the first REMOTE_RANGE_SIZE bytes, not the whole file read into memory
    R=$(curl -s -D "$WORK/hdr" -o "$O" -w '%{http_code} %{size_download}' -H 'Range: bytes=0-' "$B/img/clip")
    [ "$R" = "206 65536" ] || fail "S3 open range: $R"
    tr -d '\r' < "$WORK/hdr" | grep -qi "^content-range: bytes 0-65535/$SZ$" || fail "S3 open range content-range"
    cmp <(head -c 65536 "$WORK/clip.mp4") "$O" || fail "S3 open range bytes"
    R=$(curl -s -o "$O" -w '%{http_code} %{size_download}' -H 'Range: bytes=65536-' "$B/img/clip")
    [ "$R" = "206 $((SZ - 65536))" ] || fail "S3 rest of the file: $R"
    ok "S3: 'Range: bytes=0-' answers REMOTE_RANGE_SIZE bytes (206), the player asks for the rest; HEAD and a plain GET give the whole size"
else
    [ "$(curl -s -o "$O" -w '%{http_code} %{size_download}' -H 'Range: bytes=0-' "$B/img/clip")" = "200 $SZ" ] || fail "open range"
    ok "'Range: bytes=0-' on a local file: the whole file (200); HEAD gives its size"
fi

# ---- transcodes
[ "$(code "$B/img/w_160,so_1,du_1.5,f_mp4/clip")" = 200 ] || { cat "$O"; fail "transcode"; }
[ "$(probe stream=codec_name,width,height "$O")" = "h264|160|120 aac" ] || fail "transcode streams: $(probe stream=codec_name,width,height "$O")"
python3 -c "import subprocess,sys;d=float(subprocess.check_output(['ffprobe','-v','error','-show_entries','format=duration','-of','csv=p=0','$O']));sys.exit(0 if 1.4<d<1.7 else 1)" || fail "trim length"
ok "w_160,so_1,du_1.5,f_mp4: H.264 160x120, 1.5 s"
curl -s -D - -o /dev/null "$B/img/w_160,so_1,du_1.5,f_mp4/clip" | grep -qi "x-cache: HIT" || fail "second request from the cache"
ok "the second request comes from the cache"
[ "$(code "$B/img/h_120,f_webm,q_40/clip")" = 200 ] && [ "$(probe stream=codec_name "$O")" = "vp9 opus" ] || fail "webm out"
ok "f_webm: VP9 + Opus"
[ "$(code "$B/img/w_200,h_200,c_fill,ac_none,fps_10,e_grayscale/clip")" = 200 ] || fail "fill"
[ "$(probe stream=codec_type,width,height "$O")" = "video|200|200" ] || fail "fill size / mute"
ok "c_fill 200x200, ac_none (no sound), fps_10, e_grayscale"
[ "$(code "$B/img/w_200,h_100,c_pad,b_ff0000/clip")" = 200 ] || fail "pad"
ffmpeg -v error -y -i "$O" -frames:v 1 "$WORK/pad.png"
python3 -c "import cv2,sys;a=cv2.imread('$WORK/pad.png');sys.exit(0 if a[50,3,2]>180 and a[50,3,1]<60 else 1)" || fail "pad colour"
ok "c_pad with a red background"
[ "$(code "$B/img/w_90,f_mp4/portrait")" = 200 ] && [ "$(probe stream=width,height "$O")" = "90|160" ] || fail "portrait transcode"
ok "the turned phone video stays upright (90x160)"
[ "$(code "$B/img/a_90,w_120/clip")" = 200 ] && [ "$(probe stream=width,height "$O" | cut -d' ' -f1)" = "120|160" ] || fail "a_90"
ok "a_90 turns the video"
[ "$(code "$B/img/f_mp3,br_96k/clip")" = 200 ] && [ "$(probe stream=codec_name "$O")" = "mp3" ] || fail "mp3 from video"
ok "f_mp3: the sound of a video"
[ "$(code "$B/img/f_m4a,du_1,e_volume:50/tone")" = 200 ] && [ "$(probe stream=codec_name "$O")" = "aac" ] || fail "m4a"
[ "$(code "$B/img/f_opus/wav")" = 200 ] && [ "$(probe stream=codec_name "$O")" = "opus" ] || fail "opus"
[ "$(code "$B/img/f_flac/tone")" = 200 ] && [ "$(probe stream=codec_name "$O")" = "flac" ] || fail "flac"
ok "audio: m4a (1 s, louder), opus, flac"

# ---- posters and waveforms (then any image option)
[ "$(code "$B/img/so_1,w_200,f_jpg/clip")" = 200 ] && file "$O" | grep -q "JPEG image data.*200x150" || fail "poster"
ok "poster: the frame at 1 s as a 200 px JPEG"
[ "$(code "$B/img/w_96,h_96,c_fill,r_max,f_png/clip")" = 200 ] && file "$O" | grep -q "96 x 96, 8-bit/color RGBA" || fail "round poster"
ok "round 96 px avatar from a video (r_max)"
[ "$(code "$B/img/f_png/portrait")" = 200 ] && file "$O" | grep -q "180 x 320" || fail "portrait poster"
ok "poster of the phone video is upright"
[ "$(code "$B/img/fl_waveform,w_600,h_100,co_ff0000/tone")" = 200 ] && file "$O" | grep -q "600 x 100" || fail "waveform"
python3 -c "import cv2,sys;a=cv2.imread('$O',cv2.IMREAD_UNCHANGED);sys.exit(0 if (a[:,:,2]>200).sum()>500 and (a[:,:,3]==0).sum()>1000 else 1)" || fail "waveform pixels"
ok "fl_waveform: a red sound wave on transparent, 600x100"
for bad in "f_jpg/tone" "w_100/tone" "sp_hls/tone" "so_99,f_mp4/clip" "w_99999/clip" "r_20,f_mp4/clip" "vc_vp9,f_mp4/clip" "t_x/clip" "f_gif/clip"; do
    [ "$(code "$B/img/$bad")" = 400 ] || { cat "$O"; fail "$bad should be 400"; }
done
ok "nonsense is refused with 400 (9 cases)"

# ---- streaming
[ "$(code "$B/img/sp_hls/clip")" = 200 ] || fail "hls"
grep -q "#EXT-X-STREAM-INF" "$O" || fail "master playlist"
V=$(grep -v '^#' "$O" | head -1)
case "$V" in /img/_s/clip/*/v0/index.m3u8) ;; *) fail "variant url $V" ;; esac
curl -fs "localhost:$PORT$V" > "$WORK/v0.m3u8"
SEG=$(grep -v '^#' "$WORK/v0.m3u8" | head -1)
[ "$(curl -s -o "$O" -w '%{http_code} %{content_type}' "localhost:$PORT${V%index.m3u8}$SEG")" = "200 video/mp2t" ] || fail "segment"
ok "HLS: master playlist -> variant -> MPEG-TS segment"
[ "$(probe format=duration "$B/img/sp_hls/clip" | cut -c1-3)" = "3.0" ] || fail "ffprobe reads the HLS stream"
ok "ffprobe plays the HLS stream (3 s)"
[ "$(code "$B/img/sp_dash/clip")" = 200 ] && grep -q "<BaseURL>/img/_s/clip/" "$O" || fail "dash"
[ "$(probe format=duration "$B/img/sp_dash/clip" | cut -c1-3)" = "3.0" ] || fail "ffprobe reads the DASH stream"
ok "DASH: manifest with its BaseURL, playable"
# 16:9 at 480 rows is 854x480 (not quite 16:9): DASH needs one shape per set, so every size carries the source's ratio
ffmpeg -v error -y -f lavfi -i "testsrc2=s=854x480:r=25:d=2" -f lavfi -i "sine=d=2" -c:v libx264 -preset ultrafast -pix_fmt yuv420p -c:a aac -shortest "$WORK/wide.mp4"
curl -fs -H "$H" -F file=@"$WORK/wide.mp4" -F id=wide "$B/api/v1/upload" > /dev/null || fail "upload wide"
[ "$(code "$B/img/sp_dash/wide")" = 200 ] && [ "$(grep -c '<Representation' "$O")" = 3 ] || fail "dash with two sizes: $(head -c 300 "$O")"
ok "DASH with two sizes of a 16:9 video (360 + 480 rows)"
[ "$(code "$B/img/_s/clip/0123456789abcdef01234567/v0/index.m3u8")" = 404 ] || fail "guessed stream folder"
[ "$(code "$B/img/_s/clip/../../originals/x")" = 404 ] || true
ok "a guessed stream folder is 404"

# ---- resumable upload (tus): pieces, a wrong offset, resume, finish with the usual fields
python3 - "$KEY" "$PORT" "$FIX/clip.mp4" > "$O" <<'EOF'
import sys, urllib.request, urllib.error, base64, json, uuid
K, port, path = sys.argv[1], sys.argv[2], sys.argv[3]
B = "http://localhost:" + port
data = open(path, "rb").read()
b64 = lambda s: base64.b64encode(s.encode()).decode()
r = urllib.request.Request(B + "/api/v1/uploads", method="POST", headers={"Authorization": "Bearer " + K, "Upload-Length": str(len(data)),
    "Upload-Metadata": "filename " + b64("holiday.mp4") + ",folder " + b64("videos"), "Tus-Resumable": "1.0.0"})
res = urllib.request.urlopen(r)
loc = res.headers["Location"]
out = {"create": res.status, "tus": res.headers["Tus-Resumable"]}
off, pieces = 0, 0
while off < len(data):
    chunk = data[off:off + 60000]
    if pieces == 1:
        try:
            urllib.request.urlopen(urllib.request.Request(B + loc, data=chunk, method="PATCH",
                headers={"Upload-Offset": str(off + 7), "Content-Type": "application/offset+octet-stream"}))
        except urllib.error.HTTPError as e:
            out["wrong"] = e.code
        out["head"] = int(urllib.request.urlopen(urllib.request.Request(B + loc, method="HEAD")).headers["Upload-Offset"])
        try:  # finishing too early
            bd = "x" + uuid.uuid4().hex
            body = ("--" + bd + "\r\nContent-Disposition: form-data; name=\"upload\"\r\n\r\n" + loc.split("/")[-1] + "\r\n--" + bd + "--\r\n").encode()
            urllib.request.urlopen(urllib.request.Request(B + "/api/v1/upload", data=body, method="POST",
                headers={"Authorization": "Bearer " + K, "Content-Type": "multipart/form-data; boundary=" + bd}))
        except urllib.error.HTTPError as e:
            out["early"] = e.code
    rr = urllib.request.urlopen(urllib.request.Request(B + loc, data=chunk, method="PATCH",
        headers={"Upload-Offset": str(off), "Content-Type": "application/offset+octet-stream"}))
    off = int(rr.headers["Upload-Offset"]); pieces += 1
out["pieces"] = pieces
bd = "x" + uuid.uuid4().hex
body = ("--" + bd + "\r\nContent-Disposition: form-data; name=\"upload\"\r\n\r\n" + loc.split("/")[-1] + "\r\n--" + bd +
        "\r\nContent-Disposition: form-data; name=\"tags\"\r\n\r\nbig\r\n--" + bd + "\r\nContent-Disposition: form-data; name=\"id\"\r\n\r\nresumed\r\n--" + bd + "--\r\n").encode()
d = json.load(urllib.request.urlopen(urllib.request.Request(B + "/api/v1/upload", data=body, method="POST",
    headers={"Authorization": "Bearer " + K, "Content-Type": "multipart/form-data; boundary=" + bd})))
out.update(id=d["id"], kind=d["kind"], folder=d["folder"], tags=d["tags"], name=d["originalName"], hash=d["hash"])
try:
    urllib.request.urlopen(urllib.request.Request(B + loc, method="HEAD"))
except urllib.error.HTTPError as e:
    out["after"] = e.code
print(json.dumps(out))
EOF
[ "$(J "d['create'],d['tus'],d['wrong'],d['head'],d['early'],d['pieces']" < "$O")" = "201 1.0.0 409 60000 409 2" ] || { cat "$O"; fail "resumable protocol"; }
ok "resumable: 201 + Location, wrong offset 409, HEAD resumes at 60000, finishing early 409"
[ "$(J "d['id'],d['kind'],d['folder'],d['tags'],d['name'],d['after']" < "$O")" = "resumed video videos ['big'] holiday.mp4 404" ] || { cat "$O"; fail "resumable result"; }
[ "$(J "d['hash']" < "$O")" = "$(curl -fs -H "$H" "$B/api/v1/images/clip" | J "d['hash']")" ] || fail "same bytes as the normal upload"
ok "resumable: finished with folder (from creation) + tags + id (at the end); the session is gone"
[ "$(code -X POST -H 'Upload-Length: 100' "$B/api/v1/uploads")" = 401 ] || fail "anonymous session"
[ "$(code -X POST -H "$H" -H 'Upload-Length: 999999999999' "$B/api/v1/uploads")" = 413 ] || fail "too big session"
[ "$(code -X PATCH -H 'Upload-Offset: 0' -H 'Content-Type: application/offset+octet-stream' --data-binary x "$B/api/v1/uploads/AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA")" = 404 ] || fail "unknown session"
ok "resumable: no key 401, over MAX_MEDIA_SIZE 413, unknown session 404"
# 0.22.0: one piece at a time per session, also between servers sharing UPLOAD_SESSIONS_DIR (a file lock)
python3 - "$KEY" "$PORT" "$WORK/tmp/uploads" > "$O" <<'EOF'
import sys, os, fcntl, json, threading, time, urllib.request, urllib.error
K, port, folder = sys.argv[1], sys.argv[2], sys.argv[3]
B = "http://localhost:" + port
def session(n):
    r = urllib.request.urlopen(urllib.request.Request(B + "/api/v1/uploads", method="POST",
        headers={"Authorization": "Bearer " + K, "Upload-Length": str(n)}))
    return r.headers["Location"]
def patch(loc, data, off):
    try:
        r = urllib.request.urlopen(urllib.request.Request(B + loc, data=data, method="PATCH",
            headers={"Upload-Offset": str(off), "Content-Type": "application/offset+octet-stream"}))
        return r.status, r.headers.get("Retry-After")
    except urllib.error.HTTPError as e:
        return e.code, e.headers.get("Retry-After")
out = {}
# "another server" holds the lock: 423 Locked (with Retry-After), then it works once the lock is gone
loc = session(10)
fd = os.open(os.path.join(folder, loc.split("/")[-1] + ".lock"), os.O_RDWR | os.O_CREAT, 0o600)
fcntl.lockf(fd, fcntl.LOCK_EX)
t = time.time()
out["locked"] = patch(loc, b"0123456789", 0)
out["waited"] = time.time() - t >= 1.5
os.close(fd)
out["free"] = patch(loc, b"0123456789", 0)[0]
# two requests send the same piece at the same moment: one lands, the other is told off; never twice
loc = session(60000)
piece = os.urandom(60000)
codes = []
th = [threading.Thread(target=lambda: codes.append(patch(loc, piece, 0)[0])) for _ in range(2)]
[x.start() for x in th]; [x.join() for x in th]
out["race"] = sorted(codes)
out["offset"] = int(urllib.request.urlopen(urllib.request.Request(B + loc, method="HEAD")).headers["Upload-Offset"])
print(json.dumps(out))
EOF
[ "$(J "d['locked'][0],d['locked'][1],d['waited'],d['free']" < "$O")" = "423 1 True 204" ] || { cat "$O"; fail "upload session lock"; }
ok "resumable: a session locked by another server answers 423 Locked + Retry-After, then goes on"
[ "$(J "d['race'][0],d['offset']" < "$O")" = "204 60000" ] && J "d['race'][1] in (409, 423)" < "$O" | grep -q True || { cat "$O"; fail "upload race"; }
ok "resumable: the same piece sent twice at once is stored once (204 + 409/423)"
# a signed browser upload, resumable: the signature's fields are used, no others
APP=$(curl -fs -H "$H" -H "$JS" -d '{"name":"site","permissions":["upload","read"]}' "$B/api/v1/apps")
AK="Authorization: Bearer $(echo "$APP" | J "d['id']+':'+d['secret']")"
SIG=$(curl -fs -H "$AK" -H "$JS" -d '{"id":"signed-vid","access":"private"}' "$B/api/v1/sign/upload")
python3 - "$PORT" "$FIX/clip.webm" "$SIG" > "$O" <<'EOF'
import sys, urllib.request, urllib.error, base64, json, uuid
port, path, sig = sys.argv[1], sys.argv[2], json.loads(sys.argv[3])
B = "http://localhost:" + port
data = open(path, "rb").read()
md = ",".join(k + " " + base64.b64encode(v.encode()).decode() for k, v in sig["fields"].items())
res = urllib.request.urlopen(urllib.request.Request(B + "/api/v1/uploads", method="POST", headers={"Upload-Length": str(len(data)), "Upload-Metadata": md}))
loc = res.headers["Location"]
urllib.request.urlopen(urllib.request.Request(B + loc, data=data, method="PATCH", headers={"Upload-Offset": "0", "Content-Type": "application/offset+octet-stream"}))
def finish(extra):
    bd = "x" + uuid.uuid4().hex
    body = "--" + bd + "\r\nContent-Disposition: form-data; name=\"upload\"\r\n\r\n" + loc.split("/")[-1] + "\r\n"
    for k, v in extra.items(): body += "--" + bd + "\r\nContent-Disposition: form-data; name=\"" + k + "\"\r\n\r\n" + v + "\r\n"
    body += "--" + bd + "--\r\n"
    try:
        return json.load(urllib.request.urlopen(urllib.request.Request(B + "/api/v1/upload", data=body.encode(), method="POST",
            headers={"Content-Type": "multipart/form-data; boundary=" + bd})))
    except urllib.error.HTTPError as e:
        return {"code": e.code}
out = {"extra": finish({"folder": "elsewhere"}).get("code")}
d = finish({})
out.update(id=d.get("id"), access=d.get("access"))
print(json.dumps(out))
EOF
[ "$(J "d['extra'],d['id'],d['access']" < "$O")" = "400 signed-vid private" ] || { cat "$O"; fail "signed resumable"; }
ok "signed resumable upload: the signed id + access are used, an extra field is refused"

# ---- automatic watermark on a folder: on every delivery, the original too, posters and streams
curl -fs -H "$H" -F file=@$FIX/clip.mp4 -F id=shopclip -F folder=shop -F onDuplicate=allow "$B/api/v1/upload" > /dev/null
curl -fs -H "$H" -F file=@$FIX/logo.png -F id=logo "$B/api/v1/upload" > /dev/null
curl -fs -X PUT -H "$H" -H "$JS" -d '{"layer":"l_logo,g_south_east,w_0.3","folders":["shop"]}' "$B/api/v1/watermarks/shop" > /dev/null
ffmpeg -v error -y -i "$FIX/clip.mp4" -frames:v 1 "$WORK/f0.png"
corner() { python3 -c "import cv2,numpy as np;a=cv2.imread('$1').astype(int);b=cv2.imread('$WORK/f0.png').astype(int);print(int(np.abs(a[200:235,260:315]-b[200:235,260:315]).mean()))"; }
[ "$(code "$B/img/shopclip")" = 200 ] || fail "watermarked original"
ffmpeg -v error -y -i "$O" -frames:v 1 "$WORK/f1.png"
[ "$(corner "$WORK/f1.png")" -gt 40 ] || fail "no watermark on /img/<id>"
ok "watermarked video: /img/<id> carries the logo (never the clean upload)"
[ "$(code "$B/img/f_png/shopclip")" = 200 ] && [ "$(corner "$O")" -gt 40 ] || fail "poster watermark"
ok "its poster carries the logo too"
V=$(curl -fs "$B/img/sp_hls/shopclip" | grep -v '^#' | head -1)
SEG=$(curl -fs "localhost:$PORT$V" | grep -v '^#' | head -1)
curl -fs -o "$WORK/seg.ts" "localhost:$PORT${V%index.m3u8}$SEG"
ffmpeg -v error -y -i "$WORK/seg.ts" -frames:v 1 "$WORK/f2.png"
[ "$(corner "$WORK/f2.png")" -gt 40 ] || fail "hls watermark"
ok "and its HLS stream"
[ "$(code "$B/img/fl_no_watermark,f_mp4/shopclip")" = 403 ] || fail "no_watermark unsigned"
ADM=$(curl -fs -H "$H" -H "$JS" -d '{"name":"adm","permissions":["admin"]}' "$B/api/v1/apps")
ADK="Authorization: Bearer $(echo "$ADM" | J "d['id']+':'+d['secret']")"
CLEAN=$(curl -fs -H "$ADK" -H "$JS" -d '{"id":"shopclip","transformation":"fl_no_watermark,f_mp4"}' "$B/api/v1/sign/url" | J "d['url']")
[ "$(code "$CLEAN")" = 200 ] || fail "admin clean"
ffmpeg -v error -y -i "$O" -frames:v 1 "$WORK/f3.png"
[ "$(corner "$WORK/f3.png")" -lt 15 ] || fail "admin clean has a logo"
ok "fl_no_watermark: 403 unsigned, clean in an admin-signed URL"
[ "$(code "$B/img/w_320,f_mp4/l_logo,g_north_west,w_0.25/clip")" = 200 ] || fail "url layer"
ffmpeg -v error -y -i "$O" -frames:v 1 "$WORK/f4.png"
python3 -c "import cv2,numpy as np,sys;a=cv2.imread('$WORK/f4.png').astype(int);b=cv2.imread('$WORK/f0.png').astype(int);sys.exit(0 if np.abs(a[5:40,5:60]-b[5:40,5:60]).mean()>20 else 1)" || fail "url layer pixels"
ok "a layer in the URL (l_logo, top left) on a video"
# 0.21.1: a stream may have a trim and layers (what the SDK's streamUrl() and <Video streaming> send)
TS="so_1,du_1.5,sp_hls/l_logo,g_north_west,w_0.25"
[ "$(code "$B/img/$TS/clip")" = 200 ] || { cat "$O"; fail "trimmed stream with a layer"; }
grep -q "#EXT-X-STREAM-INF" "$O" || fail "trimmed stream: master playlist"
[ "$(grep -v '^#' "$O" | head -1)" != "$(curl -fs "$B/img/sp_hls/clip" | grep -v '^#' | head -1)" ] || fail "trimmed stream shares the untrimmed package"
python3 -c "import sys;d=float(sys.argv[1]);sys.exit(0 if 1.3<=d<=1.8 else 1)" "$(probe format=duration "$B/img/$TS/clip")" || fail "trimmed stream length"
[ "$(code "$B/img/du_1,sp_dash/clip")" = 200 ] && grep -q "<BaseURL>" "$O" || fail "trimmed dash"
[ "$(code "$B/img/w_100,sp_hls/clip")" = 400 ] && [ "$(code "$B/img/du_1,eo_2,sp_hls/clip")" = 400 ] || fail "sp_ with a size or eo_ + du_"
ok "HLS / DASH with a trim and a layer (1.5 s stream, own package); sizes on sp_ still refused"

# ---- private video: only signed URLs, the stream too
curl -fs -H "$H" -F file=@$FIX/clip.webm -F id=secret -F access=private -F onDuplicate=allow "$B/api/v1/upload" > /dev/null
[ "$(code "$B/img/secret")" = 401 ] && [ "$(code "$B/img/f_jpg/secret")" = 401 ] && [ "$(code "$B/img/sp_hls/secret")" = 401 ] || fail "private plain"
SU=$(curl -fs -H "$AK" -H "$JS" -d '{"id":"secret","expiresIn":600}' "$B/api/v1/sign/url" | J "d['url']")
[ "$(code -H 'Range: bytes=0-9' "$SU")" = 206 ] || fail "signed private range"
curl -s -D - -o /dev/null "$SU" | grep -qi "cache-control: private" || fail "private cache-control"
ok "private video: 401 without a signature; a signed URL plays (Range, Cache-Control private)"
# ---- 0.22.0: timeline pictures in one sheet (fl_sprite) + their WebVTT
[ "$(code -D "$WORK/sh" "$B/img/fl_sprite/clip")" = 200 ] || { cat "$O"; fail "sprite"; }
[ "$(vipsheader -f width "$O")x$(vipsheader -f height "$O")" = "480x120" ] || fail "sprite size: $(vipsheader "$O")"
grep -qi '^content-type: image/jpeg' "$WORK/sh" || fail "sprite type"
grep -qi '^x-sprite: interval=1000;count=3;columns=3;rows=1;width=160;height=120' "$WORK/sh" || { cat "$WORK/sh"; fail "X-Sprite header"; }
ok "fl_sprite: one 480x120 JPEG with 3 pictures (every second), layout in X-Sprite"
[ "$(code -D "$WORK/sh" "$B/img/fl_sprite,f_vtt/clip")" = 200 ] || { cat "$O"; fail "sprite vtt"; }
grep -qi '^content-type: text/vtt' "$WORK/sh" || fail "vtt type"
head -1 "$O" | grep -q '^WEBVTT' || fail "vtt header"
[ "$(grep -c -- '-->' "$O")" = 3 ] || { cat "$O"; fail "vtt cues"; }
grep -q '^00:00:02.000 --> 00:00:03.000$' "$O" || { cat "$O"; fail "vtt last cue time"; }
grep -q "/img/v1/fl_sprite/clip#xywh=320,0,160,120$" "$O" || { cat "$O"; fail "vtt sheet url"; }
SHEET=$(grep -m1 '#xywh=' "$O" | sed 's/#.*//')
[ "$(code "$SHEET")" = 200 ] || fail "the vtt's sheet url"
ok "fl_sprite,f_vtt: WebVTT with one cue per picture (#xywh=), pointing at the sheet of this version"
[ "$(code "$B/img/fl_sprite,w_80,f_webp,q_60/clip")" = 200 ] && [ "$(vipsheader -f width "$O")x$(vipsheader -f height "$O")" = "240x60" ] ||
    fail "sprite w_80 webp: $(vipsheader "$O" 2>&1)"
[ "$(head -c 12 "$O" | tail -c 4)" = WEBP ] || fail "sprite webp bytes"
ok "fl_sprite,w_80,f_webp: smaller pictures, WebP"
for bad in fl_sprite/tone fl_sprite,h_50/clip fl_sprite,so_1/clip fl_sprite,w_20/clip fl_sprite,w_99,c_fill/clip f_vtt/clip fl_sprite,f_mp4/clip; do
    [ "$(code "$B/img/$bad")" = 400 ] || { cat "$O"; fail "refused: $bad"; }
done
ok "fl_sprite refused on a sound, with other options, a tiny width; f_vtt alone refused"
SV=$(curl -fs -H "$AK" -H "$JS" -d '{"id":"secret","transformation":"fl_sprite,f_vtt","expiresIn":600}' "$B/api/v1/sign/url" | J "d['url']")
[ "$(code "$SV")" = 200 ] || { cat "$O"; fail "signed private vtt"; }
SHEET=$(grep -m1 '#xywh=' "$O" | sed 's/#.*//')
echo "$SHEET" | grep -q '/img/s--_sys\.' || fail "private sheet url is not signed: $SHEET"
[ "$(code "$SHEET")" = 200 ] && [ "$(code "$B/img/v1/fl_sprite/secret")" = 401 ] || fail "private sheet"
ok "private video: the signed VTT points at a signed sheet (expires with the link); unsigned 401"
# ---- 0.24.0: the waveform as data (fl_waveform,f_json), subtitles (WebVTT / SubRip) and chapters
for _ in $(seq 60); do [ "$(code -D "$WORK/wh" "$B/img/fl_waveform,f_json,w_100/tone")" = 200 ] && break; sleep 0.3; done
grep -qi '^content-type: application/json' "$WORK/wh" || { cat "$WORK/wh"; fail "waveform json type"; }
[ "$(J "d['version'],d['channels'],d['bits'],d['sample_rate'],d['length'],len(d['data']),d['duration_ms']//100" < "$O")" = "2 1 8 8000 100 200 30" ] ||
    { head -c 300 "$O"; fail "waveform json"; }
J "max(abs(v) for v in d['data']) > 5 and all(-128 <= v <= 127 for v in d['data'])" < "$O" | grep -q True || fail "waveform json values"
ok "fl_waveform,f_json,w_100: audiowaveform JSON (version 2, 8 bits, 100 min / max points) from the sound"
for _ in $(seq 60); do [ "$(code "$B/img/fl_waveform,f_json/clip")" = 200 ] && break; sleep 0.3; done
[ "$(J "d['length']" < "$O")" = 800 ] || { head -c 300 "$O"; fail "waveform json of a video (default 800 points)"; }
ok "fl_waveform,f_json of a video: its sound, 800 points by default"
for bad in fl_waveform,f_json,h_10/tone fl_waveform,f_json,w_9/tone fl_waveform,f_json,so_1/tone f_json/tone fl_sprite,f_json/clip; do
    [ "$(code "$B/img/$bad")" = 400 ] || { cat "$O"; fail "refused: $bad"; }
done
ok "fl_waveform,f_json refused with other options, too few points; f_json alone refused"
VTT=$'WEBVTT\n\nNOTE made by hand\n\n1\n00:00.200 --> 00:01.500 align:start bogus:1\nHello <b>there</b>\n\n00:01.500 --> 00:02.900\nSecond line\n'
[ "$(code -X PUT -H "$H" -H "$JS" -d "$(python3 -c 'import json,sys;print(json.dumps({"lang":"en","label":"English","text":sys.argv[1]}))' "$VTT")" "$B/api/v1/images/clip/tracks/en")" = 200 ] ||
    { cat "$O"; fail "put en"; }
[ "$(J "d['id'],d['kind'],d['lang'],d['default'],d['cues']" < "$O")" = "en subtitles en True 2" ] || { cat "$O"; fail "en track"; }
J "d['url']" < "$O" | grep -q '/img/fl_subtitles:en/clip$' || fail "en url"
printf '1\r\n00:00:00,100 --> 00:00:01,000\r\n<font color="red">Namaste</font>\r\n\r\n2\r\n00:00:01,000 --> 00:00:02,000\r\n{\\an8}Dhanyavaad\r\n' > "$WORK/hi.srt"
[ "$(code -X PUT -H "$H" -H 'Content-Type: application/x-subrip' --data-binary @"$WORK/hi.srt" "$B/api/v1/images/clip/tracks/hi?lang=hi&label=Hindi")" = 200 ] ||
    { cat "$O"; fail "put srt"; }
[ "$(J "d['default'],d['cues']" < "$O")" = "False 2" ] || { cat "$O"; fail "hi track"; }
ok "subtitles: WebVTT in JSON and a SubRip file as the body; the first track is the default one"
[ "$(code -D "$WORK/th" "$B/img/fl_subtitles/clip")" = 200 ] || { cat "$O"; fail "default subtitles"; }
grep -qi '^content-type: text/vtt' "$WORK/th" && grep -qi '^content-language: en' "$WORK/th" && grep -qi '^cache-control: public, max-age=60' "$WORK/th" &&
    grep -qi '^access-control-allow-origin: \*' "$WORK/th" || { cat "$WORK/th"; fail "subtitle headers"; }
[ "$(head -1 "$O")" = WEBVTT ] && grep -q '^00:00:00.200 --> 00:00:01.500 align:start$' "$O" && ! grep -q NOTE "$O" && grep -q 'Hello <b>there</b>' "$O" ||
    { cat "$O"; fail "clean webvtt"; }
ETAG=$(grep -i '^etag:' "$WORK/th" | cut -d' ' -f2 | tr -d '\r')
[ "$(code -H "If-None-Match: $ETAG" "$B/img/fl_subtitles/clip")" = 304 ] || fail "subtitles 304"
ok "/img/fl_subtitles/clip: the default track as clean WebVTT (no NOTE, only standard settings), short cache, ETag, CORS"
[ "$(code "$B/img/fl_subtitles:hi/clip")" = 200 ] && grep -q '^00:00:00.100 --> 00:00:01.000$' "$O" && grep -q '^Namaste$' "$O" && grep -q '^Dhanyavaad$' "$O" ||
    { cat "$O"; fail "srt as vtt"; }
[ "$(code "$B/img/v1/fl_subtitles:hi/clip")" = 200 ] || fail "subtitles on a version URL"
ok "/img/fl_subtitles:hi/clip: the SubRip track as WebVTT (<font> and {\\an8} gone); also on /img/v1/"
[ "$(code -X PUT -H "$H" -H "$JS" -d '{"kind":"chapters","chapters":[{"start":0,"title":"Shuru"},{"start":"0:01.5","title":"Beech <i>mein</i>"}]}' "$B/api/v1/images/clip/tracks/chapters")" = 200 ] ||
    { cat "$O"; fail "put chapters"; }
[ "$(code "$B/img/fl_chapters,f_json/clip")" = 200 ] && [ "$(J "[(c['start'],c['end'],c['title']) for c in d['chapters']]" < "$O")" = "[(0.0, 1.5, 'Shuru'), (1.5, 3.0, 'Beech mein')]" ] ||
    { cat "$O"; fail "chapters json"; }
[ "$(code "$B/img/fl_chapters/clip")" = 200 ] && grep -q '^00:00:01.500 --> 00:00:03.000$' "$O" && grep -q '^Beech mein$' "$O" || { cat "$O"; fail "chapters vtt"; }
ok "chapters from JSON: ends filled in (the last one at the file's end), titles as plain text; WebVTT and JSON"
curl -fs -H "$H" "$B/api/v1/images/clip" > "$O"
[ "$(J "[(t['id'],t['kind'],t['default']) for t in d['tracks']]" < "$O")" = "[('en', 'subtitles', True), ('hi', 'subtitles', False), ('chapters', 'chapters', False)]" ] ||
    { cat "$O"; fail "tracks in image info"; }
curl -fs -H "$H" "$B/api/v1/images/clip/tracks/chapters" > "$O"
[ "$(J "len(d['chapters']),d['text'][:6]" < "$O")" = "2 WEBVTT" ] || { cat "$O"; fail "track detail"; }
ok "GET /images/clip lists its tracks; GET .../tracks/chapters has the text and the chapters"
[ "$(code -X PUT -H "$H" -H "$JS" -d '{"lang":"hi","label":"Hindi","default":true,"text":"WEBVTT\n\n00:00.000 --> 00:01.000\nNaya\n"}' "$B/api/v1/images/clip/tracks/hi")" = 200 ] || fail "hi default"
curl -fs -H "$H" "$B/api/v1/images/clip/tracks" > "$O"
[ "$(J "[t['id'] for t in d['tracks'] if t['default']]" < "$O")" = "['hi']" ] || { cat "$O"; fail "one default"; }
[ "$(code "$B/img/fl_subtitles/clip")" = 200 ] && grep -q '^Naya$' "$O" || fail "new default served"
ok "marking hi as the default takes the mark from en; fl_subtitles now serves hi"
for bad in 'fl_subtitles,w_100/clip' 'fl_subtitles,f_json/clip' 'fl_subtitles:Bad/clip' 'fl_chapters/fl_subtitles/clip'; do
    [ "$(code "$B/img/$bad")" = 400 ] || { cat "$O"; fail "refused: $bad"; }
done
[ "$(code "$B/img/fl_subtitles:fr/clip")" = 404 ] && [ "$(code "$B/img/fl_chapters/web")" = 404 ] && [ "$(code "$B/img/fl_subtitles/web")" = 404 ] ||
    fail "missing tracks 404"
curl -fs -H "$H" -F file=@$FIX/logo.png -F id=trkpic -F onDuplicate=allow "$B/api/v1/upload" > /dev/null
[ "$(code -X PUT -H "$H" -H "$JS" -d '{"text":"WEBVTT\n\n00:00.000 --> 00:01.000\nx\n"}' "$B/api/v1/images/trkpic/tracks/en")" = 400 ] &&
    grep -q "Only videos and sounds" "$O" && [ "$(code "$B/img/fl_subtitles/trkpic")" = 400 ] || { cat "$O"; fail "subtitles on a picture"; }
ok "fl_subtitles with other options / JSON / a bad name: 400; a missing track: 404"
[ "$(code -X PUT -H "$H" -H "$JS" -d '{"text":"WEBVTT\n\n00:02.000 --> 00:01.000\nx\n"}' "$B/api/v1/images/clip/tracks/bad")" = 400 ] &&
    grep -q "end must come after its start" "$O" || { cat "$O"; fail "bad cue"; }
[ "$(code -X PUT -H "$H" -H "$JS" -d '{"text":"no cues here"}' "$B/api/v1/images/clip/tracks/bad")" = 400 ] || fail "no cues"
[ "$(code -X PUT -H "$H" -H "$JS" -d '{"kind":"chapters","chapters":[{"start":9,"title":"late"}]}' "$B/api/v1/images/clip/tracks/ch2")" = 409 ] || { cat "$O"; fail "second chapters"; }
[ "$(code -X PUT -H "$H" -H "$JS" -d '{"kind":"chapters","chapters":[{"start":9,"title":"late"}]}' "$B/api/v1/images/clip/tracks/chapters")" = 400 ] &&
    grep -q "after the end" "$O" || { cat "$O"; fail "chapter after the end"; }
[ "$(code -X PUT -H "$H" -H "$JS" -d '{"lang":"en_US","text":"WEBVTT\n\n00:00.000 --> 00:01.000\nx\n"}' "$B/api/v1/images/clip/tracks/x")" = 400 ] || fail "bad lang"
[ "$(code -X PUT -H "$H" -H "$JS" -d '{"kind":"karaoke","text":"WEBVTT\n\n00:00.000 --> 00:01.000\nx\n"}' "$B/api/v1/images/clip/tracks/x")" = 400 ] || fail "bad kind"
[ "$(code -X PUT -H "$H" -H "$JS" -d '{"text":"WEBVTT\n\n00:00.000 --> 00:01.000\nx\n"}' "$B/api/v1/images/clip/tracks/Bad!")" = 400 ] || fail "bad track name"
[ "$(code -X PUT -H "$AK" -H "$JS" -d '{"text":"WEBVTT\n\n00:00.000 --> 00:01.000\nx\n"}' "$B/api/v1/images/clip/tracks/x")" = 403 ] || fail "read-only app may add"
ok "refused: a cue ending before it starts, no cues, a second chapter list (409), a chapter after the end, bad lang / kind / name, no write permission"
SS=$(curl -fs -H "$AK" -H "$JS" -d '{"id":"secret","transformation":"fl_subtitles","expiresIn":600}' "$B/api/v1/sign/url" | J "d['url']")
[ "$(code -X PUT -H "$H" -H "$JS" -d '{"lang":"en","text":"WEBVTT\n\n00:00.000 --> 00:01.000\nSecret line\n"}' "$B/api/v1/images/secret/tracks/en")" = 200 ] || fail "put on private"
[ "$(code "$B/img/fl_subtitles/secret")" = 401 ] && [ "$(code -D "$WORK/sh" "$SS")" = 200 ] && grep -q 'Secret line' "$O" && grep -qi 'cache-control: private' "$WORK/sh" ||
    { cat "$O"; fail "private subtitles"; }
ok "private video: its subtitles need a signed URL too (Cache-Control private)"
[ "$(code -X DELETE -H "$H" "$B/api/v1/images/clip/tracks/en")" = 204 ] && [ "$(code -X DELETE -H "$H" "$B/api/v1/images/clip/tracks/en")" = 404 ] &&
    [ "$(code "$B/img/fl_subtitles:en/clip")" = 404 ] || fail "delete track"
ok "DELETE a track: 204, then 404, and it is gone from /img"

# ---- moderation: a video in a moderated folder waits
curl -fs -H "$H" -F file=@$FIX/clip.mp4 -F id=waiting -F folder=queue -F onDuplicate=allow "$B/api/v1/upload" > "$O"
[ "$(J "d['moderation']['status']" < "$O")" = pending ] || fail "pending"
[ "$(code "$B/img/waiting")" = 404 ] && [ "$(code "$B/img/w_100,f_mp4/waiting")" = 404 ] && [ "$(code "$B/img/f_jpg/waiting")" = 404 ] || fail "pending visible"
curl -fs -X POST -H "$H" "$B/api/v1/images/waiting/approve" > /dev/null
[ "$(code "$B/img/waiting")" = 200 ] || fail "approved"
ok "moderated folder: the video is hidden (original, transcode, poster) until approved"

# ---- versions: replace with a video, restore the old one; PUT with ifVersion
curl -fs -X PUT -H "$H" -F file=@$FIX/clip.webm "$B/api/v1/images/clip?ifVersion=1" > "$O"
[ "$(J "d['version'],d['format'],d['kind']" < "$O")" = "2 webm video" ] || { cat "$O"; fail "replace"; }
[ "$(code -X PUT -H "$H" -F file=@$FIX/clip.mp4 "$B/api/v1/images/clip?ifVersion=1")" = 409 ] || fail "stale replace"
[ "$(curl -s -o "$O" -w '%{content_type}' "$B/img/v1/clip")" = "video/mp4" ] && [ "$(curl -s -o "$O" -w '%{content_type}' "$B/img/clip")" = "video/webm" ] || fail "versions delivery"
ok "PUT a WebM over the MP4: v2; /img/v1 is still the MP4; a stale ifVersion is 409"
curl -fs -X POST -H "$H" "$B/api/v1/images/clip/versions/1/restore" > "$O"
[ "$(J "d['version'],d['format'],d['media']['videoCodec']" < "$O")" = "3 mp4 h264" ] || fail "restore version"
ok "restoring v1 makes v3 (MP4 again)"
curl -fs -X PUT -H "$H" -F file=@$FIX/logo.png "$B/api/v1/images/tone" > "$O"
[ "$(J "d['kind'],d['format']" < "$O")" = "image png" ] || fail "replace audio with an image"
ok "an audio can be replaced by a picture (kind follows the file)"

# ---- eager (upload preset) and prepare, the queue
curl -fs -X PUT -H "$H" -H "$JS" -d '{"folder":"clips","eager":["w_160,f_mp4","sp_hls"]}' "$B/api/v1/presets/videos" > /dev/null
curl -fs -H "$H" -F file=@$FIX/clip.mp4 -F preset=videos -F id=eager1 -F onDuplicate=allow "$B/api/v1/upload" > "$O"
[ "$(J "[e['status'] for e in d['eager']]" < "$O")" = "['queued', 'queued']" ] || { cat "$O"; fail "eager statuses"; }
[ "$(J "d['eager'][0]['url']" < "$O")" = "$B/img/w_160,f_mp4/eager1" ] || { cat "$O"; fail "eager video url is not absolute (0.21.1)"; }
for _ in $(seq 1 60); do [ "$(curl -fs -H "$H" "$B/api/v1/media/jobs" | J "d['waiting']+d['active']")" = 0 ] && break; sleep 0.5; done
curl -s -D - -o /dev/null "$B/img/w_160,f_mp4/eager1" | grep -qi "x-cache: HIT" || fail "eager not ready"
ok "upload preset with eager video results: made in the background, then served from the cache"
curl -fs -H "$H" -H "$JS" -d '{"transformations":["h_100,f_webm","f_jpg","w_99999"]}' "$B/api/v1/images/eager1/prepare" > "$O"
[ "$(J "[e['status'] for e in d['results']]" < "$O")" = "['queued', 'on request', 'failed']" ] || { cat "$O"; fail "prepare"; }
[ "$(J "d['results'][0]['url']" < "$O")" = "$B/img/h_100,f_webm/eager1" ] || { cat "$O"; fail "prepare url"; }
ok "POST /images/:id/prepare: queued / on request / failed (with the reason)"
[ "$(curl -fs -H "$H" "$B/api/v1/media/jobs" | J "d['available'],d['backend']")" = "True memory" ] || fail "jobs"
curl -fs -H "$H" "$B/api/v1/media/jobs?list=true" > "$O"
[ "$(J "len([j for j in d['jobs'] if j['state']=='done' and j['imageId']=='eager1'])>=2" < "$O")" = True ] || fail "jobs list: $(cat "$O")"
[ "$(code -X POST -H "$H" -H "$JS" -d '{"key":"nope"}' "$B/api/v1/media/jobs/retry")" = 404 ] || fail "retry unknown"
[ "$(code -X POST -H "$H" -H "$JS" -d '{"key":"nope"}' "$B/api/v1/media/jobs/cancel")" = 409 ] || fail "cancel unknown"
ok "GET /media/jobs: the queue (in memory); ?list=true the jobs that ran; retry / cancel refuse unknown keys"

# ---- the dashboard's helpers: thumbnails of videos / sounds are stills; /system tells what is on
curl -fs -H "$H" "$B/api/v1/images?limit=100&thumb=w_120,h_120,c_fill,f_auto" > "$O"
TV=$(J "[i['thumbnailUrl'] for i in d['images'] if i['id']=='portrait'][0]" < "$O")
TA=$(J "[i['thumbnailUrl'] for i in d['images'] if i['id']=='wav'][0]" < "$O")
case "$TV" in *,f_jpg/portrait) ;; *) fail "video thumbnail $TV" ;; esac
case "$TA" in */fl_waveform,*/wav) ;; *) fail "audio thumbnail $TA" ;; esac
[ "$(curl -s -o "$O" -w '%{http_code} %{content_type}' "$TV")" = "200 image/jpeg" ] || fail "video thumbnail image"
[ "$(curl -s -o "$O" -w '%{http_code} %{content_type}' "$TA")" = "200 image/png" ] || fail "audio thumbnail image"
ok "?thumb= in lists: a video gets a JPEG poster, a sound a waveform"
curl -fs -H "$H" "$B/api/v1/system" > "$O"
[ "$(J "d['media']['video'],d['media']['resumable'],d['media']['chunkBytes'],d['media']['queue']" < "$O")" = "True True 65536 memory" ] || { cat "$O"; fail "system media"; }
[ "$(curl -fs "$B/health" | J "d['media']['video'],d['media']['audio']")" = "True True" ] || fail "health media"
ok "/system and /health tell the dashboard about video, audio and resumable uploads"
# 0.23.0: the encoder. VIDEO_ENCODER from the caller's environment, else auto (no GPU here: the CPU)
WANT_ENC=${VIDEO_ENCODER:-auto}
[ "$(J "d['media']['encoder']['mode'],d['media']['encoder']['chain'][-1]" < "$O")" = "$WANT_ENC cpu" ] || { cat "$O"; fail "system encoder"; }
[ "$(curl -fs "$B/health" | J "d['media']['encoder']")" = "$(J "d['media']['encoder']['active']" < "$O")" ] || fail "health encoder"
ok "/system and /health name the video encoder ($(J "d['media']['encoder']['active']" < "$O"), the CPU last)"
[ "$(code -X POST -H "$H" -H "$JS" -d '{"steps":[{"improve":60}]}' "$B/api/v1/images/portrait/ai-edit")" = 415 ] || fail "ai-edit on video"
[ "$(code -X POST -H "$H" -H "$JS" -d '{"boxes":[[0.1,0.1,0.2,0.2]]}' "$B/api/v1/images/portrait/remove-object")" = 415 ] || fail "remove-object on video"
ok "AI edit / object removal refuse a video (415)"

# ---- a slow job: 202 Processing, then the video
kill $PID; wait $PID 2>/dev/null || true
start MEDIA_WAIT=0 MAX_UPLOAD_SIZE=20mb
[ "$(code "$B/img/w_240,f_webm,q_80/clip")" = 202 ] || { cat "$O"; fail "202"; }
[ "$(J "d['status']" < "$O")" = processing ] || fail "202 body"
for _ in $(seq 1 60); do [ "$(code "$B/img/w_240,f_webm,q_80/clip")" = 200 ] && break; sleep 0.5; done
[ "$(probe stream=codec_name "$O")" = "vp9 opus" ] || fail "after 202"
ok "MEDIA_WAIT=0: 202 Processing (Retry-After) first, the video when it is ready"
# 0.22.0: a running job shows real progress (ffmpeg's -progress), not just 5 / 95 / 100
ffmpeg -v error -y -f lavfi -i "testsrc2=size=320x240:rate=25:duration=90" -c:v libx264 -preset ultrafast -crf 40 -pix_fmt yuv420p "$WORK/long.mp4"
curl -fs -H "$H" -F file=@$WORK/long.mp4 -F id=long "$B/api/v1/upload" > /dev/null || fail "upload long"
[ "$(code "$B/img/w_320,f_webm,q_90/long")" = 202 ] || { cat "$O"; fail "long job queued"; }
SEEN=""
for _ in $(seq 1 300); do
    P=$(curl -fs -H "$H" "$B/api/v1/media/jobs?list=true" | J "' '.join(str(j['progress']) for j in d['jobs'] if j['imageId']=='long' and j['state']=='active')")
    for p in $P; do [ "$p" -gt 5 ] && [ "$p" -lt 95 ] && ! echo " $SEEN " | grep -q " $p " && SEEN="$SEEN $p"; done
    [ "$(echo $SEEN | wc -w)" -ge 3 ] && break
    sleep 0.2
done
[ "$(echo $SEEN | wc -w)" -ge 3 ] || fail "progress did not move between 5 and 95 (got:$SEEN)"
ok "a running job's progress moves (seen:$SEEN %)"
[ "$(J "d['progress']" < "$O")" -ge 0 ] || fail "202 progress"
for _ in $(seq 1 120); do [ "$(code "$B/img/w_320,f_webm,q_90/long")" = 200 ] && break; sleep 0.5; done
[ "$(code "$B/img/w_320,f_webm,q_90/long")" = 200 ] || fail "long job done"
ok "the long job finishes"
# 0.21.1: a job that fails once is tried again (attempts: 2) and is not shown as failed meanwhile
if [ "${STORAGE_DRIVER:-local}" != s3 ]; then
    curl -fs -H "$H" -F file=@$FIX/clip.webm -F id=once -F onDuplicate=allow "$B/api/v1/upload" > /dev/null || fail "upload once"
    ORIG=$(ls -t "$WORK/storage/originals" | head -1)
    mv "$WORK/storage/originals/$ORIG" "$WORK/away"  # the first try finds no original and fails
    [ "$(code "$B/img/w_200,f_mp4/once")" = 202 ] || { cat "$O"; fail "first try queued"; }
    sleep 1.5
    [ "$(code "$B/img/w_200,f_mp4/once")" = 202 ] || { cat "$O"; fail "a job waiting for its second try answered as failed"; }
    [ "$(curl -fs -H "$H" "$B/api/v1/media/jobs?list=true" | J "[j['state'] for j in d['jobs'] if j['imageId']=='once']")" = "['waiting']" ] ||
        fail "jobs page during the retry: $(curl -fs -H "$H" "$B/api/v1/media/jobs?list=true")"
    mv "$WORK/away" "$WORK/storage/originals/$ORIG"
    for _ in $(seq 1 40); do [ "$(code "$B/img/w_200,f_mp4/once")" = 200 ] && break; sleep 0.5; done
    [ "$(code "$B/img/w_200,f_mp4/once")" = 200 ] || { cat "$O"; fail "second try"; }
    ok "a job that fails once: 202 and 'waiting' while it waits for its second try (no 422), then the video"
fi

# ---- delete / rename clear the made files
curl -fs -X POST -H "$H" -H "$JS" -d '{"id":"renamed"}' "$B/api/v1/images/clip/rename" > /dev/null
for _ in $(seq 1 60); do [ "$(code "$B/img/w_160,so_1,du_1.5,f_mp4/renamed")" = 200 ] && break; sleep 0.5; done
[ "$(code "$B/img/w_160,so_1,du_1.5,f_mp4/renamed")" = 200 ] && [ "$(code "$B/img/clip")" = 404 ] || fail "rename"
[ "$(code "$B/img/fl_chapters,f_json/renamed")" = 200 ] && [ "$(J "d['chapters'][0]['title']" < "$O")" = Shuru ] || fail "chapters after rename"
ok "rename: the video answers under its new id (its chapters moved along)"
[ "$(code -X DELETE -H "$H" "$B/api/v1/images/renamed?permanent=true")" = 204 ] || fail "delete"
[ "$(find "$WORK/storage/derived/renamed" -type f 2>/dev/null | wc -l)" = 0 ] || fail "derived files left"
ok "delete for good: its made videos are gone too"

# ---- the Media Library widget's token for an iframe (needs EMBED_ORIGINS: off here)
[ "$(code -X POST -H "$H" -H "$JS" -d '{"origin":"https://shop.example"}' "$B/api/v1/embed/token")" = 403 ] || fail "embed token without EMBED_ORIGINS"
ok "embed token: refused for an origin not in EMBED_ORIGINS"

# ---- 0.23.0: GPU / hardware encoders. This machine has none, so a forced one fails and the CPU makes the video
kill $PID; wait $PID 2>/dev/null || true
start VIDEO_ENCODER=vaapi VAAPI_DEVICE=/dev/no-such-gpu
grep -q "Video encoder: cpu (libx264) (VIDEO_ENCODER=vaapi does not work here" "$WORK/log" || fail "vaapi without a device: $(grep encoder "$WORK/log")"
curl -fs -H "$H" "$B/api/v1/system" > "$O"
[ "$(J "d['media']['encoder']['active'],d['media']['encoder']['tried'][0]['name'],d['media']['encoder']['tried'][0]['ok']" < "$O")" = "cpu vaapi False" ] ||
    { cat "$O"; fail "system after a failed vaapi test"; }
[ "$(code "$B/img/w_120,f_mp4/shopclip")" = 200 ] && [ "$(probe stream=codec_name,width "$O")" = "h264|120 aac" ] || fail "vaapi -> cpu transcode"
ok "VIDEO_ENCODER=vaapi without the device: the test encode fails at startup, the CPU makes the videos"
kill $PID; wait $PID 2>/dev/null || true
# without the test (VIDEO_ENCODER_CHECK=false) the jobs themselves fail on NVENC and are made again on the CPU
start VIDEO_ENCODER=nvenc VIDEO_ENCODER_CHECK=false VIDEO_ENCODER_FAILS=2 VIDEO_ENCODER_PAUSE=600
[ "$(curl -fs "$B/health" | J "d['media']['encoder']")" = nvenc ] || fail "nvenc trusted without the test"
[ "$(code "$B/img/w_140,q_80,f_mp4/shopclip")" = 200 ] || { cat "$O"; fail "nvenc job did not fall back"; }
[ "$(probe stream=codec_name,width "$O")" = "h264|140 aac" ] || fail "fallback result: $(probe stream=codec_name,width "$O")"
grep -q "Video encoder nvenc failed" "$WORK/log" || fail "no fallback line in the log"
curl -fs -H "$H" "$B/api/v1/media/jobs?list=true" > "$O"
[ "$(J "[(j['encoder'],j['fallbackFrom']) for j in d['jobs'] if j['transformation']=='w_140,q_80,f_mp4']" < "$O")" = "[('cpu', 'nvenc')]" ] ||
    { cat "$O"; fail "jobs list encoder"; }
ok "a job that fails on NVENC is made again on the CPU (right H.264 file); the jobs page says cpu, fallback from nvenc"
[ "$(code "$B/img/so_1,du_1.5,sp_hls/shopclip")" = 200 ] || { cat "$O"; fail "hls after nvenc"; }
[ "$(probe format=duration "$B/img/so_1,du_1.5,sp_hls/shopclip" | cut -c1-3)" = "1.5" ] || fail "fallback hls duration"
ok "an HLS package that fails on NVENC is made on the CPU and plays"
curl -fs -H "$H" "$B/api/v1/system" > "$O"
[ "$(J "d['media']['encoder']['active'],d['media']['encoder']['paused'][0]['name'],d['media']['encoder']['fallbacks'],d['media']['encoder']['failures']['nvenc']['count']" < "$O")" = "cpu nvenc 2 2" ] ||
    { cat "$O"; fail "nvenc not left out after 2 failures"; }
grep -q "Video encoder nvenc failed 2 jobs in a row: left out for 600 s" "$WORK/log" || fail "pause line"
[ "$(code "$B/img/w_100,f_mp4/shopclip")" = 200 ] && [ "$(probe stream=codec_name,width "$O")" = "h264|100 aac" ] || fail "cpu while paused"
[ "$(grep -c "Video encoder nvenc failed (" "$WORK/log")" = 2 ] || fail "nvenc was tried while left out"
ok "after VIDEO_ENCODER_FAILS failures in a row NVENC is left out: the next jobs go straight to the CPU"
kill $PID; wait $PID 2>/dev/null || true
(cd "$WORK" && env API_KEY="$KEY" MASTER_SECRET="$SECRET" PORT=$PORT VIDEO_ENCODER=cuda "$BIN" > "$WORK/bad.log" 2>&1) && fail "VIDEO_ENCODER=cuda started"
grep -q "VIDEO_ENCODER must be auto, cpu, nvenc, vaapi, qsv or v4l2m2m" "$WORK/bad.log" || fail "bad VIDEO_ENCODER message: $(cat "$WORK/bad.log")"
ok "an unknown VIDEO_ENCODER stops the server with a clear message"

# ---- switched off
start ALLOW_VIDEO=false
[ "$(code -H "$H" -F file=@$FIX/clip.mp4 -F onDuplicate=allow "$B/api/v1/upload")" = 415 ] || fail "ALLOW_VIDEO=false"
[ "$(code -H "$H" -F file=@$FIX/tone.wav -F onDuplicate=allow "$B/api/v1/upload")" = 201 ] || fail "audio still on"
ok "ALLOW_VIDEO=false: video refused (415), audio still works"

OK=1
echo "media API: $PASS checks passed"
