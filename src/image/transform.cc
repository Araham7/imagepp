#include "image/transform.hpp"

#include <vipspp/vipspp.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>
#include <vector>

#include "routes/ids.hpp"

namespace imagepp::image {

namespace {

const char *cropName(Crop c) {
    switch (c) {
        case Crop::Scale: return "scale";
        case Crop::Fill: return "fill";
        case Crop::Fit: return "fit";
        case Crop::Thumb: return "thumb";
        case Crop::Pad: return "pad";
        case Crop::Cut: return "crop";
        case Crop::Limit: return "limit";
        case Crop::MinFit: return "mfit";
        case Crop::LimitFill: return "lfill";
    }
    return "scale";
}

const std::pair<const char *, Gravity> GRAVITIES[] = {
    {"center", Gravity::Center},         {"auto", Gravity::Auto},           {"face", Gravity::Face},
    {"faces", Gravity::Faces},           {"north", Gravity::North},         {"north_east", Gravity::NorthEast},
    {"east", Gravity::East},             {"south_east", Gravity::SouthEast}, {"south", Gravity::South},
    {"south_west", Gravity::SouthWest},  {"west", Gravity::West},           {"north_west", Gravity::NorthWest},
};

const char *gravityName(Gravity g) {
    for (const auto &[n, v] : GRAVITIES)
        if (v == g) return n;
    return "";
}

// digits only, no sign, no leading zero, at most `digits` digits
int parseNumber(std::string_view v, const std::string &param, std::size_t digits = 5) {
    if (v.empty() || v.size() > digits || (v.size() > 1 && v[0] == '0'))
        throw TransformError("invalid value for " + param + ": '" + std::string(v) + "'");
    int n = 0;
    for (char ch : v) {
        if (ch < '0' || ch > '9') throw TransformError("invalid value for " + param + ": '" + std::string(v) + "'");
        n = n * 10 + (ch - '0');
    }
    return n;
}

std::vector<std::string_view> split(std::string_view text) {
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    for (;;) {
        std::size_t end = text.find(',', start);
        parts.push_back(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return parts;
}

std::string keyOf(std::string_view part) {
    auto u = part.find('_');
    if (u == std::string_view::npos || u == 0 || u + 1 >= part.size())
        throw TransformError("invalid parameter '" + std::string(part) + "'");
    return std::string(part.substr(0, u));
}

std::string dprText(int d100) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%d.%d", d100 / 100, (d100 % 100) / 10);
    std::string s = buf;
    if (d100 % 10) s += std::to_string(d100 % 10);
    return s;
}

void apply(Transform &t, const std::string &key, std::string_view value, int maxDimension) {
    std::string name = key + "_";
    if (key == "w" || key == "h") {
        if (key == "w" && (value == "auto" || value.rfind("auto:", 0) == 0)) {
            t.widthAuto = true;
            if (value.size() > 5) {
                t.widthAutoFallback = parseNumber(value.substr(5), "w_auto");
                if (t.widthAutoFallback < 1 || t.widthAutoFallback > maxDimension)
                    throw TransformError("w_auto fallback must be 1.." + std::to_string(maxDimension));
            }
            return;
        }
        int n = parseNumber(value, name);
        if (n < 1 || n > maxDimension) throw TransformError(name + " must be 1.." + std::to_string(maxDimension));
        (key == "w" ? t.width : t.height) = n;
    } else if (key == "dpr") {
        if (value == "auto") {
            t.dprAuto = true;
            return;
        }
        // 1, 1.5, 2.0, 2.75 ... up to two decimals
        std::string v(value);
        auto dot = v.find('.');
        std::string whole = v.substr(0, dot), frac = dot == std::string::npos ? "" : v.substr(dot + 1);
        if (whole.size() != 1 || whole[0] < '1' || whole[0] > '4' || frac.size() > 2 || (dot != std::string::npos && frac.empty()))
            throw TransformError("dpr_ must be 1.0 .. 4.0 or auto");
        for (char c : frac)
            if (c < '0' || c > '9') throw TransformError("dpr_ must be 1.0 .. 4.0 or auto");
        int d = (whole[0] - '0') * 100 + (frac.empty() ? 0 : (frac[0] - '0') * 10 + (frac.size() > 1 ? frac[1] - '0' : 0));
        if (d < 100 || d > 400) throw TransformError("dpr_ must be 1.0 .. 4.0 or auto");
        t.dpr100 = d;
    } else if (key == "c") {
        if (value == "scale") t.crop = Crop::Scale;
        else if (value == "fill") t.crop = Crop::Fill;
        else if (value == "fit") t.crop = Crop::Fit;
        else if (value == "thumb") t.crop = Crop::Thumb;
        else if (value == "pad") t.crop = Crop::Pad;
        else if (value == "crop") t.crop = Crop::Cut;
        else if (value == "limit") t.crop = Crop::Limit;
        else if (value == "mfit") t.crop = Crop::MinFit;
        else if (value == "lfill") t.crop = Crop::LimitFill;
        else throw TransformError("c_ must be scale, fill, fit, thumb, pad, crop, limit, mfit or lfill");
        t.cropGiven = true;
    } else if (key == "g") {
        for (const auto &[n, g] : GRAVITIES)
            if (value == n) t.gravity = g;
        if (t.gravity == Gravity::None) throw TransformError("unknown gravity g_" + std::string(value));
    } else if (key == "f") {
        if (value == "jpg" || value == "jpeg") t.format = "jpeg";
        else if (value == "png" || value == "webp" || value == "avif" || value == "gif" || value == "auto") t.format = std::string(value);
        else throw TransformError("f_ must be jpg, png, webp, avif, gif or auto");
    } else if (key == "q") {
        if (value == "auto") {
            t.quality = 0;
        } else {
            int q = parseNumber(value, name);
            if (q < 1 || q > 100) throw TransformError("q_ must be 1..100 or auto");
            t.quality = q;
        }
    } else if (key == "r") {
        if (value == "max") t.radius = -1;
        else {
            t.radius = parseNumber(value, name, 4);
            if (t.radius < 1 || t.radius > 5000) throw TransformError("r_ must be 1..5000 or max");
        }
    } else if (key == "bo") {
        auto u = value.find('_');
        if (u == std::string_view::npos) throw TransformError("bo_ needs width and colour: bo_4_ff8800");
        std::string_view w = value.substr(0, u);
        if (w.size() > 2 && w.substr(w.size() - 2) == "px") w.remove_suffix(2);
        t.borderWidth = parseNumber(w, name, 3);
        if (t.borderWidth < 1 || t.borderWidth > 100) throw TransformError("bo_ width must be 1..100");
        std::string_view col = value.substr(u + 1);
        if (col.rfind("solid_", 0) == 0) col.remove_prefix(6);  // Cloudinary's bo_4px_solid_red
        t.borderColor = canonicalColor(col, name);
    } else if (key == "b") {
        if (value == "blurred" || value.rfind("blurred:", 0) == 0) {
            t.blurredBackground = true;
            t.blurredStrength = value.size() > 8 ? parseNumber(value.substr(8), "b_blurred", 4) : 400;
            if (t.blurredStrength < 1 || t.blurredStrength > 2000) throw TransformError("b_blurred strength must be 1..2000");
        } else {
            t.background = canonicalColor(value, name);
        }
    } else if (key == "a") {
        std::string_view num = value;
        bool neg = !num.empty() && num[0] == '-';
        if (neg) num.remove_prefix(1);
        int a = parseNumber(num, name, 3);
        if (a > 360) throw TransformError("a_ must be -360..360 (degrees, clockwise)");
        t.angle = ((neg ? -a : a) % 360 + 360) % 360;
    } else if (key == "co") {
        t.color = canonicalColor(value, name);
    } else if (key == "fl") {
        // one or more flags joined with '.': fl_animated.no_watermark
        std::size_t start = 0;
        while (true) {
            std::size_t dot = value.find('.', start);
            std::string_view f = value.substr(start, dot == std::string_view::npos ? std::string_view::npos : dot - start);
            if (f == "no_watermark" && !t.noWatermark) t.noWatermark = true;
            else if (f == "animated" && !t.animated) t.animated = true;
            else if (f == "accurate" && !t.accurate) t.accurate = true;
            else throw TransformError("fl_ must be accurate, animated and / or no_watermark here, each once (fl_tiled belongs in a layer component)");
            if (dot == std::string_view::npos) break;
            start = dot + 1;
        }
    } else if (key == "pg") {
        t.page = parseNumber(value, name, 5);
        if (t.page < 1 || t.page > 10000) throw TransformError("pg_ must be 1..10000 (the first page / frame is pg_1)");
    } else if (key == "dn") {
        t.density = parseNumber(value, name, 3);
        if (t.density < 36 || t.density > 600) throw TransformError("dn_ must be 36..600 (dots per inch)");
    } else if (key == "l") {
        throw TransformError("l_ starts a layer: put it in a component of its own (w_400/l_logo,g_south_east/<id>)");
    } else if (key == "d") {
        std::string id(value);
        if (!routes::isImageId(id)) throw TransformError("d_ must be an image id");
        t.defaultImage = id;
    } else {
        throw TransformError("unknown parameter '" + key + "_' (use w h c g f q r bo b co a e d t dpr fl pg dn, or l_ for a layer)");
    }
}

// ---------------------------------------------------------------- effects

struct EffectSpec {
    const char *name;
    int min, max, def;  // def: used when the URL gives no number; REQUIRED: a number is required; NONE: takes none
    bool negative;
};
constexpr int REQUIRED = -100000, NONE = -100001;
const EffectSpec EFFECTS[] = {
    {"blur", 1, 2000, 100, false},          {"grayscale", 0, 0, NONE, false},     {"sepia", 0, 0, NONE, false},
    {"negate", 0, 0, NONE, false},          {"auto_contrast", 0, 0, NONE, false}, {"sharpen", 1, 2000, 100, false},
    {"brightness", -100, 100, REQUIRED, true}, {"contrast", -100, 100, REQUIRED, true},
    {"saturation", -100, 100, REQUIRED, true}, {"hue", 0, 360, REQUIRED, false}, {"gamma", -50, 150, REQUIRED, true},
    {"tint", 0, 100, REQUIRED, false},      {"vignette", 1, 100, 50, false},      {"pixelate", 2, 200, 20, false},
    {"median", 3, 15, 3, false},            {"trim", 0, 255, 10, false},          {"pixelate_faces", 2, 200, 20, false},
    {"blur_faces", 1, 2000, 500, false},    {"improve", 1, 100, 70, false},       {"background_removal", 0, 0, NONE, false},
};

const char *EFFECT_LIST =
    "blur, grayscale, sepia, negate, auto_contrast, sharpen, brightness, contrast, saturation, hue, gamma, tint, vignette, "
    "pixelate, median, trim, pixelate_faces, blur_faces, improve or background_removal";

Effect parseEffect(std::string_view value) {
    std::string_view nm = value, num;
    auto colon = value.find(':');
    if (colon != std::string_view::npos) nm = value.substr(0, colon), num = value.substr(colon + 1);
    std::string n(nm);
    if (n == "greyscale") n = "grayscale";
    const EffectSpec *spec = nullptr;
    for (const auto &e : EFFECTS)
        if (n == e.name) spec = &e;
    if (!spec) throw TransformError("unknown effect e_" + std::string(value) + " (use " + EFFECT_LIST + ")");
    Effect e;
    e.name = spec->name;
    std::string label = "e_" + e.name;
    if (spec->def == NONE) {
        if (colon != std::string_view::npos) throw TransformError(label + " takes no value");
        return e;
    }
    if (e.name == "tint") {
        // e_tint:<amount>:<color>   (the colour may itself contain ':' as in rgb:ff0000)
        auto c2 = num.find(':');
        if (colon == std::string_view::npos || c2 == std::string_view::npos)
            throw TransformError("e_tint needs an amount and a colour: e_tint:50:orange");
        e.value = parseNumber(num.substr(0, c2), label, 3);
        if (e.value > 100) throw TransformError("e_tint amount must be 0..100");
        e.color = canonicalColor(num.substr(c2 + 1), label);
        return e;
    }
    if (colon == std::string_view::npos) {
        if (spec->def == REQUIRED)
            throw TransformError(label + " needs a value: " + label + ":" + std::to_string(spec->max / 2));
        e.value = spec->def;
        return e;
    }
    bool neg = !num.empty() && num[0] == '-';
    if (neg) {
        if (!spec->negative) throw TransformError(label + " can't be negative");
        num.remove_prefix(1);
    }
    int v = parseNumber(num, label, 4);
    v = neg ? -v : v;
    if (v < spec->min || v > spec->max)
        throw TransformError(label + " must be " + std::to_string(spec->min) + ".." + std::to_string(spec->max));
    if (e.name == "median" && v % 2 == 0) throw TransformError("e_median size must be odd (3, 5 ... 15)");
    e.value = v;
    return e;
}

// ---------------------------------------------------------------- layers

bool isUnreserved(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '~';
}

// "%C2%A9 me" -> "© me"; throws on a broken escape
std::string percentDecode(std::string_view v) {
    std::string out;
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < v.size(); i++) {
        if (v[i] == '%') {
            if (i + 2 >= v.size() || hex(v[i + 1]) < 0 || hex(v[i + 2]) < 0) throw TransformError("l_text: broken %-escape in the text");
            out += static_cast<char>(hex(v[i + 1]) * 16 + hex(v[i + 2]));
            i += 2;
        } else {
            out += v[i];
        }
    }
    return out;
}

std::string percentEncode(const std::string &s) {
    static const char *digits = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (isUnreserved(c) || c == '_') out += static_cast<char>(c);
        else {
            out += '%';
            out += digits[c >> 4];
            out += digits[c & 15];
        }
    }
    return out;
}

bool validUtf8Text(const std::string &s) {
    for (std::size_t i = 0; i < s.size();) {
        unsigned char c = s[i];
        if (c < 0x20 || c == 0x7f) return false;  // no control characters (no new lines either)
        int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (len == 0 || i + len > s.size()) return false;
        for (int k = 1; k < len; k++)
            if ((static_cast<unsigned char>(s[i + k]) >> 6) != 2) return false;
        i += len;
    }
    return true;
}

// "-20" / "20" pixels or "0.05" / "-0.5" fraction (thousandths); returns {value, relative}
std::pair<int, bool> pixelsOrFraction(std::string_view v, const std::string &param, int maxPixels, int maxMilli, bool allowNegative) {
    std::string_view num = v;
    bool neg = false;
    if (!num.empty() && num[0] == '-') {
        if (!allowNegative) throw TransformError(param + " can't be negative");
        neg = true;
        num.remove_prefix(1);
    }
    auto dot = num.find('.');
    if (dot == std::string_view::npos) {
        int n = parseNumber(num, param, 5);
        if (n > maxPixels) throw TransformError(param + " is more than " + std::to_string(maxPixels) + " pixels");
        return {neg ? -n : n, false};
    }
    std::string_view whole = num.substr(0, dot), frac = num.substr(dot + 1);
    if (whole.size() != 1 || (whole[0] != '0' && whole[0] != '1') || frac.empty() || frac.size() > 3)
        throw TransformError("invalid value for " + param + ": '" + std::string(v) + "' (a fraction like 0.25)");
    int milli = (whole[0] - '0') * 1000;
    int scale = 100;
    for (char c : frac) {
        if (c < '0' || c > '9') throw TransformError("invalid value for " + param + ": '" + std::string(v) + "'");
        milli += (c - '0') * scale;
        scale /= 10;
    }
    if (milli > maxMilli) throw TransformError(param + " fraction must be at most " + std::to_string(maxMilli / 1000) + ".0");
    return {neg ? -milli : milli, true};
}

std::string milliText(int m) {
    std::string sign = m < 0 ? "-" : "";
    m = std::abs(m);
    std::string frac = std::to_string(1000 + m % 1000).substr(1);  // 3 digits
    while (frac.size() > 1 && frac.back() == '0') frac.pop_back();
    return sign + std::to_string(m / 1000) + "." + frac;
}

const std::pair<const char *, const char *> FONTS[] = {
    {"arial", "sans"},  {"helvetica", "sans"}, {"sans", "sans"},       {"verdana", "sans"},   {"times", "serif"},
    {"georgia", "serif"}, {"serif", "serif"},  {"courier", "monospace"}, {"mono", "monospace"}, {"monospace", "monospace"},
};

// "arial_40_bold" -> font, size, style
void parseTextStyle(std::string_view style, Layer &l) {
    std::vector<std::string_view> bits;
    std::size_t start = 0;
    for (;;) {
        auto u = style.find('_', start);
        bits.push_back(style.substr(start, u == std::string_view::npos ? std::string_view::npos : u - start));
        if (u == std::string_view::npos) break;
        start = u + 1;
    }
    if (bits.size() < 2 || bits.size() > 4)
        throw TransformError("l_text needs <font>_<size>[_bold][_italic]: l_text:arial_40:Hello");
    std::string font(bits[0]);
    for (auto &c : font) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const char *family = nullptr;
    for (const auto &[n, f] : FONTS)
        if (font == n) family = f;
    if (!family) throw TransformError("l_text font must be arial, helvetica, verdana, sans, times, georgia, serif, courier, mono or monospace");
    l.font = family;
    l.fontSize = parseNumber(bits[1], "l_text size", 3);
    if (l.fontSize < 4 || l.fontSize > 500) throw TransformError("l_text size must be 4..500");
    for (std::size_t i = 2; i < bits.size(); i++) {
        if (bits[i] == "bold" && !l.bold) l.bold = true;
        else if (bits[i] == "italic" && !l.italic) l.italic = true;
        else throw TransformError("l_text style must be bold and/or italic");
    }
}

}  // namespace

