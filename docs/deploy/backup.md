# Backups to Cloudflare R2 (free)

Cloudflare R2 is S3-compatible storage; the free plan includes **10 GB** of storage and no fees for
downloads, enough for many thousands of originals. imagepp's `backup` service (part of
`docker-compose.yml`) uploads every night:

- the **database**: a consistent snapshot taken while imagepp runs (SQLite online backup), checked
  for integrity, gzipped, one file per night, kept `BACKUP_KEEP_DAYS` days (default 14);
- the **originals** (every version, trashed images too), **incremental**: only new files are sent.
  The transformation cache is skipped; imagepp makes it again when a URL is requested.
  Files deleted on the server are kept in the bucket under `deleted/<date>/` for
  `DELETED_KEEP_DAYS` days (default 30).

Without R2 settings the backup service just waits and does nothing.

## 1. Create the bucket and a token (phone browser)

1. https://dash.cloudflare.com → sign up / log in → left menu **R2 Object Storage**. The first time
   it asks to add a payment method for the R2 plan; the free allowance is not billed.
2. **Create bucket** → name e.g. `imagepp-backup` → location *Automatic* → *Create*.
3. Back on the R2 overview: **Account ID** is shown on the right, copy it.
4. **Manage API tokens** (R2 → API → *Manage API tokens*) → **Create API token**:
   - Permissions: **Object Read & Write**
   - Specify bucket: **only `imagepp-backup`**
   - TTL: forever → *Create*.
5. Copy the **Access Key ID** and **Secret Access Key** (the secret is shown only once).

## 2. Turn backups on

On the server:

```bash
sudo nano /opt/imagepp/.env
```

Fill in (Ctrl+O, Enter, Ctrl+X to save):

```ini
R2_ACCOUNT_ID=your-account-id
R2_ACCESS_KEY_ID=your-access-key-id
R2_SECRET_ACCESS_KEY=your-secret-access-key
R2_BUCKET=imagepp-backup
BACKUP_TIME=03:30
TZ=Asia/Kolkata
```

`BACKUP_TIME` is in the `TZ` time zone. Apply and make a first backup right away:

```bash
sudo /opt/imagepp/update.sh
cd /opt/imagepp && sudo docker compose run --rm --no-deps --entrypoint imagepp-backup backup now
```

The last line says `done: imagepp-YYYYMMDD-HHMMSS.db.gz`. In the Cloudflare dashboard the bucket now
has `imagepp/db/…` and `imagepp/storage/originals/…`.

Check later: `sudo docker compose -f /opt/imagepp/docker-compose.yml logs backup` (one block per
night; a failed night is logged and retried the next night).

**Also keep a copy of `/opt/imagepp/.env`** somewhere safe (password manager): the backup holds
your images and database, the `.env` holds the keys (`API_KEY`, `MASTER_SECRET`) that make app
keys, signed URLs and webhook secrets valid. Show it with `sudo cat /opt/imagepp/.env`.

## 3. Restore onto a new server

1. Create the server and run the installer as usual ([oracle.md](oracle.md) or [local.md](local.md)).
2. Edit `/opt/imagepp/.env`: put back your saved `API_KEY` and `MASTER_SECRET`, and the `R2_*` lines.
3. Run:

   ```bash
   sudo /opt/imagepp/restore.sh --list     # backups in the bucket
   sudo /opt/imagepp/restore.sh            # the newest one
   sudo /opt/imagepp/restore.sh imagepp-20261220-033000.db.gz    # or a given night
   ```

imagepp is stopped, the database and exactly the originals it refers to come back, imagepp starts
again and answers `/health`. The database that was there before is kept as
`imagepp.db.before-restore-<time>` in the volume.

A new, empty server never overwrites existing backups: its nightly backup refuses to run while it
has no images and the bucket has snapshots (restore first, or set `BACKUP_FORCE=true` if you really
want to back up an empty server).

## 4. Test a restore (do it once)

A backup you never restored is a hope, not a backup. Easiest test: on your PC with Docker Desktop
([local.md](local.md)) put the same `.env` (with `COMPOSE_PROFILES=` empty) next to the compose files,
`docker compose up -d`, then

```bash
docker compose stop imagepp backup
docker compose run --rm --no-deps --entrypoint imagepp-backup backup restore
docker compose up -d
```

and open a few image URLs on `http://localhost:4000/img/<id>`. Then delete that test copy
(`docker compose down -v`) — **don't leave it running with the same R2 settings**, or two servers
back up into the same bucket.

## Other S3 storage

Any S3-compatible service works (Backblaze B2, MinIO, Wasabi, AWS S3): set
`R2_ENDPOINT=https://…` instead of `R2_ACCOUNT_ID`, plus the key, secret and bucket.
`BACKUP_PREFIX` (default `imagepp`) is the folder inside the bucket.
