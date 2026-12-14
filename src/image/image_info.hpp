#pragma once
/* What kind of image is this, really? Decided from the file's first bytes (magic bytes), never from
   the file name or the Content-Type the client sent, both of which anyone can fake.

     auto info = image::detect(bytes);
     if (!info) -> not a JPEG / PNG / WebP / GIF / PDF (a PDF's size is 0 x 0 here: see probe())
     info->format, info->ext ("jpg"), info->mime ("image/jpeg"), info->width, info->height

   Only the headers are read (no decoding), so this is cheap even for big files.                    */

#include <optional>
#include <string>
#include <string_view>

namespace imagepp::image {

enum class Format { Jpeg, Png, Webp, Gif, Pdf };

struct Info {
    Format format;
    std::string name;  // "jpeg" | "png" | "webp" | "gif" | "pdf"
    std::string ext;   // "jpg"  | "png" | "webp" | "gif" | "pdf"
    std::string mime;  // "image/jpeg" ...
    int width = 0;
    int height = 0;
};

// nullopt: not a supported image, or the header is broken / has no size
std::optional<Info> detect(std::string_view bytes);

}  // namespace imagepp::image