Layer parseLayer(std::string_view component, int maxDimension) {
    if (component.empty()) throw TransformError("empty layer");
    Layer l;
    bool haveL = false;
    std::map<std::string, std::string_view> seen;
    for (std::string_view part : split(component)) {
        if (part.empty()) throw TransformError("empty parameter (stray comma) in a layer");
        std::string key = keyOf(part);
        std::string_view value = part.substr(key.size() + 1);
        if (!seen.emplace(key, value).second) throw TransformError(key + "_ given twice in one layer");
        std::string name = key + "_";
        if (key == "l") {
            haveL = true;
            if (value.rfind("text:", 0) == 0) {
                l.kind = LayerKind::Text;
                std::string_view rest = value.substr(5);
                auto colon = rest.find(':');
                if (colon == std::string_view::npos) throw TransformError("l_text needs a style and a text: l_text:arial_40:Hello");
                parseTextStyle(rest.substr(0, colon), l);
                l.text = percentDecode(rest.substr(colon + 1));
                if (l.text.empty()) throw TransformError("l_text: the text is empty");
                if (l.text.size() > 200) throw TransformError("l_text: at most 200 bytes of text");
                if (!validUtf8Text(l.text)) throw TransformError("l_text: the text must be UTF-8 without control characters");
            } else {
                std::string id(value);
                if (!routes::isImageId(id)) throw TransformError("l_ must be an image id or text:<font>_<size>:<text>");
                l.imageId = id;
            }
        } else if (key == "g") {
            bool ok = false;
            for (const auto &[n, g] : GRAVITIES)
                if (value == n && g != Gravity::Auto && g != Gravity::Face && g != Gravity::Faces) l.gravity = g, ok = true;
            if (!ok) throw TransformError("layer g_ must be center, north, north_east, east, south_east, south, south_west, west or north_west");
        } else if (key == "x" || key == "y") {
            auto [v, rel] = pixelsOrFraction(value, name, maxDimension, 1000, true);
            (key == "x" ? l.x : l.y) = v;
            (key == "x" ? l.xRelative : l.yRelative) = rel;
        } else if (key == "w") {
            auto [v, rel] = pixelsOrFraction(value, name, maxDimension, 1000, false);
            if (v < 1) throw TransformError("layer w_ must be at least 1 pixel or 0.001");
            l.width = v;
            l.widthRelative = rel;
        } else if (key == "o") {
            l.opacity = parseNumber(value, name, 3);
            if (l.opacity > 100) throw TransformError("o_ must be 0..100");
        } else if (key == "a") {
            std::string_view num = value;
            bool neg = !num.empty() && num[0] == '-';
            if (neg) num.remove_prefix(1);
            int a = parseNumber(num, name, 3);
            if (a > 360) throw TransformError("a_ must be -360..360");
            l.angle = neg ? -a : a;
        } else if (key == "fl") {
            if (value != "tiled") throw TransformError("in a layer fl_ must be tiled");
            l.tiled = true;
        } else if (key == "e") {
            if (value == "multiply" || value == "screen") l.blend = std::string(value);
            else if (value == "shadow") l.shadow = true;
            else throw TransformError("in a layer e_ must be multiply, screen or shadow");
        } else if (key == "co") {
            l.color = canonicalColor(value, name);
        } else if (key == "bo") {
            auto u = value.find('_');
            if (u == std::string_view::npos) throw TransformError("layer bo_ needs width and colour: bo_2_black");
            std::string_view w = value.substr(0, u);
            if (w.size() > 2 && w.substr(w.size() - 2) == "px") w.remove_suffix(2);
            l.outlineWidth = parseNumber(w, name, 2);
            if (l.outlineWidth < 1 || l.outlineWidth > 20) throw TransformError("layer bo_ width must be 1..20");
            l.outlineColor = canonicalColor(value.substr(u + 1), name);
        } else {
            throw TransformError("'" + key + "_' doesn't work in a layer (use l g x y o w a fl e co bo)");
        }
    }
    if (!haveL) throw TransformError("a layer needs l_");
    if (l.kind == LayerKind::Image && (l.shadow || l.outlineWidth))
        throw TransformError("e_shadow and bo_ work only on text layers");
    return l;
}

