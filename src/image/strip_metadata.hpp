#pragma once
/* stripMetadata (Stage 4): remove private metadata from an uploaded original WITHOUT re-encoding it
   (pixels and quality stay exactly the same, only metadata blocks are cut out).

   Removed:  EXIF (GPS location, camera, serial numbers, dates, thumbnails), XMP, IPTC/Photoshop,
             comments, PNG text/time chunks, JPEG MPF extras and anything after the end of the image.
   Kept:     the pixels, the ICC colour profile, JPEG JFIF/Adobe headers (needed to decode colours),
             and the orientation: if the photo said "rotate 90°", a tiny new EXIF block with only
             that one tag is written back, so phones' portrait photos don't turn sideways.

   Formats: JPEG, PNG, WebP (animated too), GIF (comments + non-loop application blocks; frames kept).
   Bytes are untrusted: every length is bounds-checked. If a file cannot be
   parsed safely, ok=false is returned and the caller falls back to a re-encode (see image_service).  */

#include <string>
#include <string_view>

namespace imagepp::image {

struct StripResult {
    bool ok = false;           // parsed and rewritten (or nothing to remove)
    std::string bytes;         // the cleaned file (when ok)
    std::size_t removed = 0;   // bytes of metadata cut out
    int orientation = 1;       // EXIF orientation found (1 = normal); kept in the output when != 1
};

// format: "jpeg" | "png" | "webp" | "gif" (image::Info::name); other formats: ok = false
StripResult stripMetadata(std::string_view bytes, const std::string &format);

// raw TIFF block (no "Exif\0\0" prefix) -> orientation 1..8, or 1 if absent / unreadable
int exifOrientation(std::string_view tiff);

}  // namespace imagepp::image
