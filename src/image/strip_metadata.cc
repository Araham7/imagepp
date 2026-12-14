#include "image/strip_metadata.hpp"

#include <array>
#include <cstdint>
#include <cstring>

namespace imagepp::image {

namespace {

std::uint16_t be16(std::string_view s, std::size_t p) {
    return static_cast<std::uint16_t>((static_cast<unsigned char>(s[p]) << 8) | static_cast<unsigned char>(s[p + 1]));
}
std::uint32_t be32(std::string_view s, std::size_t p) {
    return (std::uint32_t(static_cast<unsigned char>(s[p])) << 24) | (std::uint32_t(static_cast<unsigned char>(s[p + 1])) << 16) |
           (std::uint32_t(static_cast<unsigned char>(s[p + 2])) << 8) | std::uint32_t(static_cast<unsigned char>(s[p + 3]));
}
std::uint32_t le32(std::string_view s, std::size_t p) {
    return std::uint32_t(static_cast<unsigned char>(s[p])) | (std::uint32_t(static_cast<unsigned char>(s[p + 1])) << 8) |
           (std::uint32_t(static_cast<unsigned char>(s[p + 2])) << 16) | (std::uint32_t(static_cast<unsigned char>(s[p + 3])) << 24);
}
void putBe16(std::string &o, std::uint32_t v) {
    o.push_back(static_cast<char>((v >> 8) & 0xff));
    o.push_back(static_cast<char>(v & 0xff));
}
void putBe32(std::string &o, std::uint32_t v) {
    putBe16(o, v >> 16);
    putBe16(o, v & 0xffff);
}
void putLe32(std::string &o, std::uint32_t v) {
    for (int i = 0; i < 4; i++) o.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}
bool startsWith(std::string_view s, std::string_view prefix) { return s.substr(0, prefix.size()) == prefix; }

// TIFF with one IFD entry: Orientation (0x0112, SHORT) = o. Big-endian, 26 bytes.
std::string minimalTiff(int o) {
    std::string t("MM\0\x2a\0\0\0\x08", 8);
    putBe16(t, 1);            // entries
    putBe16(t, 0x0112);       // tag
    putBe16(t, 3);            // SHORT
    putBe32(t, 1);            // count
    putBe16(t, static_cast<std::uint32_t>(o));
    putBe16(t, 0);            // padding of the 4-byte value field
    putBe32(t, 0);            // no next IFD
    return t;
}

std::uint32_t crc32(std::string_view data) {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t n = 0; n < 256; n++) {
            std::uint32_t c = n;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }();
    std::uint32_t c = 0xFFFFFFFFu;
    for (unsigned char ch : data) c = table[(c ^ ch) & 0xff] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

// ------------------------------------------------------------------ JPEG

bool keepJpegSegment(unsigned char marker, std::string_view payload) {
    if (marker == 0xE0) return startsWith(payload, std::string_view("JFIF\0", 5)) || startsWith(payload, std::string_view("JFXX\0", 5));
    if (marker == 0xE2) return startsWith(payload, std::string_view("ICC_PROFILE\0", 12));
    if (marker == 0xEE) return startsWith(payload, "Adobe");  // colour transform flag: needed to decode CMYK/YCCK
    if (marker >= 0xE1 && marker <= 0xEF) return false;      // EXIF, XMP, MPF, IPTC (APP13), Ducky, ...
    if (marker == 0xFE) return false;                        // comment
    return true;                                             // DQT, DHT, SOFn, DRI, DNL, ... : the image itself
}

StripResult stripJpeg(std::string_view in) {
    StripResult r;
    std::size_t n = in.size();
    if (n < 4 || static_cast<unsigned char>(in[0]) != 0xFF || static_cast<unsigned char>(in[1]) != 0xD8) return r;
    std::string out;
    out.reserve(n);
    out.append(in.substr(0, 2));  // SOI
    std::size_t afterHeaders = std::string::npos;  // where the new orientation block goes
    std::size_t p = 2;
    bool sawEoi = false;

    // copies one marker segment at p (p points at 0xFF); false if malformed
    auto segment = [&](bool &endOfImage, bool &scan) -> bool {
        while (p < n && static_cast<unsigned char>(in[p]) == 0xFF) p++;  // fill bytes
        if (p >= n) return false;
        unsigned char m = static_cast<unsigned char>(in[p++]);
        if (m == 0xD9) {  // EOI
            out.append("\xFF\xD9", 2);
            endOfImage = true;
            return true;
        }
        if (m == 0x01 || (m >= 0xD0 && m <= 0xD7)) {  // no length
            out.push_back('\xFF');
            out.push_back(static_cast<char>(m));
            return true;
        }
        if (m == 0x00 || m == 0xD8) return false;
        if (p + 2 > n) return false;
        std::size_t len = be16(in, p);
        if (len < 2 || p + len > n) return false;
        std::string_view payload = in.substr(p + 2, len - 2);
        if (m == 0xE1 && startsWith(payload, std::string_view("Exif\0\0", 6)) && r.orientation == 1)
            r.orientation = exifOrientation(payload.substr(6));
        if (keepJpegSegment(m, payload)) {
            if (m == 0xE0 && afterHeaders == std::string::npos) afterHeaders = out.size() + 2 + len;
            out.push_back('\xFF');
            out.push_back(static_cast<char>(m));
            out.append(in.substr(p, len));
        } else {
            r.removed += len + 2;
        }
        p += len;
        scan = m == 0xDA;
        return true;
    };

    while (p < n && !sawEoi) {
        if (static_cast<unsigned char>(in[p]) != 0xFF) return r;
        bool scan = false;
        if (!segment(sawEoi, scan)) return r;
        if (!scan) continue;
        // entropy-coded data: copy until the next real marker (FF00 = stuffed byte, FFD0..D7 = restart)
        std::size_t start = p;
        while (p + 1 < n) {
            if (static_cast<unsigned char>(in[p]) == 0xFF) {
                unsigned char next = static_cast<unsigned char>(in[p + 1]);
                if (next == 0x00 || (next >= 0xD0 && next <= 0xD7)) {
                    p += 2;
                    continue;
                }
                if (next == 0xFF) {
                    p++;
                    continue;
                }
                break;  // a marker: DHT / SOS (progressive) / EOI ...
            }
            p++;
        }
        if (p + 1 >= n) {  // truncated: no EOI. Keep what we have (decoders cope), nothing after it.
            out.append(in.substr(start));
            p = n;
            break;
        }
        out.append(in.substr(start, p - start));
    }
    if (p < n) r.removed += n - p;  // anything after EOI (MPF extra images, appended data)

    if (r.orientation > 1 && r.orientation <= 8) {
        std::string payload = std::string("Exif\0\0", 6) + minimalTiff(r.orientation);
        std::string seg("\xFF\xE1", 2);
        putBe16(seg, static_cast<std::uint32_t>(payload.size() + 2));
        seg += payload;
        out.insert(afterHeaders == std::string::npos ? 2 : afterHeaders, seg);
        r.removed -= std::min(r.removed, seg.size());
    }
    r.ok = true;
    r.bytes = std::move(out);
    return r;
}

// ------------------------------------------------------------------ PNG

StripResult stripPng(std::string_view in) {
    StripResult r;
    static const std::string_view sig("\x89PNG\r\n\x1a\n", 8);
    if (!startsWith(in, sig)) return r;
    std::string out(sig);
    out.reserve(in.size());
    std::size_t p = 8;
    bool sawEnd = false;
    std::size_t idatAt = std::string::npos;
    while (p + 12 <= in.size()) {
        std::uint32_t len = be32(in, p);
        if (len > in.size() - p - 12) return r;
        std::string_view type = in.substr(p + 4, 4);
        std::size_t total = 12 + static_cast<std::size_t>(len);
        if (type == "eXIf") {
            if (r.orientation == 1) r.orientation = exifOrientation(in.substr(p + 8, len));
            r.removed += total;
        } else if (type == "tEXt" || type == "zTXt" || type == "iTXt" || type == "tIME") {
            r.removed += total;
        } else {
            if (type == "IDAT" && idatAt == std::string::npos) idatAt = out.size();
            out.append(in.substr(p, total));
        }
        p += total;
        if (type == "IEND") {
            sawEnd = true;
            break;
        }
    }
    if (!sawEnd || idatAt == std::string::npos) return r;
    if (p < in.size()) r.removed += in.size() - p;
    if (r.orientation > 1 && r.orientation <= 8) {  // eXIf must come before IDAT
        std::string tiff = minimalTiff(r.orientation);
        std::string c;
        putBe32(c, static_cast<std::uint32_t>(tiff.size()));
        c += "eXIf" + tiff;
        putBe32(c, crc32(std::string_view(c).substr(4)));
        out.insert(idatAt, c);
        r.removed -= std::min(r.removed, c.size());
    }
    r.ok = true;
    r.bytes = std::move(out);
    return r;
}

// ------------------------------------------------------------------ WebP

StripResult stripWebp(std::string_view in) {
    StripResult r;
    if (in.size() < 12 || !startsWith(in, "RIFF") || in.substr(8, 4) != "WEBP") return r;
    std::size_t end = std::min<std::size_t>(in.size(), std::size_t(le32(in, 4)) + 8);
    std::string body;  // chunks after "WEBP"
    std::size_t vp8x = std::string::npos;
    std::size_t p = 12;
    while (p + 8 <= end) {
        std::string_view fourcc = in.substr(p, 4);
        std::uint32_t size = le32(in, p + 4);
        std::size_t padded = static_cast<std::size_t>(size) + (size & 1);
        if (padded > end - p - 8) return r;
        std::size_t total = 8 + padded;
        if (fourcc == "EXIF") {
            std::string_view data = in.substr(p + 8, size);
            if (startsWith(data, std::string_view("Exif\0\0", 6))) data.remove_prefix(6);
            if (r.orientation == 1) r.orientation = exifOrientation(data);
            r.removed += total;
        } else if (fourcc == "XMP ") {
            r.removed += total;
        } else {
            if (fourcc == "VP8X") vp8x = body.size();
            body.append(in.substr(p, total));
        }
        p += total;
    }
    if (p != end) return r;
    if (in.size() > end) r.removed += in.size() - end;
    bool keepOrientation = r.orientation > 1 && r.orientation <= 8;
    if (vp8x != std::string::npos) {
        if (body.size() < vp8x + 9) return r;
        unsigned char &flags = reinterpret_cast<unsigned char &>(body[vp8x + 8]);
        flags = static_cast<unsigned char>(flags & ~0x04);  // XMP
        flags = keepOrientation ? static_cast<unsigned char>(flags | 0x08) : static_cast<unsigned char>(flags & ~0x08);
    } else {
        keepOrientation = false;  // a simple (VP8/VP8L) file cannot carry EXIF; nothing to remove either
    }
    if (keepOrientation) {  // EXIF chunk goes after the image data
        std::string tiff = minimalTiff(r.orientation);
        std::string c = "EXIF";
        putLe32(c, static_cast<std::uint32_t>(tiff.size()));
        c += tiff;  // 26 bytes: even, no padding
        body += c;
        r.removed -= std::min(r.removed, c.size());
    }
    std::string out = "RIFF";
    putLe32(out, static_cast<std::uint32_t>(4 + body.size()));
    out += "WEBP";
    out += body;
    r.ok = true;
    r.bytes = std::move(out);
    return r;
}

// GIF: drop comment extensions and application extensions other than the loop counter (NETSCAPE2.0 /
// ANIMEXTS1.0, e.g. "XMP DataXMP" packets). Frames, palettes and timing are copied byte for byte.
StripResult stripGif(std::string_view in) {
    StripResult r;
    auto u8 = [&](std::size_t i) { return static_cast<unsigned char>(in[i]); };
    if (in.size() < 13 || (in.substr(0, 6) != "GIF87a" && in.substr(0, 6) != "GIF89a")) return r;
    std::size_t p = 13;
    if (u8(10) & 0x80) p += 3u * (1u << ((u8(10) & 7) + 1));  // global colour table
    if (p > in.size()) return r;
    std::string out(in.substr(0, p));
    // copies (or skips) a chain of sub-blocks starting at p; false when it runs off the end
    auto subBlocks = [&](std::size_t &q, bool keep) {
        while (true) {
            if (q >= in.size()) return false;
            std::size_t n = u8(q);
            if (q + 1 + n > in.size()) return false;
            if (keep) out.append(in.substr(q, 1 + n));
            q += 1 + n;
            if (n == 0) return true;
        }
    };
    while (p < in.size()) {
        unsigned char b = u8(p);
        if (b == 0x3B) {  // trailer: anything after it is dropped
            out.push_back(static_cast<char>(0x3B));
            r.removed += in.size() - p - 1;
            r.ok = true;
            r.bytes = std::move(out);
            return r;
        }
        if (b == 0x2C) {  // image descriptor (+ local colour table) + LZW data
            if (p + 10 > in.size()) return r;
            std::size_t q = p + 10;
            if (u8(p + 9) & 0x80) q += 3u * (1u << ((u8(p + 9) & 7) + 1));
            if (q + 1 > in.size()) return r;
            out.append(in.substr(p, q + 1 - p));  // + LZW minimum code size
            q += 1;
            if (!subBlocks(q, true)) return r;
            p = q;
        } else if (b == 0x21) {  // extension
            if (p + 2 > in.size()) return r;
            unsigned char label = u8(p + 1);
            bool keep = true;
            if (label == 0xFE) keep = false;  // comment
            if (label == 0xFF) {              // application: keep only the loop counter
                if (p + 3 > in.size()) return r;
                std::size_t n = u8(p + 2);
                if (p + 3 + n > in.size()) return r;
                std::string_view app = in.substr(p + 3, n);
                keep = app == "NETSCAPE2.0" || app == "ANIMEXTS1.0";
            }
            std::size_t q = p + 2;
            std::size_t start = p;
            if (keep) out.append(in.substr(p, 2));
            if (!subBlocks(q, keep)) return r;
            if (!keep) r.removed += q - start;
            p = q;
        } else {
            return r;  // unknown block: not safe to rewrite
        }
    }
    return r;  // no trailer
}

}  // namespace

int exifOrientation(std::string_view t) {
    if (t.size() < 8) return 1;
    bool little;
    if (startsWith(t, "II")) little = true;
    else if (startsWith(t, "MM")) little = false;
    else return 1;
    auto u16 = [&](std::size_t p) -> std::uint32_t {
        return little ? std::uint32_t(static_cast<unsigned char>(t[p])) | (std::uint32_t(static_cast<unsigned char>(t[p + 1])) << 8)
                      : be16(t, p);
    };
    auto u32 = [&](std::size_t p) -> std::uint32_t { return little ? le32(t, p) : be32(t, p); };
    if (u16(2) != 42) return 1;
    std::size_t ifd = u32(4);
    if (ifd > t.size() || t.size() - ifd < 2) return 1;
    std::size_t count = u16(ifd);
    if (count > (t.size() - ifd - 2) / 12) return 1;
    for (std::size_t i = 0; i < count; i++) {
        std::size_t e = ifd + 2 + i * 12;
        if (u16(e) == 0x0112 && u16(e + 2) == 3 && u32(e + 4) >= 1) {
            std::uint32_t o = u16(e + 8);
            return o >= 1 && o <= 8 ? static_cast<int>(o) : 1;
        }
    }
    return 1;
}

StripResult stripMetadata(std::string_view bytes, const std::string &format) {
    if (format == "jpeg") return stripJpeg(bytes);
    if (format == "png") return stripPng(bytes);
    if (format == "webp") return stripWebp(bytes);
    if (format == "gif") return stripGif(bytes);
    return {};
}

}  // namespace imagepp::image
