#!/usr/bin/env bash
# Stage 10d: AI on the CPU, against a real server with the real models.
#   tests/ai_api.sh [path/to/imagepp] [models dir]      (models: tools/fetch-models.sh <dir>)
# Needs python3 with OpenCV (pip install opencv-python-headless) for the pixel checks.
# Covers: GET /ai, tags + text on upload (background), ?ocr= search, POST /analyze, MODERATION=auto
# (thresholds set so safe test pictures exercise every outcome), e_background_removal, e_improve,
# remove-object (preview + save as a new version), and a server without models (501, refuses to
# start when a feature is switched on).
set -Eeuo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=$(realpath "${1:-$ROOT/build/imagepp}")
MODELS=$(realpath "${2:-$ROOT/models}")
FIX=$ROOT/tests/fixtures
WORK=$(mktemp -d)
PORT=${PORT:-4341}
B="http://localhost:$PORT"
KEY=$(openssl rand -hex 32)
SECRET=$(openssl rand -hex 32)
PASS=0
PIDS=()
cleanup() {
    for p in "${PIDS[@]}"; do kill "$p" 2>/dev/null && wait "$p" 2>/dev/null || true; done
    if [ "${OK:-}" != 1 ]; then for l in "$WORK"/log*; do echo "---- $l"; tail -30 "$l" || true; done; fi
    rm -rf "$WORK"
}
trap cleanup EXIT
ok() { PASS=$((PASS + 1)); echo "ok - $*"; }
fail() { echo "FAIL - $*"; exit 1; }
J() { python3 -c "import sys,json;d=json.load(sys.stdin);print($1)"; }
H="Authorization: Bearer $KEY"
JS='Content-Type: application/json'
code() { curl -s -o "$WORK/out" -w '%{http_code}' "$@"; }

start() { # $1 = name, rest = env
    local name=$1; shift
    mkdir -p "$WORK/$name"
    (cd "$WORK/$name" && exec env API_KEY="$KEY" MASTER_SECRET="$SECRET" PORT=$PORT HOST=127.0.0.1 \
        STORAGE_ROOT="$WORK/$name/storage" DB_PATH="$WORK/$name/imagepp.db" TMP_DIR="$WORK/$name/tmp" \
        ADMIN_ENABLED=false "$@" "$BIN" >"$WORK/log-$name" 2>&1) &
    PIDS+=($!)
    for _ in $(seq 1 60); do curl -fs "$B/health" >/dev/null 2>&1 && return 0; sleep 0.25; done
    fail "server $name did not start"
}
stop() { kill "${PIDS[-1]}" 2>/dev/null; wait "${PIDS[-1]}" 2>/dev/null || true; unset 'PIDS[-1]'; }

# ------------------------------------------------------------ a server with every AI feature on
# review / reject thresholds are tiny so that safe pictures still show every moderation outcome:
# cat.jpg scores ~0.0001 (approved), sign.png ~0.007 (pending), coffee.jpg ~0.0135 (rejected)
start full AI_MODELS_DIR="$MODELS" AI_TAGGING=true AI_OCR=true MODERATION=auto MODERATION_FOLDERS=ugc \
    AI_MODERATION_REVIEW=0.002 AI_MODERATION_REJECT=0.0105
grep -q "AI (" "$WORK/log-full" && ok "startup line names the AI features" || fail "startup line"

INFO=$(curl -fs -H "$H" "$B/api/v1/ai")
echo "$INFO" | J "all(d['features'][k]['available'] for k in ['tagging','ocr','moderation','backgroundRemoval','enhance','objectRemoval']) and d['built'] and d['missing']==[]" | grep -q True \
    && ok "GET /ai: every feature available" || fail "GET /ai: $INFO"
echo "$INFO" | J "d['features']['tagging']['onUpload'] and d['features']['ocr']['onUpload'] and d['features']['moderation']['auto'] and d['features']['ocr']['languages']==['eng']" | grep -q True \
    && ok "GET /ai: settings" || fail "GET /ai settings"
