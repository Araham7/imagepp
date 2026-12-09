// stripMetadata: private metadata out, pixels / ICC / orientation kept, every fixture still decodes,
// truncated and corrupted files never crash.
#include <vipspp/vipspp.hpp>

#include "check.hpp"
#include "image/image_info.hpp"
#include "image/strip_metadata.hpp"

using namespace imagepp;

static std::string fixture(const char *name) { return test::readFile(std::string(IMAGEPP_FIXTURES) + "/" + name); }
static std::size_t count(const std::string &h, const std::string &n) {
    std::size_t c = 0;
    for (auto p = h.find(n); p != std::string::npos; p = h.find(n, p + 1)) c++;
    return c;
}
// decode + orient + PNG: equal strings = equal pixels as displayed
static std::string pixels(const std::string &bytes) { return vipspp::Image::load(bytes).png().toBuffer(); }

int main() {
    vipspp::configure({});
    struct Case {
        const char *file, *format, *icc;
    } cases[] = {{"gps.jpg", "jpeg", "ICC_PROFILE"}, {"gps.png", "png", "iCCP"}, {"gps.webp", "webp", "ICCP"}};

    for (const auto &c : cases) {
        std::string in = fixture(c.file);
        std::string name = c.file;
        test::check(count(in, "SECRET") > 0, name + ": fixture really has private data");
        auto r = image::stripMetadata(in, c.format);
        test::check(r.ok, name + ": stripped");
        test::check(count(r.bytes, "SECRET") == 0, name + ": no camera model / XMP / comment text left");
        test::check(count(r.bytes, "PrivacyCam") == 0, name + ": no camera make left");
        test::check(r.orientation == 6, name + ": orientation 6 found");
        test::check(r.removed > 0 && r.bytes.size() < in.size(), name + ": smaller");
        test::check(count(r.bytes, c.icc) == 1, name + ": ICC profile kept");
        auto info = image::detect(r.bytes);
        test::check(info && info->name == c.format && info->width == 60 && info->height == 40, name + ": still a valid " + c.format);
        auto meta = vipspp::metadata(r.bytes);
        test::check(meta.orientation == 6 && meta.width == 40 && meta.height == 60, name + ": orientation kept (shown portrait)");
        test::check(pixels(r.bytes) == pixels(in), name + ": pixels identical (no re-encode)");
        auto again = image::stripMetadata(r.bytes, c.format);
        test::check(again.ok && again.bytes == r.bytes, name + ": stripping twice changes nothing");

        // never crash on broken input: every truncation, and some flipped bytes
        bool survived = true;
        for (std::size_t len = 0; len < in.size(); len += 7) {
            auto t = image::stripMetadata(std::string_view(in).substr(0, len), c.format);
            survived = survived && (!t.ok || t.bytes.size() <= len + 64);
        }
        for (std::size_t i = 0; i < in.size(); i += 13) {
            std::string bad = in;
            bad[i] = static_cast<char>(bad[i] ^ 0x5a);
            (void)image::stripMetadata(bad, c.format);
        }
        test::check(survived, name + ": truncated / corrupted inputs handled");
    }

    // files without metadata: unchanged pixels, nothing (or almost nothing) removed
    for (const char *f : {"photo.jpg", "progressive.jpg", "photo.png", "lossy.webp", "lossless.webp", "alpha.webp"}) {
        std::string in = fixture(f);
        auto info = image::detect(in);
        auto r = image::stripMetadata(in, info->name);
        test::check(r.ok && r.orientation == 1, std::string(f) + ": parsed");
        test::check(pixels(r.bytes) == pixels(in), std::string(f) + ": pixels identical");
    }

    // orientation reader
    test::check(image::exifOrientation("") == 1 && image::exifOrientation("garbage!") == 1, "orientation: junk -> 1");
    test::check(!image::stripMetadata("not an image", "jpeg").ok && !image::stripMetadata("", "png").ok &&
                    !image::stripMetadata("RIFF", "webp").ok && !image::stripMetadata("x", "gif").ok,
                "not parseable -> ok=false");
    return test::report();
}