std::string Layer::canonical() const {
    std::string out = kind == LayerKind::Text
                          ? "l_text:" + font + "_" + std::to_string(fontSize) + (bold ? "_bold" : "") + (italic ? "_italic" : "") + ":" +
                                percentEncode(text)
                          : "l_" + imageId;
    auto add = [&](const std::string &p) { out += "," + p; };
    if (angle) add("a_" + std::to_string(angle));
    if (outlineWidth) add("bo_" + std::to_string(outlineWidth) + "_" + outlineColor);
    if (!color.empty()) add("co_" + color);
    if (!blend.empty()) add("e_" + blend);
    if (shadow) add("e_shadow");
    if (tiled) add("fl_tiled");
    if (gravity != Gravity::Center && gravity != Gravity::None) add(std::string("g_") + gravityName(gravity));
    if (opacity != 100) add("o_" + std::to_string(opacity));
    if (width) add("w_" + (widthRelative ? milliText(width) : std::to_string(width)));
    if (x) add("x_" + (xRelative ? milliText(x) : std::to_string(x)));
    if (y) add("y_" + (yRelative ? milliText(y) : std::to_string(y)));
    return out;
}

std::string Effect::canonical() const {
    for (const auto &e : EFFECTS)
        if (name == e.name && e.def == NONE) return "e_" + name;
    if (name == "tint") return "e_tint:" + std::to_string(value) + ":" + color;
    return "e_" + name + ":" + std::to_string(value);
}

