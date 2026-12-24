// Stage 10d: AI module. The parts without models always run; with IMAGEPP_MODELS=<dir>
// (tools/fetch-models.sh) the model parts run too (CI sets it).
#include <vipspp/vipspp.hpp>

#include <cmath>
#include <cstdlib>
#include <string>

#include "ai/ai.hpp"
#include "check.hpp"
#include "image/media.hpp"
#include "image/render.hpp"
#include "image/transform.hpp"
#include "images/analysis.hpp"

using namespace imagepp;
using test::check;

namespace {
std::string fixture(const std::string &name) { return test::readFile(std::string(IMAGEPP_FIXTURES) + "/" + name); }

std::string png(const std::string &bytes) { return images::analysisInput(bytes); }

// mean grey value over a box (fractions of the picture)
double meanOf(const std::string &bytes, double x0, double y0, double x1, double y1) {
    auto g = vipspp::analysisPixels(bytes, 4096);
    int l = int(x0 * g.width), t = int(y0 * g.height), r = int(x1 * g.width), btm = int(y1 * g.height);
    double sum = 0;
    int n = 0;
    for (int y = t; y < btm; y++)
        for (int x = l; x < r; x++) sum += g.pixels[std::size_t(y) * g.width + x], n++;
    return n ? sum / n : -1;
}
// spread of the grey values (contrast)
double spreadOf(const std::string &bytes) {
    auto g = vipspp::analysisPixels(bytes, 1024);
    double m = 0, q = 0;
    for (auto p : g.pixels) m += p;
    m /= g.pixels.size();
    for (auto p : g.pixels) q += (p - m) * (p - m);
    return std::sqrt(q / g.pixels.size());
}
}  // namespace

