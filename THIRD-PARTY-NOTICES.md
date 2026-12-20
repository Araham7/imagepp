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
