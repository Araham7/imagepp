#!/usr/bin/env bash
# End-to-end test of deploy/: install.sh (local mode) with a locally built image, an upgrade
# (--update keeps keys), backups to a local S3 server (moto) standing in for Cloudflare R2, wiping all
# data, and restore.sh. Needs root (sudo) and Docker. Used by .github/workflows/docker.yml.
#   sudo tests/docker/deploy.sh imagepp:test
set -Eeuo pipefail
IMAGE=${1:?usage: deploy.sh IMAGE}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
DIR=/tmp/imagepp-install
FIX="$ROOT/tests/fixtures"
ok() { echo "ok - $*"; }
dc() { docker compose --project-directory "$DIR" -f "$DIR/docker-compose.yml" "$@"; }
envget() { sed -n "s/^$1=//p" "$DIR/.env" | tail -1; }
J() { python3 -c "import sys,json;d=json.load(sys.stdin);print($1)"; }
trap 'echo "--- logs"; dc logs --tail 40 || true; tail -5 /tmp/moto.log 2>/dev/null || true' ERR

echo "=== install (local mode)"
bash "$ROOT/deploy/install.sh" --local --no-docker --image "$IMAGE" --dir "$DIR"
test "$(stat -c %a "$DIR/.env")" = 600 && ok ".env readable only by root"
KEY=$(envget API_KEY); SECRET=$(envget MASTER_SECRET)
test ${#KEY} -eq 64 && test ${#SECRET} -eq 64 && test "$KEY" != "$SECRET" && ok "random API_KEY + MASTER_SECRET"
B=http://127.0.0.1:4000; H="Authorization: Bearer $KEY"
curl -fs "$B/health" >/dev/null && ok "/health on localhost:4000"
dc ps --services | grep -qx caddy && { echo "caddy must not run in local mode"; exit 1; }
dc logs backup | grep -q "backups are off" && ok "backup service idles without R2 settings"

for f in photo.jpg photo.png scene.jpg anim.gif; do
    curl -fs -H "$H" -F "file=@$FIX/$f" -F folder=e2e "$B/api/v1/upload" | J "d['id']"
done > /tmp/ids
FIRST=$(head -1 /tmp/ids)
curl -fs -X PUT -H "$H" -F "file=@$FIX/photo.png" "$B/api/v1/images/$FIRST" | grep -q '"version":2'
curl -fs -o /dev/null "$B/img/w_40/$FIRST"
curl -fs -X POST -H "$H" -H 'Content-Type: application/json' -d '{"name":"site","permissions":["read"]}' "$B/api/v1/apps" >/dev/null
ok "4 uploads, a second version, a cached transform, an app"

echo "=== R2 stand-in (moto S3 server on this machine) + backup settings"
# the S3 server runs on the host; containers reach it through their network's gateway address
gateway() { docker network inspect imagepp_default -f '{{(index .IPAM.Config 0).Gateway}}'; }
python3 -m pip install -q --break-system-packages 'moto[server]' >/dev/null 2>&1 || python3 -m pip install -q 'moto[server]'
(moto_server -H 0.0.0.0 -p 5055 > /tmp/moto.log 2>&1 &)
for _ in $(seq 1 30); do curl -fs -o /dev/null http://127.0.0.1:5055/ && break; sleep 1; done
AWS_ACCESS_KEY_ID=test AWS_SECRET_ACCESS_KEY=test python3 -c \
    "import boto3;boto3.client('s3',endpoint_url='http://127.0.0.1:5055',region_name='us-east-1').create_bucket(Bucket='imagepp-backup')"
sed -i -e 's|^R2_ACCESS_KEY_ID=.*|R2_ACCESS_KEY_ID=test|' -e 's|^R2_SECRET_ACCESS_KEY=.*|R2_SECRET_ACCESS_KEY=test|' \
       -e 's|^R2_BUCKET=.*|R2_BUCKET=imagepp-backup|' "$DIR/.env"
echo "R2_ENDPOINT=http://$(gateway):5055" >> "$DIR/.env"
grep R2_ENDPOINT "$DIR/.env"

echo "=== upgrade (install.sh --update): keys, data stay"
bash "$ROOT/deploy/install.sh" --update --no-docker --dir "$DIR" | tee /tmp/update.log
! grep -q "$KEY" /tmp/update.log && ok "update does not print the key again"
test "$(envget API_KEY)" = "$KEY" && test "$(envget MASTER_SECRET)" = "$SECRET" && ok "keys unchanged after update"
test "$(curl -fs -H "$H" "$B/api/v1/images?limit=100" | J "d['total']")" = 4 && ok "images still there after update"
sleep 2; dc logs backup | grep -q "backups every day at" && ok "backup daemon scheduled"

echo "=== backup"
dc run --rm --no-deps -T --entrypoint imagepp-backup backup now
curl -fs -X POST -H "$H" -H 'Content-Type: application/json' -d '{"name":"site2","permissions":["read"]}' "$B/api/v1/apps" >/dev/null
# delete one image for good after the first backup: the second backup keeps its file under deleted/
LAST=$(tail -1 /tmp/ids)
test "$(curl -s -o /dev/null -w '%{http_code}' -X DELETE -H "$H" "$B/api/v1/images/$LAST?permanent=true")" = 204
curl -fs -H "$H" -F "file=@$FIX/face.jpg" -F id=e2e-late "$B/api/v1/upload" >/dev/null
dc run --rm --no-deps -T --entrypoint imagepp-backup backup now | tee /tmp/b2.log
"$DIR/restore.sh" --list | grep -c '^imagepp-' | grep -qx 2 && ok "two database snapshots in the bucket"

sums() { dc exec -T imagepp sh -c 'cd /data/storage/originals && find . -type f -exec sha256sum {} + | sort -k2'; }
sums > /tmp/sums.before
curl -fs -H "$H" "$B/api/v1/images?limit=100" > /tmp/list.before
curl -fs -H "$H" "$B/api/v1/apps" | J "sorted(a['name'] for a in (d['apps'] if isinstance(d,dict) else d))" > /tmp/apps.before
cat /tmp/apps.before

echo "=== disaster: delete the data volume"
dc down -v
dc up -d
sed -i "s|^R2_ENDPOINT=.*|R2_ENDPOINT=http://$(gateway):5055|" "$DIR/.env"   # in case the network got a new address
for _ in $(seq 1 60); do curl -fs "$B/health" >/dev/null && break; sleep 1; done
test "$(curl -fs -H "$H" "$B/api/v1/images?limit=100" | J "d['total']")" = 0 && ok "fresh empty server"
! dc run --rm --no-deps -T --entrypoint imagepp-backup backup now 2>&1 | tee /tmp/guard.log | tail -1
grep -q "not overwriting" /tmp/guard.log && ok "an empty server refuses to back up over the existing backups"

echo "=== restore.sh"
"$DIR/restore.sh"
sums > /tmp/sums.after
diff /tmp/sums.before /tmp/sums.after && ok "originals byte-identical ($(wc -l < /tmp/sums.after) files)"
curl -fs -H "$H" "$B/api/v1/images?limit=100" > /tmp/list.after
python3 -c "
import json;a=json.load(open('/tmp/list.before'));b=json.load(open('/tmp/list.after'))
assert a==b,(a,b);print('ok - image list identical:',a['total'],'images')"
curl -fs -H "$H" "$B/api/v1/apps" | J "sorted(a['name'] for a in (d['apps'] if isinstance(d,dict) else d))" | diff /tmp/apps.before - && ok "apps restored"
curl -fs -o /tmp/r.png "$B/img/v2/$FIRST" && cmp /tmp/r.png "$FIX/photo.png" && ok "version 2 served after restore"
curl -fs -o /tmp/r1.jpg "$B/img/v1/$FIRST" && cmp /tmp/r1.jpg "$FIX/photo.jpg" && ok "version 1 served after restore"
curl -fs -o /dev/null "$B/img/w_40,f_webp/e2e-late" && ok "transform after restore (cache rebuilt)"
test "$(curl -s -o /dev/null -w '%{http_code}' "$B/img/$LAST")" = 404 && ok "permanently deleted image stays deleted"
echo "all deploy tests passed"
