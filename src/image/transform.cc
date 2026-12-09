#include "image/transform.hpp"

#include <vipspp/vipspp.hpp>

#include <algorithm>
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
        else throw TransformError("c_ must be scale, fill, fit, thumb, pad or crop");
        t.cropGiven = true;
    } else if (key == "g") {
        for (const auto &[n, g] : GRAVITIES)
            if (value == n) t.gravity = g;
        if (t.gravity == Gravity::None) throw TransformError("unknown gravity g_" + std::string(value));
    } else if (key == "f") {
        if (value == "jpg" || value == "jpeg") t.format = "jpeg";
        else if (value == "png" || value == "webp" || value == "avif" || value == "auto") t.format = std::string(value);
        else throw TransformError("f_ must be jpg, png, webp, avif or auto");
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
        t.background = canonicalColor(value, name);
    } else if (key == "co") {
        t.color = canonicalColor(value, name);
    } else if (key == "e") {
        if (value == "grayscale" || value == "greyscale") {
            t.effect = "grayscale";
        } else if (value == "blur" || value.rfind("blur:", 0) == 0) {
            t.effect = "blur";
            t.effectStrength = value.size() > 5 ? parseNumber(value.substr(5), "e_blur", 4) : 100;
            if (t.effectStrength < 1 || t.effectStrength > 2000) throw TransformError("e_blur strength must be 1..2000");
        } else {
            throw TransformError("e_ must be blur, blur:<n> or grayscale");
        }
    } else if (key == "d") {
        std::string id(value);
        if (!routes::isImageId(id)) throw TransformError("d_ must be an image id");
        t.defaultImage = id;
    } else {
        throw TransformError("unknown parameter '" + key + "_' (use w h c g f q r bo b co e d t dpr)");
    }
}

}  // namespace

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
        if (r.width > maxDimension || r.height > maxDimension)
            throw TransformError("with dpr the size is over " + std::to_string(maxDimension) + " pixels");
    }
    r.dpr100 = 0;
    return r;
}

std::string Transform::canonical() const {
    std::string out;
    auto add = [&](const std::string &part) { out += (out.empty() ? "" : ",") + part; };
    if (!background.empty()) add("b_" + background);
    if (borderWidth) add("bo_" + std::to_string(borderWidth) + "_" + borderColor);
    if (cropGiven) add(std::string("c_") + cropName(crop));
    if (!color.empty()) add("co_" + color);
    if (dprAuto) add("dpr_auto");
    else if (dpr100) add("dpr_" + dprText(dpr100));
    if (effect == "blur") add("e_blur:" + std::to_string(effectStrength));
    else if (!effect.empty()) add("e_" + effect);
    if (!format.empty()) add("f_" + format);
    if (gravity != Gravity::None) add(std::string("g_") + gravityName(gravity));
    if (height) add("h_" + std::to_string(height));
    if (quality) add("q_" + std::to_string(quality));
    if (radius) add(radius < 0 ? "r_max" : "r_" + std::to_string(radius));
    if (widthAuto) add("w_auto:" + std::to_string(widthAutoFallback));
    else if (width) add("w_" + std::to_string(width));
    return out;
}

Transform parseTransform(std::string_view text, int maxDimension, const NamedLookup &named) {
    if (text.empty()) throw TransformError("empty transformation");
    if (text.size() > 300) throw TransformError("transformation too long");

    // named transformations first, then the URL's own parameters override them
    std::map<std::string, std::string> fromNamed;  // key -> value
    std::map<std::string, std::string_view> own;
    for (std::string_view part : split(text)) {
        if (part.empty()) throw TransformError("empty parameter (stray comma)");
        std::string key = keyOf(part);
        std::string_view value = part.substr(key.size() + 1);
        if (key == "t") {
            std::string name(value);
            std::optional<std::string> expansion = named ? named(name) : std::nullopt;
            if (!expansion) throw TransformError("unknown named transformation t_" + name);
            for (std::string_view np : split(*expansion)) {
                if (np.empty()) continue;
                std::string nk = keyOf(np);
                if (nk == "t") throw TransformError("named transformations can't contain t_");
                fromNamed[nk] = std::string(np.substr(nk.size() + 1));
            }
            if (own.count("t")) throw TransformError("t_ given twice");
            own["t"] = value;
            continue;
        }
        if (!own.emplace(key, value).second) throw TransformError(key + "_ given twice");
    }
    Transform t;
    for (const auto &[k, v] : fromNamed)
        if (!own.count(k)) apply(t, k, v, maxDimension);
    for (const auto &[k, v] : own)
        if (k != "t") apply(t, k, v, maxDimension);

    if (t.cropGiven && !t.resizes()) throw TransformError("c_ needs w_ or h_");
    if (t.crop == Crop::Cut && (!t.width || !t.height) && !t.widthAuto) throw TransformError("c_crop needs w_ and h_");
    if (t.gravity != Gravity::None && !(t.crop == Crop::Fill || t.crop == Crop::Thumb || t.crop == Crop::Cut))
        throw TransformError("g_ works with c_fill, c_thumb or c_crop");
    return t;
}

}  // namespace imagepp::image
