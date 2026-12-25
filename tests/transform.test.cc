// URL transformation parsing: valid forms, canonical text, and everything that must be a 400.
#include "check.hpp"
#include "image/transform.hpp"

#include <string>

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
    test::check(bad("f_bmp"), "unsupported format -> 400");
    test::check(parseTransform("f_gif", 2500).format == "gif", "f_gif");
    // Stage 10b: pages, density, animated
    {
        auto p = parseTransform("pg_2,dn_300,w_400", 2500);
        test::check(p.page == 2 && p.density == 300 && p.canonical() == "dn_300,w_400,pg_2", "pg_ + dn_ canonical: " + p.canonical());
        auto a = parseTransform("fl_animated,f_auto,w_100", 2500);
        test::check(a.animated && a.canonical() == "f_auto,w_100,fl_animated", "fl_animated: " + a.canonical());
        auto both = parseTransform("fl_no_watermark.animated", 2500);
        test::check(both.animated && both.noWatermark && both.canonical() == "fl_animated.no_watermark", "two flags in one fl_");
        test::check(parseTransform("fl_animated.no_watermark", 2500).canonical() == both.canonical(), "flag order doesn't matter");
        auto three = parseTransform("fl_no_watermark.accurate.animated", 2500);
        test::check(three.accurate && three.canonical() == "fl_accurate.animated.no_watermark", "fl_accurate with the other flags: " + three.canonical());
        test::check(bad("fl_accurate.accurate"), "a flag twice -> 400");
        test::check(bad("pg_0"), "pg_0 -> 400");
        test::check(bad("pg_10001"), "pg_ too big -> 400");
        test::check(bad("pg_-1"), "pg_ negative -> 400");
        test::check(bad("dn_35"), "dn_ too low -> 400");
        test::check(bad("dn_601"), "dn_ too high -> 400");
        test::check(bad("dn_150.5"), "dn_ not whole -> 400");
        test::check(bad("fl_animated,pg_2"), "fl_animated with pg_ -> 400");
        test::check(bad("fl_animated,f_jpg"), "fl_animated with a still format -> 400");
        test::check(bad("fl_animated.animated"), "a flag twice -> 400");
        test::check(bad("fl_bogus"), "unknown flag -> 400");
        test::check(bad("pg_1,pg_2"), "pg_ twice -> 400");
        test::check(!bad("fl_animated,f_gif") && !bad("fl_animated,f_webp"), "fl_animated with gif / webp");
    }
    test::check(bad("q_0"), "q_0 -> 400");
    test::check(bad("q_101"), "q_101 -> 400");
    test::check(bad("W_100"), "upper-case key -> 400");
    test::check(bad(std::string(120, 'w').c_str()), "too long -> 400");
    test::check(bad("w_300", 200), "custom max dimension respected");

    // ---- Stage 6
    auto a = parseTransform("w_128,h_128,c_thumb,g_face,r_max,bo_4_ff8800,b_white,e_grayscale,f_auto", 2500);
    test::check(a.gravity == Gravity::Face && a.radius == -1 && a.borderWidth == 4 && a.borderColor == "ff8800ff" &&
                    a.background == "ffffffff" && a.effects.size() == 1 && a.effects[0].name == "grayscale",
                "avatar parameters parsed");
    test::check(a.canonical() == "b_ffffffff,bo_4_ff8800ff,c_thumb,e_grayscale,f_auto,g_face,h_128,r_max,w_128",
                "avatar canonical: " + a.canonical());
    test::check(parseTransform("bo_4px_solid_red,w_10", 2500).borderColor == "ff0000ff", "Cloudinary-style bo_4px_solid_red");
    test::check(parseTransform("b_rgb:0f0,w_1", 2500).background == "00ff00ff", "b_rgb:0f0");
    test::check(parseTransform("r_20,w_10", 2500).radius == 20, "r_20");
    test::check(parseTransform("e_blur,w_10", 2500).effects[0].value == 100 && parseTransform("e_blur:300", 2500).effects[0].value == 300,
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
    test::check(bad("e_sepiaa"), "unknown effect -> 400");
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


    // ---- Stage 10: layers (own "/"-separated components)
    auto lt = parseTransform("w_400/l_logo,g_south_east,o_60,w_0.2,x_0.03,y_10", 2500);
    test::check(lt.width == 400 && lt.layers.size() == 1, "base + one layer component");
    if (lt.layers.size() == 1) {
        const auto &l = lt.layers[0];
        test::check(l.kind == LayerKind::Image && l.imageId == "logo" && l.gravity == Gravity::SouthEast && l.opacity == 60 &&
                        l.widthRelative && l.width == 200 && l.xRelative && l.x == 30 && !l.yRelative && l.y == 10,
                    "image layer parameters");
        test::check(l.canonical() == "l_logo,g_south_east,o_60,w_0.2,x_0.03,y_10", "layer canonical: " + l.canonical());
    }
    test::check(lt.canonical() == "w_400/l_logo,g_south_east,o_60,w_0.2,x_0.03,y_10", "canonical with layer: " + lt.canonical());
    test::check(parseTransform("l_logo,y_10,x_0.03,w_0.2,o_60,g_south_east/w_400", 2500).canonical() == lt.canonical(),
                "layer parameter order and component order don't change the key");
    test::check(parseTransform("l_logo,g_south_east", 2500).width == 0, "a layer doesn't resize the base");
    auto tx = parseTransform("l_text:Arial_40_bold:Hello%20World%2C%20me,co_yellow,e_shadow,bo_2_black,g_south,a_-15", 2500);
    test::check(tx.layers.size() == 1 && tx.layers[0].kind == LayerKind::Text && tx.layers[0].text == "Hello World, me" &&
                    tx.layers[0].font == "sans" && tx.layers[0].fontSize == 40 && tx.layers[0].bold && !tx.layers[0].italic &&
                    tx.layers[0].shadow && tx.layers[0].outlineWidth == 2 && tx.layers[0].angle == -15 &&
                    tx.layers[0].color == "ffff00ff",
                "text layer parsed, text percent-decoded");
    test::check(tx.layers[0].canonical() ==
                    "l_text:sans_40_bold:Hello%20World%2C%20me,a_-15,bo_2_000000ff,co_ffff00ff,e_shadow,g_south",
                "text layer canonical: " + tx.layers[0].canonical());
    test::check(parseTransform("l_text:times_20_italic:%C2%A9%20%E0%A4%85,fl_tiled,e_multiply", 2500).layers[0].text == "\xC2\xA9 \xE0\xA4\x85",
                "UTF-8 text, serif italic, tiled, multiply");
    test::check(parseTransform("l_text:sans_20:Hi there", 2500).layers[0].text == "Hi there", "a plain space works too");
    auto two = parseTransform("l_a/w_100/l_text:mono_12:x,g_north", 2500);
    test::check(two.layers.size() == 2 && two.layers[0].imageId == "a" && two.layers[1].font == "monospace" && two.width == 100,
                "two layers keep their order");
    test::check(parseTransform("w_200,fl_no_watermark", 2500).noWatermark, "fl_no_watermark");
    test::check(bad("l_logo,w_50,w_60"), "a layer parameter given twice -> 400");
    auto dl = parseTransform("dpr_2.0,w_100/l_logo,w_50,x_10,y_-4", 2500).resolved({}, 2500);
    test::check(dl.layers[0].width == 100 && dl.layers[0].x == 20 && dl.layers[0].y == -8, "dpr scales layer pixels, keeps signs");
    test::check(dl.layers[0].canonical() == "l_logo,w_100,x_20,y_-8", "resolved layer canonical");

    auto inLayer = parseTransform("w_100,l_logo", 2500);
    test::check(inLayer.width == 0 && inLayer.layers.size() == 1 && inLayer.layers[0].width == 100,
                "in a component with l_ every parameter belongs to the layer (Cloudinary rule)");
    test::check(bad("l_logo,l_other"), "two l_ in one layer -> 400");
    test::check(bad("l_logo,c_fill"), "base parameter in a layer -> 400");
    test::check(bad("l_logo,g_face"), "g_face in a layer -> 400");
    test::check(bad("l_logo,o_101") && bad("l_logo,o_-1"), "opacity 0..100");
    test::check(bad("l_logo,w_0") && bad("l_logo,w_1.5") && bad("l_logo,w_0.0001") && bad("l_logo,w_2501"), "layer w_ limits");
    test::check(bad("l_logo,x_1.5") && bad("l_logo,x_2501") && bad("l_logo,x_abc"), "layer x_ limits");
    test::check(bad("l_logo,a_361") && bad("l_logo,a_1.5"), "angle -360..360");
    test::check(bad("l_logo,fl_no_watermark") && bad("fl_tiled"), "fl_ values belong to their component");
    test::check(bad("l_logo,e_shadow") && bad("l_logo,bo_2_red"), "text-only options on an image layer -> 400");
    test::check(bad("l_bad!id") && bad("l_v12") && bad("l_"), "bad layer ids -> 400");
    test::check(bad("l_text:comic_20:x") && bad("l_text:arial_3:x") && bad("l_text:arial_501:x") && bad("l_text:arial_20_wide:x"),
                "font allowlist, size 4..500, style bold/italic");
    test::check(bad("l_text:arial_20:") && bad("l_text:arial_20") && bad("l_text:arial_20:%ZZ") && bad("l_text:arial_20:a%0Ab"),
                "empty text, missing text, broken escape, control characters -> 400");
    test::check(bad(("l_text:arial_20:" + std::string(201, 'a')).c_str()), "text at most 200 bytes");
    test::check(bad("l_text:arial_20:%FF%FE"), "invalid UTF-8 -> 400");
    test::check(bad("l_a/l_b/l_c/l_d/l_e/l_f"), "at most 5 layers");
    test::check(!bad("l_a/l_b/l_c/l_d/l_e"), "5 layers are fine");
    test::check(bad("w_100//l_a") && bad("w_100/") && bad("/w_100"), "empty components -> 400");
    test::check(bad("w_100/w_200"), "a parameter given twice across components -> 400");
    test::check(bad("a_1/b_2/c_3/d_4/e_5/f_6/g_7/h_8/i_9"), "at most 8 components");

    // layers inside named transformations
    NamedLookup marks = [](const std::string &name) -> std::optional<std::string> {
        if (name == "stamp") return std::string("w_300/l_logo,g_south_east,o_50");
        return std::nullopt;
    };
    auto st = parseTransform("t_stamp,f_webp", 2500, marks);
    test::check(st.width == 300 && st.format == "webp" && st.layers.size() == 1 && st.layers[0].imageId == "logo",
                "a named transformation can carry layers");
    test::check(parseTransform("t_stamp/l_text:sans_10:x", 2500, marks).layers.size() == 2, "named layers + URL layers");

    // ---- Stage 10a: effects, angle, new crops, blurred padding, logo colour
    {
        auto e = parseTransform("w_400,e_sepia,e_brightness:-20/e_pixelate:8", 2500);
        test::check(e.effects.size() == 3 && e.effects[0].name == "sepia" && e.effects[1].name == "brightness" &&
                        e.effects[1].value == -20 && e.effects[2].name == "pixelate" && e.effects[2].value == 8,
                    "several e_ in one and in several components, in URL order");
        test::check(e.canonical() == "e_sepia,e_brightness:-20,e_pixelate:8,w_400", "effects canonical keeps the order: " + e.canonical());
        test::check(parseTransform("e_pixelate", 2500).effects[0].value == 20 &&
                        parseTransform("e_pixelate", 2500).canonical() == parseTransform("e_pixelate:20", 2500).canonical(),
                    "defaults are written out: e_pixelate == e_pixelate:20");
        auto tint = parseTransform("e_tint:40:rgb:ff8800", 2500);
        test::check(tint.effects[0].value == 40 && tint.effects[0].color == "ff8800ff" && tint.canonical() == "e_tint:40:ff8800ff",
                    "e_tint amount + colour (rgb: colour with its own colon)");
        for (const char *ok : {"e_sharpen", "e_sharpen:300", "e_contrast:50", "e_saturation:-100", "e_hue:180", "e_gamma:-50",
                               "e_gamma:150", "e_negate", "e_auto_contrast", "e_vignette", "e_vignette:80", "e_median:5", "e_trim",
                               "e_trim:0", "e_pixelate_faces", "e_pixelate_faces:30", "e_blur_faces", "e_blur_faces:900", "e_greyscale"})
            test::check(!bad(ok), std::string("accepted: ") + ok);
        test::check(parseTransform("e_blur_faces", 2500).hasFaceEffects() && !parseTransform("e_blur", 2500).hasFaceEffects(),
                    "hasFaceEffects");
        for (const char *no : {"e_brightness", "e_brightness:101", "e_brightness:-101", "e_hue:-1", "e_hue:361", "e_gamma:151",
                               "e_gamma:-51", "e_sepia:50", "e_negate:1", "e_tint:50", "e_tint:101:red", "e_tint:50:nocolour",
                               "e_pixelate:1", "e_pixelate:201", "e_median:4", "e_median:17", "e_trim:256", "e_vignette:0",
                               "e_sharpen:0", "e_blur_faces:0", "e_contrast:abc", "e_sepia,e_sepia", "e_sepia/e_sepia",
                               "e_sepia,e_negate,e_hue:10,e_blur,e_median,e_trim", "e_", "e_sharpen:-5"})
            test::check(bad(no), std::string("rejected: ") + no);

        test::check(parseTransform("a_45,w_10", 2500).angle == 45 && parseTransform("a_-90", 2500).angle == 270 &&
                        parseTransform("a_360", 2500).angle == 0 && parseTransform("a_-90", 2500).canonical() == "a_270",
                    "a_ normalised to 0..359 clockwise");
        test::check(bad("a_361") && bad("a_1.5") && bad("a_x"), "a_ limits");
        test::check(parseTransform("c_limit,w_100", 2500).crop == Crop::Limit && parseTransform("c_mfit,w_100", 2500).crop == Crop::MinFit &&
                        parseTransform("c_lfill,w_100,h_50,g_north", 2500).crop == Crop::LimitFill,
                    "c_limit, c_mfit, c_lfill (with gravity)");
        test::check(bad("c_limit") && bad("c_mfit,g_north,w_10"), "new crops need a size; g_ only with lfill");
        auto bl = parseTransform("c_pad,w_300,h_200,b_blurred", 2500);
        test::check(bl.blurredBackground && bl.blurredStrength == 400 && bl.canonical() == "b_blurred:400,c_pad,h_200,w_300",
                    "b_blurred default 400: " + bl.canonical());
        test::check(parseTransform("c_pad,w_3,h_2,b_blurred:50", 2500).blurredStrength == 50, "b_blurred:50");
        test::check(bad("w_300,b_blurred") && bad("c_fill,w_10,b_blurred") && bad("c_pad,w_3,h_2,b_blurred:0") &&
                        bad("c_pad,w_3,h_2,b_blurred:2001"),
                    "b_blurred only with c_pad, strength 1..2000");
        auto lc = parseTransform("w_400/l_logo,co_black,g_south_east", 2500);
        test::check(lc.layers.size() == 1 && lc.layers[0].color == "000000ff" && lc.canonical() == "w_400/l_logo,co_000000ff,g_south_east",
                    "co_ recolours an image layer");
        // named transformations: the URL's own e_ replace the named ones
        NamedLookup named = [](const std::string &n) -> std::optional<std::string> {
            if (n == "vintage") return std::string("e_sepia,e_vignette:60,w_300");
            return std::nullopt;
        };
        test::check(parseTransform("t_vintage", 2500, named).canonical() == "e_sepia,e_vignette:60,w_300", "e_ from t_");
        test::check(parseTransform("t_vintage,e_negate", 2500, named).canonical() == "e_negate,w_300", "URL e_ replace t_'s e_");
    }

    return test::report();
}
