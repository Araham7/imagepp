// Stage 6 rendering: face gravity, smart thumbs, rounding / border / background, pad, crop,
// effects, initials avatars, placeholders.
#include <vips/vips8>
#include <vipspp/vipspp.hpp>

#include <cmath>
#include <cstdlib>
#include <fstream>

#include "check.hpp"
#include "image/faces.hpp"
#include "image/render.hpp"

using namespace imagepp::image;

static std::string fixture(const char *name) { return test::readFile(std::string(IMAGEPP_FIXTURES) + "/" + name); }
static std::vector<double> px(const std::string &bytes, int x, int y) {
    return vips::VImage::new_from_buffer(bytes.data(), bytes.size(), "").getpoint(x, y);
}
static std::pair<int, int> dims(const std::string &b) {
    auto i = vipspp::metadata(b);
    return {i.width, i.height};
}
static Transform T(const char *text) { return parseTransform(text, 2500); }
static std::string R(const std::string &orig, const char *text, vipspp::Format f = vipspp::Format::Png) {
    return render(orig, T(text), f, 2500);
}

int main() {
    vipspp::configure({});
    const std::string face = fixture("face.jpg");    // 500x300, a drawn face around x=380, y=150
    const std::string photo = fixture("photo.jpg");  // 64x48

    // ---- faces
    auto &det = FaceDetector::instance();
    std::printf("face detection: %s\n", det.available() ? det.cascadePath().c_str() : "not available (attention fallback)");
    if (det.available()) {
        auto faces = det.detect(face);
        test::check(faces.size() == 1, "one face found");
        if (!faces.empty())
            test::check(std::abs(faces[0].cx() - 0.76) < 0.06 && std::abs(faces[0].cy() - 0.5) < 0.1,
                        "face centre on the right side");
        test::check(det.detect(photo).empty(), "no face in a plain photo");
        test::check(det.detect("not an image").empty(), "garbage -> no faces, no crash");

        // a 150-wide strip: g_face keeps the face (x 305..455), the centre crop doesn't
        auto withFace = R(face, "w_150,h_300,c_fill,g_face");
        auto centre = R(face, "w_150,h_300,c_fill");
        test::check(dims(withFace) == std::make_pair(150, 300), "g_face result size");
        test::check(px(withFace, 75, 125)[1] < 190 && px(centre, 75, 125)[1] > 200,
                    "g_face crop shows the face, the centre crop shows background");
        // c_thumb,g_face zooms in: mostly face
        // the same face, small in a big picture (padded, not scaled): room to zoom in
        auto wide = vipspp::Image::load(face)
                        .resize(512, 420, {.fit = vipspp::Fit::Contain, .withoutEnlargement = true, .background = {227, 210, 178, 255}})
                        .jpeg({.quality = 90})
                        .toBuffer();
        auto thumb = R(wide, "w_100,h_100,c_thumb,g_face");
        test::check(det.detect(wide).size() == 1, "face found in the padded picture");
        auto g = vipspp::analysisPixels(thumb, 100);
        double mean = 0;
        for (auto v : g.pixels) mean += v;
        mean /= g.pixels.size();
        auto c2 = vipspp::analysisPixels(R(wide, "w_100,h_100,c_fill"), 100);
        double meanPlain = 0;
        for (auto v : c2.pixels) meanPlain += v;
        meanPlain /= c2.pixels.size();
        test::check(dims(thumb) == std::make_pair(100, 100) && mean + 8 < meanPlain,
                    "c_thumb,g_face zooms in on the face (darker features fill the result)");
        RenderStats st;
        render(face, T("w_50,h_50,c_fill,g_faces"), vipspp::Format::Png, 2500, &st);
        test::check(st.faceDetection && st.facesFound == 1, "g_faces runs the detector");
    }
    test::check(dims(R(photo, "w_30,h_30,c_fill,g_face")) == std::make_pair(30, 30), "g_face without a face: still a crop");
    test::check(dims(R(face, "w_100,h_100,c_fill,g_north_west")) == std::make_pair(100, 100), "corner gravity");
    test::check(dims(R(face, "w_100,h_100,c_fill,g_auto")) == std::make_pair(100, 100), "g_auto");

    // ---- c_crop / c_pad
    auto cut = R(face, "c_crop,w_100,h_80,g_north_west");
    test::check(dims(cut) == std::make_pair(100, 80) && px(cut, 50, 40)[1] > 190, "c_crop cuts without scaling");
    auto pad = R(face, "c_pad,w_200,h_200,b_ff0000");
    test::check(dims(pad) == std::make_pair(200, 200) && px(pad, 100, 5)[0] > 240 && px(pad, 100, 5)[1] < 20,
                "c_pad fills with b_");
    test::check(dims(R(face, "c_pad,w_200")) == std::make_pair(200, 120), "c_pad with one side = fit");

    // ---- rounding, border, background
    auto round = R(photo, "w_48,h_48,c_fill,r_max");
    test::check(vipspp::metadata(round).hasAlpha && px(round, 0, 0)[3] == 0 && px(round, 24, 24)[3] == 255, "r_max: circle");
    auto rj = R(photo, "w_48,h_48,c_fill,r_max,b_00ff00", vipspp::Format::Jpeg);
    test::check(px(rj, 1, 1)[1] > 200 && px(rj, 1, 1)[0] < 60, "JPEG corners take b_");
    auto ring = R(photo, "w_40,h_40,c_fill,r_max,bo_4_ff0000");
    test::check(dims(ring) == std::make_pair(48, 48) && px(ring, 24, 1)[0] > 200 && px(ring, 0, 0)[3] == 0, "bo_ ring around r_max");

    // ---- effects
    auto gray = R(photo, "e_grayscale,w_20");
    auto p = px(gray, 5, 5);
    test::check(p.size() <= 2 || (std::abs(p[0] - p[1]) < 2 && std::abs(p[1] - p[2]) < 2), "e_grayscale");
    test::check(dims(R(photo, "e_blur:400,w_32")) == std::make_pair(32, 24), "e_blur");

    // ---- limits
    bool limited = false;
    try {
        render(photo, T("w_100,bo_100_red"), vipspp::Format::Png, 250);
    } catch (const RenderLimitError &) {
        limited = true;
    }
    test::check(limited, "border can't push past the max dimension");

    // ---- initials
    test::check(initialsOf("Araham Abeddin") == "AA", "initials of two words");
    test::check(initialsOf("jo") == "J", "one word -> one letter, upper-case");
    test::check(initialsOf("  maria de la cruz ") == "MC", "first and last word");
    test::check(initialsOf("ana_maria-lopez") == "AL", "_ and - split words");
    test::check(initialsOf("अरहम खान") == "अख", "UTF-8 letters");
    test::check(initialsOf("__") == "?", "no letters -> ?");
    test::check(colorFor("Araham") == colorFor("araham") && !(colorFor("Araham") == colorFor("Someone Else")),
                "colour per name is stable (case-insensitive)");
    auto av = renderInitials("Araham Abeddin", T("w_64,r_max"), vipspp::Format::Png, 2500);
    test::check(dims(av) == std::make_pair(64, 64) && px(av, 0, 0)[3] == 0, "initials avatar, round");
    auto avDefault = renderInitials("x", Transform{}, vipspp::Format::Webp, 2500);
    test::check(dims(avDefault) == std::make_pair(128, 128), "initials default size 128");
    auto custom = renderInitials("x", T("w_32,b_000000,co_ffffff"), vipspp::Format::Png, 2500);
    test::check(px(custom, 1, 1)[0] < 10, "b_ sets the initials background");

    // ---- placeholder
    auto lqip = placeholderDataUri(face);
    test::check(lqip.rfind("data:image/webp;base64,", 0) == 0 && lqip.size() < 1200, "placeholder data URI is tiny");

    return test::report();
}
