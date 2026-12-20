#!/usr/bin/env bash
# Restore imagepp from the Cloudflare R2 backup (docs/deploy/backup.md).
#
# On a fresh server: run install.sh first, put the same R2_* lines (and the old API_KEY /
# MASTER_SECRET, so keys, apps and signed URLs keep working) into /opt/imagepp/.env, then:
#
#   sudo /opt/imagepp/restore.sh              newest backup
#   sudo /opt/imagepp/restore.sh --list       show the backups
#   sudo /opt/imagepp/restore.sh imagepp-20260101-033000.db.gz    a given one
#
# imagepp is stopped while files come back, then started again. The database that was there is
# kept next to it as imagepp.db.before-restore-<time>. Transformation cache is rebuilt on demand.
set -Eeuo pipefail
DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
[[ -f "$DIR/.env" ]] || DIR=/opt/imagepp
[[ -f "$DIR/.env" ]] || { echo "no imagepp install in $DIR (run install.sh first)" >&2; exit 1; }
cd "$DIR"
dc() { docker compose --project-directory "$DIR" -f "$DIR/docker-compose.yml" "$@"; }
backup() { dc run --rm --no-deps -T --entrypoint imagepp-backup backup "$@"; }

if [[ "${1:-}" == --list || "${1:-}" == list ]]; then backup list; exit; fi

grep -q '^R2_BUCKET=..*' .env || { echo "R2_* settings are empty in $DIR/.env (docs/deploy/backup.md)" >&2; exit 1; }
echo "==> backups in the bucket:"
backup list | tail -5
echo "==> stopping imagepp"
dc stop imagepp backup
echo "==> restoring ${1:-the newest backup}"
if backup restore ${1:+"$1"}; then
    echo "==> starting imagepp"
    dc up -d
    port=$(sed -n 's/^LOCAL_PORT=//p' .env | tail -1)
    for _ in $(seq 1 60); do curl -fsS "http://127.0.0.1:${port:-4000}/health" >/dev/null 2>&1 && break; sleep 2; done
    curl -fsS "http://127.0.0.1:${port:-4000}/health" && echo && echo "==> restore done"
else
    echo "restore failed; starting imagepp with the data it had" >&2
    dc up -d
    exit 1
fi
