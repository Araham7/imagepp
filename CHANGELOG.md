# Changelog

All notable changes to imagepp are listed here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses
[Semantic Versioning](https://semver.org/) (0.x: the API may still change between minor versions).

## [Unreleased]

### Planned
- Stage 2: URL transforms (`/img/w_200,h_200,c_fill,f_webp/<id>`) on libvips, via the separate `vipspp` package.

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

[Unreleased]: https://github.com/Araham7/imagepp/compare/v0.3.0...HEAD
[0.3.0]: https://github.com/Araham7/imagepp/releases/tag/v0.3.0
[0.2.0]: https://github.com/Araham7/imagepp/releases/tag/v0.2.0
