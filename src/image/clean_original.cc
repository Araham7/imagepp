#include "image/clean_original.hpp"

#include <vipspp/vipspp.hpp>

#include <stdexcept>

#include "image/strip_metadata.hpp"

namespace imagepp::image {

Cleaned cleanOriginal(std::string bytes, const Info &info) {
    if (info.format == Format::Pdf) return Cleaned{std::move(bytes), info, "kept", 0};  // PDFs are stored as uploaded
    auto r = stripMetadata(bytes, info.name);
    if (r.ok) {
        auto again = detect(r.bytes);
        if (again && again->width == info.width && again->height == info.height)
            return Cleaned{std::move(r.bytes), *again, "lossless", r.removed};
    }
    auto fmt = vipspp::formatFromString(info.name);
    if (!fmt) throw std::runtime_error("cannot clean a " + info.name + " file");
    std::string out;
    try {
        // allPages: an animation that couldn't be cleaned losslessly stays animated when re-encoded
        bool multi = *fmt == vipspp::Format::Gif || *fmt == vipspp::Format::Webp;
        out = vipspp::Image::load(bytes, {.allPages = multi}).toFormat(*fmt, *fmt == vipspp::Format::Png ? 0 : 95).toBuffer();
    } catch (const std::exception &e) {
        throw std::runtime_error(std::string("image could not be decoded: ") + e.what());
    }
    auto again = detect(out);
    if (!again) throw std::runtime_error("re-encoded image is not readable");
    return Cleaned{std::move(out), *again, "reencoded", 0};
}

}  // namespace imagepp::image
