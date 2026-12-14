// Stage 10b: animated GIF / WebP and PDF pages - upload probing, GIF metadata stripping and rendering
// (frames + delays kept, pg_ picks a frame / page, dn_ sets the PDF density, limits refuse).
#include <vips/vips8>
#include <vipspp/vipspp.hpp>

#include <functional>

#include "check.hpp"
#include "image/image_info.hpp"
#include "image/media.hpp"
#include "image/render.hpp"
#include "image/strip_metadata.hpp"

using namespace imagepp::image;

static std::string fixture(const char *name) { return test::readFile(std::string(IMAGEPP_FIXTURES) + "/" + name); }
static Transform T(const char *text) { return parseTransform(text, 2500); }
static vipspp::Info meta(const std::string &b) {
    vipspp::LoadOptions o;
    o.allowPdf = true;
    return vipspp::metadata(b, o);
}
// colour of frame `n` (0-based) at its centre
static std::vector<double> frameColour(const std::string &b, int n) {
    auto img = n == 0 ? vips::VImage::new_from_buffer(b.data(), b.size(), "")
                      : vips::VImage::new_from_buffer(b.data(), b.size(), "", vips::VImage::option()->set("page", n));
    return img.getpoint(img.width() / 2, img.height() / 2);
}
static bool near(const std::vector<double> &p, int r, int g, int b, int tol = 40) {
    return std::abs(p[0] - r) < tol && std::abs(p[1] - g) < tol && std::abs(p[2] - b) < tol;
}
template <class E, class F> static bool throws(F f) {
    try {
        f();
    } catch (const E &) {
        return true;
    } catch (...) {
        return false;
    }
    return false;
}
static int statusOf(const std::function<void()> &f) {
    try {
        f();
    } catch (const MediaError &e) {
        return e.status();
    }
    return 0;
}

