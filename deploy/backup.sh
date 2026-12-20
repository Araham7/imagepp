#!/usr/bin/env bash
# imagepp backup to Cloudflare R2 (or any S3-compatible storage), inside the imagepp image.
#
#   imagepp-backup daemon            run every day at BACKUP_TIME (the "backup" service in docker-compose.yml)
#   imagepp-backup now               one backup now
#   imagepp-backup list              list database snapshots in the bucket
#   imagepp-backup restore [NAME]    restore the newest (or the named) snapshot + all originals.
#                                    imagepp must be stopped (deploy/restore.sh does that for you).
#
# What is backed up:
#   - the SQLite database: a consistent online snapshot (sqlite3 .backup, safe while imagepp runs),
#     checked with PRAGMA integrity_check, gzipped, kept BACKUP_KEEP_DAYS days
#   - the originals in STORAGE_ROOT (incremental; the derived/ cache is skipped, imagepp re-creates it).
#     Files deleted on the server are moved to deleted/<date>/ in the bucket and kept DELETED_KEEP_DAYS days.
#
# Settings (environment, usually from .env):
#   R2_ACCOUNT_ID, R2_ACCESS_KEY_ID, R2_SECRET_ACCESS_KEY, R2_BUCKET   (all four, or backups are off)
#   R2_ENDPOINT        optional; default https://<R2_ACCOUNT_ID>.r2.cloudflarestorage.com (any S3 URL works)
#   BACKUP_PREFIX      folder in the bucket (default: imagepp)
#   BACKUP_TIME        HH:MM in TZ (default 03:30)       BACKUP_ON_START  true = also back up at start
#   BACKUP_KEEP_DAYS   database snapshots (default 14)   DELETED_KEEP_DAYS  deleted originals (default 30)
#   BACKUP_FORCE       true = back up even a server without images over existing backups
set -euo pipefail

DB_PATH=${DB_PATH:-/data/imagepp.db}
STORAGE_ROOT=${STORAGE_ROOT:-/data/storage}
PREFIX=${BACKUP_PREFIX:-imagepp}
KEEP=${BACKUP_KEEP_DAYS:-14}
DELETED_KEEP=${DELETED_KEEP_DAYS:-30}
WHEN=${BACKUP_TIME:-03:30}

log() { echo "[backup $(date '+%Y-%m-%d %H:%M:%S %Z')] $*"; }
die() { log "ERROR: $*"; exit 1; }

WORK=""
new_workdir() { WORK=$(mktemp -d); }
trap '[[ -n "$WORK" ]] && rm -rf "$WORK"' EXIT

configured() {
    [[ -n "${R2_ACCESS_KEY_ID:-}" && -n "${R2_SECRET_ACCESS_KEY:-}" && -n "${R2_BUCKET:-}" ]] &&
        [[ -n "${R2_ENDPOINT:-}" || -n "${R2_ACCOUNT_ID:-}" ]]
}

setup_rclone() {
    configured || die "R2 is not configured (set R2_ACCOUNT_ID, R2_ACCESS_KEY_ID, R2_SECRET_ACCESS_KEY, R2_BUCKET)"
    export RCLONE_CONFIG_R2_TYPE=s3
    export RCLONE_CONFIG_R2_ACCESS_KEY_ID="$R2_ACCESS_KEY_ID"
    export RCLONE_CONFIG_R2_SECRET_ACCESS_KEY="$R2_SECRET_ACCESS_KEY"
    if [[ -n "${R2_ENDPOINT:-}" ]]; then
        export RCLONE_CONFIG_R2_PROVIDER=Other RCLONE_CONFIG_R2_ENDPOINT="$R2_ENDPOINT"
    else
        export RCLONE_CONFIG_R2_PROVIDER=Cloudflare
        export RCLONE_CONFIG_R2_ENDPOINT="https://${R2_ACCOUNT_ID}.r2.cloudflarestorage.com"
    fi
    export RCLONE_CONFIG_R2_REGION=auto RCLONE_CONFIG_R2_NO_CHECK_BUCKET=true
    export RCLONE_CONFIG_R2_FORCE_PATH_STYLE=true
    export RCLONE_CONFIG=/dev/null RCLONE_STATS_LOG_LEVEL=NOTICE
    REMOTE="r2:${R2_BUCKET}/${PREFIX}"
}

