# imagepp container image (linux/amd64 and linux/arm64, e.g. Oracle Cloud Ampere A1, Raspberry Pi 4/5).
#
#   docker build -t imagepp .
#   docker run -p 4000:4000 -v imagepp-data:/data -e API_KEY=... -e MASTER_SECRET=... imagepp
#   video on the GPU: add --gpus all (NVIDIA) or --device /dev/dri (Intel / AMD); see docs/deploy/gpu.md
#
# Ready-made image: ghcr.io/araham7/imagepp (see docs/deploy/). Everything imagepp writes lives in
# /data: storage/ (originals + cache), imagepp.db (SQLite), tmp/.
#
# libvips (0.26.0): built from https://github.com/Araham7/libvips/tree/fix-threadpool-stop-race, which
# fixes the libvips threadpool race (libvips/libvips#5430, PR #5431), so this image runs several libvips
# threads per image (LIBVIPS_THREADS). vipspp's script also builds libheif 1.23.7 (AVIF output here; for
# HEIC / AVIF input libvips 8.18.6+ needs libheif 1.23.2+). See README "Multi-threaded libvips".

ARG UBUNTU=ubuntu:24.04

# ------------------------------------------------------------------ build
# ---- the dashboard (/admin): plain-JavaScript React app, built once (its files run on any CPU)
FROM --platform=$BUILDPLATFORM node:22-bookworm-slim AS dashboard
WORKDIR /src/dashboard
COPY dashboard/package.json dashboard/package-lock.json ./
RUN npm ci --no-audit --no-fund
COPY dashboard/ ./
RUN npm run build   # -> /src/admin

FROM ${UBUNTU} AS build
ARG DEBIAN_FRONTEND=noninteractive
# pinned dependency versions (commits on main): change them to update
ARG EXPRESSPP_REF=18657e56e7fa602ea04317ccc15c9c57fdd78d7d
ARG VIPSPP_REF=cf47552064e6e086dacc268a07ffe8489806ce47
# libvips with the threadpool fix (branch fix-threadpool-stop-race) and libheif v1.23.7
ARG LIBVIPS_REPO=https://github.com/Araham7/libvips
ARG LIBVIPS_REF=08f17c369d64c2be172223eb8bd762c01926689c
ARG LIBHEIF_REF=12a259a5882dd99d45ec5fc77e296a3b620d1e2e
ARG BULLMQPP_REF=bb288bff662a2d494a1498514ad06743409294ae

RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential cmake pkg-config git ca-certificates \
      libdrogon-dev libtrantor-dev libjsoncpp-dev uuid-dev zlib1g-dev libbrotli-dev libc-ares-dev \
      libssl-dev libsodium-dev libcrypt-dev libhiredis-dev libsqlite3-dev libpq-dev libmariadb-dev \
      libyaml-cpp-dev libcurl4-openssl-dev libqpdf-dev \
      libopencv-objdetect-dev libopencv-imgproc-dev libopencv-dnn-dev libopencv-photo-dev libtesseract-dev \
      meson ninja-build libglib2.0-dev libexpat1-dev libarchive-dev libcgif-dev libexif-dev libfftw3-dev \
      libfontconfig1-dev libhwy-dev libimagequant-dev libjpeg-turbo8-dev libjxl-dev liblcms2-dev libopenjp2-7-dev \
      libpango1.0-dev libpoppler-glib-dev librsvg2-dev libspng-dev libtiff-dev libwebp-dev libde265-dev libaom-dev \
    && rm -rf /var/lib/apt/lists/*

# fetch one commit of a GitHub repo (no history)
RUN printf '#!/bin/sh\nset -e\nmkdir -p "$3" && cd "$3" && git init -q && git remote add origin "$1" && git fetch -q --depth 1 origin "$2" && git checkout -q FETCH_HEAD\n' \
      > /usr/local/bin/fetch-commit && chmod +x /usr/local/bin/fetch-commit

RUN fetch-commit https://github.com/Araham7/expresspp "$EXPRESSPP_REF" /src/expresspp \
 && cmake -S /src/expresspp -B /src/expresspp/build -DCMAKE_BUILD_TYPE=Release \
      -DEXPRESSPP_BUILD_TESTS=OFF -DEXPRESSPP_BUILD_EXAMPLES=OFF \
 && cmake --build /src/expresspp/build -j"$(nproc)" && cmake --install /src/expresspp/build

# libheif + libvips (fixed) into /usr/local, with vipspp's script (it checks that the fix is in the source)
RUN fetch-commit https://github.com/Araham7/vipspp "$VIPSPP_REF" /src/vipspp \
 && LIBVIPS_REPO="$LIBVIPS_REPO" LIBVIPS_REF="$LIBVIPS_REF" LIBHEIF_REF="$LIBHEIF_REF" LIBVIPS_WORK=/src/libvips-work \
      sh /src/vipspp/scripts/build-fixed-libvips.sh /usr/local \
 && rm -rf /src/libvips-work \
 && mkdir -p /opt/libvips-runtime && cp -a /usr/local/lib/libvips*.so* /usr/local/lib/libheif.so* /opt/libvips-runtime/

RUN cmake -S /src/vipspp -B /src/vipspp/build -DCMAKE_BUILD_TYPE=Release \
      -DVIPSPP_BUILD_TESTS=OFF -DVIPSPP_BUILD_EXAMPLES=OFF \
 && cmake --build /src/vipspp/build -j"$(nproc)" && cmake --install /src/vipspp/build

RUN fetch-commit https://github.com/Araham7/bullmqpp "$BULLMQPP_REF" /src/bullmqpp \
 && cmake -S /src/bullmqpp -B /src/bullmqpp/build -DCMAKE_BUILD_TYPE=Release \
      -DBULLMQPP_BUILD_TESTS=OFF -DBULLMQPP_BUILD_EXAMPLES=OFF \
 && cmake --build /src/bullmqpp/build -j"$(nproc)" && cmake --install /src/bullmqpp/build

COPY CMakeLists.txt expresspp.json /src/imagepp/
COPY src /src/imagepp/src
RUN cmake -S /src/imagepp -B /src/imagepp/build -DCMAKE_BUILD_TYPE=Release -DIMAGEPP_BUILD_TESTS=OFF \
 && cmake --build /src/imagepp/build -j"$(nproc)" --target imagepp \
 && strip /src/imagepp/build/imagepp

# ---- the AI models (Stage 10d): downloaded once, SHA-256 checked (tools/fetch-models.sh)
FROM --platform=$BUILDPLATFORM ${UBUNTU} AS models
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates curl && rm -rf /var/lib/apt/lists/*
COPY tools/fetch-models.sh /fetch-models.sh
RUN sh /fetch-models.sh /models

# ------------------------------------------------------------------ runtime
FROM ${UBUNTU}
ARG DEBIAN_FRONTEND=noninteractive
ARG VERSION=dev
LABEL org.opencontainers.image.title="imagepp" \
      org.opencontainers.image.description="Self-hosted image and video service (uploads, URL transformations, avatars, watermarks, HLS) on Express++ / libvips / ffmpeg" \
      org.opencontainers.image.source="https://github.com/Araham7/imagepp" \
      org.opencontainers.image.licenses="MIT" \
      org.opencontainers.image.version="${VERSION}"

# runtime libraries only; sqlite3 + rclone are for the backup service (deploy/docker-compose.yml);
# ffmpeg (+ ffprobe) runs the video / sound work (Stage 11), hiredis the shared job queue (REDIS_URL);
# amd64: Intel's VAAPI drivers so VIDEO_ENCODER=auto can use an Intel GPU (--device /dev/dri), 0.23.0
RUN apt-get update && apt-get install -y --no-install-recommends \
      ca-certificates curl tzdata \
      libdrogon1t64 libtrantor1 libjsoncpp25 \
      libglib2.0-0t64 libexpat1 libarchive13t64 libcgif0 libexif12 libfftw3-double3 libfontconfig1 libhwy1t64 \
      libimagequant0 libjpeg-turbo8 libjxl0.7 liblcms2-2 libopenjp2-7 libpango-1.0-0 libpangocairo-1.0-0 \
      libpangoft2-1.0-0 libpoppler-glib8t64 librsvg2-2 libspng0 libtiff6 libwebp7 libwebpdemux2 libwebpmux3 \
      libde265-0 libaom3 \
      libqpdf29t64 libcurl4t64 libsqlite3-0 libuuid1 zlib1g \
      libopencv-objdetect406t64 libopencv-imgproc406t64 libopencv-core406t64 opencv-data \
      libopencv-dnn406t64 libopencv-photo406t64 libtesseract5 tesseract-ocr-eng \
      ffmpeg libhiredis1.1.0 libpq5 \
      fonts-dejavu-core fontconfig \
      sqlite3 rclone \
    && if [ "$(dpkg --print-architecture)" = amd64 ]; then \
         apt-get install -y --no-install-recommends intel-media-va-driver i965-va-driver; fi \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --uid 10001 --home-dir /data --shell /usr/sbin/nologin imagepp \
    && mkdir -p /data /usr/share/doc/imagepp \
    && chown imagepp:imagepp /data

COPY --from=build /src/imagepp/build/imagepp /usr/local/bin/imagepp
# the fixed libvips + libheif 1.23.7 (shared libraries only)
COPY --from=build /opt/libvips-runtime/ /usr/local/lib/
RUN ldconfig
COPY deploy/backup.sh /usr/local/bin/imagepp-backup
COPY LICENSE THIRD-PARTY-NOTICES.md /usr/share/doc/imagepp/
# the dashboard (/admin): static files, served by imagepp itself
COPY --from=dashboard /src/admin /opt/imagepp/admin
# AI models (tags, background removal, moderation); the features stay off until switched on
COPY --from=models /models /opt/imagepp/models
RUN chmod 755 /usr/local/bin/imagepp-backup

ENV NODE_ENV=production \
    PORT=4000 \
    HOST=0.0.0.0 \
    STORAGE_ROOT=/data/storage \
    TMP_DIR=/data/tmp \
    DB_PATH=/data/imagepp.db \
    ADMIN_DIR=/opt/imagepp/admin \
    AI_MODELS_DIR=/opt/imagepp/models \
    FACE_CASCADE=/usr/share/opencv4/haarcascades/haarcascade_frontalface_default.xml \
    NVIDIA_DRIVER_CAPABILITIES=compute,video,utility \
    LIBVIPS_THREADS=auto

USER imagepp
WORKDIR /data
VOLUME ["/data"]
EXPOSE 4000
HEALTHCHECK --interval=30s --timeout=5s --start-period=30s --start-interval=2s --retries=3 \
  CMD curl -fsS "http://127.0.0.1:${PORT}/health" >/dev/null || exit 1
CMD ["imagepp"]
