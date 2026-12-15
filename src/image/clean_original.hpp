#pragma once
/* cleanOriginal (Stage 4): what is stored when STRIP_METADATA=true.
   1. lossless: stripMetadata() cuts out EXIF/GPS/XMP/comments, pixels untouched (normal case)
   2. fallback: a file we cannot parse safely is re-encoded by vipspp (upright, no metadata,
      JPEG/WebP quality 95, PNG lossless)
   PDFs: see pdf_clean.hpp (document info, XMP, scripts, attachments removed; pages unchanged).
   Throws std::runtime_error if neither works (the upload is then refused).                        */

#include <string>

#include "image/image_info.hpp"

namespace imagepp::image {

struct Cleaned {
    std::string bytes;
    Info info;               // re-detected (a re-encode may swap width/height when it applies rotation)
    std::string method;      // "lossless" | "reencoded" | "pdf-cleaned"
    std::size_t removed = 0; // metadata bytes cut out (lossless)
};

Cleaned cleanOriginal(std::string bytes, const Info &info);

}  // namespace imagepp::image