backup_once() {
    setup_rclone
    [[ -f "$DB_PATH" ]] || die "no database at $DB_PATH yet (has imagepp started?)"
    # a new, empty server must not overwrite a good backup (restore it first: deploy/restore.sh)
    local count
    count=$(sqlite3 "$DB_PATH" ".timeout 10000" "SELECT count(*) FROM images" 2>/dev/null || echo 0)
    if [[ "$count" == 0 && "${BACKUP_FORCE:-false}" != true ]] && [[ -n "$(list_snapshots 2>/dev/null | head -1)" ]]; then
        die "this server has no images but the bucket has backups: not overwriting them. Restore with deploy/restore.sh, or set BACKUP_FORCE=true to back up an empty server"
    fi
    local stamp snap
    stamp=$(date -u +%Y%m%d-%H%M%S)
    new_workdir
    snap="$WORK/imagepp-$stamp.db"

    log "database snapshot"
    sqlite3 "$DB_PATH" ".timeout 10000" ".backup '$snap'"
    [[ "$(sqlite3 "$snap" 'PRAGMA integrity_check')" == "ok" ]] || die "snapshot failed the integrity check"
    gzip -9 "$snap"
    rclone copyto "$snap.gz" "$REMOTE/db/imagepp-$stamp.db.gz"

    log "originals (incremental)"
    mkdir -p "$STORAGE_ROOT"
    rclone sync "$STORAGE_ROOT" "$REMOTE/storage" \
        --exclude "derived/**" --exclude ".*" --exclude "**/.*" \
        --backup-dir "$REMOTE/deleted/$(date -u +%Y%m%d)" --transfers 4 --checkers 8

    log "removing database snapshots older than $KEEP days, deleted originals older than $DELETED_KEEP days"
    rclone delete "$REMOTE/db" --min-age "${KEEP}d" || true
    rclone delete "$REMOTE/deleted" --min-age "${DELETED_KEEP}d" || true
    rclone rmdirs "$REMOTE/deleted" --leave-root 2>/dev/null || true
    echo "imagepp-$stamp.db.gz" | rclone rcat "$REMOTE/LATEST"
    rm -rf "$WORK"
    log "done: imagepp-$stamp.db.gz"
}

list_snapshots() {
    setup_rclone
    rclone lsf "$REMOTE/db" --files-only | sort
}

restore() {
    setup_rclone
    local name=${1:-}
    [[ -z "$name" || "$name" == latest ]] && name=$(list_snapshots | tail -n 1)
    [[ -n "$name" ]] || die "no snapshots in $REMOTE/db"
    [[ "$name" =~ ^imagepp-[0-9]{8}-[0-9]{6}\.db\.gz$ ]] || die "unexpected snapshot name: $name"
    new_workdir
    local work=$WORK

    log "downloading $name"
    rclone copyto "$REMOTE/db/$name" "$work/db.gz"
    gunzip "$work/db.gz"
    [[ "$(sqlite3 "$work/db" 'PRAGMA integrity_check')" == "ok" ]] || die "$name failed the integrity check"
    mkdir -p "$(dirname "$DB_PATH")"
    if [[ -f "$DB_PATH" ]]; then
        local old
        old="$DB_PATH.before-restore-$(date -u +%Y%m%d-%H%M%S)"
        mv "$DB_PATH" "$old"
        log "the old database was kept as $old"
    fi
    rm -f "$DB_PATH-wal" "$DB_PATH-shm"
    mv "$work/db" "$DB_PATH"

    # exactly the files this database refers to (trashed images and older versions included)
    sqlite3 "$DB_PATH" "SELECT storage_key FROM images UNION SELECT storage_key FROM image_versions" \
        | { grep -E '^[A-Za-z0-9._/-]+$' || true; } | { grep -v '\.\.' || true; } | sort -u > "$work/wanted"
    log "originals: $(wc -l < "$work/wanted") files"
    mkdir -p "$STORAGE_ROOT"
    rclone copy "$REMOTE/storage" "$STORAGE_ROOT" --files-from "$work/wanted" --transfers 8 --checkers 16
    # a file deleted on the server between the snapshot and the storage sync sits in deleted/<day>/
    local day missing
    missing=$(missing_files "$work/wanted")
    if [[ -n "$missing" ]]; then
        for day in $(rclone lsf "$REMOTE/deleted" --dirs-only 2>/dev/null | sort -r); do
            printf '%s\n' "$missing" > "$work/missing"
            rclone copy "$REMOTE/deleted/$day" "$STORAGE_ROOT" --files-from "$work/missing" --ignore-existing
            missing=$(missing_files "$work/wanted")
            [[ -z "$missing" ]] && break
        done
    fi
    if [[ -n "$missing" ]]; then
        log "WARNING: $(printf '%s\n' "$missing" | wc -l) original(s) are not in the backup:"
        printf '%s\n' "$missing" | head -20
    fi
    rm -rf "$WORK"
    log "restored $name; start imagepp again"
}

missing_files() { # files in the list that are not on disk
    local f
    while IFS= read -r f; do [[ -f "$STORAGE_ROOT/$f" ]] || printf '%s\n' "$f"; done < "$1"
}

daemon() {
    if ! configured; then
        log "R2 is not configured, backups are off (see docs/deploy/backup.md). Sleeping."
        exec sleep infinity
    fi
    [[ "$WHEN" =~ ^([01][0-9]|2[0-3]):[0-5][0-9]$ ]] || die "BACKUP_TIME must be HH:MM, got '$WHEN'"
    log "backups every day at $WHEN ($(date +%Z)) to bucket $R2_BUCKET/$PREFIX"
    if [[ "${BACKUP_ON_START:-false}" == true ]]; then backup_once || log "backup failed, will retry at $WHEN"; fi
    while true; do
        local now next
        now=$(date +%s)
        next=$(date -d "today $WHEN" +%s)
        (( next > now )) || next=$(date -d "tomorrow $WHEN" +%s)
        sleep $((next - now))
        backup_once || log "backup failed, will retry tomorrow at $WHEN"
    done
}

case "${1:-}" in
    daemon) daemon ;;
    now) backup_once ;;
    list) list_snapshots ;;
    restore) restore "${2:-}" ;;
    *) sed -n '2,8p' "$0"; exit 2 ;;
esac
