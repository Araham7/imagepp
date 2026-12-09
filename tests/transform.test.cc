// URL transformation parsing: valid forms, canonical text, and everything that must be a 400.
#include "check.hpp"
#include "image/transform.hpp"

using namespace imagepp::image;

static bool bad(const char *text, int maxDim = 2500) {
    try {
        parseTransform(text, maxDim);
    } catch (const TransformError &) {
        return true;
    }
    return false;
}

int main() {
    auto t = parseTransform("w_200,h_100,c_fill,f_webp,q_80", 2500);
    test::check(t.width == 200 && t.height == 100 && t.crop == Crop::Fill && t.cropGiven && t.format == "webp" &&
                    t.quality == 80,
                "all parameters parsed");
    test::check(t.canonical() == "c_fill,f_webp,h_100,q_80,w_200", "canonical order: " + t.canonical());
    test::check(parseTransform("q_80,f_webp,c_fill,h_100,w_200", 2500).canonical() == t.canonical(),
                "any order -> same canonical text");

    auto w = parseTransform("w_300", 2500);
    test::check(w.width == 300 && w.height == 0 && w.crop == Crop::Scale && !w.cropGiven && w.format.empty(),
                "width only, Cloudinary default crop = scale");
    test::check(parseTransform("f_jpg", 2500).format == "jpeg", "f_jpg -> jpeg");
    test::check(parseTransform("f_auto", 2500).format == "auto", "f_auto");
    test::check(parseTransform("f_avif", 2500).format == "avif", "f_avif");
    test::check(parseTransform("q_auto", 2500).quality == 0, "q_auto -> 0 (format default)");
    test::check(parseTransform("q_auto", 2500).canonical().empty(), "q_auto adds nothing to canonical");
    test::check(parseTransform("w_100,c_thumb", 2500).crop == Crop::Thumb, "c_thumb");
    test::check(parseTransform("h_50,c_fit", 2500).crop == Crop::Fit, "c_fit");
    test::check(parseTransform("w_2500", 2500).width == 2500, "max dimension allowed");

    test::check(bad(""), "empty -> 400");
    test::check(bad("w_0"), "w_0 -> 400");
    test::check(bad("w_2501"), "over the max -> 400");
    test::check(bad("w_99999"), "w_99999 -> 400");
    test::check(bad("w_123456"), "6 digits -> 400");
    test::check(bad("w_-5"), "negative -> 400");
    test::check(bad("w_020"), "leading zero -> 400 (one URL per result)");
    test::check(bad("w_20px"), "unit suffix -> 400");
    test::check(bad("w_200,w_300"), "repeated parameter -> 400");
    test::check(bad("w_200,"), "trailing comma -> 400");
    test::check(bad(",w_200"), "leading comma -> 400");
    test::check(bad("w200"), "missing underscore -> 400");
    test::check(bad("x_10"), "unknown parameter -> 400");
    test::check(bad("c_pad,w_10"), "unknown crop -> 400");
    test::check(bad("c_fill"), "crop without size -> 400");
    test::check(bad("f_gif"), "unsupported format -> 400");
    test::check(bad("q_0"), "q_0 -> 400");
    test::check(bad("q_101"), "q_101 -> 400");
    test::check(bad("W_100"), "upper-case key -> 400");
    test::check(bad(std::string(120, 'w').c_str()), "too long -> 400");
    test::check(bad("w_300", 200), "custom max dimension respected");

    return test::report();
}
