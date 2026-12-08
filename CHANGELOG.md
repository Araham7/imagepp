# Changelog

All notable changes to imagepp are listed here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses
[Semantic Versioning](https://semver.org/) (0.x: the API may still change between minor versions).

## [Unreleased]

### Planned
- Stage 2: URL transforms (`/img/w_200,h_200,c_fill,f_webp/<id>`) on libvips, via the separate `vipspp` package.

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

[Unreleased]: https://github.com/Araham7/imagepp/compare/v0.2.0...HEAD
[0.2.0]: https://github.com/Araham7/imagepp/releases/tag/v0.2.0
