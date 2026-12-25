#!/usr/bin/env bash
# 0.27.0: the seven problems the December 25 load test left open (loadtest/RESULTS.md), each checked
# against a running server:
#   2 memory goes back to the system after a burst     5 a new resumable upload counts in UPLOAD_RATE_LIMIT
#   3 duplicateOf lists 10 copies at most              6 no 40 ms Nagle delay on file answers (TCP_NODELAY)
#   4 resumable uploads in parallel (no global lock)   7 SQLite lists big folders from an index
#                                                      8 a finished video job wakes its request at once
# Needs Node.js 18+, python3, ffmpeg (for the 16 MB test file).
#   tests/fixes_api.sh [path/to/imagepp]
set -Eeuo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=$(realpath "${1:-$ROOT/build/imagepp}")
FIX=$ROOT/tests/fixtures
WORK=$(mktemp -d)
PORT=${PORT:-4371}
B="http://127.0.0.1:$PORT"
KEY=$(openssl rand -hex 32)
PASS=0
cleanup() {
    [ -n "${PID:-}" ] && kill "$PID" 2>/dev/null && wait "$PID" 2>/dev/null || true
    if [ "${OK:-}" != 1 ]; then echo "---- server log"; tail -30 "$WORK/log" || true; fi
    rm -rf "$WORK"
}
trap cleanup EXIT
ok() { PASS=$((PASS + 1)); echo "ok - $*"; }
fail() { echo "FAIL - $*"; exit 1; }
H="Authorization: Bearer $KEY"
O="$WORK/out"
code() { curl -s -o "$O" -w '%{http_code}' "$@"; }
J() { python3 -c "import sys,json;d=json.load(sys.stdin);print($1)" < "$O"; }
start() {  # start [ENV=value ...]
    [ -n "${PID:-}" ] && kill "$PID" 2>/dev/null && wait "$PID" 2>/dev/null || true
    (cd "$WORK" && exec env API_KEY="$KEY" PORT=$PORT HOST=127.0.0.1 STORAGE_ROOT="$WORK/storage" DB_PATH="$WORK/imagepp.db" \
        TMP_DIR="$WORK/tmp" API_RATE_LIMIT=1000000 "$@" "$BIN" >> "$WORK/log" 2>&1) &
    PID=$!
    for _ in $(seq 1 80); do curl -fs "$B/health" >/dev/null 2>&1 && return 0; sleep 0.25; done
    fail "the server did not start"
}
rss() { awk '/^VmRSS/{print $2}' /proc/$PID/status; }

# ------------------------------------------------------------------ 5. tus create in UPLOAD_RATE_LIMIT
start UPLOAD_RATE_LIMIT=3
for i in 1 2 3; do
    [ "$(code -X POST -H "$H" -H 'Upload-Length: 5' "$B/api/v1/uploads")" = 201 ] || fail "tus session $i"
done
[ "$(code -X POST -H "$H" -H 'Upload-Length: 5' "$B/api/v1/uploads")" = 429 ] || fail "4th tus session is not 429 (only API_RATE_LIMIT counted it)"
[ "$(code -H "$H" -F file=@"$FIX/cat.jpg" "$B/api/v1/upload")" = 429 ] || fail "upload after 3 sessions"
ok "a new resumable upload counts in UPLOAD_RATE_LIMIT (4th of 3: 429)"
start UPLOAD_RATE_LIMIT=2
python3 - "$KEY" "$PORT" "$FIX/clip.mp4" <<'EOF' || fail "a whole resumable upload counts once"
import sys, json, urllib.request, base64
K, P, path = sys.argv[1], sys.argv[2], sys.argv[3]
B = "http://127.0.0.1:" + P
data = open(path, "rb").read()
def call(method, url, body=None, headers={}):
    r = urllib.request.Request(B + url, data=body, method=method, headers={"Authorization": "Bearer " + K, **headers})
    try:
        return urllib.request.urlopen(r)
    except urllib.error.HTTPError as e:
        return e
