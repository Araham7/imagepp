# imagepp

[![CI](https://img.shields.io/github/actions/workflow/status/Araham7/imagepp/ci.yml?branch=main&label=CI)](https://github.com/Araham7/imagepp/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

Self-hosted image service in C++20 — Cloudinary-style uploads and URL transforms, built on
[Express++](https://github.com/Araham7/expresspp) (Drogon underneath).

> Status: **Stage 3.5 — trash, versions and rename** on top of cached on-the-fly transforms: resize, crop,
> WebP / AVIF straight from the URL, powered by [vipspp](https://github.com/Araham7/vipspp) (libvips), served
> from a disk cache in about a millisecond. Deleted images can be restored for 30 days (on by default),
> and replacing an image keeps its old versions. Uploads are protected by an admin API key.
>
> 🔑 Set `API_KEY` before putting imagepp on the internet. Without it (development only) the
> management API is open; with `NODE_ENV=production` the server refuses to start without one.

## Quick start

```bash
# needs Express++ and vipspp installed (see CONTRIBUTING.md), plus libsqlite3-dev
cp .env.example .env
echo "API_KEY=$(openssl rand -hex 32)" >> .env
cmake -S . -B build && cmake --build build -j
ctest --test-dir build --output-on-failure
./build/imagepp                              # http://localhost:4000
```

```bash
curl -H "Authorization: Bearer $API_KEY" -F file=@avatar.jpg localhost:4000/api/v1/upload
```

```json
{"id":"6MnvYGd8DY5TxWy_","url":"http://localhost:4000/img/6MnvYGd8DY5TxWy_","format":"jpeg",
 "mime":"image/jpeg","width":400,"height":300,"bytes":2529,"originalName":"avatar.jpg","createdAt":1796751996}
```

Open the `url` in a browser and the image shows up. Put a transformation in front of the id and you
get a resized copy:

```
http://localhost:4000/img/w_200,h_200,c_fill,f_auto/6MnvYGd8DY5TxWy_
```

## Transformations

`/img/<transformation>/<id>`, parameters separated by commas, in any order (Cloudinary syntax):

| Parameter | Meaning |
|-----------|---------|
| `w_<n>` / `h_<n>` | width / height in pixels, 1 … `MAX_TRANSFORM_DIMENSION`; give one and the other follows the aspect ratio |
| `c_scale` | (default) stretch to exactly `w` × `h` |
| `c_fill`  | keep the aspect ratio, crop to fill `w` × `h` from the centre — **the usual choice for avatars** |
| `c_fit`   | keep the aspect ratio, fit inside `w` × `h`, nothing cropped |
| `c_thumb` | like `c_fill`, but keeps the most interesting area (smart crop) |
| `f_jpg` `f_png` `f_webp` `f_avif` | output format (default: the original's) |
| `f_auto`  | AVIF or WebP when the browser says it accepts them, otherwise the original format |
| `q_<n>` / `q_auto` | quality 1–100; `q_auto` = the format's default |

```html
<!-- 96x96 round-ready avatar, smallest format the browser supports -->
<img src="https://img.example.com/img/w_96,h_96,c_fill,f_auto/6MnvYGd8DY5TxWy_" width="96" height="96">
```

Behaviour:

- EXIF orientation is applied, and **metadata (camera, GPS location) is removed** from every
  transformed image. `/img/<id>` without a transformation still serves the untouched original.
- Results are cacheable forever (`Cache-Control: immutable`, `ETag`, 304); `f_auto` adds `Vary: Accept`.
  Parameter order doesn't matter for the ETag.
- Parsing is strict: unknown or repeated parameters, `w_020`, `w_0` or values over the limit → **400**.
  A result larger than `MAX_TRANSFORM_DIMENSION` on any side (e.g. `w_2500` on a very tall image) → **400**.
- At most `TRANSFORM_CONCURRENCY` transforms run at once. A request waits up to
  `TRANSFORM_QUEUE_TIMEOUT` ms for a free slot, then gets **503** with `Retry-After: 1`.

## Transform cache

Each result is made **once**, stored under `STORAGE_ROOT/derived/<id>/`, and served from there
afterwards (`X-Cache: HIT`; the first request says `MISS`). On a laptop a cached avatar answers in
about 1 ms instead of 15–20 ms.

- **Same result, same file**: parameter order doesn't matter (`w_200,h_200` = `h_200,w_200`);
  `f_auto` keeps one file per format it hands out.
- **Single-flight**: when many people ask for a not-yet-cached result at the same moment, one request
  makes it and the others wait for that result (30 identical requests → 1 render).
- **Size limit**: above `CACHE_MAX_SIZE` the least recently used results are deleted, down to 90 %,
  checked every `CACHE_SWEEP_INTERVAL` seconds (and sooner after many new results). Access times are
  written in batches, not once per hit.
- **Self-healing**: a cached file whose first bytes don't match its format is deleted and made again.
  A full disk doesn't break delivery: the image is served, just not kept.
- **Clean-up**: deleting (or trashing) an image deletes all its cached results. Each version has its
  own cached results, so `/img/v1/w_200/<id>` and `/img/v2/w_200/<id>` never mix.
- Error responses (400 / 404 / 503) never carry caching headers.
- `CACHE_ENABLED=false` turns it off (every request renders again; identical requests are still shared).

Admin endpoints (API key):

```bash
curl -H "Authorization: Bearer $API_KEY" localhost:4000/api/v1/cache/stats
# {"enabled":true,"entries":4,"bytes":4359,"maxBytes":2147483648,"hits":3,"misses":33,"renders":4,"shared":29,"hitRate":0.08}
curl -X DELETE -H "Authorization: Bearer $API_KEY" localhost:4000/api/v1/images/<id>/cache   # one image
curl -X DELETE -H "Authorization: Bearer $API_KEY" localhost:4000/api/v1/cache               # everything
```

`hits`, `misses`, `renders` and `shared` count since the server started. `/health` shows the same numbers. Image URLs are public (an `<img>` tag cannot
send headers); everything under `/api/v1` needs the key.

## Trash, versions and rename

**Trash (on by default).** `DELETE /api/v1/images/:id` moves the image to the trash: its URLs answer
404 at once and its cached copies are freed, but the original is kept for `TRASH_RETENTION_DAYS`
(30). `POST /api/v1/images/:id/restore` brings it back with the same id and the same URLs. After the
retention a background job deletes it for good. `?permanent=true` skips the trash;
`TRASH_RETENTION_DAYS=0` turns the trash off.

```bash
curl -X DELETE -H "Authorization: Bearer $API_KEY" localhost:4000/api/v1/images/<id>          # oops
curl -H "Authorization: Bearer $API_KEY" localhost:4000/api/v1/trash                          # {total, images: [{id, deletedAt, purgeAt, ...}]}
curl -X POST -H "Authorization: Bearer $API_KEY" localhost:4000/api/v1/images/<id>/restore    # back
```

**Versions.** `PUT /api/v1/images/:id` (multipart `file`) replaces the image and keeps the old one:
the id stays, `version` goes up. Up to `MAX_VERSIONS` (10) older versions are kept.

| URL | Serves | Browser cache |
|-----|--------|---------------|
| `/img/<id>` · `/img/w_200/<id>` | the current version | `max-age=DELIVERY_MAX_AGE` (300 s), then a cheap 304 check |
| `/img/v3/<id>` · `/img/v3/w_200/<id>` | exactly version 3 | one year, `immutable` |

API responses carry both: `url` (always the latest) and `versionUrl` (this exact version; store
this one if you want perfect caching, and update it after a replace).

```bash
curl -X PUT -H "Authorization: Bearer $API_KEY" -F file=@new.jpg localhost:4000/api/v1/images/<id>  # {version: 2, ...}
curl -H "Authorization: Bearer $API_KEY" localhost:4000/api/v1/images/<id>/versions                  # {current: 2, versions: [...]}
curl -X POST -H "Authorization: Bearer $API_KEY" localhost:4000/api/v1/images/<id>/versions/1/restore # v1 back, as v3
```

**Rename.** `POST /api/v1/images/:id/rename` with `{"id": "user-42-avatar"}` gives an image a chosen
id (1–64 letters, digits, `-`, `_`; not `v` + digits). Versions and history follow; the old URLs stop
working. Files are stored under random keys, so a rename moves no bytes. (Moving into folders comes
with folders in Stage 5.)

## Authentication

Every `/api/v1` request needs the admin key from `API_KEY`, in either header:

```
Authorization: Bearer <API_KEY>
X-API-Key: <API_KEY>
```

- No key or a wrong key: **401** with `WWW-Authenticate: Bearer`.
- Keys are compared in constant time (SHA-256 digests), so response timing reveals nothing.
- Rate limits per IP (15-minute window): `API_RATE_LIMIT` for all `/api/v1` requests and
  `UPLOAD_RATE_LIMIT` for uploads. Over the limit: **429** with `Retry-After`.
  Behind Nginx / Cloudflare set `BEHIND_PROXY=true`, or every client shares the proxy's IP.
- Keep the key on your server. A browser app should upload through your own backend; direct
  browser uploads with signed, short-lived tokens come in Stage 4.

## API

| Method & path               | What it does                                   | Responses                         |
|-----------------------------|------------------------------------------------|-----------------------------------|
| `POST /api/v1/upload` 🔑     | upload one image, multipart field **`file`**   | 201 · 400 · 401 · 413 · 415 · 422 · 429 |
| `GET /api/v1/images` 🔑      | list, newest first (`?limit=20&offset=0`)      | 200 `{total, count, images}` · 401 |
| `GET /api/v1/images/:id` 🔑  | one image's metadata                           | 200 · 401 · 404                   |
| `DELETE /api/v1/images/:id` 🔑 | move to the trash (`?permanent=true`: delete for good) | 204 · 401 · 404           |
| `POST /api/v1/images/:id/restore` 🔑 | take it out of the trash               | 200 · 401 · 404                   |
| `GET /api/v1/trash` 🔑        | trashed images with `deletedAt`, `purgeAt`     | 200 · 401                         |
| `DELETE /api/v1/trash` 🔑     | empty the trash now                            | 200 `{removed}` · 401             |
| `PUT /api/v1/images/:id` 🔑   | replace with a new version (multipart `file`)  | 200 · 400 · 401 · 404 · 413 · 415 · 422 |
| `GET /api/v1/images/:id/versions` 🔑 | current + older versions with URLs       | 200 · 401 · 404                   |
| `POST /api/v1/images/:id/versions/:v/restore` 🔑 | make version `v` current again (as a new version) | 200 · 401 · 404 |
| `DELETE /api/v1/images/:id/versions/:v` 🔑 | delete one older version           | 204 · 401 · 404 · 409             |
| `POST /api/v1/images/:id/rename` 🔑 | new id, JSON `{"id": "..."}`             | 200 · 400 · 401 · 404 · 409 · 422 |
| `DELETE /api/v1/images/:id/cache` 🔑 | delete this image's cached results     | 200 `{removed}` · 401 · 404       |
| `DELETE /api/v1/cache` 🔑     | delete every cached result                     | 200 `{removed}` · 401             |
| `GET /api/v1/cache/stats` 🔑  | cache size and hit counters                    | 200 · 401                         |
| `GET /img/:id`              | the original image (public)                    | 200 · 304 · 404                   |
| `GET /img/:transformation/:id` | resized / converted image (public)          | 200 · 304 · 400 · 404 · 422 · 503 |
| `GET /img/v:n/:id` · `GET /img/v:n/:transformation/:id` | one exact version (public, immutable) | 200 · 304 · 400 · 404 · 422 · 503 |
| `GET /health`               | storage + database check (public)              | 200 · 503                         |

🔑 = needs the API key.

Upload errors:

- **415** not a JPEG / PNG / WebP. The type is read from the file's **magic bytes**, never from its
  name or Content-Type, so `evil.php` renamed to `photo.jpg` is rejected.
- **422** wider or taller than `MAX_DIMENSION` (protects the transform engine from pixel bombs).
- **413** bigger than `MAX_UPLOAD_SIZE`.
- **400** no `file` field, or an unexpected field.

`/img/:id` sends `Cache-Control: public, max-age=31536000, immutable` and `ETag`: an id always means
the same bytes (a new upload gets a new id), so browsers and CDNs can cache it forever, and a
repeat request with `If-None-Match` gets **304**.

Ids are 16 random base64url characters (96 bits): they cannot be guessed or counted.

## Configuration (`.env`)

| Variable          | Default              | What it does                                      |
|-------------------|----------------------|---------------------------------------------------|
| `PORT`            | `4000`               | HTTP port                                         |
| `HOST`            | `0.0.0.0`            | bind address                                      |
| `NODE_ENV`        | `development`        | `production` hides internal error details         |
| `CLIENT_URL`      | `*`                  | CORS origin of the website using imagepp          |
| `BEHIND_PROXY`    | `false`              | trust `X-Forwarded-*` (Nginx / Cloudflare)        |
| `STORAGE_DRIVER`  | `local`              | only `local` for now (`s3` in Stage 7)            |
| `STORAGE_ROOT`    | `./data/storage`     | folder for image files (local driver)             |
| `TMP_DIR`         | `./data/tmp`         | Drogon's temp files for big request bodies        |
| `METADATA_DRIVER` | `sqlite`             | only `sqlite` for now                             |
| `DB_PATH`         | `./data/imagepp.db`  | SQLite file (WAL mode)                            |
| `MAX_UPLOAD_SIZE` | `5mb`                | biggest upload                                    |
| `MAX_DIMENSION`   | `8000`               | biggest width / height in pixels                  |
| `MAX_TRANSFORM_DIMENSION` | `2500`       | largest `w_` / `h_` and largest result side       |
| `TRANSFORM_CONCURRENCY` | `0` (= cores)  | transforms running at once                        |
| `TRANSFORM_QUEUE_TIMEOUT` | `2000`       | ms a request waits for a free slot before 503     |
| `CACHE_ENABLED`   | `true`               | keep transformation results                       |
| `CACHE_MAX_SIZE`  | `2gb`                | cache size limit (least recently used go first)   |
| `CACHE_SWEEP_INTERVAL` | `300`           | seconds between size checks                       |
| `TRASH_RETENTION_DAYS` | `30`            | days a deleted image can be restored; `0` = no trash |
| `TRASH_SWEEP_INTERVAL` | `3600`          | seconds between checks for expired trash          |
| `MAX_VERSIONS`    | `10`                 | older versions kept per image; `0` = none         |
| `DELIVERY_MAX_AGE` | `300`               | browser cache seconds for `/img/<id>` (versioned URLs: 1 year) |
| `API_KEY`         | *(empty)*            | admin key for `/api/v1`; required in production (≥ 32 chars) |
| `API_RATE_LIMIT`  | `600`                | `/api/v1` requests per IP per 15 minutes          |
| `UPLOAD_RATE_LIMIT` | `60`               | uploads per IP per 15 minutes                     |
| `PUBLIC_URL`      | *(empty)*            | base for `url` in responses; empty = request Host |

## Layout

```
src/
  main.cc                        load config, open storage + database, listen
  app.cc / app.hpp               middleware + routes (like app.js), Services
  config/                        typed settings from .env
  storage/storage.hpp            Storage interface + key rules (swap disk for S3 later)
  storage/local_storage.*        files under STORAGE_ROOT, atomic writes
  cache/transform_cache.*        derived results: lookup / store / LRU sweep / purge
  cache/single_flight.hpp        identical concurrent requests share one render (coroutines, no blocking)
  images/image_service.*         trash, restore, versions, rename, expired-trash janitor
  metadata/metadata_store.hpp    MetadataStore interface (swap SQLite for another DB later)
  metadata/sqlite_metadata_store.*
  image/image_info.*             magic bytes + width/height from JPEG / PNG / WebP headers
  image/transform.*              parse w_/h_/c_/f_/q_ URL transformations
  routes/api.routes.cc           /api/v1: upload, list, info, delete, trash, versions, rename
  routes/delivery.routes.cc      /img/[v<n>/][transformation/]:id (vipspp)
  routes/health.routes.cc        /  and  /health
  routes/ids.hpp                 random public ids, chosen ids, v<n> tokens
  middlewares/api_key.*          admin API key check for /api/v1
  middlewares/error.*            404 + error JSON, imagepp errors -> HTTP status
tests/                           storage, image_info, metadata, auth, transform, cache, lifecycle  (+ fixtures/)
```

### Two interfaces, swappable backends

- **`Storage`** holds the bytes (`put/get/stat/remove`). Today: local disk.
- **`MetadataStore`** holds what we know about each image. Today: SQLite.

Routes only use these interfaces, so S3, MySQL, MongoDB (nevla) or a home-made database can be
added as one more driver without touching the API. Upload order is bytes first, then the row (and
the file is removed again if the row fails), so a row never points at a missing file.

Both interfaces block; handlers run them with `express::offload`, which keeps the event loop free.

## Roadmap

0. **Foundation** ✅ config, storage interface, health, errors
1. **Upload + serve originals** ✅ magic bytes, dimension limit, SQLite metadata, `/img/:id`
   - **1.5 Admin API key** ✅ `API_KEY` for `/api/v1`, per-IP rate limits
2. **Transforms** ✅ `w_ h_ c_ f_ q_` on [vipspp](https://github.com/Araham7/vipspp), `f_auto`, limits, concurrency cap
3. **Cache** ✅ disk cache with LRU size limit, single-flight, queue before 503, purge endpoints
   - **3.5 Trash + versions** ✅ soft delete, restore, auto-purge, version history, versioned URLs, rename
4. Security: per-app keys with permissions, signed uploads/URLs, private + expiring links, EXIF strip, audit log
5. Organize: tags, folders (move), metadata, search, upload presets, named + eager transforms, remote URL upload
6. Avatar features: face crop, round avatars, initials avatars, responsive images, LQIP, overlays
7. SDKs (JS + upload widget, Node, C++ client), CLI
8. S3 / MinIO storage, own-DB driver, CDN + invalidation, Docker, backups
9. Dashboard (media library, trash, versions, keys, usage reports)
10. Add-ons: watermark, filters, background removal, webhooks, moderation, auto-tagging, OCR
11. Video + audio: streaming/resumable uploads, ffmpeg transcoding, thumbnails, HLS

## Contributing

Issues and pull requests are welcome: see [CONTRIBUTING.md](CONTRIBUTING.md) for the setup,
the checks a PR must pass, and the code style. Changes are recorded in [CHANGELOG.md](CHANGELOG.md).

## License

[MIT](LICENSE) © 2026 Araham Abeddin — free to use, modify and distribute, also commercially,
as long as the copyright notice and license text are kept.
