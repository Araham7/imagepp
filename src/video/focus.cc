#include "video/focus.hpp"

#include <vips/vips.h>

#include <algorithm>
#include <cmath>

#include "image/faces.hpp"

namespace imagepp::video {

bool needsFocus(const VideoTransform &t) {
    if (t.isPicture() || t.isAudioOut() || t.isStreaming()) return false;
    if (t.crop != "fill" || !t.width || !t.height) return false;
    return t.gravity == "face" || t.gravity == "faces" || t.gravity == "auto";
}

std::vector<std::int64_t> focusTimes(const VideoTransform &t, const Probe &p, int count) {
    std::int64_t start = std::max<std::int64_t>(0, t.startMs);
    std::int64_t end = p.durationMs;
    if (t.durationMs > 0) end = std::min(end, start + t.durationMs);
    else if (t.endMs > 0) end = std::min(end, t.endMs);
    if (end <= start) end = start + 1;
    std::vector<std::int64_t> out;
    for (int i = 0; i < count; i++)
        out.push_back(start + static_cast<std::int64_t>((end - start) * (i + 0.5) / count));
    return out;
}

namespace {

// libvips' attention point of a picture, for a crop box of this shape (width / height)
std::optional<FocusPoint> attention(const std::string &bytes, double aspect) {
#if VIPS_MAJOR_VERSION > 8 || (VIPS_MAJOR_VERSION == 8 && VIPS_MINOR_VERSION >= 15)
    VipsImage *in = vips_image_new_from_buffer(bytes.data(), bytes.size(), "", nullptr);
    if (!in) {
        vips_error_clear();
        return std::nullopt;
    }
    int W = vips_image_get_width(in), H = vips_image_get_height(in);
    int bw = W, bh = H;
    if (aspect > 0) {
        if (static_cast<double>(W) / H > aspect) bw = std::max(1, static_cast<int>(std::lround(H * aspect)));
        else bh = std::max(1, static_cast<int>(std::lround(W / aspect)));
    }
    bw = std::clamp(bw, 1, W);
    bh = std::clamp(bh, 1, H);
    VipsImage *out = nullptr;
    int ax = 0, ay = 0;
    int rc = vips_smartcrop(in, &out, bw, bh, "interesting", VIPS_INTERESTING_ATTENTION, "attention_x", &ax, "attention_y", &ay, nullptr);
    if (out) g_object_unref(out);
    g_object_unref(in);
    if (rc != 0) {
        vips_error_clear();
        return std::nullopt;
    }
    FocusPoint f;
    f.x = std::clamp((ax + 0.5) / W, 0.0, 1.0);
    f.y = std::clamp((ay + 0.5) / H, 0.0, 1.0);
    f.frames = 1;
    return f;
#else
    (void)bytes, (void)aspect;
    return std::nullopt;  // older libvips: no attention point (center)
#endif
}

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    std::size_t n = v.size();
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

}  // namespace

std::optional<FocusPoint> focusOfPicture(const std::string &bytes, const std::string &gravity, double aspect) {
    if (gravity == "face" || gravity == "faces") {
        auto &detector = image::FaceDetector::instance();
        if (detector.available()) {
            auto faces = detector.detect(bytes);
            if (!faces.empty()) {
                auto box = gravity == "face" ? faces.front() : image::unionOf(faces);
                FocusPoint f;
                f.x = std::clamp(box.cx(), 0.0, 1.0);
                f.y = std::clamp(box.cy(), 0.0, 1.0);
                f.frames = 1;
                f.faces = true;
                return f;
            }
        }
    }
    return attention(bytes, aspect);  // g_auto, or no face found
}

FocusPoint turned(FocusPoint f, int angle) {
    FocusPoint o = f;
    if (angle == 90) o.x = 1 - f.y, o.y = f.x;
    else if (angle == 180) o.x = 1 - f.x, o.y = 1 - f.y;
    else if (angle == 270) o.x = f.y, o.y = 1 - f.x;
    return o;
}

std::optional<FocusPoint> findFocus(const std::string &path, const Probe &p, const VideoTransform &t) {
    if (!needsFocus(t) || p.kind != "video" || p.width <= 0 || p.height <= 0) return std::nullopt;
    // the shape of the crop box in the frame as shown (before a_ turns it)
    double aspect = static_cast<double>(t.width) / t.height;
    if (t.angle == 90 || t.angle == 270) aspect = 1 / aspect;
    std::vector<double> xs, ys, fxs, fys;
    for (auto at : focusTimes(t, p)) {
        std::string png;
        try {
            png = frame(path, p, at);
        } catch (const MediaError &) {
            continue;  // a frame that can't be read: the others decide
        }
        auto f = focusOfPicture(png, t.gravity, aspect);
        if (!f) continue;
        (f->faces ? fxs : xs).push_back(f->x);
        (f->faces ? fys : ys).push_back(f->y);
    }
    // frames with faces win over attention points (a face in 2 of 5 frames is still where people look)
    bool faces = !fxs.empty();
    auto &X = faces ? fxs : xs;
    auto &Y = faces ? fys : ys;
    if (X.empty()) return std::nullopt;
    FocusPoint f;
    f.x = median(X);
    f.y = median(Y);
    f.frames = static_cast<int>(X.size());
    f.faces = faces;
    return f;
}

}  // namespace imagepp::video