for n in range(2):  # two whole resumable uploads with a limit of 2: create + finish = one upload
    r = call("POST", "/api/v1/uploads", headers={"Upload-Length": str(len(data)), "Upload-Metadata": "filename " + base64.b64encode(b"c.mp4").decode()})
    assert r.status == 201, r.status
    sid = json.loads(r.read())["id"]
    r = call("PATCH", "/api/v1/uploads/" + sid, data, {"Upload-Offset": "0", "Content-Type": "application/offset+octet-stream"})
    assert r.status == 204, r.status
    bnd = "xYz"
    form = ("--%s\r\nContent-Disposition: form-data; name=\"upload\"\r\n\r\n%s\r\n--%s--\r\n" % (bnd, sid, bnd)).encode()
    r = call("POST", "/api/v1/upload", form, {"Content-Type": "multipart/form-data; boundary=" + bnd})
    assert r.status == 201, (n, r.status, r.read())
r = call("POST", "/api/v1/uploads", headers={"Upload-Length": "5"})
assert r.status == 429, r.status
EOF
ok "a whole resumable upload (start + finish) is one upload in the limit, not two"

# ------------------------------------------------------------------ 3. duplicateOf: 10 at most
start ON_DUPLICATE=allow
for i in $(seq 1 14); do
    [ "$(code -H "$H" -F file=@"$FIX/cat.jpg" -F id=dup$((100 + i)) "$B/api/v1/upload")" = 201 ] || fail "duplicate upload $i"
done
[ "$(J 'len(d["duplicateOf"]), d["duplicateCount"], d["duplicateOf"][0], d["duplicateOf"][-1]')" = "10 13 dup101 dup110" ] ||
    fail "duplicateOf: $(J 'len(d["duplicateOf"]), d.get("duplicateCount")')"
ok "the 14th copy lists the oldest 10 in duplicateOf and duplicateCount 13"
[ "$(code -H "$H" "$B/api/v1/images/dup114/duplicates?limit=5&offset=10")" = 200 ] || fail "duplicates page"
[ "$(J 'd["count"], len(d["duplicates"]), d["duplicates"][0]["id"], d["limit"], d["offset"]')" = "13 3 dup111 5 10" ] ||
    fail "duplicates page: $(cat "$O" | head -c 300)"
code -H "$H" "$B/api/v1/images/dup114/duplicates" > /dev/null
[ "$(J 'd["count"], len(d["duplicates"])')" = "13 13" ] || fail "duplicates, first page"
ok "GET /images/:id/duplicates pages (limit / offset), count is all of them"

# ------------------------------------------------------------------ 7. SQLite: a big folder lists from an index
if [ "${METADATA_DRIVER:-sqlite}" = sqlite ]; then
python3 - "$WORK/imagepp.db" <<'EOF'
import sqlite3, sys
db = sqlite3.connect(sys.argv[1])
row = db.execute("SELECT * FROM images WHERE id = 'dup101'").fetchone()
cols = [c[1] for c in db.execute("PRAGMA table_info(images)")]
rows = []
for i in range(20000):
    r = dict(zip(cols, row))
    r["id"] = "big%05d" % i
    r["folder"] = "shop/sub" if i % 4 == 0 else "shop"
    r["created_at"] = r["created_at"] + i
    r["content_hash"] = "x%d" % i
    rows.append(tuple(r[c] for c in cols))