std::string canonicalColor(std::string_view value, const std::string &param) {
    auto c = vipspp::parseColor(value);
    if (!c) throw TransformError("invalid colour for " + param + ": '" + std::string(value) + "'");
    char buf[12];
    std::snprintf(buf, sizeof buf, "%02x%02x%02x%02x", c->r, c->g, c->b, c->a);
    return buf;
}

Transform Transform::resolved(const ClientHints &hints, int maxDimension) const {
    Transform r = *this;
    if (r.widthAuto) {
        int w = hints.width > 0 ? hints.width : r.widthAutoFallback;
        w = (w + 49) / 50 * 50;  // few cache variants
        r.width = std::clamp(w, 1, maxDimension);
        r.widthAuto = false;
    }
    if (r.dprAuto) {
        double d = hints.dpr > 0 ? hints.dpr : 1.0;
        r.dpr100 = d < 1.25 ? 100 : d < 1.75 ? 150 : d < 2.5 ? 200 : 300;
        r.dprAuto = false;
    }
    if (r.dpr100 && r.dpr100 != 100) {
        auto scale = [&](int v) { return v > 0 ? int(std::lround(v * r.dpr100 / 100.0)) : v; };
        r.width = scale(r.width);
        r.height = scale(r.height);
        r.radius = scale(r.radius);
        r.borderWidth = scale(r.borderWidth);
        for (auto &l : r.layers) {
            auto signedScale = [&](int v) { return v < 0 ? -scale(-v) : scale(v); };
            if (!l.xRelative) l.x = signedScale(l.x);
            if (!l.yRelative) l.y = signedScale(l.y);
            if (!l.widthRelative) l.width = scale(l.width);
            l.fontSize = std::min(1000, scale(l.fontSize));
            l.outlineWidth = std::min(20, scale(l.outlineWidth));
        }
        if (r.width > maxDimension || r.height > maxDimension)
            throw TransformError("with dpr the size is over " + std::to_string(maxDimension) + " pixels");
    }
    r.dpr100 = 0;
    return r;
}

