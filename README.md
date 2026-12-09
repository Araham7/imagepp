# imagepp

[![CI](https://img.shields.io/github/actions/workflow/status/Araham7/imagepp/ci.yml?branch=main&label=CI)](https://github.com/Araham7/imagepp/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

Self-hosted image service in C++20 — Cloudinary-style uploads and URL transforms, built on
[Express++](https://github.com/Araham7/expresspp) (Drogon underneath).

> Status: **Stage 1.5 — upload + serve originals, protected by an admin API key**.
> Transforms (resize, crop, WebP/AVIF) come in Stage 2.
>
> 🔑 Set `API_KEY` before putting imagepp on the internet. Without it (development only) the
> management API is open; with `NODE_ENV=production` the server refuses to start without one.

## Quick start

```bash
# needs Express++ installed (see expresspp-starter/scripts/install-deps.sh) and libsqlite3-dev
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

Open the `url` in a browser and the image shows up. Image URLs are public (an `<img>` tag cannot
send headers); everything under `/api/v1` needs the key.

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
| `DELETE /api/v1/images/:id` 🔑 | delete metadata + file                       | 204 · 401 · 404                   |
| `GET /img/:id`              | the image itself (public)                      | 200 · 304 · 404                   |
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
  metadata/metadata_store.hpp    MetadataStore interface (swap SQLite for another DB later)
  metadata/sqlite_metadata_store.*
  image/image_info.*             magic bytes + width/height from JPEG / PNG / WebP headers
  routes/api.routes.cc           /api/v1: upload, list, info, delete
  routes/delivery.routes.cc      /img/:id
  routes/health.routes.cc        /  and  /health
  routes/ids.hpp                 random public ids
  middlewares/api_key.*          admin API key check for /api/v1
  middlewares/error.*            404 + error JSON, imagepp errors -> HTTP status
tests/                           storage, image_info, metadata, auth  (+ fixtures/)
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
2. Transform engine on libvips, as its own package (`/img/w_200,h_200,c_fill,f_webp/<id>`)
3. Derived-image cache, concurrency limit
4. Security: per-app API keys, signed uploads/URLs, EXIF strip
5. Avatar features: face crop, round avatars, initials avatars, versions
6. SDKs (JS + upload widget, C++ client)
7. S3 / MinIO storage, CDN, Docker
8. Dashboard (React media library, usage stats)
9. Add-ons: blurhash, auto AVIF, NSFW check, webhooks, multi-tenant

## Contributing

Issues and pull requests are welcome: see [CONTRIBUTING.md](CONTRIBUTING.md) for the setup,
the checks a PR must pass, and the code style. Changes are recorded in [CHANGELOG.md](CHANGELOG.md).

## License

[MIT](LICENSE) © 2026 Araham Abeddin — free to use, modify and distribute, also commercially,
as long as the copyright notice and license text are kept.
