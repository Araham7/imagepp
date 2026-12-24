# Third-party notices

imagepp itself is MIT-licensed (see `LICENSE`). The container image `ghcr.io/araham7/imagepp` also
contains the programs and libraries below, installed unmodified from Ubuntu 24.04 packages (or built
from their public source, for Express++ and vipspp). Each keeps its own license; the full license texts
are inside the image under `/usr/share/doc/<package>/copyright`.

| Component | Used for | License |
|-----------|----------|---------|
| [libvips](https://www.libvips.org/) | image decoding, transforms, encoding | LGPL-2.1-or-later |
| [Drogon](https://github.com/drogonframework/drogon) + Trantor | HTTP server under Express++ | MIT |
| [Express++](https://github.com/Araham7/expresspp) | Express-style web framework | MIT |
| [vipspp](https://github.com/Araham7/vipspp) | C++ wrapper around libvips | MIT |
| [OpenCV](https://opencv.org/) (core, imgproc, objdetect, data) | face detection (`g_face`, `e_pixelate_faces`) | Apache-2.0 (4.x); cascades: BSD-3-Clause / Intel license |
| OpenCV dnn + photo | running the AI models, object removal (Stage 10d) | Apache-2.0 |
| [Tesseract](https://github.com/tesseract-ocr/tesseract) + Leptonica + `tesseract-ocr-eng` data | OCR | Apache-2.0 / BSD-2-Clause / Apache-2.0 |
| [MobileNetV2](https://github.com/onnx/models) (ONNX model zoo, `mobilenetv2-7.onnx`) | auto-tagging | Apache-2.0 |
| [U²-Net-p](https://github.com/xuebinqin/U-2-Net) (ONNX export by [rembg](https://github.com/danielgatis/rembg), MIT) | background removal | Apache-2.0 |
| [open_nsfw](https://github.com/yahoo/open_nsfw) (Yahoo) | automatic moderation | BSD-2-Clause |
| [WordNet 3.0](https://wordnet.princeton.edu/) (Princeton) | the tag groups in `src/ai/imagenet_tags.inc` (generated) | WordNet License (BSD-style) |
| [qpdf](https://qpdf.sourceforge.io/) | removing PDF scripts, attachments and metadata | Apache-2.0 |
| [libcurl](https://curl.se/) | uploads from a URL, webhooks | curl license (MIT-style) |
| [SQLite](https://sqlite.org/) + `sqlite3` tool | metadata database, backup snapshots | public domain |
| [JsonCpp](https://github.com/open-source-parsers/jsoncpp) | JSON | MIT / public domain |
| libheif, libaom, libwebp, libjpeg-turbo, libpng, giflib, libtiff, poppler-glib, librsvg, cairo, pango, fontconfig, freetype, glib, expat, zlib, … | formats and text rendering through libvips | LGPL / BSD / MIT / zlib / FreeType / GPL-compatible licenses, see each package's copyright file |
| DejaVu fonts | text layers | Bitstream Vera / public domain |
| [rclone](https://rclone.org/) | backups to Cloudflare R2 | MIT |
| [Ubuntu](https://ubuntu.com/) base image | operating system | various (see `/usr/share/doc`) |

`deploy/docker-compose.yml` additionally runs the official [Caddy](https://caddyserver.com/) image
(Apache-2.0) as the HTTPS reverse proxy.

## LGPL (libvips and others)

libvips and some of its format libraries are licensed under the GNU Lesser General Public License.
imagepp links to them dynamically as shared libraries from the Ubuntu packages, unmodified. You may
replace them with your own modified versions: rebuild the image from the `Dockerfile` in this repository
(or install other `libvips42t64` packages in a derived image). The corresponding source code is
available from Ubuntu (`apt-get source vips`) and from https://github.com/libvips/libvips.

## AI models and data (Stage 10d)

The model files are downloaded by `tools/fetch-models.sh` (and put into the Docker image in
`/opt/imagepp/models`) unmodified; each keeps its licence above. `src/ai/imagenet_tags.inc` is made
from the ImageNet class list and the WordNet 3.0 noun hierarchy by `tools/gen_imagenet_tags.py`.
WordNet 3.0 Copyright 2006 by Princeton University. All rights reserved. THIS SOFTWARE AND DATABASE
IS PROVIDED "AS IS" AND PRINCETON UNIVERSITY MAKES NO REPRESENTATIONS OR WARRANTIES, EXPRESS OR
IMPLIED. The name of Princeton University or Princeton may not be used in advertising or publicity
pertaining to distribution of the software and/or database.

Test pictures `tests/fixtures/cat.jpg` and `coffee.jpg` are scikit-image sample images, CC0 (Stefan
van der Walt; Rachel Michetti).