std::string Transform::canonical() const {
    std::string out;
    auto add = [&](const std::string &part) { out += (out.empty() ? "" : ",") + part; };
    if (angle) add("a_" + std::to_string(angle));
    if (blurredBackground) add("b_blurred:" + std::to_string(blurredStrength));
    if (!background.empty()) add("b_" + background);
    if (borderWidth) add("bo_" + std::to_string(borderWidth) + "_" + borderColor);
    if (cropGiven) add(std::string("c_") + cropName(crop));
    if (!color.empty()) add("co_" + color);
    if (dprAuto) add("dpr_auto");
    else if (dpr100) add("dpr_" + dprText(dpr100));
    for (const auto &e : effects) add(e.canonical());
    if (density) add("dn_" + std::to_string(density));
    if (!format.empty()) add("f_" + format);
    if (gravity != Gravity::None) add(std::string("g_") + gravityName(gravity));
    if (height) add("h_" + std::to_string(height));
    if (quality) add("q_" + std::to_string(quality));
    if (radius) add(radius < 0 ? "r_max" : "r_" + std::to_string(radius));
    if (widthAuto) add("w_auto:" + std::to_string(widthAutoFallback));
    else if (width) add("w_" + std::to_string(width));
    {
        std::string fl;  // fixed order, so one transform always gives the same text (cache key)
        for (auto [on, name] : {std::pair{accurate, "accurate"}, std::pair{animated, "animated"}, std::pair{noWatermark, "no_watermark"}})
            if (on) fl += (fl.empty() ? "" : ".") + std::string(name);
        if (!fl.empty()) add("fl_" + fl);
    }
    if (page) add("pg_" + std::to_string(page));
    for (const auto &l : layers) out += "/" + l.canonical();
    return out;
}

