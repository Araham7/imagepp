#include "image/image_info.hpp"

#include <cstdint>

namespace imagepp::image {

namespace {

uint8_t u8(std::string_view b, size_t i) { return static_cast<uint8_t>(b[i]); }
uint32_t be16(std::string_view b, size_t i) { return (u8(b, i) << 8) | u8(b, i + 1); }
uint32_t be32(std::string_view b, size_t i) { return (be16(b, i) << 16) | be16(b, i + 2); }
uint32_t le16(std::string_view b, size_t i) { return u8(b, i) | (u8(b, i + 1) << 8); }
uint32_t le24(std::string_view b, size_t i) { return le16(b, i) | (u8(b, i + 2) << 16); }

Info make(Format f, uint32_t w, uint32_t h) {
    switch (f) {
        case Format::Jpeg: return {f, "jpeg", "jpg", "image/jpeg", static_cast<int>(w), static_cast<int>(h)};
        case Format::Png: return {f, "png", "png", "image/png", static_cast<int>(w), static_cast<int>(h)};
        case Format::Gif: return {f, "gif", "gif", "image/gif", static_cast<int>(w), static_cast<int>(h)};
        case Format::Pdf: return {f, "pdf", "pdf", "application/pdf", static_cast<int>(w), static_cast<int>(h)};
        case Format::Webp: break;
    }
    return {Format::Webp, "webp", "webp", "image/webp", static_cast<int>(w), static_cast<int>(h)};
}

std::optional<Info> png(std::string_view b) {
    // 8-byte signature, then the IHDR chunk: length(4) "IHDR"(4) width(4) height(4)
    static const char sig[] = "\x89PNG\r\n\x1a\n";
    if (b.size() < 24 || b.substr(0, 8) != std::string_view(sig, 8) || b.substr(12, 4) != "IHDR") return std::nullopt;
    return make(Format::Png, be32(b, 16), be32(b, 20));
}

std::optional<Info> jpeg(std::string_view b) {
    if (b.size() < 4 || u8(b, 0) != 0xFF || u8(b, 1) != 0xD8 || u8(b, 2) != 0xFF) return std::nullopt;
    // walk the marker segments until a Start Of Frame, which holds the size
    size_t p = 2;
    while (p + 1 < b.size()) {
        if (u8(b, p) != 0xFF) return std::nullopt;  // lost sync: broken file
        while (p < b.size() && u8(b, p) == 0xFF) p++;   // fill bytes
        if (p >= b.size()) break;
        uint8_t m = u8(b, p++);
        if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) continue;  // markers without a length
        if (m == 0xD9 || m == 0xDA) return std::nullopt;                   // end / scan data before any SOF
        if (p + 2 > b.size()) break;
        uint32_t len = be16(b, p);
        if (len < 2) return std::nullopt;
        bool sof = m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC;
        if (sof) {
            if (p + 7 > b.size()) break;
            return make(Format::Jpeg, be16(b, p + 5), be16(b, p + 3));  // len(2) precision(1) height(2) width(2)
        }
        p += len;
    }
    return std::nullopt;
}

std::optional<Info> webp(std::string_view b) {
    if (b.size() < 30 || b.substr(0, 4) != "RIFF" || b.substr(8, 4) != "WEBP") return std::nullopt;
    std::string_view chunk = b.substr(12, 4);
    if (chunk == "VP8 ") {  // lossy: frame tag(3) start code 9D 01 2A, then 14-bit width / height
        if (u8(b, 23) != 0x9D || u8(b, 24) != 0x01 || u8(b, 25) != 0x2A) return std::nullopt;
        return make(Format::Webp, le16(b, 26) & 0x3FFF, le16(b, 28) & 0x3FFF);
    }
    if (chunk == "VP8L") {  // lossless: signature 0x2F, then (width-1):14 (height-1):14 bits
        if (u8(b, 20) != 0x2F) return std::nullopt;
        uint32_t bits = u8(b, 21) | (u8(b, 22) << 8) | (u8(b, 23) << 16) | (static_cast<uint32_t>(u8(b, 24)) << 24);
        return make(Format::Webp, (bits & 0x3FFF) + 1, ((bits >> 14) & 0x3FFF) + 1);
    }
    if (chunk == "VP8X") {  // extended (alpha / animation): 24-bit (width-1) and (height-1)
        return make(Format::Webp, le24(b, 24) + 1, le24(b, 27) + 1);
    }
    return std::nullopt;
}

std::optional<Info> gif(std::string_view b) {
    // "GIF87a" / "GIF89a", then the logical screen: width(2) height(2), little-endian
    if (b.size() < 13 || (b.substr(0, 6) != "GIF87a" && b.substr(0, 6) != "GIF89a")) return std::nullopt;
    return make(Format::Gif, le16(b, 6), le16(b, 8));
}

std::optional<Info> pdf(std::string_view b) {
    // "%PDF-1.x": the page size is only known after parsing (vipspp::metadata), so 0 x 0 here
    if (b.size() < 8 || b.substr(0, 5) != "%PDF-") return std::nullopt;
    return make(Format::Pdf, 0, 0);
}

}  // namespace

std::optional<Info> detect(std::string_view bytes) {
    std::optional<Info> info = png(bytes);
    if (!info) info = jpeg(bytes);
    if (!info) info = webp(bytes);
    if (!info) info = gif(bytes);
    if (!info) info = pdf(bytes);
    if (info && info->format != Format::Pdf && (info->width <= 0 || info->height <= 0)) return std::nullopt;
    return info;
}

}  // namespace imagepp::image
