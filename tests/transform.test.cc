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
    test::check(bad("c_zoom,w_10"), "unknown crop -> 400");
    test::check(bad("c_fill"), "crop without size -> 400");
    test::check(bad("f_gif"), "unsupported format -> 400");
    test::check(bad("q_0"), "q_0 -> 400");
    test::check(bad("q_101"), "q_101 -> 400");
    test::check(bad("W_100"), "upper-case key -> 400");
    test::check(bad(std::string(120, 'w').c_str()), "too long -> 400");
    test::check(bad("w_300", 200), "custom max dimension respected");

    // ---- Stage 6
    auto a = parseTransform("w_128,h_128,c_thumb,g_face,r_max,bo_4_ff8800,b_white,e_grayscale,f_auto", 2500);
    test::check(a.gravity == Gravity::Face && a.radius == -1 && a.borderWidth == 4 && a.borderColor == "ff8800ff" &&
                    a.background == "ffffffff" && a.effect == "grayscale",
                "avatar parameters parsed");
    test::check(a.canonical() == "b_ffffffff,bo_4_ff8800ff,c_thumb,e_grayscale,f_auto,g_face,h_128,r_max,w_128",
                "avatar canonical: " + a.canonical());
    test::check(parseTransform("bo_4px_solid_red,w_10", 2500).borderColor == "ff0000ff", "Cloudinary-style bo_4px_solid_red");
    test::check(parseTransform("b_rgb:0f0,w_1", 2500).background == "00ff00ff", "b_rgb:0f0");
    test::check(parseTransform("r_20,w_10", 2500).radius == 20, "r_20");
    test::check(parseTransform("e_blur,w_10", 2500).effectStrength == 100 && parseTransform("e_blur:300", 2500).effectStrength == 300,
                "e_blur default 100, e_blur:300");
    test::check(parseTransform("c_pad,w_100,h_50,b_transparent", 2500).crop == Crop::Pad, "c_pad");
    test::check(parseTransform("c_crop,w_100,h_50,g_north_west", 2500).crop == Crop::Cut, "c_crop with gravity");
    test::check(parseTransform("d_fallback-1,w_10", 2500).defaultImage == "fallback-1", "d_<id>");
    test::check(parseTransform("d_fallback-1,w_10", 2500).canonical() == "w_10", "d_ not in the canonical text");
    test::check(bad("g_face,w_10"), "gravity without fill/thumb/crop -> 400");
    test::check(bad("c_crop,w_10"), "c_crop needs w and h -> 400");
    test::check(bad("r_0"), "r_0 -> 400");
    test::check(bad("bo_4"), "bo_ without colour -> 400");
    test::check(bad("bo_4_notacolor"), "bad colour -> 400");
    test::check(bad("bo_200_red"), "border too wide -> 400");
    test::check(bad("e_sepia"), "unknown effect -> 400");
    test::check(bad("e_blur:0") && bad("e_blur:5000"), "blur strength range");
    test::check(bad("g_up,c_fill,w_1"), "unknown gravity -> 400");
    test::check(bad("d_a/b"), "bad default id -> 400");

    // dpr + client hints
    auto d = parseTransform("w_100,h_50,r_10,dpr_2.0", 2500);
    test::check(d.dpr100 == 200 && d.canonical() == "dpr_2.0,h_50,r_10,w_100", "dpr_2.0 parsed: " + d.canonical());
    auto dr = d.resolved({}, 2500);
    test::check(dr.width == 200 && dr.height == 100 && dr.radius == 20 && dr.dpr100 == 0 && dr.canonical() == "h_100,r_20,w_200",
                "dpr folded into sizes");
    test::check(parseTransform("w_10,dpr_1.25", 2500).dpr100 == 125, "dpr_1.25");
    test::check(bad("dpr_5") && bad("dpr_0.5") && bad("dpr_2.") && bad("dpr_2.123") && bad("dpr_x"), "bad dpr -> 400");
    bool limit = false;
    try {
        parseTransform("w_2000,dpr_2.0", 2500).resolved({}, 2500);
    } catch (const TransformError &) {
        limit = true;
    }
    test::check(limit, "dpr can't push past the max dimension");
    auto wa = parseTransform("w_auto:300,c_fill,h_200", 2500);
    test::check(wa.widthAuto && wa.usesHints(), "w_auto parsed");
    test::check(wa.resolved({}, 2500).width == 300, "w_auto without hints -> fallback");
    test::check(wa.resolved({.width = 612}, 2500).width == 650, "w_auto rounds the hint up to 50");
    test::check(wa.resolved({.width = 99999}, 2500).width == 2500, "w_auto capped at the max");
    auto da = parseTransform("w_100,dpr_auto", 2500);
    test::check(da.resolved({.dpr = 2.6}, 2500).width == 300 && da.resolved({}, 2500).width == 100 &&
                    da.resolved({.dpr = 1.5}, 2500).width == 150,
                "dpr_auto: 1 / 1.5 / 2 / 3 buckets");

    // named transformations
    NamedLookup named = [](const std::string &n) -> std::optional<std::string> {
        if (n == "avatar") return std::string("w_128,h_128,c_fill,g_face,r_max");
        if (n == "loop") return std::string("t_avatar");
        return std::nullopt;
    };
    auto nt = parseTransform("t_avatar", 2500, named);
    test::check(nt.width == 128 && nt.radius == -1 && nt.gravity == Gravity::Face, "t_avatar expands");
    auto ov = parseTransform("t_avatar,w_64,h_64,f_webp", 2500, named);
    test::check(ov.width == 64 && ov.height == 64 && ov.format == "webp" && ov.radius == -1, "URL parameters override t_");
    test::check(parseTransform("f_webp,t_avatar", 2500, named).canonical() == parseTransform("t_avatar,f_webp", 2500, named).canonical(),
                "t_ position doesn't matter");
    bool unknownNamed = false, nested = false;
    try { parseTransform("t_nope", 2500, named); } catch (const TransformError &) { unknownNamed = true; }
    try { parseTransform("t_loop", 2500, named); } catch (const TransformError &) { nested = true; }
    test::check(unknownNamed && nested && bad("t_avatar"), "unknown / nested / no lookup -> 400");

    return test::report();
}