bool Transform::removesBackground() const {
    for (const auto &e : effects)
        if (e.name == "background_removal") return true;
    return false;
}

bool Transform::hasFaceEffects() const {
    for (const auto &e : effects)
        if (e.isFace()) return true;
    return false;
}

bool Transform::hasImageLayers() const {
    for (const auto &l : layers)
        if (l.kind == LayerKind::Image) return true;
    return false;
}

namespace {
std::vector<std::string_view> components(std::string_view text) {
    std::vector<std::string_view> out;
    std::size_t start = 0;
    for (;;) {
        auto end = text.find('/', start);
        out.push_back(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return out;
}

bool isLayerComponent(std::string_view comp) {
    for (std::string_view part : split(comp))
        if (part.rfind("l_", 0) == 0) return true;
    return false;
}
}  // namespace

Transform parseTransform(std::string_view text, int maxDimension, const NamedLookup &named) {
    if (text.empty()) throw TransformError("empty transformation");
    if (text.size() > 1500) throw TransformError("transformation too long");
    auto comps = components(text);
    if (comps.size() > 8) throw TransformError("at most 8 components separated by /");

    // named transformations first, then the URL's own parameters override them.
    // Layers (from t_ and the URL) are drawn in the order they appear.
    std::map<std::string, std::string> fromNamed;  // key -> value
    std::map<std::string, std::string_view> own;
    std::vector<std::string> namedEffects, ownEffects;  // e_ values in order
    std::vector<Layer> layers;
    for (std::string_view comp : comps) {
        if (comp.empty()) throw TransformError("empty component (stray /)");
        if (isLayerComponent(comp)) {
            layers.push_back(parseLayer(comp, maxDimension));
            continue;
        }
        for (std::string_view part : split(comp)) {
            if (part.empty()) throw TransformError("empty parameter (stray comma)");
            std::string key = keyOf(part);
            std::string_view value = part.substr(key.size() + 1);
            if (key == "t") {
                std::string name(value);
                std::optional<std::string> expansion = named ? named(name) : std::nullopt;
                if (!expansion) throw TransformError("unknown named transformation t_" + name);
                if (own.count("t")) throw TransformError("t_ given twice");
                for (std::string_view ncomp : components(*expansion)) {
                    if (ncomp.empty()) continue;
                    if (isLayerComponent(ncomp)) {
                        layers.push_back(parseLayer(ncomp, maxDimension));
                        continue;
                    }
                    for (std::string_view np : split(ncomp)) {
                        if (np.empty()) continue;
                        std::string nk = keyOf(np);
                        if (nk == "t") throw TransformError("named transformations can't contain t_");
                        if (nk == "e") namedEffects.emplace_back(np.substr(2));
                        else fromNamed[nk] = std::string(np.substr(nk.size() + 1));
                    }
                }
                own["t"] = value;
                continue;
            }
            if (key == "e") {
                ownEffects.emplace_back(value);
                continue;
            }
            if (!own.emplace(key, value).second) throw TransformError(key + "_ given twice");
        }
    }
    if (layers.size() > static_cast<std::size_t>(MAX_LAYERS))
        throw TransformError("at most " + std::to_string(MAX_LAYERS) + " layers");
    Transform t;
    for (const auto &[k, v] : fromNamed)
        if (!own.count(k)) apply(t, k, v, maxDimension);
    for (const auto &[k, v] : own)
        if (k != "t") apply(t, k, v, maxDimension);
    t.layers = std::move(layers);
    for (const auto &v : ownEffects.empty() ? namedEffects : ownEffects) {
        Effect e = parseEffect(v);
        for (const auto &have : t.effects)
            if (have.name == e.name) throw TransformError("e_" + e.name + " given twice");
        t.effects.push_back(std::move(e));
    }
    if (t.effects.size() > static_cast<std::size_t>(MAX_EFFECTS))
        throw TransformError("at most " + std::to_string(MAX_EFFECTS) + " effects (e_) per URL");
    if (t.blurredBackground && t.crop != Crop::Pad) throw TransformError("b_blurred works with c_pad");
    if (t.animated && t.page) throw TransformError("fl_animated and pg_ don't go together (pg_ picks one still frame)");
    if (t.animated && !(t.format.empty() || t.format == "auto" || t.format == "gif" || t.format == "webp"))
        throw TransformError("fl_animated needs f_gif, f_webp, f_auto or no f_");

    if (t.cropGiven && !t.resizes()) throw TransformError("c_ needs w_ or h_");
    if (t.crop == Crop::Cut && (!t.width || !t.height) && !t.widthAuto) throw TransformError("c_crop needs w_ and h_");
    if (t.gravity != Gravity::None &&
        !(t.crop == Crop::Fill || t.crop == Crop::Thumb || t.crop == Crop::Cut || t.crop == Crop::LimitFill))
        throw TransformError("g_ works with c_fill, c_thumb, c_crop or c_lfill");
    return t;
}

}  // namespace imagepp::image