curl -fs -H "$H" "$B/api/v1/system" | J "d['ai']['tagging'] and d['ai']['backgroundRemoval'] and d['ai']['taggingOnUpload']" | grep -q True \
    && ok "/system lists the AI features" || fail "/system ai"
test "$(code "$B/api/v1/ai")" = 401 && ok "GET /ai needs a key" || fail "GET /ai without key"

# ---- tags + text after upload (background)
CAT=$(curl -fs -H "$H" -F "file=@$FIX/cat.jpg" -F id=cat -F tags=mine "$B/api/v1/upload")
echo "$CAT" | J "d['moderation']['status']" | grep -qx approved && ok "outside MODERATION_FOLDERS: approved, no AI moderation" || fail "cat moderation"
SIGN=$(curl -fs -H "$H" -F "file=@$FIX/sign.png" -F id=sign "$B/api/v1/upload")
for _ in $(seq 1 80); do
    n=$(curl -fs -H "$H" "$B/api/v1/images/sign" | J "1 if 'text' in d.get('analysis',{}) else 0")
    m=$(curl -fs -H "$H" "$B/api/v1/images/cat" | J "1 if 'tags' in d.get('analysis',{}) else 0")
    [ "$n$m" = 11 ] && break
    sleep 0.25
done
CATJ=$(curl -fs -H "$H" "$B/api/v1/images/cat")
echo "$CATJ" | J "'cat' in d['tags'] and 'animal' in d['tags'] and 'mine' in d['tags']" | grep -q True \
    && ok "tags added after upload (cat, animal; own tag kept)" || fail "auto tags: $CATJ"
echo "$CATJ" | J "d['analysis']['tags'][0]['score']>0.9 and 'cat' in d['analysis']['addedTags'] and 'mine' not in d['analysis']['addedTags'] and d['analysis']['version']==1" | grep -q True \
    && ok "analysis keeps scores + which tags it added" || fail "analysis json: $CATJ"
SIGNJ=$(curl -fs -H "$H" "$B/api/v1/images/sign")
echo "$SIGNJ" | J "'Grand Opening Sale' in d['analysis']['text']['text'] and d['analysis']['text']['confidence']>70" | grep -q True \
    && ok "text read from the picture" || fail "ocr: $SIGNJ"
echo "$CATJ" | J "d['analysis'].get('text',{}).get('words',0)" | grep -qx 0 && ok "a photo without text gives no words" || fail "cat ocr not empty"
curl -fs -H "$H" "$B/api/v1/images?ocr=opening" | J "[i['id'] for i in d['images']]" | grep -qx "\['sign'\]" \
    && ok "?ocr= finds the picture by its text (any case)" || fail "ocr search"
curl -fs -H "$H" "$B/api/v1/images?ocr=nothing-like-this" | J "d['total']" | grep -qx 0 && ok "?ocr= no match" || fail "ocr search none"
test "$(code -H "$H" "$B/api/v1/images?ocr=$(python3 -c 'print("x"*201)')")" = 400 && ok "?ocr= too long: 400" || fail "ocr too long"

# ---- POST /analyze
A=$(curl -fs -H "$H" -H "$JS" -d '{"tasks":["tags","moderation"],"apply":false}' "$B/api/v1/images/sign/analyze")
echo "$A" | J "'tags' in d['analysis'] and 'moderation' in d['analysis'] and 'text' not in d['analysis'] and d['analysis']['moderation']['score']<0.5" | grep -q True \
    && ok "analyze: chosen tasks only, apply=false" || fail "analyze: $A"
A=$(curl -fs -H "$H" -X POST "$B/api/v1/images/cat/analyze")
echo "$A" | J "all(k in d['analysis'] for k in ['tags','text','moderation']) and d['analysis']['moderation']['decision']=='approved' and 'moderation' in d['image']['analysis']" | grep -q True \
    && ok "analyze: every task by default, kept with the image" || fail "analyze all: $A"
