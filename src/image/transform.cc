#include "image/transform.hpp"

#include <set>

namespace imagepp::image {

namespace {

const char *cropName(Crop c) {
    switch (c) {
        case Crop::Scale: return "scale";
        case Crop::Fill: return "fill";
        case Crop::Fit: return "fit";
        case Crop::Thumb: return "thumb";
    }
    return "scale";
}

// digits only, no sign, no leading zero, at most 5 digits
int parseNumber(std::string_view v, const std::string &param) {
    if (v.empty() || v.size() > 5 || (v.size() > 1 && v[0] == '0'))
        throw TransformError("invalid value for " + param + ": '" + std::string(v) + "'");
    int n = 0;
    for (char ch : v) {
        if (ch < '0' || ch > '9') throw TransformError("invalid value for " + param + ": '" + std::string(v) + "'");
        n = n * 10 + (ch - '0');
    }
    return n;
}

}  // namespace

std::string Transform::canonical() const {
    std::string out;
    auto add = [&](const std::string &part) { out += (out.empty() ? "" : ",") + part; };
    if (cropGiven) add(std::string("c_") + cropName(crop));
    if (!format.empty()) add("f_" + format);
    if (height) add("h_" + std::to_string(height));
    if (quality) add("q_" + std::to_string(quality));
    if (width) add("w_" + std::to_string(width));
    return out;
}

Transform parseTransform(std::string_view text, int maxDimension) {
    if (text.empty()) throw TransformError("empty transformation");
    if (text.size() > 100) throw TransformError("transformation too long");

    Transform t;
    std::set<char> seen;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find(',', start);
        if (end == std::string_view::npos) end = text.size();
        std::string_view part = text.substr(start, end - start);
        start = end + 1;

        if (part.size() < 3 || part[1] != '_') throw TransformError("invalid parameter '" + std::string(part) + "'");
        char key = part[0];
        std::string_view value = part.substr(2);
        std::string name = std::string(1, key) + "_";
        if (!seen.insert(key).second) throw TransformError(name + " given twice");

        switch (key) {
            case 'w':
            case 'h': {
                int n = parseNumber(value, name);
                if (n < 1 || n > maxDimension)
                    throw TransformError(name + " must be 1.." + std::to_string(maxDimension));
                (key == 'w' ? t.width : t.height) = n;
                break;
            }
            case 'c':
                if (value == "scale") t.crop = Crop::Scale;
                else if (value == "fill") t.crop = Crop::Fill;
                else if (value == "fit") t.crop = Crop::Fit;
                else if (value == "thumb") t.crop = Crop::Thumb;
                else throw TransformError("c_ must be scale, fill, fit or thumb");
                t.cropGiven = true;
                break;
            case 'f':
                if (value == "jpg" || value == "jpeg") t.format = "jpeg";
                else if (value == "png" || value == "webp" || value == "avif" || value == "auto") t.format = std::string(value);
                else throw TransformError("f_ must be jpg, png, webp, avif or auto");
                break;
            case 'q':
                if (value == "auto") {
                    t.quality = 0;
                } else {
                    int q = parseNumber(value, name);
                    if (q < 1 || q > 100) throw TransformError("q_ must be 1..100 or auto");
                    t.quality = q;
                }
                break;
            default:
                throw TransformError("unknown parameter '" + std::string(part) + "' (use w_, h_, c_, f_, q_)");
        }
        if (end == text.size()) break;
    }
    if (t.cropGiven && !t.resizes()) throw TransformError("c_ needs w_ or h_");
    return t;
}

}  // namespace imagepp::image