db.executemany("INSERT INTO images VALUES (%s)" % ",".join("?" * len(cols)), rows)
db.commit()
EOF
plan=$(python3 - "$WORK/imagepp.db" <<'EOF'
import sqlite3, sys
db = sqlite3.connect(sys.argv[1])
p = lambda q, *a: " ".join(r[3] for r in db.execute("EXPLAIN QUERY PLAN " + q, a))
print(p("SELECT COUNT(*) FROM images WHERE deleted_at = 0 AND folder = ?", "shop"), "|",
      p("SELECT COUNT(*) FROM images WHERE deleted_at = 0 AND (folder = ? OR (folder >= ? AND folder < ?))", "shop", "shop/", "shop0"))
EOF
)
[[ "$plan" == *"COVERING INDEX images_folder_live"*"|"*"COVERING INDEX images_folder_live"* ]] || fail "folder count does not read the index alone: $plan"
ok "a folder's total (exact and with sub-folders) is counted from the index alone"
[ "$(code -H "$H" "$B/api/v1/images?folder=shop&recursive=true&limit=3")" = 200 ] || fail "recursive list"
[ "$(J 'd["total"], [i["id"] for i in d["images"]]')" = "20000 ['big19999', 'big19998', 'big19997']" ] || fail "recursive list: $(J 'd["total"]')"
[ "$(code -H "$H" "$B/api/v1/images?folder=shop&limit=2&offset=1")" = 200 ] || fail "exact list"
[ "$(J 'd["total"], [i["id"] for i in d["images"]]')" = "15000 ['big19998', 'big19997']" ] || fail "exact list: $(J 'd["total"]')"
node - "$B/api/v1/images?folder=shop&limit=20" "$KEY" <<'EOF' || fail "folder lists are slow"
const http = require('http');
const [url, key] = process.argv.slice(2);
const agent = new http.Agent({ keepAlive: true, maxSockets: 4 });
let n = 0; const end = Date.now() + 3000;
const one = () => new Promise((ok) => http.get(url, { agent, headers: { Authorization: 'Bearer ' + key } }, (r) => { r.resume(); r.on('end', ok); }));
(async () => {
  await Promise.all([0, 1, 2, 3].map(async () => { while (Date.now() < end) { await one(); n++; } }));
  agent.destroy();
  console.log(`folder of 15,000: ${(n / 3).toFixed(0)} lists/s`);
  process.exit(n / 3 >= 150 ? 0 : 1);  // 0.26: ~30 /s with 20,000 images; 0.27: ~1,000 /s on a CI runner
})();
EOF
ok "a folder of 15,000 images lists fast (total + page)"
fi

# ------------------------------------------------------------------ 6. no Nagle delay on big file answers
ffmpeg -hide_banner -loglevel error -y -f lavfi -i "testsrc2=s=1920x1280,noise=alls=10:allf=t" -frames:v 1 -q:v 4 "$WORK/big.jpg"
[ "$(code -H "$H" -F file=@"$WORK/big.jpg" -F id=bigphoto "$B/api/v1/upload")" = 201 ] || fail "big photo"
node - "$B/img/bigphoto" <<'EOF' || fail "file answers wait for the client's delayed ACK (Nagle)"
const http = require('http');
const agent = new http.Agent({ keepAlive: true, maxSockets: 1 });
(async () => {
  const t = [];
  for (let i = 0; i < 300; i++) {
    const s = process.hrtime.bigint();
    await new Promise((ok) => http.get(process.argv[2], { agent }, (r) => { r.resume(); r.on('end', ok); }));
    t.push(Number(process.hrtime.bigint() - s) / 1e6);
  }
  agent.destroy();
  const slow = t.filter((x) => x >= 38 && x <= 60).length;  // the delayed-ACK step (~40 ms)
  console.log(`0.4 MB original, one kept-alive client: ${slow} of 300 answers took ~40 ms`);
  process.exit(slow <= 3 ? 0 : 1);  // 0.26: 30-65 of 500
})();
EOF
ok "no ~40 ms delay on a kept-alive connection (TCP_NODELAY)"

# ------------------------------------------------------------------ 4. parallel resumable uploads
ffmpeg -hide_banner -loglevel error -y -f lavfi -i "testsrc2=s=640x360:r=25" -t 4 -c:v libx264 -preset ultrafast -pix_fmt yuv420p "$WORK/v.mp4"
python3 - "$KEY" "$PORT" "$WORK/v.mp4" <<'EOF' || fail "parallel resumable uploads"
import sys, json, urllib.request, threading, os
K, P, path = sys.argv[1], sys.argv[2], sys.argv[3]
B = "http://127.0.0.1:" + P
data = open(path, "rb").read()
piece = 64 * 1024
errors = []
def one(i):
    try:
        h = {"Authorization": "Bearer " + K}
        r = urllib.request.urlopen(urllib.request.Request(B + "/api/v1/uploads", method="POST", headers={**h, "Upload-Length": str(len(data))}))
        sid = json.loads(r.read())["id"]
        off = 0
        while off < len(data):
            chunk = data[off:off + piece]
            urllib.request.urlopen(urllib.request.Request(B + "/api/v1/uploads/" + sid, data=chunk, method="PATCH",
                                   headers={**h, "Upload-Offset": str(off), "Content-Type": "application/offset+octet-stream"}))
            off += len(chunk)
        r = urllib.request.urlopen(urllib.request.Request(B + "/api/v1/uploads/" + sid, method="HEAD", headers=h))
        assert int(r.headers["Upload-Offset"]) == len(data)
    except Exception as e:
        errors.append(repr(e))
