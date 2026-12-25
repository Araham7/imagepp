# imagepp

[![CI](https://img.shields.io/github/actions/workflow/status/Araham7/imagepp/ci.yml?branch=main&label=CI)](https://github.com/Araham7/imagepp/actions/workflows/ci.yml)
[![Docker image](https://img.shields.io/github/actions/workflow/status/Araham7/imagepp/docker.yml?branch=main&label=image)](https://github.com/Araham7/imagepp/pkgs/container/imagepp)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

Self-hosted image and video service in C++20 — Cloudinary-style uploads and URL transforms, built on
[Express++](https://github.com/Araham7/expresspp) (Drogon underneath).

> Status: **0.20 — scale out**: S3 / MinIO / R2 storage, PostgreSQL, several servers, CDN purges and
> upload mappings ([details](#scale-out-s3-postgresql-cdn-several-servers)), after **0.19 — video and sound** (resumable uploads, ffmpeg transcodes, trims, posters, waveforms,
> HLS / DASH, watermarks on video, a job queue; [details](#video-and-sound)) and an embeddable
> [Media Library widget](#media-library-widget), on top of **AI on the CPU** (auto-tags, OCR search, auto moderation, background removal,
> auto-enhance, object removal; [details](#ai-on-the-cpu)), the dashboard at `/admin`,
> webhooks, moderation, watermarks, animations and PDFs, and **Stages 5 + 6 — organize and avatars**: folders, tags, searchable metadata, upload presets,
> named and eager transformations, upload from URL, duplicate detection; face-aware crops, round
> avatars with borders, initials avatars, retina / client-hint sizes and blurred placeholders.
> On top of: signed URLs and app keys, GPS stripping, an audit log, a 30-day trash, version history
> and cached on-the-fly transforms powered by [vipspp](https://github.com/Araham7/vipspp).
>
> 🔑 Set `API_KEY` before putting imagepp on the internet. Without it (development only) the
> management API is open; with `NODE_ENV=production` the server refuses to start without one.

## Quick start

```bash
# needs Express++ 0.6.1+, vipspp 0.7.1+ and bullmqpp installed (see CONTRIBUTING.md), plus libsqlite3-dev, libcurl and libqpdf-dev
# (optional: OpenCV for g_face; OpenCV dnn/photo + Tesseract for the AI features, tools/fetch-models.sh;
#  ffmpeg for videos and sounds)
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
{"id":"6MnvYGd8DY5TxWy_","url":"http://localhost:4000/img/6MnvYGd8DY5TxWy_",
 "versionUrl":"http://localhost:4000/img/v1/6MnvYGd8DY5TxWy_","version":1,"format":"jpeg",
 "width":400,"height":300,"bytes":2529,"folder":"","tags":[],"context":{},"access":"public",
 "placeholder":"data:image/webp;base64,UklGR…","hash":"c29433b6…", …}
```

Open the `url` in a browser and the image shows up. Put a transformation in front of the id and you
get a resized copy:

```
http://localhost:4000/img/w_200,h_200,c_fill,f_auto/6MnvYGd8DY5TxWy_
```

## Deploy

A ready-made image for **linux/amd64 and linux/arm64** is on GitHub's registry:
`ghcr.io/araham7/imagepp` (`:latest`, `:<version>` like `:0.14.0`, `:sha-<commit>`).

| Where | Guide | Cost |
|-------|-------|------|
| Oracle Cloud Always Free (Ampere A1, Ubuntu), from a phone | [docs/deploy/oracle.md](docs/deploy/oracle.md) | free |
| Your PC (Docker Desktop on Windows / macOS, Linux), Raspberry Pi, Cloudflare Tunnel | [docs/deploy/local.md](docs/deploy/local.md) | free |
| Nightly backups to Cloudflare R2 + restore | [docs/deploy/backup.md](docs/deploy/backup.md) | free up to 10 GB |

On a fresh Ubuntu server, one line installs Docker, opens ports 80/443, writes new keys and starts
imagepp behind [Caddy](https://caddyserver.com/) with automatic HTTPS:

```bash
curl -fsSL https://raw.githubusercontent.com/Araham7/imagepp/main/deploy/install.sh | sudo bash -s -- --domain img.example.com --email you@example.com
```

`--ip-only` serves plain HTTP on the server's IP, `--local` runs it on `http://localhost:4000`.
Run it again (or `sudo /opt/imagepp/update.sh`) to upgrade; keys and data stay.

```mermaid
flowchart LR
  user([Browser / your website]) -->|HTTPS 443| caddy[Caddy<br/>certificates, headers, body limit]
  caddy --> app[imagepp<br/>:4000]
  app --- vol[(volume imagepp-data<br/>originals · cache · SQLite)]
  backup[backup service<br/>every night] --- vol
  backup -->|DB snapshot + new originals| r2[(Cloudflare R2)]
```

Files in [`deploy/`](deploy): `docker-compose.yml`, `Caddyfile`, `.env.example`, `install.sh`,
`update.sh`, `restore.sh`, `backup.sh` (inside the image as `imagepp-backup`). The image runs as
an unprivileged user, keeps everything in `/data`, has a `HEALTHCHECK` on `/health` and includes
the OpenCV face cascade. Licenses of the bundled libraries (libvips is LGPL):
[THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

Build it yourself: `docker build -t imagepp .`

## Transformations

`/img/<transformation>/<id>`, parameters separated by commas, in any order (Cloudinary syntax):

| Parameter | Meaning |
|-----------|---------|
| `w_<n>` / `h_<n>` | width / height in pixels, 1 … `MAX_TRANSFORM_DIMENSION`; give one and the other follows the aspect ratio |
| `w_auto[:<n>]` | width from the browser's client hint (`Sec-CH-Width` / `Width`), rounded up to 50 px; `<n>` if none is sent |
| `dpr_<x>` / `dpr_auto` | device pixel ratio 1.0–4.0 (multiplies `w`, `h`, `r`, `bo`); `auto` reads `Sec-CH-DPR` / `DPR` |
| `c_scale` | (default) stretch to exactly `w` × `h` |
| `c_fill`  | keep the aspect ratio, crop to fill `w` × `h` — **the usual choice for avatars** |
| `c_fit`   | keep the aspect ratio, fit inside `w` × `h`, nothing cropped |
| `c_thumb` | like `c_fill`, but smart: the interesting area; with `g_face` it zooms in on the face |
| `c_pad`   | fit inside, then pad to exactly `w` × `h` with `b_` (white by default) |
| `c_crop`  | cut a `w` × `h` piece out of the original, no scaling |
| `c_limit` | like `c_fit`, but only ever shrinks: a small image is left as it is |
| `c_mfit`  | like `c_fit`, but only ever enlarges: a big image is left as it is |
| `c_lfill` | like `c_fill`, but never enlarges (gravity works as with `c_fill`) |
| `g_face` · `g_faces` | crop around the biggest face / all faces (OpenCV; attention crop without it) |
| `g_auto` · `g_center` · `g_north` … `g_south_west` | smart / centre / edge or corner gravity for `c_fill`, `c_thumb`, `c_crop`, `c_lfill` |
| `r_<n>` / `r_max` | rounded corners / circle (transparent corners; JPEG fills them with `b_`) |
| `bo_<n>_<color>` | border, follows `r_`: `bo_4_ff8800`, `bo_4px_solid_red` |
| `b_<color>` | background for `c_pad`, for `a_` corners and for transparency in JPEG: `b_ffffff`, `b_rgb:f0f0f0`, `b_transparent` |
| `b_blurred[:<n>]` | with `c_pad`: pad with a blurred, enlarged copy of the picture instead of a colour (blur 1–2000, default 400) |
| `a_<deg>` | rotate −360…360, clockwise. 90 / 180 / 270 are exact; other angles fill the corners with `b_` (transparent in PNG / WebP / AVIF without `b_`) |
| `e_…` | effects, see [Effects](#effects) |
| `f_jpg` `f_png` `f_webp` `f_avif` `f_gif` | output format (default: the original's; a PDF gives PNG) |
| `f_auto`  | AVIF or WebP when the browser says it accepts them, otherwise the original format. An animation: animated WebP, else GIF |
| `pg_<n>` | one frame of an animation / one page of a PDF, 1-based (see [Animated images](#animated-images), [PDF](#pdf)) |
| `dn_<dpi>` | PDF only: render density 36–600 (default `PDF_DENSITY`, 150) |
| `fl_animated` | insist on an animated result (refused with `pg_` or a still format); flags join with `.`: `fl_animated.no_watermark` |
| `fl_accurate` | the most accurate picture (0.29.0): scaled in linear light and, for WebP, sharp RGB -> YUV colour. Closer to the real scene than imgproxy, imaginary and Thumbor (table under "More accurate than the others" below); ~5% bigger WebP and about 70% of the default's renders per second (0.29.1), so the default stays the fast path |
| `q_<n>` / `q_auto` | quality 1–100; `q_auto` = the format's default |
| `d_<id>` | default image when the requested one doesn't exist (same transformation) |
| `t_<name>` | a named transformation (see below); other parameters in the URL override it |

Colours: 3, 4, 6 or 8 hex digits (`rgb:` prefix allowed) or `white black transparent red green blue
yellow orange purple pink gray`.

```html
<!-- 96x96 round avatar centred on the face, smallest format the browser supports, sharp on retina -->
<img src="https://img.example.com/img/w_96,h_96,c_thumb,g_face,r_max,f_auto,dpr_2.0/6MnvYGd8DY5TxWy_" width="96" height="96">
```

Behaviour:

- EXIF orientation is applied, and **metadata (camera, GPS location) is removed** from every
  transformed image (originals are cleaned on upload too, see Security).
- `/img/<id>…` can change when the image is replaced: `max-age=DELIVERY_MAX_AGE`. Versioned URLs
  `/img/v3/…` are `immutable`. `f_auto` adds `Vary: Accept`, `w_auto` / `dpr_auto` add `Vary` for
  their hints (the page must send `Accept-CH: Sec-CH-Width, Sec-CH-DPR` for browsers to send them).
  Errors (404, 503 …) are `Cache-Control: no-store` since 0.30.0, so no browser or CDN keeps them.
  Behind a CDN, see [Behind Cloudflare or Bunny CDN](#behind-cloudflare-or-bunny-cdn-step-by-step).
- Parsing is strict: unknown or repeated parameters, `w_020`, `w_0` or values over the limit → **400**.
  A result larger than `MAX_TRANSFORM_DIMENSION` on any side (e.g. `w_2500` on a very tall image) → **400**.
- At most `TRANSFORM_CONCURRENCY` transforms run at once (default since 0.28.0: two per CPU core). A
  request waits in line, first come first served, up to `TRANSFORM_QUEUE_TIMEOUT` ms for a free slot,
  then gets **503** with `Retry-After: 1`. A slot that comes free goes straight to the oldest request in
  line (0.28.0; before, waiting requests looked every 20 ms, which left cores idle and gave some 503s).
- Since 0.25.0 transforms run on their own `render` pool (`TRANSFORM_CONCURRENCY` threads) and uploads
  on an `upload` pool (`UPLOAD_CONCURRENCY` threads), both Express++ 0.6.0 worker pools. Cache hits,
  database reads and the API keep the default pool, so they stay fast while renders or video uploads
  run. Express++'s `EXPRESS_POOL_RENDER_THREADS` / `EXPRESS_POOL_UPLOAD_THREADS` / `EXPRESS_POOL_THREADS`
  win over these settings; `GET /api/v1/system` shows the pools (`pools`).
- Since 0.26.0 one transform can also use several libvips threads (`LIBVIPS_THREADS`), but only on the
  fixed libvips from **https://github.com/Araham7/libvips/tree/fix-threadpool-stop-race**, which the
  Docker image has: [Multi-threaded libvips](#multi-threaded-libvips). Since 0.28.0 the threads are
  shared out: one request alone gets all of them, a busy server gives each render one (CPU cores /
  renders running, at most `LIBVIPS_THREADS`), so threads never fight over the cores.

## Animated images

Animated GIF and animated WebP uploads keep every frame, their delays and the loop count. The API
JSON tells you: `"pages": 7, "animated": true, "duration": 840` (ms, one loop), `"loop": 0` (0 = forever).
Static GIFs are accepted too and behave like any still image.

```bash
/img/w_240,f_gif/<id>          # resized, still animated, same delays
/img/w_240,f_auto/<id>         # animated WebP if the browser takes WebP, else animated GIF
/img/w_240,e_sepia/<id>        # effects, layers and automatic watermarks go on every frame
/img/pg_3,w_240,f_jpg/<id>     # frame 3 as a JPEG
/img/w_240,f_jpg/<id>          # JPEG / PNG / AVIF without pg_: the first frame
```

- Every operation runs on every frame: resize and crops, `r_` / `bo_`, `a_`, effects, layers and the
  [automatic watermarks](#automatic-watermarks) (so a watermark can't be dodged by asking for a GIF).
- Face effects (`e_pixelate_faces`, `e_blur_faces`): faces are looked for in **every frame**, and the
  union of all of them is hidden in every frame, so a face seen in one frame only is still covered.
  No face detector → **501**, never a frame with a visible face.
- `b_blurred` on an animation → **400** (add `pg_1` for a still).
- Limits, checked on upload (**422**) and on every render (**400**): `MAX_FRAMES` (300) frames and
  `MAX_ANIMATION_PIXELS` (100 million) width × height × frames, for the original and the result.
  Every render stops after `RENDER_TIMEOUT` ms (30 000) → **503** with `Retry-After`.
- `pg_` beyond the last frame → **400**. `pg_` / `dn_` on a still image → **400** (`pg_1` is allowed).
- Uploaded GIFs lose comments and application blocks (XMP and the like) without re-encoding; the
  loop block stays.

## PDF

Off by default: PDFs are read by poppler, which libvips counts as an *untrusted* loader. With
`ALLOW_PDF=true` imagepp switches on **only** the PDF loader (every other untrusted loader stays
blocked) and accepts PDF uploads.

```bash
/img/<id>                      # the PDF itself: application/pdf, inline, sandboxed
/img/w_300,f_jpg/<id>          # page 1 as a 300 px wide JPEG (default 150 dpi, then resized)
/img/pg_2,dn_300,f_png/<id>    # page 2 at 300 dpi
/img/t_cover/<id>              # named transformations, presets and eager renders take pg_ / dn_ too
```

- The API JSON has `"pages"` and the first page's size in points (`width` / `height`, 72 per inch).
- `dn_` is 36–600; the default is `PDF_DENSITY`. Without `f_` a page comes out as PNG; `f_auto`
  picks AVIF / WebP / PNG.
- Limits: `MAX_UPLOAD_SIZE`, `MAX_PDF_PAGES` (500, upload → **422**), `MAX_PDF_PIXELS` (40 million
  pixels for one page at its `dn_` → **400**), `RENDER_TIMEOUT` → **503**. A broken PDF → **422**.
- The original is served as `application/pdf` with `Content-Disposition: inline`,
  `X-Content-Type-Options: nosniff` and `Content-Security-Policy: sandbox` (no scripts, forms or
  plugins run in its origin). With `STRIP_METADATA=true` (default) the stored PDF has lost its
  document info (Author, Creator, Producer, Title, dates), XMP metadata, scripts (`/OpenAction`,
  `/AA`, JavaScript), embedded files and page thumbnails; the pages look the same. A PDF that can't be
  cleaned (e.g. one with a user password) is refused with **422**, never stored uncleaned.
- A PDF that an automatic watermark matches is never served raw: `/img/<id>` gives a watermarked PNG
  of page 1 instead.
- Switching `ALLOW_PDF` off later: rendering stored PDFs → **415**; the raw file is still served.

## Effects

`e_` parameters change the look. Up to **5 per URL**, each at most once, applied **in the order they
appear** (they may share a component or be spread over several: `/img/w_800,e_sepia,e_vignette/<id>`
and `/img/w_800/e_sepia/e_vignette/<id>` are the same). `e_` in a named transformation are replaced
when the URL has its own.

| Effect | Example | Meaning |
|--------|---------|---------|
| `e_blur[:1..2000]` | `/img/w_800,e_blur:300/<id>` | blur (default 100) |
| `e_grayscale` | `/img/w_800,e_grayscale/<id>` | black and white |
| `e_sepia` | `/img/w_800,e_sepia/<id>` | old-photo brown |
| `e_negate` | `/img/w_800,e_negate/<id>` | photo negative |
| `e_sharpen[:1..2000]` | `/img/w_800,e_sharpen:200/<id>` | sharper edges (default 100) |
| `e_brightness:<-100..100>` | `/img/w_800,e_brightness:30/<id>` | brighter / darker |
| `e_contrast:<-100..100>` | `/img/w_800,e_contrast:40/<id>` | more / less contrast |
| `e_saturation:<-100..100>` | `/img/w_800,e_saturation:-60/<id>` | more / less colour (−100 = grey) |
| `e_hue:<0..360>` | `/img/w_800,e_hue:120/<id>` | turn the colour wheel |
| `e_gamma:<-50..150>` | `/img/w_800,e_gamma:50/<id>` | 0 = unchanged; 50 lightens the shadows (×2), −50 darkens (×0.5) |
| `e_tint:<0..100>:<color>` | `/img/w_800,e_tint:40:orange/<id>` | tint towards a colour, shading kept |
| `e_auto_contrast` | `/img/w_800,e_auto_contrast/<id>` | stretch the tones to the full range (dull / hazy photos) |
| `e_vignette[:1..100]` | `/img/w_800,e_vignette:60/<id>` | darker corners (default 50) |
| `e_pixelate[:2..200]` | `/img/w_800,e_pixelate:12/<id>` | blocks of n px (default 20) |
| `e_median[:3..15]` | `/img/w_800,e_median:5/<id>` | noise removal, odd sizes (default 3) |
| `e_trim[:0..255]` | `/img/e_trim/<id>` | cut away a plain border (threshold, default 10); the result is smaller |
| `e_pixelate_faces[:2..200]` | `/img/w_800,e_pixelate_faces/<id>` | pixelate every face (default 20 px blocks) |
| `e_blur_faces[:1..2000]` | `/img/w_800,e_blur_faces/<id>` | blur every face (default 500) |
| `e_improve[:1..100]` | `/img/w_800,e_improve/<id>` | AI auto-enhance: white balance, levels, local contrast, a little colour (default 70) |
| `e_background_removal` | `/img/w_600,e_background_removal/<id>` | AI: the subject on a transparent background (a JPEG original without `f_` comes back as PNG; `f_jpg` fills it with `b_`) |

Face effects use the face detector (OpenCV, like `g_face`) on the resized picture. They **fail
closed**: a server without face detection answers **501** instead of delivering the faces visible. A
picture without a (detectable) face comes back unchanged — check important privacy cases yourself,
detection isn't perfect (profiles, small or covered faces). The AI effects need their model
([AI](#ai-on-the-cpu)): without it **501**; on animations **400** (add `pg_1`).

Order of operations: crop / resize (`c_`, `g_`, faces) → `a_` → effects in URL order → layers →
`r_` → `bo_` → `b_` (JPEG) → encode.

## Avatars

**Face crops.** `g_face` finds the biggest face with OpenCV's frontal-face detector (built in when
CMake finds OpenCV; `FACE_CASCADE` picks another cascade file), `g_faces` keeps all of them.
`c_thumb,g_face` zooms in so the face fills about 60 % of the result. No detector, or no face
found: the attention crop (skin tones, contrast) is used instead. Detection runs only when a
result is rendered, never for cache hits.

**Initials avatars.** For users without a photo:

```
/img/initials:Ada_Lovelace                      128 px PNG, "AL" on a colour picked from the name
/img/w_64,r_max,f_webp/initials:Ada%20Lovelace  64 px circle, WebP
/img/w_64,b_222222,co_ffcc00/initials:Ada       own colours (b_ background, co_ letters)
```

Same name → same colour, every time. UTF-8 names work (first letter of the first and last word).
Cached by browsers for a year.

**Fallbacks.** `/img/w_96,h_96,c_fill,d_default-avatar/<user-id>` shows `default-avatar` while the
user has no image yet (never cached as immutable, so the real one appears as soon as it exists).

**Placeholders.** Every image gets a tiny blurred `placeholder` (a ~300-byte `data:` URI) in the
API response: show it while the real image loads. Images from before 0.8.0 get one the first time
`GET /api/v1/images/:id` asks.

## Watermarks and overlays

Nothing is ever added to a picture unless you ask for it: either in the URL (a **layer**), or with
an **automatic watermark** for a folder or tag.

### Layers in the URL

A layer is a component of its own, separated by `/`. Everything in a component that starts with
`l_` belongs to the layer; components before and after keep their normal meaning.

```
/img/w_800/l_brand-logo,g_south_east,o_60,w_0.2,x_0.03,y_0.03/<id>    logo: corner, 60 %, 1/5 of the width
/img/l_text:arial_36_bold:%C2%A9%20Araham,co_white,e_shadow,g_south/<id>   text with a shadow
/img/l_brand-logo,fl_tiled,a_-30,o_40,w_0.15/<id>                       tiled diagonal pattern
/img/w_400/l_logo,g_north_west/l_text:sans_20:SALE,co_red,g_south_east/<id>   two layers
```

| Parameter | Meaning |
|-----------|---------|
| `l_<id>` | another image of this server (e.g. a transparent PNG logo). A **private** image only in a signed URL |
| `l_text:<font>_<size>[_bold][_italic]:<text>` | font: `arial helvetica verdana sans` / `times georgia serif` / `courier mono monospace`; size 4–500 px; text percent-encoded, ≤ 200 bytes, no markup |
| `g_` | `center` (default) `north north_east east south_east south south_west west north_west` |
| `x_` `y_` | distance from that edge: pixels (`x_20`, `x_-20`) or a fraction of the picture (`x_0.03`) |
| `w_` | layer width: pixels, or a fraction of the picture width (`w_0.2`) |
| `o_` | opacity 0–100 |
| `a_` | angle −360…360, clockwise |
| `fl_tiled` | repeat over the whole picture |
| `e_multiply` `e_screen` | blend mode |
| `co_<color>` | text: the letter colour. Image: **recolour the logo** — every visible pixel becomes the colour, transparency kept (`/img/w_800/l_logo,co_white,g_south_east/<id>` makes a dark logo white for dark photos). Meant for one-colour logos; use `o_` for see-through |
| `e_shadow` `bo_<n>_<color>` | text only: drop shadow, outline |

At most 5 layers; they are drawn on the resized picture after `e_` and before `r_` / `bo_`, and
work in named transformations (`t_`), presets and eager renders too. In a URL the text is decoded
once by the server and once more by the layer, so a `,` `/` or `%` in the text is written `%252C`
`%252F` `%2525` (the SDKs do this for you; spaces may be `%20`). `POST /api/v1/sign/url` takes the
transformation as the server reads it (`l_text:arial_30:Hi%20there`) and returns it encoded.

### Automatic watermarks

So nobody gets the clean picture by deleting `l_` from a URL: a watermark with rules. Every
delivery of a matching image is watermarked - transformed URLs, `/img/v<n>/<id>` and the plain
`/img/<id>` (rendered in its own format). Initials avatars never.

```bash
curl -X PUT -H "Authorization: Bearer $API_KEY" -H 'Content-Type: application/json' \
     -d '{"layer": "l_brand-logo,g_south_east,o_60,w_0.2,x_0.03,y_0.03", "folders": ["products"]}' \
     http://localhost:4000/api/v1/watermarks/shop
```

| Field | |
|-------|-|
| `layer` | one layer component, as in a URL (the logo must exist; it may be private) |
| `folders` | folders (and their sub-folders): `["products"]` matches `products/shoes` |
| `tags` | images with any of these tags |
| `all` | `true`: every image |
| `enabled` | `false` switches it off without deleting it |

An image gets every enabled watermark that matches (at most 3, by name). The clean picture is
available only with `fl_no_watermark` in a URL **signed by an app with the admin permission**
(`POST /api/v1/sign/url` with an admin app key); anything else gets 403. Changing a watermark or
replacing its logo changes the cache key, so the disk cache never serves an old picture (browsers and
CDNs keep theirs until `max-age`; versioned URLs are immutable, so purge a CDN after changing a
watermark). If a watermark's logo is deleted, matching images answer 500 instead of going out clean.
Saves and deletes are in the audit log (`watermark.save`, `watermark.delete`).

## Organize: folders, tags, metadata, search

```bash
curl -H "Authorization: Bearer $API_KEY" -F file=@me.jpg -F folder=users/42 -F tags=avatar,staff \
     -F 'context=alt=Ada|userId=42' localhost:4000/api/v1/upload
curl -X PATCH -H "Authorization: Bearer $API_KEY" -H 'Content-Type: application/json' \
     -d '{"folder":"users/43","tags":["avatar"],"context":{"alt":"Ada L."}}' localhost:4000/api/v1/images/<id>
curl -H "Authorization: Bearer $API_KEY" "localhost:4000/api/v1/images?folder=users&recursive=true&tag=avatar&context.userId=42"
```

- **Folders** (`a/b/c`, 10 levels): `GET /api/v1/folders` lists them with counts,
  `POST /api/v1/folders/move {"from","to"}` moves a whole folder (sub-folders too). URLs don't
  change: an image's id is independent of its folder.
- **Tags** (30 per image): `GET /api/v1/tags` with counts.
- **Context**: your own key/value text (`alt`, `userId`, …), searchable.
- **Bulk**: `POST /api/v1/images/bulk {"ids": [...], "folder", "addTags", "removeTags", "access"}`.
- **Search**: `GET /api/v1/images` (or `/search`) with `folder`, `recursive`, `tag=a,b` (all),
  `anyTag=a,b`, `format`, `access`, `context.<key>=<value>`, `q` (id / file name), `hash`,
  `minWidth` `maxWidth` `minHeight` `maxHeight` `minBytes` `maxBytes` `createdAfter` `createdBefore`,
  `sort` (`created_at` `updated_at` `bytes` `width` `height` `id`), `order=asc`, `limit`, `offset`.
  Folder names match case-sensitively, with and without `recursive` (on SQLite since 0.27.0, as on
  PostgreSQL: `recursive=true` for `users` finds `users/42`, not `Users/42`).
- **Duplicates**: every image has a SHA-256 `hash`. An upload of bytes that already exist answers
  with `duplicateOf: [...]` (the oldest 10 copies) and `duplicateCount` (all of them, since 0.27.0);
  `onDuplicate=reuse` returns the existing image instead (200, `reused: true`), `onDuplicate=reject`
  refuses (409). Default: `ON_DUPLICATE`. All copies: `GET /api/v1/images/:id/duplicates?limit=100&offset=0`
  (`count` = all, at most 500 per page).
- **Upload from a URL**: send `url=https://…` instead of `file`. Only http(s), at most 3 redirects,
  the size limit applies while downloading, and URLs that resolve to private or local addresses
  (localhost, 10.x, 192.168.x, 169.254.169.254 cloud metadata, …) are refused unless
  `REMOTE_UPLOAD_ALLOW_PRIVATE=true`.

### Named transformations

```bash
curl -X PUT -H "Authorization: Bearer $API_KEY" -H 'Content-Type: application/json' \
     -d '{"transformation":"w_128,h_128,c_thumb,g_face,r_max,f_auto"}' localhost:4000/api/v1/transforms/avatar
# then: /img/t_avatar/<id>   or   /img/t_avatar,w_64,h_64/<id>  (URL parameters win)
```

With `SIGNED_DELIVERY=transforms`, `/img/t_<name>/<id>` works **without** a signature (unless saved
with `"allowUnsigned": false`), so you can publish a few sizes and nothing else.

### Upload presets

```bash
curl -X PUT -H "Authorization: Bearer $API_KEY" -H 'Content-Type: application/json' -d '{
  "folder": "avatars", "tags": ["avatar"], "transformation": "w_1024,h_1024,c_fit",
  "eager": ["t_avatar"], "onDuplicate": "reuse", "allowedFormats": ["jpeg", "png", "webp"],
  "maxBytes": 2000000, "unsigned": true }' localhost:4000/api/v1/presets/signup
# a browser, no key at all:
curl -F file=@me.jpg -F preset=signup localhost:4000/api/v1/upload
```

- `transformation` is applied to the original **before** it is stored (e.g. shrink 12 MP phone photos).
- `eager` transformations are rendered into the cache right after the upload, in the background, so
  the first visitor already gets `X-Cache: HIT`. Also as an upload field: `eager=t_avatar|w_64,h_64`.
- `unsigned: true` lets anyone upload with just `file` + `preset` (no other fields, no URLs), so
  keep its limits tight; rate limits apply. Other presets work with keys and signed uploads.
- Upload fields override the preset's folder / access / context and add tags.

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

**Editing an image that is already uploaded (0.17).** An editor opens version N, the user changes it,
and the result is saved as version N+1: same id, same URLs, folder, tags and access; version N stays
in the history. Two things make this safe:

- `PUT /api/v1/images/:id?ifVersion=N` saves only if N is still the current version. If someone saved
  another version meanwhile, the answer is **409** and nothing is overwritten.
- From a browser, without a key: your server signs a *replace* for one image
  (`POST /api/v1/sign/upload {"id": "<id>", "replace": true, "version": N}`, the app needs `upload` and
  `write`), and the browser posts the fields with `file` to `/api/v1/upload`. The signature covers
  `id`, `replace` and `version`; nothing else may be sent (no folder, tags, access). If the app loses
  `write` before the upload, it is refused (403).

The dashboard has this as **Edit image** (turn, flip, crop to a shape, brightness / contrast /
saturation) and `@imagepp/react` 0.9 as `<ImageEditor>` (crop, turn, marks, blur, pixelate, erase).
An edit in a moderated folder goes back to the queue.

![Edit image in the dashboard, on a laptop and a phone](docs/screenshots/dashboard-edit-image.jpg)

**Rename.** `POST /api/v1/images/:id/rename` with `{"id": "user-42-avatar"}` gives an image a chosen
id (1–64 letters, digits, `-`, `_`; not `v` + digits). Versions and history follow; the old URLs stop
working. Files are stored under random keys, so a rename moves no bytes. (Moving into folders comes
with folders in Stage 5.)

## Security: keys, apps, signed URLs, privacy

### Keys and permissions

Every `/api/v1` request needs a key. Two kinds:

| Key | How to send it | Can do |
|-----|----------------|--------|
| **root** `API_KEY` from `.env` | `Authorization: Bearer <API_KEY>` | everything (use it to create apps) |
| **app** `appId:secret` | `Authorization: Bearer ak_…:<secret>` · `Basic base64(ak_…:<secret>)` · `X-API-Key: ak_…:<secret>` | only its permissions |

App permissions: `upload` (upload, sign uploads) · `read` (list, info, versions, trash, cache stats,
sign URLs) · `write` (replace, delete, restore, rename, versions, access) · `moderate` (approve /
reject, the moderation queue, and signed URLs that show images still waiting) · `admin` (everything,
plus apps, webhooks, audit log, emptying the trash or the whole cache). Wrong key → **401**, missing permission → **403**.

App secrets are **never stored**: each one is derived from `MASTER_SECRET` + the app id + a random
salt, so a copied database reveals no secret. Rotating an app gives it a new secret; revoking it stops
its key, its signed URLs and its signed uploads at once.

```bash
# needs MASTER_SECRET in .env (openssl rand -hex 32)
curl -H "Authorization: Bearer $API_KEY" -H 'Content-Type: application/json' \
     -d '{"name":"website","permissions":["upload","read"]}' localhost:4000/api/v1/apps
# {"id":"ak_x7Hq2…","secret":"…","connectionString":"imagepp://ak_x7Hq2…:…@localhost:4000", …}
```

The secret is shown once. `connectionString` is for `IMAGEPP_URL` (like `CLOUDINARY_URL`); the SDKs
in Stage 7 read it. Keys are compared in constant time.

### Signed URLs

```
/img/s--<appId>.<mac>--/w_200,h_200,c_fill/<id>              never expires
/img/s--<appId>.<expires>.<mac>--/w_200/<id>                 valid until <expires>
```

Your server asks imagepp to sign (`POST /api/v1/sign/url` with `{"id", "transformation", "version",
"expiresIn"}`) or computes it itself: `mac` = first 24 characters of base64url HMAC-SHA256(secret,
`"url:" + expires + ":" + path after the signature`). Changing anything in the URL breaks it.

- `SIGNED_DELIVERY=transforms`: every transformation needs a signature, so nobody can make your server
  render thousands of random sizes. Originals stay public.
- `SIGNED_DELIVERY=all`: every image needs a signature.
- **Private images** (`access=private` on upload, or `POST /api/v1/images/:id/access`) always need one,
  whatever the mode, and are sent `Cache-Control: private` so no CDN keeps them.
- A link with an expiry is never cached longer than it is valid.

### Signed uploads (browser → imagepp, no key in the browser)

1. Your server: `POST /api/v1/sign/upload` with `{"id": "user-42", "access": "private"}` (both optional)
   → `{uploadUrl, fields: {key, timestamp, signature, id, access}}`.
2. The browser posts those fields plus `file` to `uploadUrl`. Valid for `UPLOAD_SIGNATURE_TTL` (1 hour).

The signature covers every field, so the browser cannot change the id or the access. Within its
lifetime a signature can be used more than once (like Cloudinary's); sign with an `id` to allow
exactly one upload. To let a browser save an edit as a new version of an existing image, sign a
*replace* (`"replace": true`, see "Editing an image that is already uploaded").
`signature` = hex HMAC-SHA256(secret, `"upload:" + fields except file/key/signature, sorted, "a=1&b=2"`).

### Private data in photos

With `STRIP_METADATA=true` (default) uploads lose their **GPS location**, camera make/model/serial,
dates, XMP, IPTC and comments **before they are stored**. It is lossless: metadata blocks are cut out,
the pixels are not re-encoded. The colour profile is kept, and so is the orientation (a phone photo
stays upright). Files that can't be parsed safely are re-encoded instead. Images uploaded before
0.7.0 are not changed. PDFs (0.12.0) are rewritten with qpdf without their document info, XMP,
scripts, embedded files and thumbnails (see "PDF" above); PDFs uploaded before 0.12.0 are not changed.

### Audit log

Every change through `/api/v1` is recorded: who (root / app id / signed upload), what, which image,
from which IP. `GET /api/v1/audit?action=image.delete_permanent&actor=ak_…` (admin). Kept
`AUDIT_RETENTION_DAYS` (90).

### Rate limits

Per IP, 15-minute window: `API_RATE_LIMIT` for all `/api/v1` requests and `UPLOAD_RATE_LIMIT` for
uploads (since 0.27.0 also the start of a resumable upload, `POST /api/v1/uploads`; its last step,
`POST /api/v1/upload` with `upload=<id>`, is not counted a second time). Over the limit: **429** with `Retry-After`. Behind Nginx / Cloudflare set `BEHIND_PROXY=true`.

## Webhooks

imagepp can tell your other servers when something happens to an image. Save an endpoint (admin):

```bash
curl -H "Authorization: Bearer $API_KEY" -H 'Content-Type: application/json' \
     -d '{"url":"https://api.example.com/hooks/imagepp","events":["image.uploaded","image.deleted"]}' \
     localhost:4000/api/v1/webhooks
# {"id":"wh_…","url":"…","events":[…],"enabled":true,"secret":"whsec_…", …}   <- the secret is shown once
```

| Event | When | `data` |
|-------|------|--------|
| `image.uploaded` | a new image | `image` |
| `image.updated` | folder, tags, context, access, rename (`previousId`), bulk edits (one event per image) | `image` |
| `image.deleted` | moved to the trash (also: a rejected image swept to the trash) | `image` (with `deletedAt`) |
| `image.restored` | taken out of the trash | `image` |
| `image.purged` | deleted for good (`?permanent=true`, empty trash, trash expiry) | `image: {id}` only |
| `image.version_created` | replaced, or an older version restored | `image` (new `version`) |
| `moderation.pending` / `.approved` / `.rejected` | see Moderation | `image` (+ `reason`) |
| `webhook.ping` | `POST /api/v1/webhooks/:id/test` | `webhook`, `message` |

`"events": ["*"]` (the default) means every event. Moving a whole folder sends no per-image events.

Every delivery is a `POST` with JSON `{"id": "evt_…", "type": "image.uploaded", "created": <unix>, "data": {"image": {…}}}`
(`data.image` is the same JSON as `GET /api/v1/images/:id`) and these headers:

```
Imagepp-Event: image.uploaded
Imagepp-Event-Id: evt_…          the same for every endpoint and every retry: drop duplicates with it
Imagepp-Delivery: 42
Imagepp-Signature: t=1765432100,v1=<hex HMAC-SHA256(secret, "1765432100." + raw body)>
```

**Check the signature** before you trust a webhook: compute the HMAC over `t + "." + raw body` with the
endpoint's secret, compare in constant time, and refuse a `t` more than 5 minutes away from your clock
(replay protection; every retry is signed again with the current time). With Node:

```js
import express from "express";
import { verifyWebhook } from "@imagepp/node";

app.post("/hooks/imagepp", express.raw({ type: "application/json" }), (req, res) => {
  let event;
  try {
    event = verifyWebhook(req.body, req.get("Imagepp-Signature"), process.env.IMAGEPP_WEBHOOK_SECRET);
  } catch {
    return res.sendStatus(400);
  }
  if (event.type === "image.uploaded") { /* event.data.image.id ... */ }
  res.sendStatus(204);  // any 2xx = delivered
});
```

**Delivery.** Events are written to SQLite first and sent by one background thread, so a request never
waits for a webhook and a restart loses nothing. A 2xx answer means delivered; anything else (3xx too:
redirects are not followed), a timeout (`WEBHOOK_TIMEOUT`, 10 s) or a network error is retried after
1 min, 5 min, 15 min, 1 h, 3 h, 6 h, 12 h (`WEBHOOK_RETRY_DELAYS`), 8 attempts in all
(`WEBHOOK_MAX_ATTEMPTS`, about 22 hours); then the delivery is `failed`. See the log with
`GET /api/v1/webhooks/:id/deliveries` (status code, error and duration of each attempt) and send one
again with `POST /api/v1/webhooks/deliveries/:n/redeliver`. Logs are kept `WEBHOOK_LOG_DAYS` (30).

**Safety.** The same SSRF rules as upload-from-URL: endpoints on private, loopback or link-local
addresses are refused unless `WEBHOOK_ALLOW_PRIVATE=true`; curl connects only to the address that was
checked (no DNS rebinding), uses no proxy, follows no redirect and reads at most 64 KB of the answer.
In production only `https://` endpoints are accepted (`WEBHOOK_ALLOW_HTTP`). Endpoint secrets are
derived from `MASTER_SECRET` (never stored; webhooks need it), and every change to an endpoint is in
the audit log.

## Moderation

Let a person approve new uploads before anyone can see them:

```bash
MODERATION=manual                      # every new upload waits
MODERATION=manual MODERATION_FOLDERS=ugc,users/avatars   # only uploads into these folders (and below)
```

or per upload preset: `{"moderation": "manual"}` (even with `MODERATION=off`), `{"moderation": "none"}`
for trusted presets. Images uploaded before 0.13.0 count as approved. Replacing an image in a
moderated folder sends it back to `pending`.

While an image is `pending` or `rejected` it **does not exist for the public**: `/img/<id>`, every
transformation, version URL and use as an overlay answer **404** (a `d_` default image is shown
instead, like for a missing image), and nothing is served from the cache. A URL signed by an app with
the `moderate` or `admin` permission shows it (for your review screen); those answers are
`Cache-Control: private`.

```bash
GET  /api/v1/moderation?status=pending&folder=ugc&limit=20   # oldest first
POST /api/v1/images/:id/approve                               # -> delivered normally
POST /api/v1/images/:id/reject     {"reason": "not a photo"}  # -> hidden, its cached files deleted
POST /api/v1/moderation/bulk       {"ids": [...], "action": "approve" | "reject", "reason": "..."}
GET  /api/v1/images?moderation=rejected                       # search filter
```

These need the `moderate` permission (or `admin`). Every image's JSON has
`"moderation": {"status": "pending" | "approved" | "rejected", "by", "at", "reason"}`. Each decision is
in the audit log and sends a `moderation.approved` / `moderation.rejected` webhook (an upload that waits
sends `moderation.pending`). With `MODERATION_REJECTED_TRASH_DAYS=30` rejected images move to the
trash 30 days after the decision; with `0` (default) they stay, hidden. `MODERATION=auto` (or a
preset's `"moderation": "auto"`) lets the AI decide: see [AI](#ai-on-the-cpu).

## AI on the CPU

No outside service, no paid API, no GPU: small models run inside imagepp with OpenCV's `dnn` module,
plus Tesseract for text. Download the models once (~43 MB, SHA-256 checked; the Docker image has them):

```bash
tools/fetch-models.sh ./models          # then AI_MODELS_DIR=./models (the default)
GET /api/v1/ai                          # what this server can do, and what is missing
```

| Feature | How to use it | Model (licence) |
|---------|---------------|-----------------|
| **Auto-tagging** | `AI_TAGGING=true`: tags like `cat`, `animal`, `egyptian-cat` added after each upload | MobileNetV2, ImageNet (Apache-2.0) + WordNet groups |
| **OCR** | `AI_OCR=true`: the text in each picture is kept; search it with `GET /api/v1/images?ocr=sale` | Tesseract (`OCR_LANGUAGES=eng+hin`) |
| **Auto moderation** | `MODERATION=auto`: a "not safe" score decides at upload time | Yahoo open_nsfw (BSD-2) |
| **Background removal** | `/img/e_background_removal/<id>` (PNG/WebP/AVIF keep the transparency) | U²-Net-p (Apache-2.0) |
| **Auto-enhance** | `/img/e_improve/<id>`, `e_improve:40` (1–100, default 70) | none (white balance, levels, local contrast) |
| **Object removal** | `POST /api/v1/images/:id/remove-object`, or paint it in the dashboard | none (PatchMatch inpainting) |

```mermaid
flowchart LR
  up[upload] --> mod{MODERATION=auto?}
  mod -->|score < REVIEW| ok[approved by ai]
  mod -->|REVIEW .. REJECT| wait[pending: a person decides]
  mod -->|score >= REJECT| no[rejected by ai]
  up --> bg[(background: AI_WORKERS)]
  bg --> tags[tags added]
  bg --> text[text kept, ?ocr= search]
  tags & text --> ev[image.analyzed webhook + live event]
```

**Moderation** (`MODERATION=auto`, optionally `MODERATION_FOLDERS=ugc`): the score is worked out during
the upload, so the answer already says `approved` / `pending` / `rejected` (`"moderation": {"by": "ai"}`,
rejected with `"reason": "AI moderation: score 0.93"`). `AI_MODERATION_REVIEW` (0.4) and
`AI_MODERATION_REJECT` (0.85) set the bands; a replace is scored again. If the score can't be worked
out the image waits for a person: it is **never approved unchecked**. A video is judged on
`AI_MODERATION_FRAMES` (8) frames spread over its length, and the worst frame decides. No AI listens
to sound, so sounds wait for a person unless you set `AI_MODERATION_AUDIO=approve`. Models make mistakes in both
directions: keep the review band for anything that matters.

**What was found** stays with the image's current version as `"analysis"` in its JSON:

```json
"analysis": {"version": 1, "at": 1798078908,
  "tags": [{"tag": "cat", "score": 0.996}, {"tag": "egyptian-cat", "score": 0.931}], "addedTags": ["animal", "cat", "egyptian-cat"],
  "text": {"text": "Grand Opening Sale\nEverything 50 percent off", "confidence": 95.6, "words": 7},
  "moderation": {"score": 0.0001, "decision": "approved", "model": "open_nsfw"}}
```

```bash
POST /api/v1/images/:id/analyze  {"tasks": ["tags", "ocr", "moderation"], "apply": true}   # now; -> {image, analysis}
     # tasks: default all this server has; "apply": false only reports (needs just "read")
POST /api/v1/images/:id/remove-object  {"boxes": [[0.4, 0.37, 0.2, 0.27]]}                # -> the picture (preview)
POST /api/v1/images/:id/remove-object  -F mask=@mask.png -F save=true -F ifVersion=3       # white = remove -> version 4
POST /api/v1/images/:id/ai-edit  {"steps": [{"improve": 70}, {"backgroundRemoval": true},
                                            {"removeObject": {"mask": "data:image/png;base64,..."}}], "maxSide": 1600}
```

`remove-object` boxes are `[left, top, width, height]` as fractions of the picture; at most 40% of it
can go at once. `ai-edit` runs the dashboard editor's steps in order and returns the result (nothing
is kept); the editor saves with `PUT ?ifVersion`. These work on still JPEG / PNG / WebP images.
Webhook / live event `image.analyzed` follows each background analysis.

Speed on one CPU core (2026 laptop): tags ~50 ms, moderation ~90 ms, OCR 0.2–1 s, background removal
~0.8 s, object removal 0.1–1.5 s. Results of `e_` effects are cached like any transformation.

## Video and sound

imagepp keeps videos and sounds next to the pictures (same ids, folders, tags, privacy, moderation,
versions, trash, webhooks) and changes them from the URL like pictures. The work is done by
[ffmpeg](https://ffmpeg.org) on the server (`apt install ffmpeg`; the Docker image has it). Without
ffmpeg, videos and sounds are refused (415) and everything else works as before.

| Kind | Upload | Out |
|------|--------|-----|
| Video | MP4 / M4V, MOV, WebM, MKV (H.264, H.265, VP8, VP9, AV1, MPEG-4; AAC, MP3, Opus, Vorbis, AC-3 …) | `f_mp4` (H.264 + AAC), `f_webm` (VP9 + Opus), `vc_h265` / `vc_av1` if your ffmpeg has them; posters `f_jpg` `f_png` `f_webp` `f_avif`; `sp_hls`, `sp_dash` |
| Sound | MP3, M4A (AAC / ALAC), WAV, Ogg (Vorbis / Opus), FLAC, WebA | `f_mp3` `f_m4a` `f_ogg` `f_opus` `f_wav` `f_flac`; `fl_waveform` (a picture) |

On upload a file is checked (container from its magic bytes, codecs on an allow-list, size, length
and width / height limits), then **copied without its metadata** (GPS, titles, comments, cover art,
chapters; no re-encode, MP4 index moved to the front so it plays while downloading). A turned phone
video is stored as shown (`width` / `height` already turned, `media.rotation`). The JSON has
`"kind": "video" | "audio"`, `duration` (ms) and `media` (codecs, fps, bitrate, channels …).

```bash
/img/<id>                                   # the original (Range requests: seek and resume; 206)
/img/w_640,c_limit,f_mp4/<id>               # H.264 640 px wide (even sizes), AAC
/img/h_360,f_webm,q_60/<id>                 # VP9 + Opus
/img/so_5,du_10,f_mp4/<id>                  # 10 s from 0:05  (also eo_15: until 0:15)
/img/w_320,h_320,c_fill,ac_none,fps_15/<id> # square, no sound, 15 fps
/img/a_90,e_grayscale,f_mp4/<id>            # turned, grey
/img/f_mp3,br_128k/<id>                     # the sound of a video (or a sound in another format)
/img/so_2,w_800,f_jpg/<id>                  # a poster: the frame at 0:02; any picture option works on it
/img/w_96,h_96,c_fill,r_max,f_png/<id>      # a round avatar from a video
/img/fl_waveform,w_800,h_120,co_4f46e5/<id> # a sound's waveform as a PNG
/img/sp_hls/<id>                            # adaptive HLS: master playlist (.m3u8), up to 4 sizes ≤ the source
/img/sp_dash/<id>                           # the same as DASH (.mpd)
/img/so_10,du_30,sp_hls/l_logo,g_south_east/<id>  # a stream of 0:10-0:40 with a logo (0.21.1)
/img/w_360,h_640,c_fill,g_face,f_mp4/<id>   # a phone-shaped crop that keeps the face in the picture (0.22.0)
/img/fl_sprite/<id>                         # timeline pictures: one sheet, a picture every second (0.22.0)
/img/fl_sprite,f_vtt/<id>                   # their WebVTT (#xywh= per picture) for a player's hover preview
/img/fl_waveform,f_json,w_1200/<id>         # the waveform as data: 1200 min / max points for a scrub bar (0.24.0)
/img/fl_subtitles:hi/<id>                   # the subtitle track "hi" as WebVTT (fl_subtitles alone: the default one) (0.24.0)
/img/fl_chapters,f_json/<id>                # the chapters: {"chapters": [{start, end, title}]} (fl_chapters: WebVTT) (0.24.0)
/img/w_640,f_mp4/l_logo,g_south_east,w_0.2/<id>   # layers / text on a video (and automatic watermarks)
```

Options: `w_ h_ c_ (scale fit fill pad limit) g_ b_` size, `f_ q_ br_ fps_ vc_ (h264 h265 vp9 av1)`
encoding, `so_ eo_ du_` trim (seconds, 1.5), `a_90/180/270`, `e_grayscale`, `e_volume:-100..400`,
`ac_none`, `fl_waveform` (+ `co_` `b_`), `sp_hls` / `sp_dash` (with a trim `so_ eo_ du_` and `l_`
layers; the server picks the sizes, so `w_`, `f_`, `vc_` … are refused there), `fl_no_watermark` (signed
by an admin app), and `l_` layers. Results are cached like pictures.

**Smart crops on videos** (0.22.0): with `c_fill`, `g_face` (the biggest face), `g_faces` (all faces)
and `g_auto` (libvips' attention point: skin tones, contrast, colour) look at 5 frames of the part
that is kept (`so_` / `eo_` / `du_`) and centre the crop on the middle (median) of what they found.
`g_face` / `g_faces` fall back to the attention point in frames without a face, or without OpenCV.
The crop stays in one place for the whole clip (a window that follows a face would jump).

**Timeline pictures** (0.22.0): `fl_sprite` makes one sheet of small pictures of the whole video in
one ffmpeg run, a picture every second (longer steps for long videos, at most 100 pictures), 10 per
row. `w_` (40..480, default 160) is the width of one picture, `q_` its quality, `f_webp` / `f_png`
other formats. The answer's `X-Sprite` header gives the layout
(`interval=1000;count=3;columns=3;rows=1;width=160;height=120`), and `fl_sprite,f_vtt` is a WebVTT
file whose cues point at the sheet (`…/img/v3/fl_sprite/<id>#xywh=160,0,160,120`), the format video
players use for hover previews. A signed VTT (private videos, `SIGNED_DELIVERY`) carries signed sheet
URLs that expire with the link; automatic watermarks are drawn on every picture of the sheet. Automatic watermarks of a folder / tag are
drawn on every delivery of a video, its original, posters and streams too.

**The waveform as data** (0.24.0): `fl_waveform,f_json` decodes the sound once (a job, cached like any
result) to mono 8000 Hz and gives the lowest and highest sample of `w_` equal parts (16..4000,
default 800) in the JSON of BBC's audiowaveform (version 2, 8 bits), which
[wavesurfer.js](https://wavesurfer.xyz) and [peaks.js](https://github.com/bbc/peaks.js) read as it is:
`{"version": 2, "channels": 1, "sample_rate": 8000, "samples_per_pixel": 30, "bits": 8, "length": 800,
"duration_ms": 24000, "data": [-12, 15, …]}`. It works for sounds and for videos with sound; only `w_`
may go with it. The dashboard's audio player draws it as its scrub bar.

**Subtitles and chapters** (0.24.0): a video or sound can have up to 20 text tracks: subtitles /
captions (one per language or more) and one chapter list. Upload WebVTT or SubRip (`.srt`, 512 KB
at most); imagepp checks it and keeps clean WebVTT (cues sorted, times in one form, `NOTE` / `STYLE`
/ `REGION` blocks dropped, only the standard cue settings `line position size align vertical`, no
`-->` inside a cue's text; SubRip's `<font>` and `{\an8}` removed). Chapters can also come as JSON:
a missing end is the next chapter's start, the last one ends with the file; titles are plain text.
The first subtitle track is the default one until another is marked. Tracks follow their file: a
rename moves them, a permanent delete removes them (the trash keeps them). They are not part of a
version, so `/img` answers them with `max-age=60` and an ETag; a private file's tracks need a signed
URL like the file itself.

```bash
PUT    /api/v1/images/:id/tracks/en   {"kind": "subtitles", "lang": "en", "label": "English", "default": true, "text": "WEBVTT …"}
PUT    /api/v1/images/:id/tracks/hi?lang=hi&label=Hindi   # the .srt / .vtt itself as the body (Content-Type text/vtt, application/x-subrip)
PUT    /api/v1/images/:id/tracks/chapters  {"kind": "chapters", "chapters": [{"start": 0, "title": "Intro"}, {"start": "1:30", "title": "Demo"}]}
GET    /api/v1/images/:id/tracks      # [{id, kind, lang, label, default, cues, url}]; GET /api/v1/images/:id has them too
GET    /api/v1/images/:id/tracks/en   # + "text" (WebVTT); chapters also as "chapters"
DELETE /api/v1/images/:id/tracks/en
```

```mermaid
flowchart LR
  up[".vtt / .srt / chapters JSON"] --> check[checked + cleaned] --> db[(media_tracks: WebVTT)]
  db --> sub["/img/fl_subtitles:en/id (WebVTT)"]
  db --> chv["/img/fl_chapters/id (WebVTT)"]
  db --> chj["/img/fl_chapters,f_json/id (JSON)"]
  snd[the sound] --> job[(job: decode once)] --> peaks["/img/fl_waveform,f_json/id (points)"]
  sub & chv & chj & peaks --> player[players: dashboard, track elements, wavesurfer.js]
```

In your own page: `<video crossorigin="anonymous">` with `<track kind="subtitles" srclang="en"
src="…/img/fl_subtitles:en/<id>">` and `<track kind="chapters" src="…/img/fl_chapters/<id>">` (the
answers carry `Access-Control-Allow-Origin: *`); `@imagepp/react` 0.15 does this with
`<Video subtitles chapters>` and draws the waveform with `<Audio scrubber>`.

```mermaid
flowchart LR
  req[GET /img/w_640,f_mp4/clip] --> cache{in the cache?}
  cache -->|yes| send[send it: Range, ETag]
  cache -->|no| q[(job queue: bullmqpp)]
  q --> ff[ffmpeg: limits on time, memory, threads]
  ff --> store[cache] --> send
  q -. "not ready after MEDIA_WAIT s" .-> p[202 Processing, Retry-After: 5]
  pic[poster / waveform] --> img[picture pipeline: layers, effects, f_auto]
```

**Slow work** (transcodes, HLS / DASH) runs in a job queue
([bullmqpp](https://github.com/Araham7/bullmqpp); in memory, or in Redis with `REDIS_URL` so several
servers share it), `MEDIA_WORKERS` at once. A request waits up to `MEDIA_WAIT` seconds; then it gets
`202 {"status": "processing"}` with `Retry-After` and asks again. Make results ahead of time with
an upload preset's `eager` list or:

```bash
POST /api/v1/images/:id/prepare  {"transformations": ["h_720,f_mp4", "sp_hls", "so_2,f_jpg"]}
     # -> results: queued (in the queue) · done (already cached) · on request (pictures) · failed (+ error)
GET  /api/v1/media/jobs                                   # {available, backend, waiting, active, failed}
GET  /api/v1/media/jobs?list=true                         # + "jobs": waiting, running and the last 100 finished
POST /api/v1/media/jobs/retry  {"key": "..."}             # a failed job again (write)
POST /api/v1/media/jobs/cancel {"key": "..."}             # a waiting job out of the queue (write)
```

**On the GPU** (0.23.0): H.264 (`f_mp4`, `sp_hls`, `sp_dash`) is made by a GPU or another hardware
encoder when one works, the CPU (libx264) otherwise. `VIDEO_ENCODER=auto` (the default) tests them
at startup in this order and keeps every one that works, with the CPU always last; a job that fails
on the hardware is made again with the next one, so it always finishes. A server without such
hardware does exactly what it did before. Decoding and the filters (sizes, crops, watermarks) stay
on the CPU; H.265, VP9, AV1 and sound too. Setup, Docker (`--gpus all`, `--device /dev/dri`) and a
test on your own machine: [docs/deploy/gpu.md](docs/deploy/gpu.md).

```mermaid
flowchart LR
  nv[NVENC: NVIDIA] -->|not there / fails| va[VAAPI: Intel, AMD]
  va -->|not there / fails| qs[QSV: Intel Quick Sync]
  qs -->|not there / fails| v4[V4L2: Raspberry Pi 4]
  v4 -->|not there / fails| cpu[CPU: libx264]
  job[video job] --> first[first encoder that passed the startup test]
  first -->|the job fails there| again[same job, next encoder] --> cpu2[the CPU last]
```

`/health` and `/api/v1/system` (`media.encoder`) say which one is used, the jobs list says which one
made each job (`encoder`, `fallbackFrom`), and the dashboard's Video jobs page shows both.

**Big files: resumable uploads** ([tus 1.0](https://tus.io), core + creation + termination). The file
goes up in pieces of at most `UPLOAD_CHUNK_SIZE`; after a dropped connection `HEAD` says how much
arrived and only the rest is sent. Up to `MAX_MEDIA_SIZE` (pictures may use it too; a normal upload
stays limited to `MAX_UPLOAD_SIZE`). The pieces are written to disk, never kept in memory.

```bash
POST   /api/v1/uploads   Upload-Length: 734003200   Upload-Metadata: filename aG9saWRheS5tcDQ=
       # -> 201, Location: /api/v1/uploads/<sid>  (a key, the dashboard login, or a signed upload's
       #    fields in Upload-Metadata: they are checked now and used at the end)
PATCH  /api/v1/uploads/<sid>   Upload-Offset: 0   Content-Type: application/offset+octet-stream   (a piece)
HEAD   /api/v1/uploads/<sid>   # -> Upload-Offset: how much the server has
POST   /api/v1/upload   -F upload=<sid> -F folder=videos -F tags=holiday   # finish: like any upload
DELETE /api/v1/uploads/<sid>                                                # give up
```

The SDKs do this for you: `imagepp.uploadLarge(file)` (Node), `<UploadWidget>` for files over 8 MB,
`imagepp upload big.mp4` (CLI), `Client::uploadLarge` (C++), and the dashboard.

Limits: `MAX_MEDIA_SIZE`, `MAX_MEDIA_DURATION`, `MAX_VIDEO_DIMENSION`; each ffmpeg run gets
`MEDIA_TIMEOUT` seconds and `FFMPEG_MEMORY` of memory, reads only local files (no network, no
playlists) and is stopped with its children when it takes too long. A sound can't become a picture
except as `fl_waveform`; AI editing and object removal are for pictures (415).

A job that fails is tried once more 5 s later; until that second try has failed too, requests get
202 (Processing) and the Video jobs page shows it as waiting. A failed job's error is remembered for
a minute. A job's **progress** follows ffmpeg itself (`-progress`: the output time against the
result's length): 5 % when the file is ready, up to 95 % while ffmpeg works, 100 % when it is kept.
It is kept with the job, so with `REDIS_URL` every server (and its jobs page and 202 answers) sees
the progress of a job that runs on another one.

Without local files (`STORAGE_DRIVER=s3`) a video is never read into memory whole: a range bigger
than `REMOTE_RANGE_SIZE` (8 MB; browsers start a `<video>` with `bytes=0-`) is answered with its
first 8 MB as 206 and the player asks for the rest, and a download without `Range` goes through a
temporary file.

## Scale out: S3, PostgreSQL, CDN, several servers

One small server with a folder and a SQLite file is the default and stays the simplest. When you
outgrow it, each part can be swapped with settings only:

```mermaid
flowchart LR
  user[visitors] --> cdn[CDN: Cloudflare / Fastly / Bunny]
  cdn --> lb[load balancer]
  lb --> a[imagepp A - leader]
  lb --> b[imagepp B]
  a & b --> pg[(PostgreSQL: metadata)]
  a & b --> s3[(S3 / MinIO / R2: files)]
  a & b -. "LISTEN / NOTIFY" .- pg
  a -. "purge by tag" .-> cdn
```

**S3-compatible storage** (`STORAGE_DRIVER=s3`): AWS S3, MinIO, Cloudflare R2, Backblaze B2, Wasabi …
Requests are signed with AWS Signature V4 (no SDK); big files go up and down streamed from disk,
video seeking uses ranged reads, a folder is deleted in batches. Objects stay private: imagepp
delivers them.

```bash
STORAGE_DRIVER=s3 S3_BUCKET=imagepp S3_ENDPOINT=https://<account>.r2.cloudflarestorage.com S3_REGION=auto \
S3_ACCESS_KEY_ID=... S3_SECRET_ACCESS_KEY=... S3_PREFIX=prod   # S3_ENDPOINT empty = AWS (bucket.s3.<region>.amazonaws.com)
```

**PostgreSQL** (`METADATA_DRIVER=postgres DATABASE_URL=postgres://user:pass@host:5432/imagepp`): the
same tables and queries as SQLite; the tables are made at the first start (one server at a time).

**Several servers**: point them at the same PostgreSQL and the same bucket. They find each other
through the database (no extra service): one **leader** (a PostgreSQL advisory lock) does the work
that must happen once — sending webhooks, emptying the trash, keeping the cache in size, pruning —
and another takes over within seconds when it stops. Live events reach every dashboard, and a
changed watermark or named transformation is used by all servers at once (LISTEN / NOTIFY). Video
jobs share one queue with `REDIS_URL`: set it on every server (without it each server has its own
queue, two servers may make the same video at once, and the server says so at start). Resumable
uploads keep their pieces in `UPLOAD_SESSIONS_DIR`: a shared folder, or sticky sessions at the load
balancer. One request at a time works on an upload, on every server that shares the folder (a file
lock per upload, `<id>.lock`, which works on NFS too): a second piece sent at the same moment waits up
to 2 s, then gets **423 Locked** with `Retry-After: 1` (tus clients try again). Metadata on PostgreSQL
uses a pool of `PG_POOL_SIZE` connections per server (4; calls from several threads run at the same
time; a connection left broken or inside a transaction is closed, not reused). With
`CLUSTER_BUS=redis` (and `REDIS_URL`) the leader lock (`SET NX PX`, renewed every 3 s) and the
messages (pub/sub) go through Redis instead of PostgreSQL. On S3, files over 64 MB go up as
multipart uploads (16 MB parts; a failed upload is aborted, nothing half-written stays).

**CDN mode**: every `/img` answer carries `Cache-Tag: ipp-<id>,ipp-all` and `Surrogate-Key: ipp-<id>
ipp-all`. When an image changes (new version, deleted, renamed, made private, rejected, its cache
cleared) imagepp purges its tag at the CDN; watermark / named-transformation / folder changes purge
`ipp-all`. An upload mapping's URLs (`/img/…/@shop/products/shoe.jpg`) carry the fetched image's tag
too, so they are purged with it. Purges are gathered for `CDN_PURGE_DELAY` ms and tried 3 times. `CDN_URL` puts the CDN's
host in every URL imagepp hands out. With `CDN_PROVIDER=bunny` the answers also carry `CDN-Tag: ipp-<id>`
(0.30.0). The step-by-step setup for Cloudflare and Bunny is just below.

```bash
CDN_PROVIDER=cloudflare CDN_ZONE_ID=... CDN_API_TOKEN=...      # a token with "Cache Purge"
CDN_PROVIDER=fastly CDN_SERVICE_ID=... CDN_API_TOKEN=...
CDN_PROVIDER=bunny CDN_ZONE_ID=<pull zone id> CDN_API_TOKEN=<API key>   # 0.30.0, also sends CDN-Tag: ipp-<id>
CDN_PROVIDER=webhook CDN_PURGE_URL=https://... CDN_API_TOKEN=<16+ chars>   # {"tags", "ids", "all"}, X-Imagepp-Signature: sha256=<HMAC>
CDN_URL=https://cdn.example.com
GET  /api/v1/cdn                                # provider, purges sent / failed, last error
POST /api/v1/cdn/purge {"ids": ["abc"]} | {"all": true}, "wait": true   # by hand
```

### Behind Cloudflare or Bunny CDN (step by step)

A CDN keeps copies of `/img` answers near your visitors, so most requests never reach imagepp. Only
`/img` belongs in the CDN's cache. The API, uploads and the dashboard pass through, or skip the CDN.

```mermaid
flowchart LR
  v[visitor's browser] -->|"/img/..."| cdn{CDN edge}
  cdn -->|HIT: its own copy| v
  cdn -->|MISS: asks once| ip[imagepp]
  ip -->|"Cache-Control, ETag, Vary, tags"| cdn
  app[your backend / SDK] -->|"/api/v1, uploads"| ip
  ip -. "purge by tag on change" .-> cdn
```

**What imagepp already sends.** The CDN only has to follow these headers:

| URL | `Cache-Control` from imagepp | At the CDN |
|-----|------------------------------|------------|
| `/img/v<n>/…` (the API's `versionUrl`) | `public, max-age=31536000, immutable` | keep for a year; it never changes |
| `/img/<id>`, `/img/<transformation>/<id>` | `public, max-age=DELIVERY_MAX_AGE` (300 s) + `ETag` | keep; imagepp purges it when the image changes |
| `/img/s--…--/…` signed URLs | `public`, `max-age` never past the link's expiry | keep; the signature is part of the path, so each signed URL is its own entry |
| private images (`access=private`) | `private` | not kept by any CDN |
| `/img/_s/<id>/<token>/…` (HLS / DASH parts) | `immutable`, one year | keep |
| `f_auto` · `w_auto` · `dpr_auto` | adds `Vary: Accept` · `Sec-CH-Width, Width` · `Sec-CH-DPR, DPR` | see "f_auto behind a CDN" below |
| a video still being made (202), every error (404, 503 …) | `no-store` (errors since 0.30.0) | never kept |
| `/api/v1/…`, `/admin`, uploads | JSON (neither CDN caches JSON by default); resumable uploads `no-store` | don't cache |

imagepp reads nothing from the query string on `/img`, so the CDN can leave the query string out of its
cache key; `?x=1` then can't make extra copies. Use `versionUrl` wherever you can: it is immutable, so
the CDN never has to ask again and a purge can't miss it.

#### Cloudflare

1. **DNS**: point `img.example.com` at imagepp and switch on the proxy (orange cloud). SSL/TLS mode
   **Full (strict)**, since imagepp's host has a real certificate (Caddy / Let's Encrypt in
   [docs/deploy](docs/deploy)). Set `BEHIND_PROXY=true`, so rate limits see the visitor's IP.
2. **Cache Rule** (Caching → Cache Rules): when *URI Path starts with `/img/`* → **Eligible for cache**,
   Edge TTL **Use cache-control header if present**. This rule is needed: by default Cloudflare caches by
   file extension only, and imagepp's URLs (`/img/w_400/6MnvYGd8`) have none.
3. **Purges** in `.env`: an API token with the *Cache Purge* permission for the zone.
   ```bash
   CDN_PROVIDER=cloudflare CDN_ZONE_ID=<zone id> CDN_API_TOKEN=<token>
   ```
   imagepp sends `Cache-Tag: ipp-<id>,ipp-all` on every `/img` answer (Cloudflare removes that header
   before it reaches a visitor) and purges `ipp-<id>` when the image is replaced, deleted, renamed, made
   private or rejected, and `ipp-all` after a watermark, named-transformation or folder change. Purge by
   tag works on every Cloudflare plan since April 2025 (before, Enterprise only).
4. **Check**: open a URL twice. The second answer has `CF-Cache-Status: HIT`.

#### Bunny CDN

1. **Pull zone**: origin URL `https://img.example.com` (imagepp), hostname `cdn.example.com` (a CNAME to
   the zone's `*.b-cdn.net` name) or the `*.b-cdn.net` name itself.
2. **Caching**: keep the cache time on *following the origin's `Cache-Control`*. Leave **Smart Cache**
   off for this zone: it caches by file extension only, and imagepp's URLs have none. Leave
   **Perma-Cache** and **Vary by request headers** off too, because Bunny can't purge by tag with either.
3. **imagepp's `.env`**: the pull zone's id and an API key that may purge it.
   ```bash
   CDN_PROVIDER=bunny CDN_ZONE_ID=<pull zone id> CDN_API_TOKEN=<API key>
   CDN_URL=https://cdn.example.com          # url / versionUrl / signed URLs in API answers use the CDN
   ```
   Since 0.30.0 imagepp sends `CDN-Tag: ipp-<id>` on every `/img` answer and, when the image changes,
   calls `POST https://api.bunny.net/pullzone/<id>/purgeCache` with `{"CacheTag": "ipp-<id>"}` (one call
   per tag, `AccessKey` header). "Purge everything" (`ipp-all`: watermarks, named transformations,
   folders, `POST /api/v1/cdn/purge {"all": true}`) empties the whole pull zone, because Bunny takes one
   tag per call and doesn't document several tags in one header.
4. **Check**: the second answer for a URL has `CDN-Cache: HIT`.

```mermaid
sequenceDiagram
  participant B as your backend
  participant I as imagepp
  participant C as CDN (Cloudflare / Bunny)
  B->>I: PUT /api/v1/images/abc (new version)
  I-->>B: 200, versionUrl /img/v2/abc
  Note over I: waits CDN_PURGE_DELAY ms (1000), gathers purges
  I->>C: purge tag ipp-abc (3 tries)
  C-->>I: 2xx
  Note over C: next /img/.../abc is a MISS, the new picture
```

`GET /api/v1/cdn` shows the provider, purges sent / failed and the last error; the dashboard has the
same on its CDN page.

#### f_auto behind a CDN

`f_auto` gives one URL a different picture per browser (AVIF, WebP or the original format), and says so
with `Vary: Accept`. A CDN that keeps one copy per URL would hand the first visitor's AVIF to a browser
that can't show it, so check your CDN before you use `f_auto` (the React `<Image>` uses it by default):

- **Cloudflare**: *Vary for images* (Pro and up) works only for URLs that end in an image extension,
  which imagepp's don't. The **Vary** setting of a Cache Rule (all plans) can split the cache by the
  `Accept` header (action *normalize*). Test it: fetch one URL with `Accept: image/avif,*/*` and again with
  `Accept: image/jpeg`; both must be `HIT`s with their own `Content-Type`.
- **Bunny**: its WebP / AVIF cache variations apply only to URLs with an image extension, and *vary by
  request headers* turns off purge by tag.
- **The sure way**: name the format in the URL and let the browser choose, with `<picture>` sources
  (`f_avif`, `f_webp`, then `f_jpg`) or `<Image format="webp">` in `@imagepp/react`. Every URL is then
  one picture and any CDN caches it. The same goes for `w_auto` / `dpr_auto`: use fixed widths in a
  `srcset` instead.

### Upload mappings

Moving from another image host or an old site? Let imagepp fetch each picture the first time it is
asked for, then keep it:

```bash
PUT /api/v1/mappings/shop {"origin": "https://old-shop.example.com/media/", "folder": "shop"}
GET /img/w_400,f_auto/@shop/products/shoe-12.jpg
#   first time: fetches https://old-shop.example.com/media/products/shoe-12.jpg, stores it as image
#   shop-<16 hex> in folder "shop" (context.source = that URL), then serves it like any upload
```

The fetch is SSRF-safe (private addresses only with `"allowPrivate": true`), at most `MAX_UPLOAD_SIZE`,
cleaned of GPS / EXIF and moderated like an upload; many requests at once make one fetch; a missing
file (404) or an origin error is remembered for 60 s. Deleting a mapping keeps what it fetched.
Videos and sounds work too (when the server has ffmpeg), up to `MAPPING_MAX_MEDIA_SIZE` (100 MB):
`/img/w_640,f_mp4/@shop/videos/intro.mp4` fetches the video once, then transcodes it like an upload.

## Dashboard (Stage 9)

Open **`https://<your server>/admin`** and log in with `API_KEY` (or an app key with `admin` or
`moderate`). Everything the API does, in a browser: made for phones first, with a sidebar on
tablets in landscape, laptops and desktops, light and dark mode.

![Dashboard: Home on a phone, a tablet and a laptop](docs/screenshots/dashboard-home.jpg)

| Page | What you can do |
|------|-----------------|
| Home | numbers (images, storage, waiting for approval, trash), uploads per day, formats, latest images, live activity |
| Library | grid with thumbnails (posters for videos, waveforms for sounds, with their length), search, filters (folder, tag, kind, format, access, moderation), sort; select up to 100 or change every image that matches (up to 1000): tags, folder, access, trash |
| Image | preview (pages / frames; **our own video player** — see below — and a player for sounds), details (length, codecs), copyable URLs, edit folder / tags / context, **edit the image** (turn, flip, crop, brightness / contrast / saturation → new version), public ↔ private, rename, versions (replace, restore, delete), duplicates, clear cache, delete |
| Upload | several files at once with progress, folder / tags / access / preset / duplicates, upload from a URL; videos and sounds, big ones in resumable pieces |
| Moderation | waiting and rejected images, approve / reject (with a reason), many at once |
| Folders & tags | folder tree with counts, rename / move a folder; rename (merge) or remove a tag everywhere |
| Trash | restore, delete for good, empty |
| Playground | build a transformation with controls, live preview (private images too), copy the URL or a signed URL, save as `t_<name>` |
| Presets & transforms | upload presets and named transformations |
| Upload mappings | add / change / delete mappings, try a path (fetches and shows it), open the fetched pictures |
| Watermarks | logo, position, opacity, size, which folders / tags, live preview, on / off |
| Webhooks | add, events, on / off, test, deliveries with errors, send again, new secret |
| API keys | add with permissions, change, new secret, revoke (secrets are shown once) |
| Video jobs | transcodes / HLS / DASH the server makes in the background: waiting, running (with progress), done, failed (with ffmpeg's error); retry a failed one, cancel a waiting one; refreshes itself |
| CDN | provider, purges sent / failed, the last error; purge some ids or everything by hand |
| Usage | images delivered, bytes served, uploads, API calls per day and per key |
| Audit log | who did what, filter by key or action |
| Settings | what this server can do, render cache, your login |

Pages update by themselves (live events): an upload from your website shows up at once.

![Library](docs/screenshots/dashboard-library.jpg)
![Image page](docs/screenshots/dashboard-detail.jpg)
![Transform playground](docs/screenshots/dashboard-playground.jpg)
![Moderation](docs/screenshots/dashboard-moderation.jpg)

**The video player** (on a video's page) is the dashboard's own, made for phones and laptops:

- **Quality**: Original, 360p / 480p / 720p / 1080p … (MP4s the server makes) and **Auto** (adaptive
  HLS: Safari plays it itself, other browsers through [hls.js](https://github.com/video-dev/hls.js),
  loaded only when picked). While the server is still making a version (202) the player says so and
  starts it when it is there, at the same time and still playing.
- A timeline with what is already loaded and a **preview picture** of the spot under the finger /
  mouse (0.22.0: from one sheet of timeline pictures, `fl_sprite` + its WebVTT, loaded once in the
  background; single frames only until the sheet is there); ±10 s, speed 0.25×–2×, volume, loop, picture in picture, full screen, save the current frame.
- Keys: space / K play, ← → 5 s, J / L 10 s, ↑ ↓ volume, M mute, F full screen, P picture in picture,
  , / . one frame, < / > speed, 0–9 jump, ? the list. Phones: double-tap left / right for ±10 s.
- Remembers volume and speed, and where you were in each video (this browser session); private
  videos play through short-lived signed URLs.
- **Subtitles** (0.24.0): a CC button with the file's tracks (and Off), the C key; the player draws the
  lines itself, the same in full screen. **Chapters**: marks on the timeline, the chapter's name over
  the preview picture and next to the time, a list to jump.

**The audio player** (0.24.0, on a sound's page): the waveform (`fl_waveform,f_json`) is the scrub bar,
played part in colour; click or drag to jump, the chapter's name while hovering, chapters as gaps in
the wave and a list, the current subtitle line under it, ±10 s, speed, volume, loop, the same keys.
A file the browser can't play gets "Play as MP3" (the server makes it). The **Subtitles and chapters**
card on a video's or sound's page adds `.vtt` / `.srt` files (language, name, default) and edits the
chapters as lines like `1:30 The second part`.

![The video player: a preview picture over the timeline](docs/screenshots/dashboard-player.jpg)

The app's source is in [`dashboard/`](dashboard/) (React, plain JavaScript, built with Vite); the
built files are committed in `admin/`, so a plain `./build/imagepp` serves them without Node.js.
After changing the dashboard: `cd dashboard && npm ci && npm run build`, then commit `admin/` (CI
checks that it matches). The Docker image builds it itself.

### Media Library widget

Let editors pick (or upload) pictures, videos and sounds from **your own site's admin pages**. The
library opens in a popup on the imagepp server, where people log in to the dashboard as usual; the
picks go back to your page. Only sites listed in `EMBED_ORIGINS` get them.

```html
<script src="https://img.example.com/admin/media-library.js"></script>
<button id="pick">Choose media</button>
<script>
  const library = imagepp.createMediaLibrary({
    server: "https://img.example.com",
    multiple: true, kind: "",                   // "image" | "video" | "audio" | "" (anything)
    folder: "products",                         // start there (and upload there)
    transformation: "w_800,c_limit,f_auto",     // each picture also gets a derivedUrl
    videoTransformation: "h_720,f_mp4",         // ... each video (audioTransformation for sounds)
    onSelect(assets) { console.log(assets) },   // [{id, kind, format, width, height, duration, bytes,
  });                                           //   folder, tags, context, url, versionUrl, secureUrl,
  document.getElementById("pick").onclick = () => library.open();  // derivedUrl, thumbnailUrl}]
  // 0.24.0, videos and sounds also: subtitles [{id, kind, lang, label, default, url}], chaptersUrl,
  // chaptersJsonUrl (when it has chapters), waveformUrl (fl_waveform,f_json; when it has sound)
</script>
```

```bash
EMBED_ORIGINS=https://shop.example.com,http://localhost:3000   # on the imagepp server
```

**Inside your page instead of a popup** (no imagepp login for the editor): your server asks for a
token with its own key, and the library opens in an iframe with it.

```bash
POST /api/v1/embed/token {"origin": "https://shop.example.com", "ttl": 1800}   # key with read (upload to upload)
#   -> {"token", "expiresAt", "url"}; the origin must be in EMBED_ORIGINS; ttl 60..14400 s
```

```js
imagepp.createMediaLibrary({
  server: "https://img.example.com", container: "#library", height: "600px",
  getToken: () => fetch("/my/imagepp-token").then((r) => r.json()).then((d) => d.token),
  onSelect(assets) { /* … */ }, onClose() { /* … */ },
}).open();
```

The token is a session for that key (sent as `X-Imagepp-Session`, no cookie) with only its **read**
and **upload** permissions, whatever else the key may do (0.21.1: before, an admin key's token could do
everything an admin can); so a key with only `read` (+ `upload`) is enough. It lasts its `ttl` (no idle
timeout), and a key's tokens don't count toward its 20 dashboard logins (each key keeps its newest
1000 tokens). The page may be framed only by the `EMBED_ORIGINS` sites (`frame-ancestors`). React: `<MediaLibraryButton>` and
`<MediaLibrary getToken>` in `@imagepp/react` 0.13.

Private files come with signed URLs (24 hours). The popup page is the only one without
`Cross-Origin-Opener-Policy: same-origin` (it needs `window.opener`); if your own page sends COOP
`same-origin`, use `same-origin-allow-popups` there.

### Dashboard API

The dashboard's backend is part of `/api/v1`, so scripts can use the same routes with a key.

**Login with a cookie instead of a key.** `POST /api/v1/session {"key": "<API_KEY or appId:secret>"}`
answers with an `ipp_session` cookie (HttpOnly, SameSite=Strict, Path=/api/v1, Secure on HTTPS)
and a `csrfToken`. Every `/api/v1` route then accepts the cookie in place of
`Authorization`; requests that change something (not GET / HEAD) must also send
`X-CSRF-Token: <csrfToken>`, and a cross-site `Origin` is refused.

- Only keys with `admin` or `moderate` may log in (root `API_KEY` counts as admin).
- A login ends after `SESSION_IDLE_MINUTES` (30) without a request, after `SESSION_MAX_HOURS` (12)
  in any case, on logout, and **at once** when its app is rotated, revoked or loses `admin` /
  `moderate` (or `API_KEY` changes). At most 20 logins per key.
- The database stores only a SHA-256 of the cookie value. `LOGIN_RATE_LIMIT` (5) failed logins per
  IP per 15 minutes, then 429. Logins, logouts and failed logins go to the audit log.

**Thumbnails.** `GET /api/v1/images`, `/search` and `/moderation` take `?thumb=w_320,h_320,c_fill`:
every image gets a `thumbnailUrl`. Public, approved images get a plain versioned URL
(`/img/v3/w_320,h_320,c_fill/<id>`, cached for a year); private and pending ones get a URL signed
by the server's own signer (`s--_sys.…--`, valid 10–20 minutes, needs `MASTER_SECRET`). Root can
now call `POST /api/v1/sign/url` too (same signer), for the transform playground.

**Live events.** `GET /api/v1/events` is a Server-Sent Events stream with the same event names as
webhooks (`image.uploaded`, `moderation.pending`, …, plus `webhook.delivered` / `webhook.failed`).
Each answer carries the events since `Last-Event-ID` (or `?after=`) as soon as there is one, or a
`ping` after 25 s; the browser's `EventSource` reconnects by itself with `Last-Event-ID`, so
nothing is missed. The last 500 events are kept in memory; a `resync` event means some were
missed (reload the lists). `?format=json&after=<id>&wait=0..30` gives the same as JSON (long
polling, handy in Postman). Admin keys see every event, `read` keys image + moderation events,
`moderate`-only keys moderation events. At most `MAX_EVENT_STREAMS` (20) listeners at once.

```js
const es = new EventSource('/api/v1/events');            // the session cookie is sent by itself
es.addEventListener('image.uploaded', (e) => console.log(JSON.parse(e.data)));
```

A Postman collection with every route is in [`docs/postman/`](docs/postman/).

## API

| Method & path               | What it does                                   | Responses                         |
|-----------------------------|------------------------------------------------|-----------------------------------|
| `POST /api/v1/upload` 🔑     | upload one image / video / sound, multipart field **`file`** (or `url`, or `upload` = a finished resumable upload; + optional `id`, `access` …); key or signed upload | 201 · 400 · 401 · 403 · 409 · 413 · 415 · 422 · 429 |
| `GET /api/v1/images` 🔑      | list / search, newest first (filters: see Organize) | 200 `{total, count, images}` · 400 · 401 |
| `GET /api/v1/images/:id` 🔑  | one image's metadata                           | 200 · 401 · 404                   |
| `DELETE /api/v1/images/:id` 🔑 | move to the trash (`?permanent=true`: delete for good) | 204 · 401 · 404           |
| `POST /api/v1/images/:id/restore` 🔑 | take it out of the trash               | 200 · 401 · 404                   |
| `GET /api/v1/trash` 🔑        | trashed images with `deletedAt`, `purgeAt`     | 200 · 401                         |
| `DELETE /api/v1/trash` 🔑     | empty the trash now                            | 200 `{removed}` · 401             |
| `PUT /api/v1/images/:id` 🔑   | replace with a new version (multipart `file`; `?ifVersion=N`: only if N is current) | 200 · 400 · 401 · 404 · 409 · 413 · 415 · 422 |
| `GET /api/v1/images/:id/versions` 🔑 | current + older versions with URLs       | 200 · 401 · 404                   |
| `POST /api/v1/images/:id/versions/:v/restore` 🔑 | make version `v` current again (as a new version) | 200 · 401 · 404 |
| `DELETE /api/v1/images/:id/versions/:v` 🔑 | delete one older version           | 204 · 401 · 404 · 409             |
| `POST /api/v1/images/:id/rename` 🔑 | new id, JSON `{"id": "..."}`             | 200 · 400 · 401 · 404 · 409 · 422 |
| `POST /api/v1/images/:id/access` 🔑 | `{"access": "private" \| "public"}`     | 200 · 400 · 401 · 403 · 404       |
| `PATCH /api/v1/images/:id` 🔑 | folder, tags, context, access                 | 200 · 400 · 401 · 403 · 404       |
| `POST /api/v1/images/bulk` 🔑 | same for up to 100 `ids`, or up to 1000 images by `query` (+ `delete`, `dryRun`) | 200 · 400 · 401 · 403 |
| `GET /api/v1/images/:id/duplicates` 🔑 | images with the same bytes            | 200 · 401 · 404                   |
| `GET /api/v1/ai` 🔑           | AI features this server has, what is missing   | 200 · 401                         |
| `POST /api/v1/images/:id/analyze` 🔑 | tags / text / safety score now (`apply`) | 200 · 400 · 401 · 403 · 404 · 409 · 501 |
| `POST /api/v1/images/:id/remove-object` 🔑 | paint out boxes / a mask; preview or `save=true` | 200 · 400 · 401 · 403 · 404 · 409 · 501 |
| `POST /api/v1/images/:id/ai-edit` 🔑 | the editor's AI steps in order (preview)  | 200 · 400 · 401 · 403 · 404 · 501 |
| `POST /api/v1/uploads` · `HEAD/PATCH/DELETE /api/v1/uploads/:sid` | resumable upload in pieces (tus 1.0); finish with `POST /api/v1/upload` + `upload=<sid>` | 201 · 204 · 400 · 401 · 403 · 404 · 409 · 413 · 415 · 423 · 507 |
| `POST /api/v1/images/:id/prepare` 🔑 | queue video results ahead `{"transformations": [...]}` | 200 · 400 · 401 · 403 · 404 |
| `GET /api/v1/media/jobs` 🔑    | the video job queue: waiting, active, failed; `?list=true` the jobs too | 200 · 401 |
| `POST /api/v1/media/jobs/retry` 🔑 | a failed video job again `{"key"}` (write)   | 202 · 404                         |
| `POST /api/v1/media/jobs/cancel` 🔑 | a waiting video job out `{"key"}` (write)   | 200 · 409                         |
| `GET /api/v1/images/:id/tracks` 🔑 | its subtitles and chapters (0.24.0); `/tracks/:track` one with its WebVTT | 200 · 401 · 404 |
| `PUT /api/v1/images/:id/tracks/:track` 🔑 | add / replace subtitles (WebVTT, SubRip) or chapters (write) | 200 · 400 · 404 · 409 · 413 |
| `DELETE /api/v1/images/:id/tracks/:track` 🔑 | delete a track (write)                   | 204 · 404                         |
| `POST /api/v1/embed/token` 🔑  | a Media Library session for an iframe `{"origin", "ttl"?}` | 200 · 403 (origin not in `EMBED_ORIGINS`) |
| `GET /api/v1/cdn` · `POST /api/v1/cdn/purge` 🔑 | CDN status · purge `{"ids"}` / `{"all": true}` (admin) | 200 · 202 · 400 · 401 · 403 · 501 · 502 |
| `GET/PUT/DELETE /api/v1/mappings[/:name]` 🔑 | upload mappings (PUT/DELETE: admin) | 200 · 204 · 400 · 401 · 403 · 404 |
| `GET /img/[tx/]@<mapping>/<path>` | a picture from a mapping's origin (fetched once) | 200 · 304 · 404 · 413 · 415 · 422 · 502 |
| `GET /api/v1/search` 🔑       | same as `GET /api/v1/images` (filters above)   | 200 · 400 · 401                   |
| `GET /api/v1/folders` · `POST /api/v1/folders/move` 🔑 | list / move folders   | 200 · 400 · 401 · 403             |
| `GET /api/v1/tags` 🔑         | tags with counts                               | 200 · 401                         |
| `GET/PUT/DELETE /api/v1/presets[/:name]` 🔑 | upload presets (PUT/DELETE: admin) | 200 · 204 · 400 · 401 · 403 · 404 |
| `GET/PUT/DELETE /api/v1/transforms[/:name]` 🔑 | named transformations (PUT/DELETE: admin) | 200 · 204 · 400 · 401 · 403 · 404 |
| `GET/PUT/DELETE /api/v1/watermarks[/:name]` 🔑 | automatic watermarks (PUT/DELETE: admin) | 200 · 204 · 400 · 401 · 403 · 404 |
| `GET /api/v1/apps/me` 🔑      | the calling key and its permissions            | 200 · 401                         |
| `POST /api/v1/apps` 🔑        | new app `{"name", "permissions"}` → secret (once) | 201 · 400 · 401 · 403 · 503    |
| `GET /api/v1/apps` · `GET /api/v1/apps/:id` 🔑 | list / one app (no secrets)   | 200 · 401 · 403 · 404             |
| `PATCH /api/v1/apps/:id` 🔑   | change name / permissions                      | 200 · 400 · 401 · 403 · 404 · 409 |
| `POST /api/v1/apps/:id/rotate` 🔑 | new secret                                 | 200 · 401 · 403 · 404 · 409       |
| `DELETE /api/v1/apps/:id` 🔑  | revoke                                         | 200 · 401 · 403 · 404             |
| `POST /api/v1/sign/url` 🔑    | signed (optionally expiring) image URL (app key) | 200 · 400 · 401 · 403 · 404     |
| `POST /api/v1/sign/upload` 🔑 | fields for a browser upload (app key); `{"id", "replace": true, "version"?}`: a new version of that image | 200 · 400 · 401 · 403 · 404 · 422 |
| `GET/POST /api/v1/webhooks` 🔑 | list / create webhook endpoints (admin; the secret is shown once) | 200 · 201 · 400 · 401 · 403 · 503 |
| `GET/PATCH/DELETE /api/v1/webhooks/:id` 🔑 | one endpoint: url, events, enabled, description | 200 · 400 · 401 · 403 · 404 |
| `POST /api/v1/webhooks/:id/rotate` · `/test` 🔑 | new secret · send a `webhook.ping` | 200 · 202 · 401 · 403 · 404 |
| `GET /api/v1/webhooks/:id/deliveries` 🔑 | delivery log with every attempt (`?limit&offset`) | 200 · 401 · 403 · 404 |
| `POST /api/v1/webhooks/deliveries/:n/redeliver` 🔑 | send a delivery again | 202 · 401 · 403 · 404 |
| `GET /api/v1/moderation` 🔑    | images by moderation status (`?status=pending&folder&limit&offset`) | 200 · 400 · 401 · 403 |
| `POST /api/v1/images/:id/approve` · `/reject` 🔑 | moderation decision (`{"reason"}` for reject) | 200 · 401 · 403 · 404 |
| `POST /api/v1/moderation/bulk` 🔑 | approve / reject up to 100 images         | 200 · 400 · 401 · 403             |
| `GET /api/v1/audit` 🔑        | audit log (`?limit&offset&action&actor`)       | 200 · 401 · 403                   |
| `DELETE /api/v1/images/:id/cache` 🔑 | delete this image's cached results     | 200 `{removed}` · 401 · 404       |
| `DELETE /api/v1/cache` 🔑     | delete every cached result                     | 200 `{removed}` · 401             |
| `GET /api/v1/cache/stats` 🔑  | cache size and hit counters                    | 200 · 401                         |
| `POST /api/v1/session`      | dashboard login `{"key"}` → cookie + `csrfToken` | 201 · 400 · 401 · 403 · 429 |
| `GET /api/v1/session` 🍪     | the logged-in key, `csrfToken`, expiry         | 200 · 401                         |
| `DELETE /api/v1/session` 🍪  | log out (clears the cookie)                    | 204 · 403                         |
| `GET /api/v1/system` 🔑      | version, features, limits, moderation mode, worker `pools`, `libvipsThreads`, `libvipsThreadpoolFix`, `media.encoder` (no secrets) | 200 · 401              |
| `GET /api/v1/stats` 🔑       | images, bytes, by format, pending, trash, versions, uploads per day (30) | 200 · 401 · 403 |
| `GET /api/v1/stats/usage` 🔑 | per day + per key: API calls, uploads, deliveries, renders, bytes served (`?days=30`, admin) | 200 · 400 · 401 · 403 |
| `GET /api/v1/events` 🔑      | live events (SSE; `?format=json&after&wait`)   | 200 · 400 · 401 · 403 · 503       |
| `POST /api/v1/tags/rename` 🔑 | `{"from", "to"}` on every image (merges)      | 200 · 400 · 401 · 403             |
| `DELETE /api/v1/tags/:tag` 🔑 | remove a tag from every image                 | 200 · 400 · 401 · 403             |
| `POST /api/v1/transforms/validate` 🔑 | is a transformation valid? `{ok, canonical, errors}` | 200 · 400 · 401   |
| `GET /admin`                | the dashboard (static files from `ADMIN_DIR`)  | 200 · 301 · 404 · 503             |
| `GET /img/:id`              | the original image (public); videos / sounds with Range requests | 200 · 206 · 304 · 404 · 416 |
| `GET /img/_s/:id/:token/…`  | the parts of an HLS / DASH stream (playlists, segments) | 200 · 206 · 404          |
| `GET /img/:transformation/:id` | resized / converted image, transcoded video / sound, poster, stream (public) | 200 · 202 · 206 · 304 · 400 · 404 · 415 · 422 · 501 · 503 |
| `GET /img/:component/…/:id` | several components, e.g. layers: `w_800/l_logo,g_south_east` | 200 · 304 · 400 · 401 · 403 · 404 |
| `GET /img/v:n/:id` · `GET /img/v:n/:transformation/:id` | one exact version (public, immutable) | 200 · 304 · 400 · 404 · 422 · 503 |
| `GET /img/[tx/]initials:<name>` | initials avatar (public)                   | 200 · 304 · 400                   |
| `GET /img/s--…--/…`         | signed URL (needed for private images / `SIGNED_DELIVERY`) | 200 · 304 · 401 · 404 · 503 |
| `GET /health`               | storage + database check (public)              | 200 · 503                         |

🔑 = needs the API key (or the dashboard's session cookie). 🍪 = the session cookie.

Upload errors:

- **415** not a JPEG / PNG / WebP / GIF (or PDF with `ALLOW_PDF=true`, or a video / sound with ffmpeg and `ALLOW_VIDEO` / `ALLOW_AUDIO`). The type is read from the file's **magic bytes**, never from its
  name or Content-Type, so `evil.php` renamed to `photo.jpg` is rejected.
- **422** wider or taller than `MAX_DIMENSION` (protects the transform engine from pixel bombs).
- **413** bigger than `MAX_UPLOAD_SIZE` (resumable uploads: `MAX_MEDIA_SIZE`).
- **400** no `file` field, or an unexpected field.

`/img/:id` sends `Cache-Control: public, max-age=31536000, immutable` and `ETag`: an id always means
the same bytes (a new upload gets a new id), so browsers and CDNs can cache it forever, and a
repeat request with `If-None-Match` gets **304**.

Ids are 16 random base64url characters (96 bits): they cannot be guessed or counted.

## Multi-threaded libvips

> **More than one libvips thread per image needs the fixed libvips from
> https://github.com/Araham7/libvips/tree/fix-threadpool-stop-race.** The Docker image
> (`ghcr.io/araham7/imagepp`) is built with it and uses one libvips thread per CPU core. If you build
> imagepp yourself on the libvips from `apt` or a libvips release, keep `LIBVIPS_THREADS=1` (the default).

Why: every libvips release up to at least 8.19 has a race in its threadpool. With two or more threads
per image, a corrupt upload can make libvips abort the whole server
(`vips_worker_allocate: assertion failed: (!pool->stop)`; on newer release builds the assert is gone but
the race is not). The fix is reported upstream as
[libvips/libvips#5430](https://github.com/libvips/libvips/issues/5430), pull request
[#5431](https://github.com/libvips/libvips/pull/5431). Until a libvips release has it, the fork is the
way to get it; after that the fork is not needed and this section will name the version.

```mermaid
flowchart LR
    A[imagepp starts] --> B{vipspp built on the fixed libvips?<br/>Araham7/libvips fix-threadpool-stop-race}
    B -- "yes (Docker image)" --> C["LIBVIPS_THREADS=auto: one thread per core<br/>or a number"]
    B -- "no (apt / release libvips)" --> D["LIBVIPS_THREADS=1 (default)<br/>auto also means 1"]
    D -. "a number above 1" .-> E["startup warning: a corrupt upload can crash the server"]
```

| `LIBVIPS_THREADS` | |
|---|---|
| `1` (default) | one libvips thread per image: safe with any libvips |
| `auto` | one per CPU core on the fixed libvips, 1 on any other (the Docker image's setting). Since 0.28.0 this is the most: each image gets cores / renders running |
| `2` … `64` | that many; on an unfixed libvips the server prints a warning at startup |

The startup log says which libvips it is (`threadpool fix yes`, `4 libvips threads each`), and
`GET /api/v1/system` has `libvipsThreads` and `libvipsThreadpoolFix`. `VIPS_CONCURRENCY` still works
when `LIBVIPS_THREADS` is not set.

**Build imagepp on the fixed libvips** (without Docker): build it with vipspp's
`scripts/build-fixed-libvips.sh` before vipspp (vipspp README, "Multi-threaded libvips", lists the
packages), then vipspp and imagepp as in CONTRIBUTING.md. The script also builds libheif 1.23.7, which
imagepp uses for AVIF output. The Dockerfile takes the same choice as build arguments: `LIBVIPS_REPO`
(default the fork), `LIBVIPS_REF` (pinned commit) and `LIBHEIF_REF` (pinned commit of libheif 1.23.7).

**What it gains** (4-core cloud computer, imagepp on 3 cores, December 25, `loadtest/run-all.sh`):

| | 1 thread | 2 threads | auto (4) |
|---|---|---|---|
| new transformation, 1 user at a time | 23 /s, p50 42 ms | 36 /s, p50 29 ms | 33 /s, p50 31 ms |
| new transformations, full load | ~80 /s | ~75 /s | ~80 /s |
| image uploads, full load | ~125 /s | ~120 /s | ~120 /s |
| memory at 16 users rendering | 242 MB | 241 MB | 310 MB |
| one 6000x4000 JPEG to a 1600x1200 WebP (vipspp alone) | 415 ms | 335 ms | 316 ms |

So a single request, above all a big image, is faster; when every core is already busy with other
requests, the total stays the same. Uploads do not change (their limit is the `upload` pool). The race
itself: vipspp's multi-threaded test (8 threads per image, 2,400 loads of a fuzzer's corrupt GIF per run)
aborted in 2 of 20 runs on unfixed libvips master and in 0 of 20 on the fork (both debug builds). And
imagepp itself with 8 libvips threads, sent the same GIF as uploads 8 at a time: on unfixed libvips it
crashed after about 15,500 uploads; on the fork it was still up after 20,000.

## Load testing

`loadtest/` has a load test for every part of imagepp (delivery, the cache, renders, uploads, the API,
signed URLs, video Range / HLS / jobs, resumable uploads, a mix of real users, rate limits, PostgreSQL +
Redis with two servers). Each scenario starts at 1 virtual user and goes up until imagepp breaks:

```bash
loadtest/run-all.sh --bin build-release/imagepp     # a Release build; ~2 hours, --quick ~10 minutes
```

First results, on a 4-core cloud computer (imagepp on 3 cores, over localhost; see
[loadtest/RESULTS.md](loadtest/RESULTS.md) for every number, the bugs it found and how to run it on
your own server):

| | smooth (p95 under target, < 1 % errors) |
|---|---|
| real users (a click every 0.5–1.5 s, mixed traffic) | **1,000** at once, p95 50 ms |
| cached thumbnails | 6,600 req/s |
| new transformations | ~90 renders/s (0.28.0, comparison test below: 118 /s) |
| image uploads | ~120–140 /s (0.27.0: 178 /s) |
| HLS viewers | 4,000+, p95 43 ms |
| API reads, SQLite (0.27.0) | 6,196 /s, p95 15 ms |

**New transformations next to other image servers (0.28.0).** The same 4-core cloud computer, one
server at a time, 16 connections asking for fill crops of random sizes (a new WebP every request,
the same sizes for every server), 40 s each:

| server | renders / s | p95 | 503 |
|---|---|---|---|
| **imagepp 0.28.0** | **118** | **186 ms** | 0 |
| imgproxy 4 (official image) | 103 | 225 ms | 0 |
| imaginary 1.2.4 | 93 | 275 ms | 0 |
| imagepp 0.27.0 | 70 | 918 ms | 13 |
| Thumbor 7.7.7 (4 processes) | 65 | 409 ms | 0 |

**WebP quality next to the same servers (0.28.1).** 3 pictures (a photo, a star field, coloured text)
x 4 fill crops (300x300 to 1200x800) x q 60 / 75 / 80 / 90, each WebP compared with the same server's
PNG of the same crop (SSIM on brightness): imagepp's files are the same size (within 2 %) and the same
quality as imgproxy's, imaginary's and Thumbor's at every q (q 80: SSIM 0.9625, 63.2 KB on average;
the others 0.9617 to 0.9627, 63.1 to 64.7 KB). All four call the same libvips / libwebp encoder with
the same settings. Next to a careful Lanczos resize of the same crop, imagepp 0.28.1 scores SSIM 0.988
(imaginary 0.987, Thumbor 0.989); 0.28.0 scored 0.972 because its fill crops were stretched by up to a
pixel (fixed in 0.28.1).

**More accurate than the others (0.29.1).** Each picture is scored against the reference size and
centre offset that suits that server best, so crop rounding never counts as an error (q 80, 12 crops):

| server | SSIM vs sRGB Lanczos | colour error (dE) | SSIM vs linear-light Lanczos | colour error (dE) | KB |
|---|---|---|---|---|---|
| **imagepp `fl_accurate`** | 0.950 | 3.95 | **0.960** | **3.17** | 66.3 |
| **imagepp (default)** | **0.960** | 3.74 | 0.947 | 3.92 | 63.2 |
| Thumbor 7.7.7 | 0.959 | 3.78 | 0.946 | 3.94 | 64.7 |
| imaginary 1.2.4 | 0.958 | **3.73** | 0.944 | 3.97 | 63.1 |
| imgproxy 4 | 0.949 | 3.95 | 0.935 | 4.21 | 58.7 |

Linear light (averaging light, not sRGB numbers) is the physically right way to scale, and on it
`fl_accurate` is clearly ahead: 20% less colour error than the best of the others. Its extra 5% of
file size explains little of that: at the same file size it still has 19% less colour error than the
default. The price is speed. 0.29.1 made it faster (smaller JPEG decode, 16-bit linear values instead
of floats, same accuracy): 71 -> 88 renders a second under 16 connections on the same random fill
crops, and 64 -> 35 ms for one 300x200 crop of a 1920x1280 photo. The default does about 120 a second,
so `fl_accurate` stays a flag. The default is already the best on the sRGB score and stays
the fastest. Turning on libwebp's smart deblocking or effort 6 was measured too: under 0.1% better for
2x to 5x the encode time, so imagepp doesn't use them. (An earlier test that showed imagepp's WebPs ~40 % smaller had asked each server for
different sizes; with the same sizes the averages were 3.2 to 3.6 KB for all four.)

The ~20-minute hard test (`loadtest/hard.sh`: every feature at a heavy load on one server that runs the
whole time) on 0.27.0: no crash and no 500 in 23 minutes, 6,000 real users served (4 % planned 503
"busy" answers to new renders), and memory back from 1.5 GB to 230 MB a minute later.

## Configuration (`.env`)

| Variable          | Default              | What it does                                      |
|-------------------|----------------------|---------------------------------------------------|
| `PORT`            | `4000`               | HTTP port                                         |
| `HOST`            | `0.0.0.0`            | bind address                                      |
| `NODE_ENV`        | `development`        | `production` hides internal error details         |
| `CLIENT_URL`      | `*`                  | CORS origin of the website using imagepp          |
| `BEHIND_PROXY`    | `false`              | trust `X-Forwarded-*` (Nginx / Cloudflare)        |
| `STORAGE_DRIVER`  | `local`              | `local` (a folder) or `s3` (S3, MinIO, R2, B2 …)  |
| `S3_BUCKET` · `S3_ENDPOINT` · `S3_REGION` | — · AWS · `us-east-1` | the bucket, `https://…` of an S3-compatible service (empty = AWS), its region |
| `S3_ACCESS_KEY_ID` · `S3_SECRET_ACCESS_KEY` | (or `AWS_*`) | the bucket's keys                    |
| `S3_PREFIX` · `S3_PATH_STYLE` | — · `true` with an endpoint | a folder in the bucket · bucket in the path (MinIO, R2) instead of the host name |
| `STORAGE_ROOT`    | `./data/storage`     | folder for image files (local driver)             |
| `TMP_DIR`         | `./data/tmp`         | Drogon's temp files for big request bodies        |
| `METADATA_DRIVER` | `sqlite`             | `sqlite` or `postgres` (needed for several servers) |
| `DATABASE_URL`    | *(empty)*            | `postgres://user:password@host:5432/imagepp`      |
| `PG_POOL_SIZE`    | `4`                  | PostgreSQL connections one server keeps (1..64)   |
| `DB_PATH`         | `./data/imagepp.db`  | SQLite file (WAL mode)                            |
| `MAX_UPLOAD_SIZE` | `5mb`                | biggest upload                                    |
| `MAX_DIMENSION`   | `8000`               | biggest width / height in pixels                  |
| `MAX_TRANSFORM_DIMENSION` | `2500`       | largest `w_` / `h_` and largest result side       |
| `TRANSFORM_CONCURRENCY` | `0` (= 2 x cores) | transforms running at once (0.28.0; was cores) |
| `TRANSFORM_QUEUE_TIMEOUT` | `2000`       | ms a request waits in line for a free slot before 503 (first come, first served) |
| `UPLOAD_CONCURRENCY` | `0` (= cores, min 2) | threads for upload work (checks, video ingest, URL fetch) |
| `LIBVIPS_THREADS` | `1` (Docker: `auto`) | libvips threads per image; above 1 needs the [fixed libvips](#multi-threaded-libvips) |
| `MEMORY_TRIM_SECONDS` | `10`             | how often free memory goes back to the system when no work waits (0.27.0); `0` = never |
| `MALLOC_ARENAS`   | `0` (= glibc's own)  | most glibc malloc arenas (fewer: less memory, slower under load) |
| `CACHE_ENABLED`   | `true`               | keep transformation results                       |
| `CACHE_MAX_SIZE`  | `2gb`                | cache size limit (least recently used go first)   |
| `CACHE_SWEEP_INTERVAL` | `300`           | seconds between size checks                       |
| `TRASH_RETENTION_DAYS` | `30`            | days a deleted image can be restored; `0` = no trash |
| `TRASH_SWEEP_INTERVAL` | `3600`          | seconds between checks for expired trash          |
| `MAX_VERSIONS`    | `10`                 | older versions kept per image; `0` = none         |
| `DELIVERY_MAX_AGE` | `300`               | browser cache seconds for `/img/<id>` (versioned URLs: 1 year) |
| `API_KEY`         | *(empty)*            | root key for `/api/v1`; required in production (≥ 32 chars) |
| `MASTER_SECRET`   | *(empty)*            | derives app secrets; needed for apps, signed URLs and uploads (≥ 32 chars) |
| `SIGNED_DELIVERY` | `off`                | `off` · `transforms` (transformations need a signature) · `all` |
| `UPLOAD_SIGNATURE_TTL` | `3600`          | seconds a signed upload stays valid               |
| `STRIP_METADATA`  | `true`               | remove GPS/EXIF/XMP/comments from originals (lossless) |
| `AUDIT_LOG`       | `true`               | record every change made through `/api/v1`        |
| `AUDIT_RETENTION_DAYS` | `90`            | days audit entries are kept (`0` = forever)       |
| `API_RATE_LIMIT`  | `600`                | `/api/v1` requests per IP per 15 minutes          |
| `UPLOAD_RATE_LIMIT` | `60`               | uploads per IP per 15 minutes                     |
| `REMOTE_UPLOAD`   | `true`               | uploads from a `url`                              |
| `REMOTE_UPLOAD_ALLOW_PRIVATE` | `false`  | allow URLs that resolve to private / local addresses |
| `ON_DUPLICATE`    | `allow`              | same bytes again: `allow` · `reject` · `reuse`    |
| `FACE_CASCADE`    | Ubuntu's frontal-face cascade | OpenCV cascade file for `g_face`         |
| `PUBLIC_URL`      | *(empty)*            | base for `url` in responses; empty = request Host |
| `ALLOW_PDF`       | `false`              | accept and render PDFs (switches on only libvips' PDF loader) |
| `MAX_FRAMES`      | `300`                | frames of an animated GIF / WebP                  |
| `MAX_ANIMATION_PIXELS` | `100000000`     | width × height × frames of an animation (in and out) |
| `MAX_PDF_PAGES`   | `500`                | pages of a PDF upload                             |
| `PDF_DENSITY`     | `150`                | dpi of a PDF page without `dn_` (36–600)          |
| `MAX_PDF_PIXELS`  | `40000000`           | pixels of one PDF page at its density             |
| `RENDER_TIMEOUT`  | `30000`              | ms one render may take (then 503); `0` = no limit |
| `WEBHOOKS`        | `true`               | send webhook events (endpoints need `MASTER_SECRET`) |
| `WEBHOOK_ALLOW_PRIVATE` | `false`        | allow endpoints on private / local addresses      |
| `WEBHOOK_ALLOW_HTTP` | `true` outside production | allow plain `http://` endpoints          |
| `WEBHOOK_TIMEOUT` | `10000`              | ms one delivery attempt may take (500–60000)      |
| `WEBHOOK_MAX_ATTEMPTS` | `8`             | attempts before a delivery is `failed` (1–20)     |
| `WEBHOOK_RETRY_DELAYS` | `60,300,900,3600,10800,21600,43200` | seconds before retry 1, 2, … (the last repeats) |
| `WEBHOOK_LOG_DAYS` | `30`                | keep delivered / failed deliveries (0 = forever)  |
| `MODERATION`      | `off`                | `manual`: new uploads wait for approval · `auto`: the AI score decides |
| `MODERATION_FOLDERS` | *(empty)*         | with `manual` / `auto`: only these folders (comma-separated, and below) |
| `MODERATION_REJECTED_TRASH_DAYS` | `0`   | move rejected images to the trash after N days (0 = keep hidden) |
| `AI_MODELS_DIR`   | `./models` (Docker: `/opt/imagepp/models`) | the AI models (`tools/fetch-models.sh`) |
| `AI_TAGGING`      | `false`              | add tags after each upload (needs the tagging model) |
| `AI_TAG_MIN_SCORE` | `0.3`               | lowest score for a tag (0–1)                      |
| `AI_TAG_LIMIT`    | `5`                  | most tags added per image (1–30)                  |
| `AI_OCR`          | `false`              | read the text in each new picture (`?ocr=` search) |
| `OCR_LANGUAGES`   | `eng`                | Tesseract languages, `eng+hin`                    |
| `AI_MODERATION_REVIEW` | `0.4`           | `MODERATION=auto`: pending from this score        |
| `AI_MODERATION_REJECT` | `0.85`          | … rejected from this score                        |
| `AI_MODERATION_FRAMES` | `8`             | `MODERATION=auto` on a video: frames looked at, spread over its length (1–32; the worst decides) |
| `AI_MODERATION_AUDIO`  | `pending`       | `MODERATION=auto` on a sound (no AI listens): `pending` (a person decides) or `approve` |
| `AI_WORKERS`      | `1`                  | background threads for tags / text (1–16)         |
| `AI_THREADS`      | `0`                  | OpenCV threads per AI call (`0` = its default)    |
| `ALLOW_VIDEO`     | `true`               | accept videos (needs ffmpeg + ffprobe)            |
| `ALLOW_AUDIO`     | `true`               | accept sounds                                     |
| `FFMPEG_PATH` · `FFPROBE_PATH` | `ffmpeg` · `ffprobe` | the programs (a name on `PATH` or a full path) |
| `MAX_MEDIA_SIZE`  | `500mb`              | biggest video / sound (and any resumable upload)  |
| `UPLOAD_CHUNK_SIZE` | `8mb`              | biggest piece of a resumable upload               |
| `REMOTE_RANGE_SIZE` | `8mb`              | S3: most bytes one video answer reads into memory (bigger ranges get this much as 206) |
| `UPLOAD_SESSION_HOURS` | `24`            | unfinished resumable uploads are removed after this |
| `MAX_VIDEO_DIMENSION` | `4096`           | widest / tallest video accepted                   |
| `MAX_MEDIA_DURATION` | `3600`            | longest video / sound in seconds                  |
| `MEDIA_TIMEOUT`   | `600`                | seconds one ffmpeg run may take                   |
| `FFMPEG_MEMORY`   | `2gb`                | memory one ffmpeg run may use                     |
| `FFMPEG_THREADS`  | `0`                  | ffmpeg threads per job (`0` = ffmpeg decides)     |
| `MEDIA_WORKERS`   | `1`                  | video jobs at once on this server (NVENC: keep it at 1–2, cards allow few sessions) |
| `VIDEO_ENCODER`   | `auto`               | H.264 on `auto` (first that works: `nvenc`, `vaapi`, `qsv`, `v4l2m2m`, then the CPU) · `cpu` · one of them ([GPU](docs/deploy/gpu.md)) |
| `VAAPI_DEVICE`    | `/dev/dri/renderD128` | the GPU for `vaapi` / `qsv`                      |
| `VIDEO_ENCODER_CHECK` | `true`           | `false`: a named encoder is used without the startup test |
| `VIDEO_ENCODER_FAILS` · `VIDEO_ENCODER_PAUSE` | `3` · `600` | jobs in a row that failed on an encoder, then seconds it is left out |
| `MEDIA_WAIT`      | `20`                 | seconds a request waits for a job, then 202 Processing |
| `REDIS_URL`       | *(empty)*            | `redis://host:6379/0`: the job queue in Redis (shared by several servers); empty = in memory |
| `CLUSTER_BUS`     | `postgres`           | several servers: leader lock + messages through `postgres` or `redis` (needs `REDIS_URL`) |
| `MAPPING_MAX_MEDIA_SIZE` | `100mb`       | biggest video / sound an upload mapping fetches   |
| `EMBED_ORIGINS`   | *(empty)*            | sites that may use the Media Library widget (`https://shop.example.com,…`) |
| `UPLOAD_SESSIONS_DIR` | `TMP_DIR/uploads` | unfinished resumable uploads (several servers: a shared folder) |
| `CDN_PROVIDER`    | `none`               | `cloudflare` · `fastly` · `bunny` (0.30.0) · `webhook`: purge changed images |
| `CDN_URL`         | *(empty)*            | the CDN's base for URLs in answers (`https://cdn.example.com`) |
| `CDN_TAGS`        | `true` with a provider | send `Cache-Tag` / `Surrogate-Key` (and `CDN-Tag` with `bunny`) |
| `CDN_ZONE_ID` · `CDN_SERVICE_ID` · `CDN_API_TOKEN` · `CDN_PURGE_URL` | *(empty)* | Cloudflare zone or Bunny pull zone · Fastly service · the token (Bunny: API key) · the webhook URL |
| `CDN_PURGE_DELAY` | `1000`               | ms purges are gathered before they are sent       |
| `ADMIN_ENABLED`   | `true`               | serve the dashboard at `/admin`                   |
| `ADMIN_DIR`       | `./admin` (Docker: `/opt/imagepp/admin`) | the dashboard's files (`index.html`, `assets/`) |
| `SESSION_IDLE_MINUTES` | `30`            | a dashboard login ends after this long without a request (1–1440) |
| `SESSION_MAX_HOURS` | `12`               | … and after this long in any case (1–720)         |
| `LOGIN_RATE_LIMIT` | `5`                 | failed logins per IP per 15 minutes, then 429     |
| `USAGE_RETENTION_DAYS` | `90`            | days of usage counters kept (`0` = forever)       |
| `MAX_EVENT_STREAMS` | `20`               | live event listeners at once (`0` = off)          |

## Layout

```
src/
  main.cc                        load config, open storage + database, listen
  app.cc / app.hpp               middleware + routes (like app.js), Services
  config/                        typed settings from .env
  storage/storage.hpp            Storage interface + key rules (swap disk for S3 later)
  storage/local_storage.*        files under STORAGE_ROOT, atomic writes
  storage/s3_storage.*           S3 / MinIO / R2: AWS Signature V4 over libcurl, streamed, ranged reads, batch deletes
  cdn/cdn.*                      Cache-Tag / Surrogate-Key, purges to Cloudflare / Fastly / a webhook
  cluster/cluster.*              several servers on one PostgreSQL: leader lock, LISTEN / NOTIFY
  images/mappings.*              upload mappings: fetch from an origin on first request
  cache/transform_cache.*        derived results: lookup / store / LRU sweep / purge
  cache/single_flight.hpp        identical concurrent requests share one render (coroutines, no blocking)
  images/image_service.*         trash, restore, versions, rename, expired-trash janitor
  images/organize.*              folder / tag / context rules
  images/presets.*               upload presets
  images/named_transforms.*      t_<name>, cached in memory
  images/eager.*                 background renders right after upload
  images/layers.*                layer images (l_<id>): lookup, private rules, cache tag, bytes
  images/watermarks.*            automatic watermarks: rules per folder / tag, kept in memory
  images/moderation.*            manual / auto moderation: scope, approve / reject, rejected-image sweeper
  images/analysis.*              AI analysis of stored images: tags, text, score; background workers
  ai/ai.*                        AI on the CPU: tagging, OCR, background removal, moderation score, enhance
  ai/complete.*                  object removal: multi-scale PatchMatch image completion
  video/ffmpeg.*                 ffmpeg / ffprobe runs (limits, no network), sniff, probe, metadata removal, frames, waveforms
  video/vtransform.*             video / sound URL transformations -> ffmpeg arguments
  video/ingest.*                 a new video / sound: probe, clean copy, hash, poster
  video/jobs.*                   the job queue (bullmqpp): transcodes, HLS / DASH packages
  routes/uploads.routes.cc       /api/v1/uploads: resumable uploads (tus 1.0)
  webhooks/webhooks.*            webhook endpoints, signatures, SQLite queue, background sender
  metadata/metadata_store.hpp    MetadataStore interface (swap SQLite for another DB later)
  metadata/sqlite_metadata_store.*   SQLite or PostgreSQL (the same SQL, translated)
  image/image_info.*             magic bytes + width/height from JPEG / PNG / WebP / GIF headers, PDF magic
  image/transform.*              parse w_/h_/c_/f_/q_ URL transformations
  image/render.*                 transform pipeline, layers, initials avatars, placeholders
  image/faces.*                  OpenCV face detection (g_face)
  image/strip_metadata.*         lossless EXIF/GPS/XMP removal for JPEG / PNG / WebP / GIF
  image/media.*                  animated GIF / WebP + PDF: upload checks, limits, PDF switch
  image/clean_original.*         strip, or re-encode when a file can't be parsed
  routes/api.routes.cc           /api/v1: upload, list, info, delete, trash, versions, rename
  routes/delivery.routes.cc      /img/[v<n>/][transformation/]:id (vipspp)
  routes/security.routes.cc      /api/v1/apps, /sign/url, /sign/upload, /audit
  routes/organize.routes.cc      PATCH / bulk / folders / tags / duplicates / presets / transforms
  routes/webhooks.routes.cc      /api/v1/webhooks, /api/v1/moderation, approve / reject
  routes/dashboard.routes.cc     /api/v1/session, /system, /stats, /stats/usage, /events, tags, validate, thumbnails
  routes/ai.routes.cc            /api/v1/ai, /images/:id/analyze, /remove-object, /ai-edit
  net/remote_fetch.*             upload from URL and webhook POSTs, SSRF-safe (libcurl)
  routes/health.routes.cc        /  and  /health
  routes/ids.hpp                 random public ids, chosen ids, v<n> tokens
  middlewares/auth.*             who is calling (authenticate) + permission checks (need)
  security/auth.*                root key, app keys, permissions, URL / upload signature checks
  security/signing.*             app secrets, signed URL tokens, upload signatures (pure functions)
  security/audit_log.*           batched audit log writer
  security/sessions.*            dashboard logins: cookie tokens (hashed), idle / max expiry, CSRF, failed-login limit
  events/event_bus.*             live events in memory for GET /api/v1/events (long-held SSE answers)
  stats/usage.*                  daily usage counters, written to SQLite once a minute
  middlewares/error.*            404 + error JSON, imagepp errors -> HTTP status
dashboard/                       the dashboard's source (React, plain JavaScript, Vite)
admin/                           the dashboard, built (served at /admin; `npm run build` in dashboard/ writes it); media-library.js: the widget loader
docs/postman/                    Postman collection + environment for every route
deploy/                          docker-compose.yml, Caddyfile, install / update / restore / backup scripts
docs/deploy/                     Oracle Cloud, local / Raspberry Pi, backups
tests/docker/                    container smoke test, deploy + backup / restore end-to-end test
tests/                           cdn_api.sh / mappings_api.sh / cluster_api.sh: Stage 8b; storage, image_info, metadata, auth, transform, cache, lifecycle, strip, render, organize, watermark, media, webhooks, moderation, dashboard, ai  (+ fixtures/); dashboard_api.sh: the dashboard API end to end; dashboard_e2e.py: the dashboard in a browser; ai_api.sh / dashboard_ai_e2e.py: the AI parts; media_api.sh / dashboard_media_e2e.py: video, sound, the Media Library widget
tools/                           fetch-models.sh (AI models, SHA-256 checked), gen_imagenet_tags.py, make_postman.py
```

### Two interfaces, swappable backends

- **`Storage`** holds the bytes (`put/get/stat/remove`): local disk or S3-compatible.
- **`MetadataStore`** holds what we know about each image: SQLite or PostgreSQL.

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
4. **Security** ✅ apps with permissions, signed URLs + uploads, private + expiring links, lossless EXIF/GPS strip, audit log
5. **Organize** ✅ folders + move, tags, context, search, bulk edits, duplicates, presets (unsigned too), named + eager transforms, upload from URL
6. **Avatars** ✅ g_face (OpenCV), c_thumb zoom, r_ / bo_ / b_ / c_pad / c_crop / gravity, e_blur / e_grayscale, dpr + client hints, d_ fallbacks, initials avatars, placeholders
7. **SDKs** ✅ [imagepp-sdk](https://github.com/Araham7/imagepp-sdk): `@imagepp/js`, `node`, `react`, `cli`, C++ client (upload widget: 7b)
8. Deploy: **Docker image (amd64 + arm64), one-line installer, Caddy HTTPS, R2 backups + restore** ✅ (8a); **S3 / MinIO / R2 storage, PostgreSQL, several servers, CDN purges, upload mappings** ✅ (8b, 0.20)
   - **3.6 Edit an uploaded image** ✅ `?ifVersion` (409 instead of overwriting), signed replace uploads, dashboard **Edit image**, `<ImageEditor>` (0.17)
9. Dashboard ✅ backend (cookie logins + CSRF, stats, usage, live events, thumbnails, tag + bulk tools) and the app at `/admin`: 9a home, library, image page, upload · 9b folders, tags, bulk, trash, versions, playground · 9c moderation, watermarks, webhooks, keys, presets, usage, audit, settings
10. Add-ons: **watermarks + image / text overlays** ✅, **effects, face pixelation, any-angle rotation, c_limit / c_mfit / c_lfill, blurred padding, logo colour** ✅ (10a), **animated GIF / WebP, PDF pages** ✅ (10b), **webhooks + manual moderation** ✅ (10c), **AI on the CPU: auto-tagging, OCR, auto moderation, background removal, auto-enhance, object removal** ✅ (10d, 0.18)
11. **Video + audio** ✅ resumable uploads (tus), ffmpeg transcodes, trims, posters, waveforms, HLS / DASH, Range requests, watermarks on video, job queue (bullmqpp, Redis optional); **Media Library widget** ✅ (0.19); **GPU / hardware H.264 encoding** (NVENC, VAAPI, QSV, V4L2) with the CPU as fallback ✅ (0.23); **waveform data, subtitles (WebVTT / SubRip) and chapters**, the dashboard's audio player ✅ (0.24)

## Contributing

Issues and pull requests are welcome: see [CONTRIBUTING.md](CONTRIBUTING.md) for the setup,
the checks a PR must pass, and the code style. Changes are recorded in [CHANGELOG.md](CHANGELOG.md).

## License

[MIT](LICENSE) © 2026 Araham Abeddin — free to use, modify and distribute, also commercially,
as long as the copyright notice and license text are kept.