test "$(code -H "$H" -H "$JS" -d '{"tasks":["faces"]}' "$B/api/v1/images/cat/analyze")" = 400 && ok "analyze: unknown task 400" || fail "analyze bad task"
test "$(code -H "$H" -H "$JS" -d '{}' "$B/api/v1/images/nope/analyze")" = 404 && ok "analyze: unknown image 404" || fail "analyze 404"
RO=$(curl -fs -H "$H" -H "$JS" -d '{"name":"ro","permissions":["read"]}' "$B/api/v1/apps" | J "d['id']+':'+d['secret']")
test "$(code -H "Authorization: Bearer $RO" -H "$JS" -d '{}' "$B/api/v1/images/cat/analyze")" = 403 && ok "analyze + apply needs write" || fail "analyze ro apply"
test "$(code -H "Authorization: Bearer $RO" -H "$JS" -d '{"apply":false}' "$B/api/v1/images/cat/analyze")" = 200 && ok "analyze apply=false: read is enough" || fail "analyze ro"

# ---- MODERATION=auto
U=$(curl -fs -H "$H" -F "file=@$FIX/cat.jpg" -F folder=ugc "$B/api/v1/upload")
echo "$U" | J "d['moderation']['status']=='approved' and d['moderation']['by']=='ai' and d['analysis']['moderation']['decision']=='approved'" | grep -q True \
    && ok "auto: low score approved at once (by ai)" || fail "auto approve: $U"
U=$(curl -fs -H "$H" -F "file=@$FIX/coffee.jpg" -F folder=ugc "$B/api/v1/upload")
RID=$(echo "$U" | J "d['id']")
echo "$U" | J "d['moderation']['status']=='rejected' and d['moderation']['by']=='ai' and d['moderation']['reason'].startswith('AI moderation: score')" | grep -q True \
    && ok "auto: high score rejected (by ai, with reason)" || fail "auto reject: $U"
test "$(code "$B/img/$RID")" = 404 && ok "auto-rejected image is not delivered" || fail "rejected delivered"
U=$(curl -fs -H "$H" -F "file=@$FIX/sign.png" -F folder=ugc "$B/api/v1/upload")
PID2=$(echo "$U" | J "d['id']")
echo "$U" | J "d['moderation']['status']=='pending' and 'by' not in d['moderation']" | grep -q True \
    && ok "auto: middle score waits for a person" || fail "auto pending: $U"
curl -fs -H "$H" "$B/api/v1/moderation?status=pending" | J "[i['id'] for i in d['images']]" | grep -q "$PID2" && ok "pending image is in the queue" || fail "queue"
# a new version is scored again: the cat (approved) replaced by the coffee (rejected)
R=$(curl -fs -H "$H" -X PUT -F "file=@$FIX/coffee.jpg" "$B/api/v1/images/$(curl -fs -H "$H" "$B/api/v1/images?folder=ugc&sort=created_at&order=asc&limit=1" | J "d['images'][0]['id']")")
echo "$R" | J "d['version']==2 and d['moderation']['status']=='rejected' and d['analysis']['version']==2" | grep -q True \
    && ok "auto: a replace is scored again" || fail "auto replace: $R"
