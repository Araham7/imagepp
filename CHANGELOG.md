# Changelog

All notable changes to imagepp are listed here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses
[Semantic Versioning](https://semver.org/) (0.x: the API may still change between minor versions).

## [Unreleased]

### Planned
- Stage 4: per-app API keys and secrets, signed uploads and URLs, EXIF stripping of originals.

## [0.5.0] - 2026-12-09 — Stage 3: transform cache

### Added
- Transform cache: results stored under `derived/<id>/` through the Storage interface and served
  with `X-Cache: HIT` (first request `MISS`); key = SHA-256 of canonical transform + format.
- `derived` table (size, last access) with `ON DELETE CASCADE`; last-access times written in batches.
- LRU eviction above `CACHE_MAX_SIZE` down to 90 %, background sweeper every `CACHE_SWEEP_INTERVAL`
  seconds and after every 100 new results.
- Single-flight: identical concurrent requests share one render (non-blocking coroutine wait).
- `TRANSFORM_QUEUE_TIMEOUT`: wait for a free transform slot before answering 503.
- Broken cached files (wrong magic bytes) are deleted and rendered again; a failing cache write
  doesn't fail the request.
- `DELETE /api/v1/images/:id/cache`, `DELETE /api/v1/cache`, `GET /api/v1/cache/stats`; cache
  numbers in `/health`; `CACHE_ENABLED=false` to turn it off.
- Deleting an image deletes its cached results.
- `Storage::removePrefix`.
- Tests for the cache (hit/miss, broken files, eviction order, purge, cascade, disabled mode).

### Changed
- ETags of transformed images now come from the same SHA-256 fingerprint as the cache key.

### Fixed
- Error responses on `/img` (400 / 404 / 503) no longer carry `Cache-Control: immutable`, `ETag` or an
  image `Content-Type`.

## [0.4.0] - 2026-12-09 — Stage 2: on-the-fly transforms

### Added
- `GET /img/<transformation>/<id>` with Cloudinary-style parameters: `w_`, `h_`, `c_scale|fill|fit|thumb`,
  `f_jpg|png|webp|avif|auto`, `q_<1..100>|q_auto`, powered by the new
  [vipspp](https://github.com/Araham7/vipspp) package (libvips).
- `f_auto` picks AVIF / WebP from the `Accept` header (`Vary: Accept`).
- Transformed images: EXIF orientation applied, metadata (incl. GPS) removed.
- Strict parsing (400 for unknown / repeated / out-of-range parameters), `MAX_TRANSFORM_DIMENSION`
  for requested and resulting sizes, `TRANSFORM_CONCURRENCY` cap (503 + `Retry-After`).
- Immutable caching with an ETag that ignores parameter order; 304 support.
- `/health` reports the libvips version and AVIF support; startup log too.
- Tests for transformation parsing.

### Fixed
- Deliberate HTTP errors with status ≥ 500 (like 503) keep their headers and are no longer logged as crashes.

## [0.3.0] - 2026-12-09 — Stage 1.5: admin API key

### Added
- `API_KEY`: every `/api/v1` request needs `Authorization: Bearer <key>` (or `X-API-Key`); 401 with
  `WWW-Authenticate` otherwise. Keys are compared in constant time.
- Per-IP rate limits: `API_RATE_LIMIT` (all `/api/v1`, default 600 / 15 min) and `UPLOAD_RATE_LIMIT`
  (uploads, default 60 / 15 min); 429 with `Retry-After`.
- Startup refuses to run with `NODE_ENV=production` and a missing, short (< 32 chars) or `change-me` key;
  keys shorter than 16 characters are refused in every mode.
- Startup log says whether the API is protected; stdout is line-buffered so the lines reach logs at once.
- Tests for the key check and the production rules.

### Unchanged
- `/img/:id` and `/health` stay public.

## [0.2.0] - 2026-12-08 — Stage 1: upload + serve originals

### Added
- `POST /api/v1/upload` (multipart field `file`): JPEG, PNG and WebP, detected from magic bytes.
- Width/height read from the image header without decoding; `MAX_DIMENSION` limit (422).
- `MAX_UPLOAD_SIZE` limit (413); unsupported files rejected with 415.
- `GET /api/v1/images` (newest first, `limit`/`offset`), `GET /api/v1/images/:id`, `DELETE /api/v1/images/:id`.
- `GET /img/:id`: serves the original with `Cache-Control: immutable` and `ETag` / 304.
- `MetadataStore` interface with a SQLite driver (WAL mode); `METADATA_DRIVER`, `DB_PATH`.
- Random 16-character base64url image ids.
- `/health` now checks the database too.
- `PUBLIC_URL` for the `url` field in API responses.
- Tests: image detection (with fixtures) and the SQLite store.

## 0.1.0 - 2026-12-08 — Stage 0: foundation (not tagged; first published version is 0.2.0)

### Added
- Express++ app skeleton: helmet, logger, CORS, JSON errors, 404 handler.
- Typed configuration from `.env`.
- `Storage` interface with a local-disk driver: safe keys, atomic writes.
- `GET /` and `GET /health` (503 when storage is not writable).
- Storage tests.

[Unreleased]: https://github.com/Araham7/imagepp/compare/v0.5.0...HEAD
[0.5.0]: https://github.com/Araham7/imagepp/releases/tag/v0.5.0
[0.4.0]: https://github.com/Araham7/imagepp/releases/tag/v0.4.0
[0.3.0]: https://github.com/Araham7/imagepp/releases/tag/v0.3.0
[0.2.0]: https://github.com/Araham7/imagepp/releases/tag/v0.2.0
