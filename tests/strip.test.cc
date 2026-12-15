// stripMetadata: private metadata out, pixels / ICC / orientation kept, every fixture still decodes,
// truncated and corrupted files never crash.
#include <vipspp/vipspp.hpp>

#include "check.hpp"
#include "image/image_info.hpp"
#include "image/clean_original.hpp"
#include "image/pdf_clean.hpp"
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
    // ---- PDFs (0.12.0): document info, XMP, scripts, attachments out; pages unchanged
    {
        vipspp::configure({.allowPdf = true});
        std::string in = fixture("private.pdf");
        for (const char *secret : {"Secret Author", "SecretCreator", "SecretProducer", "Secret Title", "xmpmeta",
                                   "secret-script", "secret attachment", "/JavaScript", "/EmbeddedFile", "/OpenAction"})
            test::check(count(in, secret) > 0, std::string("private.pdf really has: ") + secret);
        auto info = image::detect(in);
        test::check(info && info->format == image::Format::Pdf, "private.pdf detected as PDF");
        auto c = image::cleanOriginal(in, *info);
        test::check(c.method == "pdf-cleaned" && c.removed >= 8, "PDF cleaned (" + std::to_string(c.removed) + " entries removed)");
        for (const char *secret : {"Secret Author", "SecretCreator", "SecretProducer", "Secret Title", "xmpmeta",
                                   "secret-script", "secret attachment", "/JavaScript", "/EmbeddedFile", "/OpenAction",
                                   "/FileAttachment", "/Metadata", "/AA"})
            test::check(count(c.bytes, secret) == 0, std::string("cleaned PDF has no ") + secret);
        test::check(c.bytes.compare(0, 5, "%PDF-") == 0, "still a PDF");
        auto before = vipspp::metadata(in, {.allowPdf = true}), after = vipspp::metadata(c.bytes, {.allowPdf = true});
        test::check(after.pages == 2 && after.pages == before.pages && after.width == before.width && after.height == before.height,
                    "same pages and page size");
        auto page = [](const std::string &b, int p, int l, int t, int w, int h) {
            return vipspp::Image::load(b, {.page = p, .allowPdf = true}).crop(l, t, w, h).png().toBuffer();
        };
        test::check(page(c.bytes, 1, 0, 0, 200, 300) == page(in, 1, 0, 0, 200, 300), "page 2 renders pixel-identical");
        // page 1: identical except the removed attachment's paper-clip icon (bottom left, 10..30 pt)
        test::check(page(c.bytes, 0, 40, 0, 260, 200) == page(in, 0, 40, 0, 260, 200) &&
                        page(c.bytes, 0, 0, 0, 40, 160) == page(in, 0, 0, 0, 40, 160),
                    "page 1 renders pixel-identical outside the removed attachment icon");
        test::check(count(c.bytes, "/Link") == 1, "the link annotation itself is kept (only its script removed)");
        auto again = image::cleanPdf(c.bytes);
        test::check(again.removed == 0, "cleaning twice removes nothing more");
        // a plain PDF goes through too
        auto plain = image::cleanPdf(fixture("pages.pdf"));
        test::check(vipspp::metadata(plain.bytes, {.allowPdf = true}).pages == 2, "pages.pdf survives cleaning");
        // fail closed: garbage / truncated PDFs throw (the upload is refused)
        bool threw = false;
        try {
            image::cleanPdf("%PDF-1.4\nnot really a pdf");
        } catch (const std::runtime_error &) {
            threw = true;
        }
        test::check(threw, "broken PDF -> error, never stored uncleaned");
        bool survived = true;
        for (std::size_t len = 0; len < in.size(); len += 97) {
            try {
                image::cleanPdf(std::string_view(in).substr(0, len));
            } catch (const std::runtime_error &) {
            } catch (...) {
                survived = false;
            }
        }
        test::check(survived, "truncated PDFs only ever throw runtime_error");
    }

    return test::report();
}