# 0.21.1: a new version of a video is judged on frames over its whole length, like an upload (was: the poster only)
if grep -q "🎬 Video: on" "$WORK"/*.log 2>/dev/null || command -v ffmpeg >/dev/null; then
    ffmpeg -v error -y -loop 1 -t 3 -i "$FIX/cat.jpg" -vf "scale=trunc(iw/2)*2:trunc(ih/2)*2,format=yuv420p" -r 10 -c:v libx264 -preset ultrafast "$WORK/cat.mp4"
    ffmpeg -v error -y -loop 1 -t 1 -i "$FIX/cat.jpg" -loop 1 -t 3 -i "$FIX/coffee.jpg" -filter_complex \
        "[0:v]scale=640:480,setsar=1[a];[1:v]scale=640:480,setsar=1[b];[a][b]concat=n=2:v=1:a=0,format=yuv420p" -r 10 -c:v libx264 -preset ultrafast "$WORK/mixed.mp4"
    VU=$(curl -fs -H "$H" -F "file=@$WORK/mixed.mp4" -F folder=ugc "$B/api/v1/upload") || fail "video upload"
    UP=$(echo "$VU" | J "d['moderation']['status']")
    [ "$UP" != approved ] || fail "the test video should not pass: $VU"
    VID=$(curl -fs -H "$H" -F "file=@$WORK/cat.mp4" -F folder=ugc "$B/api/v1/upload" | J "d['id']")
    R=$(curl -fs -H "$H" -X PUT -F "file=@$WORK/mixed.mp4" "$B/api/v1/images/$VID")
    [ "$(echo "$R" | J "d['version'],d['moderation']['status']")" = "2 $UP" ] || fail "video replace judged on the poster only: $R (upload: $UP)"
    ok "auto: a replaced video is judged on frames over its whole length, like an upload ($UP)"
fi
# a preset can ask for auto moderation outside the folders
curl -fs -H "$H" -H "$JS" -d '{"moderation":"auto"}' -X PUT "$B/api/v1/presets/scored" >/dev/null
U=$(curl -fs -H "$H" -F "file=@$FIX/coffee.jpg" -F preset=scored "$B/api/v1/upload")
echo "$U" | J "d['moderation']['status']" | grep -qx rejected && ok "preset moderation auto" || fail "preset auto: $U"

# ---- e_background_removal / e_improve
test "$(code "$B/img/e_background_removal/cat")" = 200 && ok "e_background_removal: 200" || fail "bg removal"
file "$WORK/out" | grep -q "PNG image data.*RGBA" && ok "a JPEG without f_ comes back as PNG with transparency" || fail "bg png: $(file "$WORK/out")"
python3 - "$WORK/out" <<'EOF' && ok "subject kept, background transparent" || fail "bg alpha"
import sys, cv2
a = cv2.imread(sys.argv[1], cv2.IMREAD_UNCHANGED)[:, :, 3]
h, w = a.shape
centre = a[h // 3: 2 * h // 3, w // 3: 2 * w // 3].mean()
corner = a[-h // 6:, -w // 8:].mean()
sys.exit(0 if centre > 200 and corner < 60 else 1)
EOF
test "$(code -H 'Accept: image/webp' "$B/img/e_background_removal,f_auto/cat")" = 200 && file "$WORK/out" | grep -q "Web/P" \
    && ok "e_background_removal + f_auto: WebP" || fail "bg f_auto"
test "$(code "$B/img/e_background_removal,f_jpg,b_white/cat")" = 200 && file "$WORK/out" | grep -q JPEG && ok "f_jpg: background filled" || fail "bg jpg"
test "$(code "$B/img/w_200,e_improve/cat")" = 200 && file "$WORK/out" | grep -q JPEG && ok "e_improve: 200 JPEG" || fail "improve"
test "$(code "$B/img/e_improve:101/cat")" = 400 && ok "e_improve:101 is 400" || fail "improve range"
test "$(code "$B/img/e_background_removal:5/cat")" = 400 && ok "e_background_removal takes no value" || fail "bg value"

# ---- remove-object
SPOT=$(curl -fs -H "$H" -F "file=@$FIX/spot.jpg" -F id=spot "$B/api/v1/upload")
test "$(code -H "$H" -H "$JS" -d '{"boxes":[[0.4,0.37,0.2,0.27]]}' "$B/api/v1/images/spot/remove-object")" = 200 \
    && file "$WORK/out" | grep -q JPEG && ok "remove-object preview (JPEG like the original)" || fail "remove preview"
python3 - "$WORK/out" "$FIX/spot.jpg" <<'EOF' && ok "the dark spot is gone, the rest unchanged" || fail "spot still there"
import sys, cv2, numpy as np
out = cv2.imread(sys.argv[1]).astype(int); src = cv2.imread(sys.argv[2]).astype(int)
spot = out[105:135, 145:175].mean()
rest = np.abs(out[:, :60] - src[:, :60]).mean()
sys.exit(0 if spot > 120 and rest < 4 else 1)
EOF
curl -fs -H "$H" "$B/api/v1/images/spot" | J "d['version']" | grep -qx 1 && ok "a preview keeps nothing" || fail "preview saved"
python3 -c "
import cv2,numpy as np
m=np.zeros((60,80),np.uint8); cv2.circle(m,(40,30),8,255,-1); cv2.imwrite('$WORK/mask.png',m)"
S1=$(curl -fs -H "$H" -F "mask=@$WORK/mask.png" -F save=true -F ifVersion=1 "$B/api/v1/images/spot/remove-object")
echo "$S1" | J "d['version']==2 and d['format']=='jpeg'" | grep -q True && ok "remove-object with a mask, saved as version 2" || fail "remove save: $S1"
test "$(code -H "$H" -F "mask=@$WORK/mask.png" -F save=true -F ifVersion=1 "$B/api/v1/images/spot/remove-object")" = 409 \
    && ok "save over a newer version: 409" || fail "remove 409"
python3 -c "import cv2,numpy as np; cv2.imwrite('$WORK/empty.png',np.zeros((10,10),np.uint8))"
test "$(code -H "$H" -F "mask=@$WORK/empty.png" "$B/api/v1/images/spot/remove-object")" = 400 && ok "empty mask: 400" || fail "empty mask"
test "$(code -H "$H" -H "$JS" -d '{"boxes":[[0,0,1,1]]}' "$B/api/v1/images/spot/remove-object")" = 400 && ok "more than 40%: 400" || fail "too big"
test "$(code -H "$H" -H "$JS" -d '{"boxes":[[0.5,0.5,0.8,0.2]]}' "$B/api/v1/images/spot/remove-object")" = 400 && ok "box outside the picture: 400" || fail "bad box"
test "$(code -H "$H" -H "$JS" -d '{}' "$B/api/v1/images/spot/remove-object")" = 400 && ok "no boxes, no mask: 400" || fail "no input"
test "$(code -H "Authorization: Bearer $RO" -H "$JS" -d '{"boxes":[[0.4,0.37,0.2,0.27]]}' "$B/api/v1/images/spot/remove-object")" = 403 \
    && ok "remove-object needs write" || fail "remove ro"
# ---- ai-edit: the dashboard editor's steps, in order, nothing kept
MASK64=$(python3 -c "import base64;print('data:image/png;base64,'+base64.b64encode(open('$WORK/mask.png','rb').read()).decode())")
test "$(curl -s -D "$WORK/hdr" -o "$WORK/out" -w '%{http_code}' -H "$H" -H "$JS" -d "{\"steps\":[{\"improve\":60},{\"removeObject\":{\"mask\":\"$MASK64\"}}],\"maxSide\":160}" "$B/api/v1/images/spot/ai-edit")" = 200 \
    && ok "ai-edit: improve + remove object" || fail "ai-edit: $(cat "$WORK/out")"
file "$WORK/out" | grep -q "JPEG image data.*160x120" && ok "ai-edit: like the original (JPEG), maxSide applied" || fail "ai-edit format: $(file "$WORK/out")"
grep -qi "x-image-version: 2" "$WORK/hdr" && ok "ai-edit says which version it ran on" || fail "ai-edit version header"
test "$(code -H "$H" -H "$JS" -d '{"steps":[{"backgroundRemoval":true}]}' "$B/api/v1/images/cat/ai-edit")" = 200 \
    && file "$WORK/out" | grep -q "PNG image data, 451 x 300, 8-bit/color RGBA" && ok "ai-edit: background removal gives an RGBA PNG at full size" || fail "ai-edit bg: $(file "$WORK/out")"
test "$(code -H "$H" -H "$JS" -d '{"steps":[{"sharpen":5}]}' "$B/api/v1/images/cat/ai-edit")" = 400 && ok "ai-edit: unknown step 400" || fail "ai-edit bad step"
test "$(code -H "$H" -H "$JS" -d '{"steps":[]}' "$B/api/v1/images/cat/ai-edit")" = 400 && ok "ai-edit: no steps 400" || fail "ai-edit empty"
test "$(code -H "$H" -H "$JS" -d '{"steps":[{"removeObject":{"mask":"hello"}}]}' "$B/api/v1/images/cat/ai-edit")" = 400 && ok "ai-edit: bad mask 400" || fail "ai-edit mask"
test "$(code -H "Authorization: Bearer $RO" -H "$JS" -d '{"steps":[{"improve":50}]}' "$B/api/v1/images/cat/ai-edit")" = 403 && ok "ai-edit needs write" || fail "ai-edit ro"
curl -fs -H "$H" "$B/api/v1/images/spot" | J "d['version']" | grep -qx 2 && ok "ai-edit keeps nothing" || fail "ai-edit saved"

GIF=$(curl -fs -H "$H" -F "file=@$FIX/anim.gif" "$B/api/v1/upload" | J "d['id']")
test "$(code -H "$H" -H "$JS" -d '{"boxes":[[0.4,0.4,0.2,0.2]]}' "$B/api/v1/images/$GIF/remove-object")" = 400 && ok "animations: 400" || fail "remove gif"
test "$(code "$B/img/e_improve/$GIF")" = 400 && ok "e_improve on an animation: 400" || fail "improve gif"
stop

# ------------------------------------------------------------ no models
start bare AI_MODELS_DIR="$WORK/no-models"
INFO=$(curl -fs -H "$H" "$B/api/v1/ai")
echo "$INFO" | J "not d['features']['tagging']['available'] and not d['features']['moderation']['available'] and not d['features']['backgroundRemoval']['available'] and d['features']['enhance']['available'] and len(d['missing'])==4" | grep -q True \
    && ok "GET /ai without models: what is missing" || fail "bare /ai: $INFO"
curl -fs -H "$H" -F "file=@$FIX/cat.jpg" -F id=cat "$B/api/v1/upload" >/dev/null
test "$(code "$B/img/e_background_removal/cat")" = 501 && ok "e_background_removal without its model: 501" || fail "bare bg"
test "$(code "$B/img/e_improve/cat")" = 200 && ok "e_improve needs no model" || fail "bare improve"
test "$(code -H "$H" -H "$JS" -d '{"tasks":["tags"]}' "$B/api/v1/images/cat/analyze")" = 501 && ok "analyze tags without the model: 501" || fail "bare analyze"
curl -fs -H "$H" -H "$JS" -d '{"tasks":["ocr"]}' "$B/api/v1/images/cat/analyze" | J "'text' in d['analysis']" | grep -q True && ok "OCR needs no model file" || fail "bare ocr"
curl -fs -H "$H" -H "$JS" -d '{"moderation":"auto"}' -X PUT "$B/api/v1/presets/scored" >/dev/null
U=$(curl -fs -H "$H" -F "file=@$FIX/cat.jpg" -F preset=scored "$B/api/v1/upload")
echo "$U" | J "d['moderation']['status']=='pending' and 'moderation' in ' '.join(d['analysis']['errors'])" | grep -q True \
    && ok "auto moderation without the model: pending, never approved unchecked" || fail "bare auto: $U"
stop

for setting in MODERATION=auto AI_TAGGING=true; do
    mkdir -p "$WORK/refuse"
    if (cd "$WORK/refuse" && env API_KEY="$KEY" PORT=$PORT HOST=127.0.0.1 STORAGE_ROOT="$WORK/refuse/s" DB_PATH="$WORK/refuse/db" \
        TMP_DIR="$WORK/refuse/t" ADMIN_ENABLED=false AI_MODELS_DIR="$WORK/no-models" "$setting" timeout 10 "$BIN" >"$WORK/log-refuse" 2>&1); then
        fail "$setting without the model started"
    fi
    grep -q "needs" "$WORK/log-refuse" && ok "$setting without its model: refuses to start" || fail "$setting refuse message"
done

OK=1
echo "1..$PASS (all passed)"
