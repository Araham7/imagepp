#include "image/render.hpp"

#include <express/crypto.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <atomic>
#include <cstdint>
#include <thread>

#include "ai/ai.hpp"
#include "image/faces.hpp"
#include "image/media.hpp"

namespace imagepp::image {

namespace {

std::atomic<int> rendersRunning{0};
struct RenderTurn {
    RenderTurn() { rendersRunning.fetch_add(1); }
    ~RenderTurn() { rendersRunning.fetch_sub(1); }
    RenderTurn(const RenderTurn &) = delete;
    RenderTurn &operator=(const RenderTurn &) = delete;
};

vipspp::Color hexColor(const std::string &hex, vipspp::Color fallback) {
    if (hex.empty()) return fallback;
    auto c = vipspp::parseColor(hex);
    return c ? *c : fallback;
}

std::optional<vipspp::Position> positionOf(Gravity g) {
    switch (g) {
        case Gravity::North: return vipspp::Position::North;
        case Gravity::NorthEast: return vipspp::Position::NorthEast;
        case Gravity::East: return vipspp::Position::East;
        case Gravity::SouthEast: return vipspp::Position::SouthEast;
        case Gravity::South: return vipspp::Position::South;
        case Gravity::SouthWest: return vipspp::Position::SouthWest;
        case Gravity::West: return vipspp::Position::West;
        case Gravity::NorthWest: return vipspp::Position::NorthWest;
        case Gravity::Auto: return vipspp::Position::Attention;
        case Gravity::Center: return vipspp::Position::Centre;
        default: return std::nullopt;
    }
}

vipspp::Gravity layerGravity(Gravity g) {
    switch (g) {
        case Gravity::North: return vipspp::Gravity::North;
        case Gravity::NorthEast: return vipspp::Gravity::NorthEast;
        case Gravity::East: return vipspp::Gravity::East;
        case Gravity::SouthEast: return vipspp::Gravity::SouthEast;
        case Gravity::South: return vipspp::Gravity::South;
        case Gravity::SouthWest: return vipspp::Gravity::SouthWest;
        case Gravity::West: return vipspp::Gravity::West;
        case Gravity::NorthWest: return vipspp::Gravity::NorthWest;
        default: return vipspp::Gravity::Centre;
    }
}

int utf8Chars(const std::string &s) {
    int n = 0;
    for (unsigned char c : s) n += (c & 0xC0) != 0x80;
    return n;
}

// the text of a layer as a transparent image just big enough for it
vipspp::Image textImage(const Layer &l, int baseW, int baseH, int targetWidth) {
    vipspp::TextOptions o;
    o.font = l.font + (l.bold ? " bold" : "") + (l.italic ? " italic" : "");
    o.size = std::clamp(l.fontSize, 4, 1000);
    o.color = hexColor(l.color, {255, 255, 255, 255});
    o.shadow = l.shadow;
    o.shadowOffset = std::max(1, o.size / 16);
    o.outline = std::clamp(l.outlineWidth, 0, 20);
    o.outlineColor = hexColor(l.outlineColor, {0, 0, 0, 255});
    int pad = o.outline + (o.shadow ? o.shadowOffset + 8 : 0) + 4;
    // never draw (much) more than can be seen: the canvas is at most twice the picture
    int maxW = std::clamp(2 * baseW, 64, 16000), maxH = std::clamp(2 * baseH, 64, 16000);
    int cw, ch;
    if (targetWidth > 0) {
        cw = std::min(targetWidth + 2 * pad, maxW);
        ch = std::clamp(std::max(o.size * 2, baseH), 16, maxH);
        o.widthPercent = std::clamp(100.0 * (cw - 2 * pad) / cw, 1.0, 100.0);
    } else {
        cw = std::clamp(int(o.size * 0.9 * (utf8Chars(l.text) + 1)) + 2 * pad, 16, maxW);
        ch = std::clamp(o.size * 2 + 2 * pad, 16, maxH);
    }
    return vipspp::Image::create(cw, ch, {0, 0, 0, 0}).text(l.text, o).trim(1);
}

}  // namespace

void drawLayers(vipspp::Image &img, const std::vector<Layer> &layers, const LayerImages *images) {
    for (const auto &l : layers) {
        int W = img.width(), H = img.height();
        int target = 0;
        if (l.width) target = l.widthRelative ? std::max(1, int(std::lround(W * l.width / 1000.0))) : l.width;
        std::optional<vipspp::Image> top;
        if (l.kind == LayerKind::Text) {
            top = textImage(l, W, H, target);
        } else {
            const std::string *bytes = nullptr;
            if (images) {
                auto it = images->find(l.imageId);
                if (it != images->end()) bytes = &it->second;
            }
            if (!bytes) throw RenderLimitError("layer image " + l.imageId + " is not available");
            top = vipspp::Image::load(*bytes, baseLoadOptions());  // a PDF logo: its first page
            if (target) top->resize(target, 0);
            if (!l.color.empty()) {
                // recolour: every visible pixel becomes the colour, transparency kept
                vipspp::Color c = hexColor(l.color, {0, 0, 0, 255});
                c.a = 255;
                top->brightness(-100).negate().tint(c, 100);
            }
        }
        if (l.angle % 360 != 0) top->rotate(double(l.angle), vipspp::Color{0, 0, 0, 0});
        vipspp::OverlayOptions ov;
        ov.gravity = layerGravity(l.gravity);
        ov.x = l.xRelative ? int(std::lround(W * l.x / 1000.0)) : l.x;
        ov.y = l.yRelative ? int(std::lround(H * l.y / 1000.0)) : l.y;
        ov.opacity = l.opacity / 100.0;
        ov.blend = l.blend == "multiply" ? vipspp::BlendMode::Multiply
                   : l.blend == "screen" ? vipspp::BlendMode::Screen
                                         : vipspp::BlendMode::Over;
        if (l.tiled) {
            ov.tile = true;
            ov.tileSpacing = std::min(4096, std::max(top->width(), top->height()) / 2);
        }
        img.overlay(*top, ov);
    }
}

namespace {

double blurSigma(int strength) { return std::clamp(strength / 20.0, 0.3, 100.0); }

// one mask covering every face (ellipses a bit bigger than the detected boxes)
vipspp::Mask faceMask(const std::vector<Face> &faces) {
    constexpr int S = 512;
    vipspp::Mask m;
    m.width = m.height = S;
    m.pixels.assign(std::size_t(S) * S, 0);
    for (const auto &f : faces) {
        auto e = vipspp::Mask::ellipse(f.cx(), f.cy(), std::max(0.002, f.w * 0.65), std::max(0.002, f.h * 0.8));
        for (std::size_t i = 0; i < m.pixels.size(); i++) m.pixels[i] = std::max(m.pixels[i], e.pixels[i]);
    }
    return m;
}

// decode the pipeline so far into a plain image: operations that read pixels twice (trim, masks,
// auto contrast) can't run on a shrink-on-load pipeline, which libvips reads only top to bottom
std::string settle(vipspp::Image &img) {
    vipspp::Image copy = img;
    if (img.pages() > 1) {  // an animation: every frame, losslessly
        std::string bytes = copy.webp({.lossless = true, .effort = 0}).toBuffer();
        img = vipspp::Image::load(bytes, {.allPages = true});
        return bytes;
    }
    std::string bytes = copy.png({.compression = 1}).toBuffer();
    img = vipspp::Image::load(bytes);
    return bytes;
}

// faces in every frame of an animation (a face in any frame is hidden in all of them: people move,
// and a mask per frame isn't possible); `strip` = settle()'s lossless WebP
std::vector<Face> facesInAllFrames(const std::string &strip, int frames) {
    std::vector<Face> all;
    for (int i = 0; i < frames; i++) {
        auto still = vipspp::Image::load(strip, {.page = i}).png({.compression = 1}).toBuffer();
        auto f = FaceDetector::instance().detect(still);
        all.insert(all.end(), f.begin(), f.end());
    }
    return all;
}

}  // namespace

void applyEffects(vipspp::Image &img, const std::vector<Effect> &effects, RenderStats *stats) {
    for (const auto &e : effects) {
        const std::string &n = e.name;
        if (n == "grayscale") img.grayscale();
        else if (n == "blur") img.blur(blurSigma(e.value));
        else if (n == "sepia") img.sepia();
        else if (n == "negate") img.negate();
        else if (n == "auto_contrast") settle(img), img.autoContrast();
        else if (n == "sharpen") img.sharpen(std::clamp(0.5 + e.value / 200.0, 0.5, 10.0), std::clamp(e.value / 50.0, 0.5, 20.0));
        else if (n == "brightness") img.brightness(e.value);
        else if (n == "contrast") img.contrast(e.value);
        else if (n == "saturation") img.saturation(e.value);
        else if (n == "hue") img.hue(e.value % 360);
        else if (n == "gamma") img.gamma(std::clamp(std::pow(2.0, e.value / 50.0), 0.1, 10.0));
        else if (n == "tint") img.tint(hexColor(e.color, {255, 0, 0, 255}), e.value);
        else if (n == "vignette") img.vignette(e.value);
        else if (n == "pixelate") img.pixelate(std::clamp(e.value, 2, 512));
        else if (n == "median") img.median(e.value);
        else if (n == "trim") settle(img), img.trim(e.value);
        else if (e.isAi()) {
            if (img.pages() > 1)
                throw RenderLimitError("e_" + n + " doesn't work on animations (add pg_1 for a still frame)");
            std::string now = settle(img);
            try {
                img = vipspp::Image::load(n == "improve" ? ai::improve(now, e.value) : ai::removeBackground(now));
            } catch (const ai::Unavailable &u) {
                throw FeatureUnavailable(std::string("e_") + n + ": " + u.what());
            }
        }
        else if (e.isFace()) {
            auto &detector = FaceDetector::instance();
            if (!detector.available()) throw FaceDetectionUnavailable();
            // find the faces in the picture as it is now (after resize / rotation)
            int frames = img.pages();
            std::string now = settle(img);
            auto faces = frames > 1 ? facesInAllFrames(now, frames) : detector.detect(now);
            if (stats) {
                stats->faceDetection = true;
                stats->facesFound = static_cast<int>(faces.size());
            }
            if (faces.empty()) continue;
            auto mask = faceMask(faces);
            if (n == "pixelate_faces") {
                int block = std::max(2, std::min(e.value, std::max(img.width(), img.height()) / 4));
                img.pixelate(block, mask);
            } else {
                img.blurMasked(blurSigma(e.value), mask.invert(), 2);  // the mask says what stays sharp
            }
        }
    }
}

namespace {

void finish(vipspp::Image &img, const Transform &t, vipspp::Format format, int maxDim, const LayerImages *layers = nullptr,
            RenderStats *stats = nullptr) {
    if (t.angle) {
        if (t.angle % 90 == 0) {
            img.rotate(t.angle);
        } else {
            double r = t.angle * M_PI / 180.0;
            double w = img.width() * std::abs(std::cos(r)) + img.height() * std::abs(std::sin(r));
            double h = img.width() * std::abs(std::sin(r)) + img.height() * std::abs(std::cos(r));
            if (w > maxDim + 2 || h > maxDim + 2)
                throw RenderLimitError("a_" + std::to_string(t.angle) + " would make the picture " + std::to_string(int(w)) + "x" +
                                       std::to_string(int(h)) + "; the limit is " + std::to_string(maxDim) + " per side");
            img.rotate(double(t.angle), hexColor(t.background, {0, 0, 0, 0}));
        }
    }
    applyEffects(img, t.effects, stats);
    if (!t.layers.empty()) drawLayers(img, t.layers, layers);
    if (t.radius) img.round(t.radius < 0 ? vipspp::RoundMax : t.radius);
    if (t.borderWidth) img.border(t.borderWidth, hexColor(t.borderColor, {0, 0, 0, 255}));
    img.background(hexColor(t.background, {255, 255, 255, 255}));
    // w_ alone on a very tall image (or h_ on a very wide one) can still blow up
    if (img.width() > maxDim || img.height() > maxDim)
        throw RenderLimitError("Result would be " + std::to_string(img.width()) + "x" + std::to_string(img.height()) +
                               "; the limit is " + std::to_string(maxDim) + " per side");
    if (t.accurate && format == vipspp::Format::Webp) img.webp({.quality = t.quality ? t.quality : 80, .smartSubsample = true});
    else img.toFormat(format, t.quality);
}

}  // namespace

int threadsPerImage() {
    static const int cores = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
    int most = std::max(1, mediaOptions().libvipsThreads);
    if (most == 1) return 1;
    return std::clamp(cores / std::max(1, rendersRunning.load()), 1, most);
}

std::string render(std::string_view original, const Transform &t, vipspp::Format format, int maxDim, RenderStats *stats,
                   const LayerImages *layers) {
    RenderTurn turn;
    const auto &mo = mediaOptions();
    vipspp::LoadOptions base = baseLoadOptions();
    vipspp::Info in = vipspp::metadata(original, base);  // throws for a PDF when PDFs are switched off
    bool pdf = in.format == "pdf";
    bool multi = in.pages > 1 && (in.format == "gif" || in.format == "webp");
    if (t.density && !pdf) throw RenderLimitError("dn_ is for PDFs only");
    if (t.page && t.page > in.pages)
        throw RenderLimitError("pg_" + std::to_string(t.page) + ": the " + (pdf ? "PDF has " : "image has ") +
                               std::to_string(in.pages) + (pdf ? " page(s)" : " frame(s)"));
    if (pdf || (multi && t.page)) {
        // one page / frame as a still picture, then the normal pipeline on it
        vipspp::LoadOptions one = base;
        one.page = std::max(1, t.page) - 1;
        if (pdf) {
            one.dpi = t.density ? t.density : mo.pdfDensity;
            auto pi = vipspp::metadata(original, one);
            if (std::uint64_t(pi.width) * std::uint64_t(pi.height) > mo.maxPdfPixels)
                throw RenderLimitError("page " + std::to_string(one.page + 1) + " at " + std::to_string(int(one.dpi)) + " dpi would be " +
                                       std::to_string(pi.width) + "x" + std::to_string(pi.height) + " pixels; the limit is " +
                                       std::to_string(mo.maxPdfPixels) + " (lower dn_)");
        }
        std::string still = vipspp::Image::load(original, one).png({.compression = 1}).toBuffer();
        Transform st = t;
        st.page = 0;
        st.density = 0;
        return render(still, st, format, maxDim, stats, layers);
    }
    bool animate = multi && (format == vipspp::Format::Gif || format == vipspp::Format::Webp);
    if (t.animated && multi && !animate) throw RenderLimitError("fl_animated needs GIF or WebP output");
    if (animate) {
        if (in.pages > mo.maxFrames)
            throw RenderLimitError("the animation has " + std::to_string(in.pages) + " frames; the limit is " +
                                   std::to_string(mo.maxFrames) + " (add pg_1 for a still frame)");
        std::uint64_t px = std::uint64_t(in.width) * std::uint64_t(in.height) * std::uint64_t(in.pages);
        if (px > mo.maxAnimationPixels)
            throw RenderLimitError("the animation has " + std::to_string(px) + " pixels in all frames; the limit is " +
                                   std::to_string(mo.maxAnimationPixels) + " (add pg_1 for a still frame)");
        if (t.blurredBackground) throw RenderLimitError("b_blurred doesn't work on animations (add pg_1 for a still frame)");
    }
    vipspp::LoadOptions lo = base;
    lo.allPages = animate;
    auto img = vipspp::Image::load(original, lo);
    img.threads(threadsPerImage());  // also for the centre fill crop, which resize() makes right away

    // faces, when asked for and a detector exists
    std::vector<Face> faces;
    bool wantFaces = t.gravity == Gravity::Face || t.gravity == Gravity::Faces;
    if (wantFaces && FaceDetector::instance().available()) {
        faces = FaceDetector::instance().detect(original);
        if (stats) {
            stats->faceDetection = true;
            stats->facesFound = static_cast<int>(faces.size());
        }
    }
    std::optional<Face> target;
    if (!faces.empty()) target = t.gravity == Gravity::Face ? faces.front() : unionOf(faces);

    int W = in.width, H = in.height;  // as displayed (one frame)
    vipspp::ResizeOptions o;
    o.linear = t.accurate;
    if (target) o.focus = vipspp::Focus{target->cx(), target->cy()};
    else if (wantFaces) o.position = vipspp::Position::Attention;  // no detector / no face: smart crop
    else if (auto p = positionOf(t.gravity)) o.position = *p;
    else if (t.crop == Crop::Thumb) o.position = vipspp::Position::Attention;

    if (t.crop == Crop::Cut) {
        // a w x h piece of the original, around the gravity point
        double fx = 0.5, fy = 0.5;
        if (o.focus) {
            fx = o.focus->x;
            fy = o.focus->y;
        } else {
            switch (t.gravity) {
                case Gravity::North: fy = 0; break;
                case Gravity::South: fy = 1; break;
                case Gravity::East: fx = 1; break;
                case Gravity::West: fx = 0; break;
                case Gravity::NorthEast: fx = 1, fy = 0; break;
                case Gravity::NorthWest: fx = 0, fy = 0; break;
                case Gravity::SouthEast: fx = 1, fy = 1; break;
                case Gravity::SouthWest: fx = 0, fy = 1; break;
                default: break;
            }
        }
        int cw = std::min(t.width, W), ch = std::min(t.height, H);
        int left = std::clamp(int(std::lround(fx * W - cw / 2.0)), 0, W - cw);
        int top = std::clamp(int(std::lround(fy * H - ch / 2.0)), 0, H - ch);
        img.crop(left, top, cw, ch);
    } else if (t.resizes()) {
        int w = t.width, h = t.height;
        if (t.crop == Crop::Thumb && target) {
            // zoom in: a piece around the face(s) with the result's aspect ratio, then scale it
            double aspect = (w && h) ? double(w) / h : 1.0;
            if (!w) w = h;
            if (!h) h = w;
            double fw = target->w * W, fh = target->h * H;
            double regionH = std::max(fh * 1.6, fw * 1.6 / aspect);  // the face fills ~60% of the result
            double regionW = regionH * aspect;
            if (regionW > W) regionW = W, regionH = regionW / aspect;
            if (regionH > H) regionH = H, regionW = regionH * aspect;
            int rw = std::max(1, int(regionW)), rh = std::max(1, int(regionH));
            int left = std::clamp(int(std::lround(target->cx() * W - rw / 2.0)), 0, W - rw);
            int top = std::clamp(int(std::lround(target->cy() * H - rh / 2.0)), 0, H - rh);
            img.crop(left, top, rw, rh);
            img.resize(w, h, vipspp::ResizeOptions{.fit = vipspp::Fit::Cover, .linear = t.accurate});
        } else {
            switch (t.crop) {
                case Crop::Fill:
                case Crop::Thumb: o.fit = vipspp::Fit::Cover; break;
                case Crop::Fit: o.fit = vipspp::Fit::Inside; break;
                case Crop::Pad:
                    o.fit = vipspp::Fit::Contain;
                    o.background = hexColor(t.background, {255, 255, 255, 255});
                    break;
                case Crop::Limit: o.fit = vipspp::Fit::Limit; break;
                case Crop::MinFit: o.fit = vipspp::Fit::MinimumFit; break;
                case Crop::LimitFill: o.fit = vipspp::Fit::LimitFill; break;
                default: o.fit = vipspp::Fit::Fill;
            }
            if ((o.fit == vipspp::Fit::Contain) && (!w || !h)) o.fit = vipspp::Fit::Inside;
            if (o.fit == vipspp::Fit::LimitFill && (!w || !h)) o.fit = vipspp::Fit::Limit;
            if (o.fit == vipspp::Fit::Contain && t.blurredBackground) {
                // the same picture, enlarged to cover the box and blurred, behind it
                vipspp::Image back = img;
                back.resize(w, h, vipspp::ResizeOptions{.fit = vipspp::Fit::Cover}).blur(blurSigma(t.blurredStrength));
                img.resize(w, h, vipspp::ResizeOptions{.fit = vipspp::Fit::Inside, .linear = t.accurate});
                back.overlay(img, vipspp::OverlayOptions{});
                img = back;
            } else {
                img.resize(w, h, o);
            }
        }
    }
    finish(img, t, format, maxDim, layers, stats);
    if (animate) {
        std::uint64_t out = std::uint64_t(img.width()) * std::uint64_t(img.height()) * std::uint64_t(img.pages());
        if (out > mo.maxAnimationPixels)
            throw RenderLimitError("the result would have " + std::to_string(out) + " pixels in all frames; the limit is " +
                                   std::to_string(mo.maxAnimationPixels));
    }
    return img.threads(threadsPerImage()).toBuffer();  // the load may have changed meanwhile
}

std::string initialsOf(const std::string &name) {
    // words split on spaces / '_' / '-' / '.'; first code point of the first and the last word
    std::vector<std::string> firsts;
    std::size_t i = 0;
    while (i < name.size()) {
        while (i < name.size() && (name[i] == ' ' || name[i] == '_' || name[i] == '-' || name[i] == '.' || name[i] == '+')) i++;
        if (i >= name.size()) break;
        unsigned char c = static_cast<unsigned char>(name[i]);
        std::size_t len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 1;
        if (i + len > name.size()) break;
        std::string cp = name.substr(i, len);
        if (len == 1) cp[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(cp[0])));
        firsts.push_back(cp);
        while (i < name.size() && !(name[i] == ' ' || name[i] == '_' || name[i] == '-' || name[i] == '.' || name[i] == '+')) i++;
    }
    if (firsts.empty()) return "?";
    return firsts.size() == 1 ? firsts[0] : firsts.front() + firsts.back();
}

