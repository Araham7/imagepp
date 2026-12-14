// Magic-byte detection + header sizes. Fixtures in tests/fixtures were made with Pillow.
#include "check.hpp"
#include "image/image_info.hpp"

using imagepp::image::detect;
using imagepp::image::Format;

static std::string fixture(const std::string &name) { return test::readFile(std::string(IMAGEPP_FIXTURES) + "/" + name); }

static void expect(const std::string &file, Format f, const char *ext, const char *mime, int w, int h) {
    auto bytes = fixture(file);
    test::check(!bytes.empty(), file + ": fixture readable");
    auto info = detect(bytes);
    test::check(info.has_value(), file + ": detected");
    if (!info) return;
    test::check(info->format == f, file + ": format");
    test::check(info->ext == ext, file + ": ext " + info->ext);
    test::check(info->mime == mime, file + ": mime " + info->mime);
    test::check(info->width == w && info->height == h,
                file + ": size " + std::to_string(info->width) + "x" + std::to_string(info->height));
}

int main() {
    expect("photo.jpg", Format::Jpeg, "jpg", "image/jpeg", 64, 48);
    expect("progressive.jpg", Format::Jpeg, "jpg", "image/jpeg", 64, 48);
    expect("photo.png", Format::Png, "png", "image/png", 64, 48);
    expect("lossy.webp", Format::Webp, "webp", "image/webp", 64, 48);
    expect("lossless.webp", Format::Webp, "webp", "image/webp", 64, 48);
    expect("alpha.webp", Format::Webp, "webp", "image/webp", 33, 17);  // VP8X (extended) header

    {
        auto g = detect(fixture("photo.gif"));
        test::check(g && g->format == Format::Gif && g->mime == "image/gif" && g->width > 0 && g->height > 0, "gif detected (Stage 10b)");
        auto a = detect(fixture("anim.gif"));
        test::check(a && a->name == "gif" && a->width == 48 && a->height == 32, "animated gif: logical screen size");
        auto pdf = detect(fixture("pages.pdf"));
        test::check(pdf && pdf->format == Format::Pdf && pdf->mime == "application/pdf" && pdf->width == 0, "pdf detected, size unknown here");
        test::check(!detect("%PDF"), "too short for a pdf");
        test::check(!detect(std::string("GIF89a\0\0\0\0\0\0\0", 13)), "gif with 0x0 size rejected");
    }
    test::check(!detect(fixture("fake.jpg")), "text with a .jpg name is rejected");
    test::check(!detect(""), "empty input rejected");
    test::check(!detect(fixture("photo.png").substr(0, 20)), "truncated png rejected");
    test::check(!detect(std::string("\xFF\xD8\xFF", 3)), "jpeg magic alone (no size) rejected");
    test::check(!detect(fixture("photo.jpg").substr(0, 40)), "jpeg cut before its size rejected");

    // a PNG header claiming 0x0 is not an image we can use
    std::string zero = fixture("photo.png");
    for (int i = 16; i < 24; i++) zero[i] = 0;
    test::check(!detect(zero), "png with 0x0 size rejected");

    return test::report();
}
