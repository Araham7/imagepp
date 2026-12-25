#pragma once
/* media: animated GIF / WebP and PDF (Stage 10b).

   - limits and switches (set once at startup from .env, see config): ALLOW_PDF, MAX_FRAMES,
     MAX_ANIMATION_PIXELS, MAX_PDF_PAGES, PDF_DENSITY, MAX_PDF_PIXELS, RENDER_TIMEOUT
   - probeUpload(): checks an upload (frames, pixels across all frames, PDF switch / page count) and
     fills in what the magic bytes can't tell (a PDF's page size)
   - mediaOf(): frames / pages, loop duration and loop count of stored bytes (never throws)          */

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

#include <vipspp/vipspp.hpp>

#include "image/image_info.hpp"

namespace imagepp::image {

struct MediaOptions {
    bool allowPdf = false;                         // ALLOW_PDF
    int maxFrames = 300;                           // MAX_FRAMES: frames of an animation
    std::uint64_t maxAnimationPixels = 100000000;  // MAX_ANIMATION_PIXELS: width x height x frames (in and out)
    int maxPdfPages = 500;                         // MAX_PDF_PAGES
    int pdfDensity = 150;                          // PDF_DENSITY: dpi when the URL has no dn_
    std::uint64_t maxPdfPixels = 40000000;         // MAX_PDF_PIXELS: one page at its dn_
    int timeoutMs = 30000;                         // RENDER_TIMEOUT: one render, milliseconds (0 = none)
    int libvipsThreads = 1;                        // LIBVIPS_THREADS (resolved): libvips worker threads per image
};
void setMediaOptions(const MediaOptions &o);  // also switches libvips' PDF loader on / off and sets its threads
const MediaOptions &mediaOptions();

// the base vipspp::LoadOptions of every render: timeout, PDF allowed or not
vipspp::LoadOptions baseLoadOptions();

// an upload that breaks a media rule: status (415 / 422) + message
class MediaError : public std::runtime_error {
  public:
    MediaError(int status, const std::string &msg) : std::runtime_error(msg), status_(status) {}
    int status() const { return status_; }

  private:
    int status_;
};

struct MediaInfo {
    int pages = 1;
    std::int64_t durationMs = 0;
    int loop = 0;
};

// checks an upload (blocking: call inside offload). For a PDF, info.width / info.height become the
// first page's size in points (72 dpi). Throws MediaError.
MediaInfo probeUpload(std::string_view bytes, Info &info);

// frames / pages of stored bytes; {1, 0, 0} for anything unreadable
MediaInfo mediaOf(std::string_view bytes);

}  // namespace imagepp::image