vipspp::Color colorFor(const std::string &name) {
    // material-ish colours that keep white letters readable
    static const vipspp::Color palette[] = {
        {229, 57, 53, 255}, {216, 27, 96, 255}, {142, 36, 170, 255}, {94, 53, 177, 255},  {57, 73, 171, 255},
        {30, 136, 229, 255}, {0, 137, 123, 255}, {67, 160, 71, 255}, {124, 179, 66, 255}, {244, 81, 30, 255},
        {109, 76, 65, 255}, {84, 110, 122, 255}};
    std::uint32_t h = 2166136261u;  // FNV-1a of the lower-cased name
    for (unsigned char c : name) h = (h ^ static_cast<unsigned char>(std::tolower(c))) * 16777619u;
    return palette[h % (sizeof palette / sizeof palette[0])];
}

std::string renderInitials(const std::string &name, const Transform &t, vipspp::Format format, int maxDim) {
    int size = std::max(t.width, t.height);
    if (!size) size = 128;
    if (size < 16) size = 16;
    if (size > maxDim) throw RenderLimitError("initials size is over " + std::to_string(maxDim));
    auto img = vipspp::Image::initials(initialsOf(name), size, hexColor(t.background, colorFor(name)),
                                       hexColor(t.color, {255, 255, 255, 255}));
    Transform look = t;
    look.layers.clear();  // initials have no layers (the route refuses them)
    look.background.clear();  // already the square's colour; JPEG corners stay white
    finish(img, look, format, maxDim);
    return img.toBuffer();
}

