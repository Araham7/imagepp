# Contributing to imagepp

Thanks for wanting to help! Bug reports, ideas and pull requests are all welcome.

## Reporting a bug

Open an issue with:

- what you did (the request, e.g. the `curl` command, and the image if you can share it),
- what you expected and what happened instead,
- your OS, compiler version and Express++ version.

**Security problems** (for example a way to read files outside the storage folder): please do not
open a public issue. Contact the maintainer privately through the email on the GitHub profile.

## Development setup

You need a C++20 compiler (GCC 13+ or Clang 16+), CMake 3.16+, Drogon, SQLite, libvips,
[Express++](https://github.com/Araham7/expresspp), [vipspp](https://github.com/Araham7/vipspp) and
[bullmqpp](https://github.com/Araham7/bullmqpp) (the video job queue), plus `ffmpeg` to run the video tests.
On Ubuntu 24.04:

```bash
sudo apt install build-essential cmake pkg-config libdrogon-dev libtrantor-dev libjsoncpp-dev \
  uuid-dev zlib1g-dev libbrotli-dev libc-ares-dev libssl-dev libsodium-dev libcrypt-dev \
  libhiredis-dev libsqlite3-dev libpq-dev libmariadb-dev libyaml-cpp-dev libvips-dev libheif-plugin-aomenc libqpdf-dev \
  libcurl4-openssl-dev
# optional, for g_face (real face detection; without it g_face uses the attention crop)
sudo apt install libopencv-objdetect-dev libopencv-imgproc-dev opencv-data
# videos and sounds (Stage 11): ffmpeg + ffprobe at run time
sudo apt install ffmpeg
git clone https://github.com/Araham7/expresspp && cd expresspp
cmake -S . -B build -DEXPRESSPP_BUILD_TESTS=OFF -DEXPRESSPP_BUILD_EXAMPLES=OFF
cmake --build build -j && sudo cmake --install build && cd ..
git clone https://github.com/Araham7/vipspp && cd vipspp
# optional (LIBVIPS_THREADS > 1): first the fixed libvips from https://github.com/Araham7/libvips
# (branch fix-threadpool-stop-race); README "Multi-threaded libvips" has the packages it needs
#   sudo scripts/build-fixed-libvips.sh /usr/local
cmake -S . -B build -DVIPSPP_BUILD_TESTS=OFF -DVIPSPP_BUILD_EXAMPLES=OFF
cmake --build build -j && sudo cmake --install build && cd ..
git clone https://github.com/Araham7/bullmqpp && cd bullmqpp
cmake -S . -B build -DBULLMQPP_BUILD_TESTS=OFF -DBULLMQPP_BUILD_EXAMPLES=OFF
cmake --build build -j && sudo cmake --install build && cd ..

git clone https://github.com/Araham7/imagepp && cd imagepp
cmake -S . -B build && cmake --build build -j
ctest --test-dir build --output-on-failure
tests/media_api.sh          # videos and sounds end to end (needs ffmpeg, python3 with opencv)
```

## Pull requests

1. Fork the repo and create a branch from `main` (`feat/upload-progress`, `fix/png-size`, ...).
2. Keep each PR focused on one thing.
3. Add or update tests in `tests/` for what you change. `ctest` must pass, and the build must have
   no new warnings (`-Wall -Wextra`).
4. Update `README.md` when behaviour or configuration changes, and add a line under
   `[Unreleased]` in `CHANGELOG.md`.
5. Use clear commit messages, for example
   `feat: add AVIF detection`, `fix: reject PNG with 0x0 size`, `docs: explain PUBLIC_URL`.

## Code style

- C++20, 4-space indentation, lines up to ~120 characters.
- Everything lives in the `imagepp::` namespace; one folder per area (`storage/`, `metadata/`, `routes/` ...).
- Blocking work (disk, database, image processing) runs inside `express::offload`, never directly
  on the event loop.
- Never trust client input: file type from magic bytes, ids and storage keys validated before use.
- Comments explain *why*, not *what*.

## License

By contributing you agree that your contributions are licensed under the [MIT License](LICENSE).