int main() {
    setMediaOptions({});  // defaults: PDF off
    const std::string gif = fixture("anim.gif");    // 48x32, 4 frames red/green/blue/white, 100..400 ms
    const std::string webp = fixture("anim.webp");  // same as animated WebP
    const std::string pdf = fixture("pages.pdf");   // page 1 300x200 red, page 2 200x300 blue (points)
    const std::string still = fixture("photo.gif"); // a one-frame GIF
    const std::vector<int> delays{100, 200, 300, 400};

    // ---- probe
    {
        auto info = *detect(gif);
        auto m = probeUpload(gif, info);
        test::check(m.pages == 4 && m.durationMs == 1000 && m.loop == 0, "gif probe: 4 frames, 1000 ms, loop forever");
        auto wi = *detect(webp);
        auto wm = probeUpload(webp, wi);
        test::check(wm.pages == 4 && wm.durationMs == 1000, "webp probe: 4 frames, 1000 ms");
        auto si = *detect(still);
        test::check(probeUpload(still, si).pages == 1, "static gif: one frame");
        auto pi = *detect(pdf);
        test::check(statusOf([&] { probeUpload(pdf, pi); }) == 415, "PDF switched off -> 415");
        test::check(mediaOf(pdf).pages == 1, "mediaOf never throws (PDF off)");

        setMediaOptions({.maxFrames = 3});
        auto i2 = *detect(gif);
        test::check(statusOf([&] { probeUpload(gif, i2); }) == 422, "too many frames -> 422");
        setMediaOptions({.maxAnimationPixels = 48 * 32 * 3});
        test::check(statusOf([&] { probeUpload(gif, i2); }) == 422, "too many pixels across frames -> 422");
        setMediaOptions({.allowPdf = true, .maxPdfPages = 1});
        auto i3 = *detect(pdf);
        test::check(statusOf([&] { probeUpload(pdf, i3); }) == 422, "too many PDF pages -> 422");
        setMediaOptions({.allowPdf = true});
        auto i4 = *detect(pdf);
        auto pm = probeUpload(pdf, i4);
        test::check(pm.pages == 2 && i4.width == 300 && i4.height == 200, "PDF on: 2 pages, page 1 300x200 points");
        auto junk = std::string("%PDF-1.4\nnot really a pdf");
        auto ji = *detect(junk);
        test::check(statusOf([&] { probeUpload(junk, ji); }) == 422, "broken PDF -> 422");
        setMediaOptions({});
    }

    // ---- GIF metadata stripping keeps the animation
    {
        // a comment extension and an unknown application extension, put after the header + palette
        auto m = meta(gif);
        std::string withJunk = gif;
        std::size_t afterPalette = 13 + ((gif[10] & 0x80) ? 3 * (1 << ((gif[10] & 7) + 1)) : 0);
        std::string comment = std::string("\x21\xFE\x08", 3) + "secret!!" + std::string(1, '\0');
        std::string app = std::string("\x21\xFF\x0B", 3) + "XMP DataXMP" + std::string("\x04", 1) + "gps!" + std::string(1, '\0');
        withJunk.insert(afterPalette, comment + app);
        test::check(meta(withJunk).pages == 4, "the junk gif still loads");
        auto r = stripMetadata(withJunk, "gif");
        test::check(r.ok && r.removed >= comment.size() + app.size(), "comment + XMP application block removed");
        test::check(r.bytes.find("secret!!") == std::string::npos && r.bytes.find("gps!") == std::string::npos, "no trace left");
        auto after = meta(r.bytes);
        test::check(after.pages == 4 && after.delays == delays && after.loop == m.loop, "frames, delays and loop kept");
        test::check(r.bytes.find("NETSCAPE2.0") != std::string::npos, "the loop block (NETSCAPE2.0) kept");
        test::check(!stripMetadata("GIF89a", "gif").ok, "truncated gif not ok");
    }

    // ---- render: animations stay animated
    {
        auto small = render(gif, T("w_24"), vipspp::Format::Gif, 2500);
        auto sm = meta(small);
        test::check(sm.pages == 4 && sm.width == 24 && sm.height == 16, "resized gif: 4 frames, 24x16");
        test::check(sm.delays == delays, "resized gif: delays kept");
        test::check(near(frameColour(small, 0), 220, 20, 30) && near(frameColour(small, 2), 30, 40, 220), "frames stay in order");

        auto fx = render(gif, T("e_grayscale"), vipspp::Format::Gif, 2500);
        auto fm = meta(fx);
        test::check(fm.pages == 4 && fm.delays == delays, "effect: frames + delays kept");
        auto g = frameColour(fx, 1);
        test::check(std::abs(g[0] - g[1]) < 6 && std::abs(g[1] - g[2]) < 6, "effect applied to frame 2 too");

        auto toWebp = render(gif, Transform{}, vipspp::Format::Webp, 2500);
        auto wm = meta(toWebp);
        test::check(wm.format == "webp" && wm.pages == 4 && wm.delays == delays, "gif -> animated webp");
        auto toGif = render(webp, T("w_24"), vipspp::Format::Gif, 2500);
        auto gm = meta(toGif);
        test::check(gm.format == "gif" && gm.pages == 4 && gm.delays == delays, "webp -> animated gif");

        auto first = render(gif, Transform{}, vipspp::Format::Png, 2500);
        auto fi = meta(first);
        test::check(fi.pages == 1 && fi.width == 48 && near(frameColour(first, 0), 220, 20, 30), "png output: the first frame");
        auto third = render(gif, T("pg_3"), vipspp::Format::Png, 2500);
        test::check(near(frameColour(third, 0), 30, 40, 220), "pg_3: the blue frame");
        auto thirdGif = render(webp, T("pg_2"), vipspp::Format::Gif, 2500);
        test::check(meta(thirdGif).pages == 1 && near(frameColour(thirdGif, 0), 20, 200, 40), "pg_2 as gif: one green frame");
        test::check(throws<RenderLimitError>([&] { render(gif, T("pg_5"), vipspp::Format::Png, 2500); }), "pg_ beyond the frames -> refused");
        test::check(throws<RenderLimitError>([&] { render(gif, T("fl_animated"), vipspp::Format::Png, 2500); }) ||
                        throws<std::exception>([&] { render(gif, T("fl_animated"), vipspp::Format::Png, 2500); }),
                    "fl_animated with png output -> refused");
        test::check(throws<RenderLimitError>([&] { render(gif, T("b_blurred,w_60,h_60,c_pad"), vipspp::Format::Gif, 2500); }),
                    "b_blurred on an animation -> refused");

        // watermark (layer) on every frame
        const std::string logo = fixture("logo.png");
        LayerImages li{{"logo", logo}};
        auto scene = render(gif, T("w_200"), vipspp::Format::Gif, 2500);  // 200x133, 4 frames
        auto wmk = render(scene, T("l_logo,g_north_west"), vipspp::Format::Gif, 2500, nullptr, &li);
        auto wmm = meta(wmk);
        test::check(wmm.pages == 4 && wmm.delays == delays && wmm.width == 200, "watermark: frames + delays kept");
        bool everyFrame = true;
        for (int n = 0; n < 4; n++) {
            auto img = vips::VImage::new_from_buffer(wmk.data(), wmk.size(), "", vips::VImage::option()->set("page", n));
            auto p = img.getpoint(40, 20);
            if (!(p[0] > 170 && p[1] < 90 && p[2] < 90)) everyFrame = false;
        }
        test::check(everyFrame, "the logo is on every frame");
        // resize + a resized layer in one render (the layer is composited once per frame)
        auto big = render(gif, T("w_480"), vipspp::Format::Gif, 2500);
        auto one = render(big, T("w_360,f_gif/l_logo,g_south_east,w_0.3,x_10,y_10"), vipspp::Format::Gif, 2500, nullptr, &li);
        test::check(meta(one).pages == 4 && meta(one).width == 360 && meta(one).delays == delays, "resize + resized layer: every frame");

        // limits on the output
        setMediaOptions({.maxAnimationPixels = 24 * 16 * 4 - 1});
        test::check(throws<RenderLimitError>([&] { render(gif, T("w_24"), vipspp::Format::Gif, 2500); }), "animation pixel limit -> refused");
        setMediaOptions({.maxFrames = 3});
        test::check(throws<RenderLimitError>([&] { render(gif, T("w_24"), vipspp::Format::Gif, 2500); }), "frame limit -> refused");
        test::check(meta(render(gif, T("pg_4"), vipspp::Format::Png, 2500)).width == 48, "one frame is still fine under a frame limit");
        setMediaOptions({});

        // a static gif
        auto st = render(still, T("w_32"), vipspp::Format::Gif, 2500);
        test::check(meta(st).pages == 1 && meta(st).width == 32, "static gif renders to a static gif");
        test::check(meta(render(still, Transform{}, vipspp::Format::Jpeg, 2500)).format == "jpeg", "static gif -> jpeg");
    }

    // ---- auto format
    {
        test::check(pickAutoFormat("image/webp,*/*", "gif", true) == "webp", "f_auto animated + webp accepted -> webp");
        test::check(pickAutoFormat("image/png,*/*", "gif", true) == "gif", "f_auto animated, no webp -> gif");
        test::check(pickAutoFormat("*/*", "pdf") == "png", "f_auto pdf, nothing special -> png");
    }

    // ---- PDF
    {
        test::check(throws<std::exception>([&] { render(pdf, Transform{}, vipspp::Format::Png, 2500); }), "PDF off: render refused");
        setMediaOptions({.allowPdf = true});
        auto p1 = render(pdf, Transform{}, vipspp::Format::Png, 2500);
        auto m1 = meta(p1);
        test::check(m1.width == 625 && m1.height == 417 && near(frameColour(p1, 0), 255, 0, 0, 30),
                    "page 1 at the default 150 dpi: 625x417, red (" + std::to_string(m1.width) + "x" + std::to_string(m1.height) + ")");
        auto p2 = render(pdf, T("pg_2,dn_72"), vipspp::Format::Png, 2500);
        auto m2 = meta(p2);
        test::check(m2.width == 200 && m2.height == 300 && near(frameColour(p2, 0), 0, 0, 255, 30), "pg_2,dn_72: 200x300, blue");
        auto p2h = render(pdf, T("pg_2,dn_144"), vipspp::Format::Png, 2500);
        test::check(meta(p2h).width == 400 && meta(p2h).height == 600, "pg_2,dn_144: 400x600");
        auto thumb = render(pdf, T("pg_2,w_100"), vipspp::Format::Jpeg, 2500);
        test::check(meta(thumb).width == 100 && meta(thumb).height == 150, "pg_2,w_100 jpeg: 100x150");
        test::check(throws<RenderLimitError>([&] { render(pdf, T("pg_3"), vipspp::Format::Png, 2500); }), "pg_3 of 2 -> refused");
        setMediaOptions({.allowPdf = true, .maxPdfPixels = 100000});
        test::check(throws<RenderLimitError>([&] { render(pdf, T("dn_600"), vipspp::Format::Png, 2500); }), "page pixels at dn_ over the limit -> refused");
        setMediaOptions({});
        test::check(throws<std::exception>([&] { render(pdf, T("pg_2"), vipspp::Format::Png, 2500); }), "PDF switched back off: refused");
    }
    test::check(throws<RenderLimitError>([&] { render(gif, T("dn_150"), vipspp::Format::Png, 2500); }), "dn_ on a gif -> refused");

    return test::report();
}