std::string pickAutoFormat(const std::string &accept, const std::string &original, bool animated) {
    if (animated) return accept.find("image/webp") != std::string::npos ? "webp" : "gif";
    if (accept.find("image/avif") != std::string::npos && vipspp::supports(vipspp::Format::Avif)) return "avif";
    if (accept.find("image/webp") != std::string::npos) return "webp";
    if (original == "gif" || original == "pdf") return "png";
    return original == "png" || original == "webp" || original == "jpeg" ? original : "jpeg";
}

std::string formatBasis(const std::string &original, const Transform &t) {
    if (t.removesBackground() && original != "png" && original != "webp" && original != "gif") return "png";
    return original;
}

std::string defaultFormatOf(const std::string &original) {
    if (original == "pdf") return "png";
    return original == "png" || original == "webp" || original == "gif" ? original : "jpeg";
}

std::string placeholderDataUri(std::string_view original) {
    auto out = vipspp::Image::load(original, baseLoadOptions())
                   .resize(16, 16, vipspp::ResizeOptions{.fit = vipspp::Fit::Inside})
                   .blur(0.6)
                   .webp({.quality = 30})
                   .toBuffer();
    return "data:image/webp;base64," + express::crypto::Buffer::from(out, "binary").toString("base64");
}

}  // namespace imagepp::image