ts = [threading.Thread(target=one, args=(i,)) for i in range(12)]
[t.start() for t in ts]
[t.join() for t in ts]
assert not errors, errors[:3]
EOF
ok "12 resumable uploads in parallel, every piece in its place (per-session lock only)"
grep -n "gMutex" "$ROOT/src/routes/uploads.routes.cc" | grep -v "^[0-9]*: *//" | grep -q . && fail "the global upload lock is back"
ok "no global lock in the resumable upload routes"

# ------------------------------------------------------------------ 8. a finished video job wakes its request
if command -v ffmpeg >/dev/null; then
    [ "$(code -H "$H" -F file=@"$FIX/clip.mp4" -F id=clip "$B/api/v1/upload")" = 201 ] || fail "video upload"
    late=$(python3 - "$KEY" "$PORT" <<'EOF'
import sys, json, time, urllib.request
K, P = sys.argv[1], sys.argv[2]
B = "http://127.0.0.1:" + P
worst = 0
for w in (200, 202, 204, 206):
    t0 = time.time()
    r = urllib.request.urlopen(B + "/img/w_%d,f_mp4/clip" % w)
    r.read()
    t1 = time.time() * 1000
    assert r.status == 200, r.status
    jobs = json.loads(urllib.request.urlopen(urllib.request.Request(B + "/api/v1/media/jobs?list=true", headers={"Authorization": "Bearer " + K})).read())["jobs"]
    fin = max(j["finishedAt"] for j in jobs if j["transformation"].startswith("w_%d," % w))
    worst = max(worst, t1 - fin)
print(int(worst))
EOF
)
    [ "$late" -lt 150 ] || fail "a finished transcode reached its request ${late} ms late (0.26: up to 400 ms)"
    ok "a finished transcode reaches the waiting request ${late} ms after the job ends (was up to 400 ms)"
fi

# ------------------------------------------------------------------ 2. memory back after a burst
start MEMORY_TRIM_SECONDS=1 ON_DUPLICATE=allow
[ "$(code -H "$H" -F file=@"$WORK/big.jpg" -F id=m1 "$B/api/v1/upload")" = 201 ] || fail "upload for the burst"
node - "$B" <<'EOF' || fail "burst"
const http = require('http');
const agent = new http.Agent({ keepAlive: true, maxSockets: 64 });
let left = 1500, done = 0;
const one = (i) => new Promise((ok) => http.get(process.argv[2] + `/img/w_${200 + (i % 600)},h_${150 + (i % 7)},c_fill/m1`, { agent }, (r) => { r.resume(); r.on('end', ok); }).on('error', ok));
(async () => { await Promise.all(Array.from({ length: 64 }, async () => { while (left-- > 0) { await one(left); done++; } })); agent.destroy(); })();
EOF
PEAK=$(rss)
sleep 4
IDLE=$(rss)
echo "memory: ${PEAK} kB right after 1,500 new renders, ${IDLE} kB 4 s later"
[ "$IDLE" -le $((PEAK + 20000)) ] || fail "memory kept growing after the burst"
grep -q "memory: gave" "$WORK/log" || fail "the trimmer gave nothing back after the burst"
ok "free memory goes back to the system after a burst ($(grep "memory: gave" "$WORK/log" | tail -1 | sed 's/.*gave //'))"

echo "$PASS checks passed"
OK=1