int main() {
    image::setMediaOptions({});

    // ---- tag names
    check(ai::tagFromName("Egyptian cat") == "egyptian-cat", "tag from a name");
    check(ai::tagFromName("jack-o'-lantern") == "jack-o-lantern" && ai::tagFromName("carpenter's kit") == "carpenters-kit",
          "apostrophes dropped");
    check(ai::tagFromName("  T-shirt, tee ") == "t-shirt-tee", "spaces and commas become one dash");

    // ---- transform: the new effects
    {
        auto t = image::parseTransform("e_improve", 2500);
        check(t.effects.size() == 1 && t.effects[0].name == "improve" && t.effects[0].value == 70 && t.effects[0].isAi(),
              "e_improve default 70");
        check(image::parseTransform("e_improve:30", 2500).canonical() == "e_improve:30", "e_improve:30 canonical");
        auto b = image::parseTransform("w_300,e_background_removal", 2500);
        check(b.removesBackground() && b.canonical().find("e_background_removal") != std::string::npos, "e_background_removal");
        bool bad = false;
        try {
            image::parseTransform("e_improve:0", 2500);
        } catch (const image::TransformError &) {
            bad = true;
        }
        check(bad, "e_improve:0 refused");
        check(image::formatBasis("jpeg", b) == "png" && image::formatBasis("webp", b) == "webp" &&
                  image::formatBasis("jpeg", t) == "jpeg",
              "a transparent result starts from PNG for JPEG originals");
    }

    // ---- analysis JSON / decisions
    {
        images::AnalysisOptions o{.reviewScore = 0.4, .rejectScore = 0.85};
        check(images::decisionFor(o, 0.1) == "approved" && images::decisionFor(o, 0.4) == "pending" &&
                  images::decisionFor(o, 0.9) == "rejected",
              "score -> decision");
        images::AnalysisResult a;
        a.version = 2;
        a.at = 100;
        a.tagged = true;
        a.tags = {{"cat", 0.9}};
        auto s1 = images::mergeAnalysis("", a, {"cat"});
        images::AnalysisResult b;
        b.version = 2;
        b.at = 200;
        b.read = true;
        b.text.text = "hello";
        b.text.words = 1;
        auto s2 = images::mergeAnalysis(s1, b, {});
        auto j = express::parseJson(s2);
        check(j["tags"][0]["tag"].asString() == "cat" && j["text"]["text"].asString() == "hello" && j["at"].asInt() == 200 &&
                  j["addedTags"][0].asString() == "cat",
              "a later partial result keeps the earlier parts");
        images::AnalysisResult c;
        c.version = 3;
        c.read = true;
        auto j3 = express::parseJson(images::mergeAnalysis(s2, c, {}));
        check(!j3.isMember("tags") && j3["version"].asInt() == 3, "another version starts over");
    }

    auto a = ai::availability();
#ifndef IMAGEPP_HAVE_AI
    check(!a.built && !a.missing.empty(), "built without AI: nothing available");
    return test::report();
#else
    check(a.built && a.enhance && a.objectRemoval, "built with AI: enhance + object removal need no model");

    // ---- e_improve (no model)
    {
        std::string cat = png(fixture("cat.jpg"));
        std::string out = ai::improve(cat, 70);
        auto img = vipspp::Image::load(out);
        check(img.width() == 451 && img.height() == 300, "improve keeps the size");
        check(out != cat, "improve changes the picture");
        // a dull, dim picture gets brighter / more contrast
        auto dim = vipspp::Image::load(cat).brightness(-35).contrast(-50).png({}).toBuffer();
        check(spreadOf(ai::improve(dim, 100)) > spreadOf(dim) * 1.15, "improve gives a flat picture more contrast");
        // through the URL pipeline
        auto t = image::parseTransform("w_200,e_improve", 2500);
        auto r = image::render(fixture("cat.jpg"), t, vipspp::Format::Jpeg, 2500);
        check(vipspp::metadata(r).width == 200, "render with e_improve");
    }

    // ---- object removal (no model)
    {
        std::string spot = png(fixture("spot.jpg"));  // 320x240 wall, dark spot at the centre (r 22)
        double before = meanOf(spot, 0.45, 0.45, 0.55, 0.55);
        std::string out = ai::removeObjects(spot, std::vector<ai::Box>{{0.4, 0.37, 0.2, 0.27}});
        double after = meanOf(out, 0.45, 0.45, 0.55, 0.55);
        check(before < 60 && after > 120, "the spot is filled from the wall around it");
        bool empty = false, huge = false, outside = false;
        try {
            ai::removeObjects(spot, std::vector<ai::Box>{});
        } catch (const ai::InputError &) {
            empty = true;
        }
        try {
            ai::removeObjects(spot, std::vector<ai::Box>{{0, 0, 0.9, 0.9}});
        } catch (const ai::InputError &) {
            huge = true;
        }
        try {
            ai::removeObjects(spot, std::vector<ai::Box>{{0.5, 0.5, 0.8, 0.1}});
        } catch (const ai::InputError &) {
            outside = true;
        }
        check(empty && huge && outside, "no boxes / over 40% / outside the picture refused");
        auto mask = vipspp::Image::create(32, 24, {0, 0, 0, 255});
        bool emptyMask = false;
        try {
            ai::removeObjects(spot, mask.png({}).toBuffer());
        } catch (const ai::InputError &) {
            emptyMask = true;
        }
        check(emptyMask, "an all-black mask removes nothing: refused");
    }

    const char *dir = std::getenv("IMAGEPP_MODELS");
    if (!dir || !*dir) {
        std::printf("(IMAGEPP_MODELS not set: model tests skipped)\n");
        ai::configure({.modelsDir = "/nonexistent"});
        auto none = ai::availability();
        check(!none.tagging && !none.moderation && !none.backgroundRemoval, "no models dir: model features unavailable");
        bool threw = false;
        try {
            ai::tagImage(png(fixture("cat.jpg")));
        } catch (const ai::Unavailable &) {
            threw = true;
        }
        check(threw, "tagging without the model throws Unavailable");
        bool r501 = false;
        try {
            image::render(fixture("cat.jpg"), image::parseTransform("e_background_removal", 2500), vipspp::Format::Png, 2500);
        } catch (const image::FeatureUnavailable &) {
            r501 = true;
        }
        check(r501, "render: e_background_removal without the model is FeatureUnavailable (501)");
        return test::report();
    }
    ai::configure({.modelsDir = dir});
    a = ai::availability();
    check(a.tagging && a.backgroundRemoval && a.moderation && a.ocr && a.missing.empty(), "every model found");

    {
        auto tags = ai::tagImage(png(fixture("cat.jpg")));
        bool cat = false, animal = false;
        for (const auto &t : tags) cat |= t.tag == "cat" && t.score > 0.9, animal |= t.tag == "animal";
        check(cat && animal && tags.size() <= 8, "the cat is tagged cat + animal");
        auto coffee = ai::tagImage(png(fixture("coffee.jpg")));
        bool espresso = false;
        for (const auto &t : coffee) espresso |= t.tag == "espresso" || t.tag == "drink";
        check(espresso, "the coffee is tagged espresso / drink");
        check(ai::tagImage(png(fixture("cat.jpg")), 0.3, 2).size() == 2, "limit");
    }
    {
        auto r = ai::readText(png(fixture("sign.png")));
        check(r.text.find("Grand Opening Sale") != std::string::npos && r.text.find('\n') != std::string::npos && r.words >= 6,
              "OCR reads the sign, line by line");
        check(ai::readText(png(fixture("cat.jpg"))).words == 0, "no words in the cat photo");
    }
    {
        double s = ai::nsfwScore(png(fixture("cat.jpg")));
        check(s >= 0 && s < 0.05, "the cat is safe");
    }
    {
        std::string cut = ai::removeBackground(png(fixture("cat.jpg")));
        auto img = vipspp::Image::load(cut);
        check(img.width() == 451 && vipspp::metadata(cut).hasAlpha, "background removal: RGBA, same size");
        auto t = image::parseTransform("w_120,e_background_removal", 2500);
        auto r = image::render(fixture("cat.jpg"), t, vipspp::Format::Png, 2500);
        check(vipspp::metadata(r).width == 120 && vipspp::metadata(r).hasAlpha, "render with e_background_removal keeps alpha");
        bool anim = false;
        try {
            image::render(fixture("anim.gif"), t, vipspp::Format::Gif, 2500);
        } catch (const image::RenderLimitError &) {
            anim = true;
        }
        check(anim, "AI effects refuse animations");
    }
    return test::report();
#endif
}
