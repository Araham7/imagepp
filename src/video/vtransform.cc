#include "video/vtransform.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <regex>
#include <set>
#include <sstream>

namespace imagepp::video {

namespace {

std::vector<std::string> split(const std::string &s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == sep) {
            out.push_back(cur);
            cur.clear();
        } else
            cur += c;
    }
    out.push_back(cur);
    return out;
}

int intIn(const std::string &name, const std::string &v, int lo, int hi) {
    static const std::regex re("^-?[0-9]{1,6}$");
    if (!std::regex_match(v, re)) throw VideoTransformError(name + " must be a whole number");
    int n = std::stoi(v);
    if (n < lo || n > hi) throw VideoTransformError(name + " must be " + std::to_string(lo) + ".." + std::to_string(hi));
    return n;
}

std::int64_t seconds(const std::string &name, const std::string &v) {
    static const std::regex re("^[0-9]{1,6}(\\.[0-9]{1,3})?$");
    if (!std::regex_match(v, re)) throw VideoTransformError(name + " must be seconds, like 2 or 1.5");
    return static_cast<std::int64_t>(std::llround(std::stod(v) * 1000));
}

std::int64_t bitrate(const std::string &v) {
    static const std::regex re("^([0-9]{1,5})(k|m)?$");
    std::smatch m;
    if (!std::regex_match(v, m, re)) throw VideoTransformError("br_ must be like 800k or 2m");
    std::int64_t n = std::stoll(m[1]);
    if (m[2] == "k") n *= 1000;
    else if (m[2] == "m") n *= 1000000;
    if (n < 16000 || n > 100000000) throw VideoTransformError("br_ must be 16k..100m");
    return n;
}

std::string color(const std::string &name, const std::string &v) {
    static const std::regex hex("^#?([0-9a-fA-F]{6})$");
    static const std::map<std::string, std::string> named = {{"white", "ffffff"}, {"black", "000000"}, {"red", "ff0000"},
                                                             {"green", "00ff00"}, {"blue", "0000ff"}, {"gray", "808080"},
                                                             {"grey", "808080"}, {"yellow", "ffff00"}, {"orange", "ffa500"}};
    std::smatch m;
    if (std::regex_match(v, m, hex)) {
        std::string s = m[1];
        std::transform(s.begin(), s.end(), s.begin(), ::tolower);
        return s;
    }
    auto it = named.find(v);
    if (it != named.end()) return it->second;
    throw VideoTransformError(name + ": '" + v + "' is not a colour (rrggbb or a name)");
}

const std::set<std::string> &videoOut() {
    static const std::set<std::string> s = {"mp4", "webm"};
    return s;
}
const std::set<std::string> &audioOut() {
    static const std::set<std::string> s = {"mp3", "m4a", "aac", "ogg", "opus", "wav", "flac"};
    return s;
}
const std::set<std::string> &pictureOut() {
    static const std::set<std::string> s = {"jpg", "jpeg", "png", "webp", "avif"};
    return s;
}
const std::set<std::string> &gravities() {
    static const std::set<std::string> s = {"center", "north", "south", "east", "west", "north_east", "north_west", "south_east", "south_west",
                                            "auto"};
    return s;
}

int even(double v) { return std::max(2, static_cast<int>(std::floor(v / 2)) * 2); }

}  // namespace

bool VideoTransform::isAudioOut() const { return audioOut().count(format) > 0; }

VideoTransform parseVideoTransform(const std::string &text, const Probe &src, int maxDim) {
    VideoTransform t;
    if (text.size() > 1500) throw VideoTransformError("the transformation is too long");
    std::set<std::string> seen;
    std::vector<std::string> imageComponents;  // poster / waveform: what the image renderer gets
    auto comps = text.empty() ? std::vector<std::string>{} : split(text, '/');
    if (comps.size() > 8) throw VideoTransformError("at most 8 components");
    for (const auto &comp : comps) {
        if (comp.empty()) throw VideoTransformError("empty component (stray '/')");
        auto params = split(comp, ',');
        bool isLayer = false;
        for (const auto &p : params)
            if (p.rfind("l_", 0) == 0) isLayer = true;
        if (isLayer) {
            t.layerComponents.push_back(comp);
            imageComponents.push_back(comp);
            continue;
        }
        std::vector<std::string> keep;  // this component's options for the image renderer
        for (const auto &p : params) {
            if (p.empty()) throw VideoTransformError("empty parameter (stray ',')");
            auto us = p.find('_');
            if (us == std::string::npos || us == 0) throw VideoTransformError("'" + p + "' is not a parameter");
            std::string k = p.substr(0, us), v = p.substr(us + 1);
            std::string once = k == "e" ? "e_" + split(v, ':')[0] : k == "fl" ? "fl_" + v : k;
            if (!seen.insert(once).second) throw VideoTransformError("'" + k + "_' is given twice");
            bool imageToo = true;  // also meaningful to the image renderer (poster)
            if (k == "w") t.width = intIn("w_", v, 1, maxDim);
            else if (k == "h") t.height = intIn("h_", v, 1, maxDim);
            else if (k == "c") {
                static const std::set<std::string> crops = {"scale", "fit", "fill", "pad", "limit", "thumb", "crop", "lfill", "mfit"};
                if (!crops.count(v)) throw VideoTransformError("c_ must be scale, fit, fill, pad or limit");
                t.crop = v == "thumb" || v == "lfill" ? "fill" : v == "mfit" ? "fit" : v == "crop" ? "fill" : v;
            } else if (k == "g") {
                if (!gravities().count(v) && v != "face" && v != "faces") throw VideoTransformError("g_: unknown gravity '" + v + "'");
                t.gravity = v;
            } else if (k == "b") {
                if (v == "transparent") t.background = "";
                else if (v.rfind("blurred", 0) == 0) throw VideoTransformError("b_blurred is for images only");
                else t.background = color("b_", v);
            } else if (k == "co") t.color = color("co_", v);
            else if (k == "f") {
                std::string f = v == "jpeg" ? "jpg" : v;
                if (f == "vtt" || f == "json") {  // fl_sprite's WebVTT / fl_waveform's data (0.24.0) (checked below)
                    t.format = f;
                    imageToo = false;
                    continue;
                }
                if (f == "auto") f = src.kind == "video" ? "mp4" : "mp3";
                if (f == "hls" || f == "m3u8" || f == "dash" || f == "mpd") throw VideoTransformError("streaming is sp_hls / sp_dash");
                if (!videoOut().count(f) && !audioOut().count(f) && !pictureOut().count(f))
                    throw VideoTransformError("f_" + v + ": video can be mp4 or webm; sound mp3, m4a, ogg, opus, wav or flac; a picture jpg, png, webp or avif");
                t.format = f == "aac" ? "m4a" : f;
            } else if (k == "q") {
                if (v == "auto") t.qualityAuto = true;
                else t.quality = intIn("q_", v, 1, 100);
            } else if (k == "br") {
                t.bitrate = bitrate(v);
                imageToo = false;
            } else if (k == "fps") {
                static const std::regex re("^[0-9]{1,2}(\\.[0-9]{1,3})?$");
                if (!std::regex_match(v, re)) throw VideoTransformError("fps_ must be like 24 or 29.97");
                t.fps = std::stod(v);
                if (t.fps < 1 || t.fps > 60) throw VideoTransformError("fps_ must be 1..60");
                imageToo = false;
            } else if (k == "so") {
                t.startMs = seconds("so_", v);
                imageToo = false;
            } else if (k == "eo") {
                t.endMs = seconds("eo_", v);
                imageToo = false;
            } else if (k == "du") {
                t.durationMs = seconds("du_", v);
                if (t.durationMs <= 0) throw VideoTransformError("du_ must be more than 0");
                imageToo = false;
            } else if (k == "a") {
                int a = intIn("a_", v, -360, 360);
                a = ((a % 360) + 360) % 360;
                if (a % 90) throw VideoTransformError("a_ on a video must be 90, 180 or 270");
                t.angle = a;
            } else if (k == "ac") {
                if (v != "none") throw VideoTransformError("ac_ must be none (no sound)");
                t.mute = true;
                imageToo = false;
            } else if (k == "vc") {
                static const std::set<std::string> codecs = {"h264", "h265", "vp9", "av1", "auto"};
                if (!codecs.count(v)) throw VideoTransformError("vc_ must be h264, h265, vp9 or av1");
                t.videoCodec = v == "auto" ? "" : v;
                imageToo = false;
            } else if (k == "sp") {
                if (v != "hls" && v != "dash" && v != "auto") throw VideoTransformError("sp_ must be hls or dash");
                t.streaming = v == "auto" ? "hls" : v;
                imageToo = false;
            } else if (k == "e") {
                auto parts = split(v, ':');
                if (parts[0] == "grayscale" || parts[0] == "greyscale") {
                    if (parts.size() > 1) throw VideoTransformError("e_grayscale takes no value");
                    t.grayscale = true;
                } else if (parts[0] == "volume") {
                    if (parts.size() != 2) throw VideoTransformError("e_volume:<-100..400> (percent)");
                    t.volume = intIn("e_volume", parts[1], -100, 400);
                    imageToo = false;
                } else if (parts[0] == "shadow" || parts[0] == "multiply" || parts[0] == "screen") {
                    throw VideoTransformError("e_" + parts[0] + " belongs to a layer");
                } else {
                    // other effects only make sense on a picture (poster): checked by the image parser
                    t.imageText += "";
                }
            } else if (k == "fl") {
                for (const auto &flag : split(v, '.')) {
                    if (flag == "waveform") t.waveform = true;
                    else if (flag == "sprite") t.sprite = true;
                    else if (flag == "no_watermark") t.noWatermark = true;
                    else if (flag != "animated") throw VideoTransformError("fl_" + flag + " is not a video flag");
                }
                // fl_no_watermark is passed on (the image renderer checks it too)
                imageToo = t.noWatermark && !t.waveform;
                if (imageToo) {
                    keep.push_back("fl_no_watermark");
                    continue;
                }
            } else if (k == "r" || k == "bo" || k == "d" || k == "dpr" || k == "x" || k == "y" || k == "o") {
                // picture-only options (rounded corners, border ...): fine on a poster, refused on video later
            } else if (k == "t") {
                throw VideoTransformError("named transformations (t_) are for images only");
            } else if (k == "pg" || k == "dn") {
                throw VideoTransformError(k + "_ is for animations and PDFs");
            } else
                throw VideoTransformError("unknown parameter '" + k + "_'");
            if (imageToo) keep.push_back(p);
        }
        if (!keep.empty()) {
            std::string c;
            for (const auto &k : keep) c += (c.empty() ? "" : ",") + k;
            imageComponents.push_back(c);
        }
    }

    if (t.sprite) {
        if (src.kind != "video") throw VideoTransformError("fl_sprite is for videos");
        if (t.waveform) throw VideoTransformError("fl_sprite and fl_waveform don't go together");
        if (t.height || !t.crop.empty() || !t.gravity.empty() || !t.background.empty() || t.bitrate || t.fps || t.startMs >= 0 ||
            t.endMs >= 0 || t.durationMs >= 0 || t.angle || t.grayscale || t.volume || t.mute || !t.videoCodec.empty() ||
            t.isStreaming() || !t.layerComponents.empty() || !t.color.empty())
            throw VideoTransformError("fl_sprite takes only w_ (the width of one picture), q_ and f_ (jpg, webp, png or vtt)");
        for (const auto &comp : comps)
            for (const auto &p : split(comp, ','))
                if (p.rfind("r_", 0) == 0 || p.rfind("bo_", 0) == 0 || p.rfind("e_", 0) == 0 || p.rfind("o_", 0) == 0 ||
                    p.rfind("x_", 0) == 0 || p.rfind("y_", 0) == 0 || p.rfind("d_", 0) == 0 || p.rfind("dpr_", 0) == 0)
                    throw VideoTransformError("fl_sprite takes only w_ (the width of one picture), q_ and f_ (jpg, webp, png or vtt)");
        if (t.width && (t.width < 40 || t.width > 480)) throw VideoTransformError("w_ with fl_sprite must be 40..480 (one picture)");
        if (t.format.empty()) t.format = "jpg";
        if (t.format != "jpg" && t.format != "webp" && t.format != "png" && t.format != "vtt")
            throw VideoTransformError("fl_sprite makes jpg, webp or png (or f_vtt)");
        t.imageText.clear();
        return t;
    }
    if (t.format == "vtt") throw VideoTransformError("f_vtt goes with fl_sprite (the timeline pictures)");
    if (t.format == "json") {  // 0.24.0: the waveform as data (points for a player's scrub bar)
        if (!t.waveform) throw VideoTransformError("f_json goes with fl_waveform (the waveform as data)");
        if (!src.hasAudio) throw VideoTransformError("this file has no sound for fl_waveform");
        if (t.height || !t.crop.empty() || !t.gravity.empty() || !t.background.empty() || t.bitrate || t.fps || t.startMs >= 0 ||
            t.endMs >= 0 || t.durationMs >= 0 || t.angle || t.grayscale || t.volume || t.mute || !t.videoCodec.empty() ||
            t.isStreaming() || !t.layerComponents.empty() || !t.color.empty() || t.quality || t.qualityAuto || t.noWatermark)
            throw VideoTransformError("fl_waveform,f_json takes only w_ (the number of points, 16..4000)");
        for (const auto &comp : comps)
            for (const auto &p : split(comp, ','))
                if (p.rfind("w_", 0) != 0 && p.rfind("f_", 0) != 0 && p.rfind("fl_", 0) != 0)
                    throw VideoTransformError("fl_waveform,f_json takes only w_ (the number of points, 16..4000)");
        if (t.width && (t.width < 16 || t.width > 4000)) throw VideoTransformError("w_ with fl_waveform,f_json must be 16..4000 (points)");
        t.imageText.clear();
        return t;
    }
    bool picture = t.isPicture();
    if (t.waveform && !t.format.empty() && !pictureOut().count(t.format))
        throw VideoTransformError("fl_waveform makes a picture: f_ must be png, jpg, webp or avif");
    if (picture) {
        if (t.isStreaming()) throw VideoTransformError("sp_ makes a stream, not a picture");
        if (t.waveform && !src.hasAudio) throw VideoTransformError("this file has no sound for fl_waveform");
        if (!t.waveform && src.kind == "audio") throw VideoTransformError("audio has no pictures (use fl_waveform)");
        // waveform: w_ h_ co_ b_ are drawn by ffmpeg, everything else goes to the image renderer
        for (const auto &c : imageComponents) {
            if (t.waveform && c.rfind("l_", 0) != 0) {
                std::string rest;
                for (const auto &p : split(c, ',')) {
                    if (p.rfind("w_", 0) == 0 || p.rfind("h_", 0) == 0 || p.rfind("co_", 0) == 0 || p.rfind("b_", 0) == 0) continue;
                    rest += (rest.empty() ? "" : ",") + p;
                }
                if (!rest.empty()) t.imageText += (t.imageText.empty() ? "" : "/") + rest;
            } else
                t.imageText += (t.imageText.empty() ? "" : "/") + c;
        }
        if (t.waveform && t.format.empty()) t.format = "png";
        return t;
    }

    // video / sound out
    // a layer component has an "l_..." part (not just "l_" somewhere: fl_no_watermark is no layer)
    auto isLayer = [&](const std::string &comp) {
        for (const auto &p : split(comp, ','))
            if (p.rfind("l_", 0) == 0) return true;
        return false;
    };
    for (const auto &comp : comps)
        for (const auto &p : split(comp, ','))
            if (!isLayer(comp) &&
                (p.rfind("r_", 0) == 0 || p.rfind("bo_", 0) == 0 || p.rfind("d_", 0) == 0 || p.rfind("dpr_", 0) == 0 ||
                 (p.rfind("e_", 0) == 0 && p.rfind("e_grayscale", 0) != 0 && p.rfind("e_greyscale", 0) != 0 && p.rfind("e_volume", 0) != 0) ||
                 p.rfind("co_", 0) == 0 || p.rfind("x_", 0) == 0 || p.rfind("y_", 0) == 0 || p.rfind("o_", 0) == 0))
                throw VideoTransformError("'" + p + "' works on pictures only (add f_jpg for a poster)");
    if (t.isStreaming()) {
        // 0.21.1: a trim (so_, eo_, du_) and layers (l_...) work on streams too; sizes, codecs and the
        // rest are the server's choice
        if (src.kind != "video") throw VideoTransformError("sp_ is for videos");
        if (t.width || t.height || !t.format.empty() || t.fps || t.bitrate || !t.videoCodec.empty() || t.angle || t.grayscale ||
            t.volume || t.mute)
            throw VideoTransformError("sp_ takes only a trim (so_, eo_, du_), layers (l_) and fl_no_watermark (the server picks the sizes)");
        if (t.endMs >= 0 && t.durationMs >= 0) throw VideoTransformError("give eo_ or du_, not both");
        if (t.endMs >= 0 && t.endMs <= std::max<std::int64_t>(0, t.startMs)) throw VideoTransformError("eo_ must be after so_");
        if (t.startMs >= src.durationMs) throw VideoTransformError("so_ is after the end (the file is " + std::to_string(src.durationMs / 1000.0).substr(0, 6) + " s)");
        t.format = t.streaming;
        return t;
    }
    if (t.format.empty()) {
        if (src.kind == "video") t.format = src.format == "webm" ? "webm" : "mp4";
        else t.format = audioOut().count(src.format) ? src.format : src.format == "weba" ? "ogg" : "m4a";
    }
    bool audioOutput = t.isAudioOut();
    if (src.kind == "audio" && !audioOutput) throw VideoTransformError("audio can become mp3, m4a, ogg, opus, wav or flac");
    if (audioOutput) {
        if (!src.hasAudio) throw VideoTransformError("this video has no sound");
        if (t.width || t.height || t.fps || !t.videoCodec.empty() || t.angle || t.grayscale || !t.layerComponents.empty() || !t.crop.empty())
            throw VideoTransformError("picture options (w_, h_, c_, fps_, vc_, a_, e_grayscale, layers) need a video f_ (mp4 or webm)");
        if (t.mute) throw VideoTransformError("ac_none on a sound file leaves nothing");
    }
    if (!t.videoCodec.empty()) {
        bool ok = (t.format == "mp4" && (t.videoCodec == "h264" || t.videoCodec == "h265" || t.videoCodec == "av1")) ||
                  (t.format == "webm" && (t.videoCodec == "vp9" || t.videoCodec == "av1"));
        if (!ok) throw VideoTransformError("vc_" + t.videoCodec + " does not fit in " + t.format);
    }
    if (t.endMs >= 0 && t.durationMs >= 0) throw VideoTransformError("give eo_ or du_, not both");
    if (t.endMs >= 0 && t.endMs <= std::max<std::int64_t>(0, t.startMs)) throw VideoTransformError("eo_ must be after so_");
    if (t.startMs >= src.durationMs) throw VideoTransformError("so_ is after the end (the file is " + std::to_string(src.durationMs / 1000.0).substr(0, 6) + " s)");
    if (t.crop == "pad" && t.background.empty() && !t.width) t.background = "000000";
    return t;
}

std::string VideoTransform::canonical() const {
    std::ostringstream o;
    o << "v1";
    auto add = [&](const char *k, const std::string &v) {
        if (!v.empty()) o << "|" << k << "=" << v;
    };
    add("w", width ? std::to_string(width) : "");
    add("h", height ? std::to_string(height) : "");
    add("c", crop);
    add("g", gravity);
    add("b", background);
    add("f", format);
    add("vc", videoCodec);
    add("q", qualityAuto ? "auto" : quality ? std::to_string(quality) : "");
    add("br", bitrate ? std::to_string(bitrate) : "");
    add("fps", fps ? std::to_string(fps) : "");
    add("so", startMs >= 0 ? std::to_string(startMs) : "");
    add("eo", endMs >= 0 ? std::to_string(endMs) : "");
    add("du", durationMs >= 0 ? std::to_string(durationMs) : "");
    add("a", angle ? std::to_string(angle) : "");
    add("gray", grayscale ? "1" : "");
    add("vol", volume ? std::to_string(volume) : "");
    add("mute", mute ? "1" : "");
    add("wave", waveform ? "1" : "");
    add("sprite", sprite ? "1" : "");
    add("co", color);
    add("sp", streaming);
    add("nowm", noWatermark ? "1" : "");
    for (const auto &l : layerComponents) add("l", l);
    add("img", imageText);
    return o.str();
}

std::int64_t posterTimeMs(const VideoTransform &t, const Probe &src) {
    if (t.startMs >= 0) return std::min(t.startMs, std::max<std::int64_t>(0, src.durationMs - 100));
    return std::min<std::int64_t>(5000, src.durationMs / 10);
}

SpriteLayout spriteLayout(const VideoTransform &t, const Probe &src) {
    SpriteLayout l;
    std::int64_t dur = std::max<std::int64_t>(1, src.durationMs);
    // at most 100 pictures: every second for short videos, longer steps for long ones (whole seconds)
    l.intervalMs = std::max<std::int64_t>(1000, (dur / 100 + 999) / 1000 * 1000);
    while ((dur + l.intervalMs - 1) / l.intervalMs > 100) l.intervalMs += 1000;
    l.count = static_cast<int>(std::max<std::int64_t>(1, (dur + l.intervalMs - 1) / l.intervalMs));
    l.columns = std::min(10, l.count);
    l.rows = (l.count + l.columns - 1) / l.columns;
    int sw = std::max(2, src.width), sh = std::max(2, src.height);
    l.width = even(std::min(t.width ? t.width : 160, sw));
    l.height = even(static_cast<double>(l.width) * sh / sw);
    return l;
}

std::string SpriteLayout::header() const {
    return "interval=" + std::to_string(intervalMs) + ";count=" + std::to_string(count) + ";columns=" + std::to_string(columns) +
           ";rows=" + std::to_string(rows) + ";width=" + std::to_string(width) + ";height=" + std::to_string(height);
}

std::string spriteVtt(const SpriteLayout &l, std::int64_t durationMs, const std::string &url) {
    auto stamp = [](std::int64_t ms) {
        char b[32];
        std::snprintf(b, sizeof b, "%02lld:%02lld:%02lld.%03lld", static_cast<long long>(ms / 3600000), static_cast<long long>(ms / 60000 % 60),
                      static_cast<long long>(ms / 1000 % 60), static_cast<long long>(ms % 1000));
        return std::string(b);
    };
    std::string out = "WEBVTT\n";
    for (int i = 0; i < l.count; i++) {
        std::int64_t from = i * l.intervalMs, to = std::min<std::int64_t>((i + 1) * l.intervalMs, std::max<std::int64_t>(durationMs, from + 1));
        int x = (i % l.columns) * l.width, y = (i / l.columns) * l.height;
        out += "\n" + stamp(from) + " --> " + stamp(to) + "\n" + url + "#xywh=" + std::to_string(x) + "," + std::to_string(y) + "," +
               std::to_string(l.width) + "," + std::to_string(l.height) + "\n";
    }
    return out;
}

Output outputOf(const VideoTransform &t, const Probe &src) {
    Output o;
    o.format = t.format;
    if (t.sprite) {  // the sheet; width / height = one picture (layers / watermarks are drawn on each)
        auto l = spriteLayout(t, src);
        o.ext = t.format == "vtt" ? "vtt" : t.format;
        o.mime = t.format == "vtt" ? "text/vtt" : t.format == "jpg" ? "image/jpeg" : "image/" + t.format;
        o.width = l.width;
        o.height = l.height;
        return o;
    }
    if (t.isPeaks()) {  // 0.24.0: the waveform's points (JSON)
        o.ext = "json";
        o.mime = "application/json";
        return o;
    }
    if (t.format == "mp4") o.ext = "mp4", o.mime = "video/mp4", o.muxer = "mp4";
    else if (t.format == "webm") o.ext = "webm", o.mime = "video/webm", o.muxer = "webm";
    else if (t.format == "mp3") o.ext = "mp3", o.mime = "audio/mpeg", o.muxer = "mp3";
    else if (t.format == "m4a") o.ext = "m4a", o.mime = "audio/mp4", o.muxer = "ipod";
    else if (t.format == "ogg") o.ext = "ogg", o.mime = "audio/ogg", o.muxer = "ogg";
    else if (t.format == "opus") o.ext = "opus", o.mime = "audio/ogg", o.muxer = "ogg";
    else if (t.format == "wav") o.ext = "wav", o.mime = "audio/wav", o.muxer = "wav";
    else if (t.format == "flac") o.ext = "flac", o.mime = "audio/flac", o.muxer = "flac";
    else if (t.format == "hls") o.ext = "m3u8", o.mime = "application/vnd.apple.mpegurl";
    else if (t.format == "dash") o.ext = "mpd", o.mime = "application/dash+xml";
    if (src.kind != "video" || t.isAudioOut() || t.isStreaming()) return o;
    // the frame size after turning, scaling, cropping, padding (even numbers: yuv420p)
    double sw = src.width, sh = src.height;
    if (t.angle == 90 || t.angle == 270) std::swap(sw, sh);
    int W = 0, H = 0;
    std::string crop = t.crop.empty() ? (t.width && t.height ? "fit" : "scale") : t.crop;
    if (!t.width && !t.height) W = even(sw), H = even(sh);
    else if (!t.height) W = even(t.width), H = even(sh * t.width / sw);
    else if (!t.width) H = even(t.height), W = even(sw * t.height / sh);
    else if (crop == "scale" || crop == "fill" || crop == "pad") W = even(t.width), H = even(t.height);
    else {  // fit / limit: inside the box, keep the shape
        double s = std::min(t.width / sw, t.height / sh);
        if (crop == "limit") s = std::min(1.0, s);
        W = even(sw * s), H = even(sh * s);
    }
    if (crop == "limit" && (t.width || t.height) && (W > sw || H > sh)) W = even(sw), H = even(sh);
    o.width = W;
    o.height = H;
    return o;
}

bool hasEncoder(const std::string &name) { return encoderList().find(" " + name + " ") != std::string::npos; }

bool hardwareEncodable(const VideoTransform &t, const Probe &src) {
    if (src.kind != "video" || t.isAudioOut() || t.isStreaming() || t.isSprite() || t.format != "mp4") return false;
    return t.videoCodec.empty() || t.videoCodec == "h264";
}

std::vector<std::string> ffmpegArgs(const VideoTransform &t, const Probe &src, const std::string &in, const std::string &overlayPng,
                                    const std::string &out, Encoder enc) {
    auto o = outputOf(t, src);
    if (!hardwareEncodable(t, src)) enc = Encoder::Cpu;
    std::vector<std::string> a = encoderDeviceArgs(enc);
    a.insert(a.end(), {"-protocol_whitelist", "file"});
    if (t.startMs > 0) {
        char s[32];
        std::snprintf(s, sizeof s, "%.3f", t.startMs / 1000.0);
        a.insert(a.end(), {"-ss", s});
    }
    a.insert(a.end(), {"-f", src.demuxer, "-i", in});
    bool overlay = !overlayPng.empty() && !t.isAudioOut();
    if (overlay) a.insert(a.end(), {"-protocol_whitelist", "file", "-f", "png_pipe", "-i", overlayPng});
    std::int64_t len = -1;
    if (t.durationMs > 0) len = t.durationMs;
    else if (t.endMs > 0) len = t.endMs - std::max<std::int64_t>(0, t.startMs);
    if (len > 0) {
        char s[32];
        std::snprintf(s, sizeof s, "%.3f", len / 1000.0);
        a.insert(a.end(), {"-t", s});
    }
    int q = t.qualityAuto || !t.quality ? 70 : t.quality;

    if (t.isAudioOut()) {
        a.insert(a.end(), {"-map", "0:a:0", "-vn", "-sn", "-dn", "-map_metadata", "-1"});
        if (t.volume) {
            char s[32];
            std::snprintf(s, sizeof s, "volume=%.2f", std::max(0.0, 1.0 + t.volume / 100.0));
            a.insert(a.end(), {"-af", s});
        }
        std::string br = t.bitrate ? std::to_string(std::clamp<std::int64_t>(t.bitrate, 32000, 320000) / 1000) + "k" : "";
        if (t.format == "mp3") a.insert(a.end(), {"-c:a", "libmp3lame", "-b:a", br.empty() ? "192k" : br, "-write_id3v1", "0", "-id3v2_version", "0"});
        else if (t.format == "m4a") a.insert(a.end(), {"-c:a", "aac", "-b:a", br.empty() ? "160k" : br, "-movflags", "+faststart"});
        else if (t.format == "ogg") a.insert(a.end(), {"-c:a", "libvorbis", "-b:a", br.empty() ? "160k" : br});
        else if (t.format == "opus") a.insert(a.end(), {"-c:a", "libopus", "-b:a", br.empty() ? "128k" : br});
        else if (t.format == "wav") a.insert(a.end(), {"-c:a", "pcm_s16le"});
        else if (t.format == "flac") a.insert(a.end(), {"-c:a", "flac"});
        a.insert(a.end(), {"-f", o.muxer, out});
        return a;
    }

    // ---- video filters
    std::vector<std::string> f;
    if (t.angle == 90) f.push_back("transpose=1");
    else if (t.angle == 180) f.push_back("transpose=1,transpose=1");
    else if (t.angle == 270) f.push_back("transpose=2");
    double sw = src.width, sh = src.height;
    if (t.angle == 90 || t.angle == 270) std::swap(sw, sh);
    std::string crop = t.crop.empty() ? (t.width && t.height ? "fit" : "scale") : t.crop;
    int W = o.width, H = o.height;
    if (crop == "fill" && t.width && t.height) {
        double s = std::max(W / sw, H / sh);
        int cw = std::max(W, even(sw * s + 1)), ch = std::max(H, even(sh * s + 1));
        f.push_back("scale=" + std::to_string(cw) + ":" + std::to_string(ch));
        std::string g = t.gravity;
        std::string x = "(iw-ow)/2", y = "(ih-oh)/2";
        if (g.find("west") != std::string::npos) x = "0";
        if (g.find("east") != std::string::npos) x = "iw-ow";
        if (g.find("north") != std::string::npos) y = "0";
        if (g.find("south") != std::string::npos) y = "ih-oh";
        if (t.focusX >= 0 && t.focusY >= 0) {  // g_face / g_faces / g_auto: around the point found in the frames
            auto at = [](double f, int full, int part) {
                int v = static_cast<int>(std::lround(f * full - part / 2.0));
                return std::to_string(std::clamp(v, 0, std::max(0, full - part)) / 2 * 2);
            };
            x = at(t.focusX, cw, W);
            y = at(t.focusY, ch, H);
        }
        f.push_back("crop=" + std::to_string(W) + ":" + std::to_string(H) + ":" + x + ":" + y);
    } else if (crop == "pad" && t.width && t.height) {
        double s = std::min(W / sw, H / sh);
        int fw = even(sw * s), fh = even(sh * s);
        f.push_back("scale=" + std::to_string(fw) + ":" + std::to_string(fh));
        f.push_back("pad=" + std::to_string(W) + ":" + std::to_string(H) + ":(ow-iw)/2:(oh-ih)/2:color=0x" +
                    (t.background.empty() ? "000000" : t.background));
    } else {
        f.push_back("scale=" + std::to_string(W) + ":" + std::to_string(H));
    }
    f.push_back("setsar=1");
    if (t.fps) {
        char s[32];
        std::snprintf(s, sizeof s, "fps=%.3f", t.fps);
        f.push_back(s);
    }
    if (t.grayscale) f.push_back("hue=s=0");
    std::string chain;
    for (const auto &x : f) chain += (chain.empty() ? "" : ",") + x;
    const std::string up = encoderUploadFilter(enc);  // "" on the CPU
    if (overlay) {
        a.insert(a.end(), {"-filter_complex", "[0:V:0]" + chain + "[v];[v][1:v]overlay=0:0:format=auto,format=yuv420p" + up + "[o]", "-map", "[o]"});
    } else {
        a.insert(a.end(), {"-filter_complex", "[0:V:0]" + chain + ",format=yuv420p" + up + "[o]", "-map", "[o]"});
    }
    if (!t.mute && src.hasAudio) a.insert(a.end(), {"-map", "0:a:0"});
    a.insert(a.end(), {"-sn", "-dn", "-map_metadata", "-1", "-map_chapters", "-1"});

    std::string codec = t.videoCodec.empty() ? (t.format == "webm" ? "vp9" : "h264") : t.videoCodec;
    std::string maxrate = t.bitrate ? std::to_string(t.bitrate / 1000) + "k" : "";
    if (codec == "h264") {
        int crf = static_cast<int>(std::lround(40 - (q - 1) * 22.0 / 99));  // q 100 -> 18, q 70 -> 25, q 1 -> 40
        auto e = encoderTranscodeArgs(enc, crf, q, W, H, t.fps ? t.fps : src.fps, t.bitrate);
        a.insert(a.end(), e.begin(), e.end());
    } else if (codec == "h265") {
        if (!hasEncoder("libx265")) throw MediaError(501, "This server's ffmpeg cannot make H.265 (no libx265)");
        int crf = static_cast<int>(std::lround(42 - (q - 1) * 22.0 / 99));
        a.insert(a.end(), {"-c:v", "libx265", "-preset", "veryfast", "-crf", std::to_string(crf), "-tag:v", "hvc1", "-pix_fmt", "yuv420p"});
    } else if (codec == "vp9") {
        int crf = static_cast<int>(std::lround(50 - (q - 1) * 30.0 / 99));
        a.insert(a.end(), {"-c:v", "libvpx-vp9", "-crf", std::to_string(crf), "-b:v", maxrate.empty() ? "0" : maxrate, "-deadline", "good",
                           "-cpu-used", "5", "-row-mt", "1", "-pix_fmt", "yuv420p"});
        maxrate.clear();
    } else if (codec == "av1") {
        if (!hasEncoder("libsvtav1")) throw MediaError(501, "This server's ffmpeg cannot make AV1 (no libsvtav1)");
        int crf = static_cast<int>(std::lround(50 - (q - 1) * 28.0 / 99));
        a.insert(a.end(), {"-c:v", "libsvtav1", "-preset", "10", "-crf", std::to_string(crf), "-pix_fmt", "yuv420p"});
    }
    if (!maxrate.empty()) a.insert(a.end(), {"-maxrate", maxrate, "-bufsize", std::to_string(t.bitrate / 500) + "k"});
    if (!t.mute && src.hasAudio) {
        if (t.volume) {
            char s[32];
            std::snprintf(s, sizeof s, "volume=%.2f", std::max(0.0, 1.0 + t.volume / 100.0));
            a.insert(a.end(), {"-af", s});
        }
        if (t.format == "webm") a.insert(a.end(), {"-c:a", "libopus", "-b:a", "96k"});
        else a.insert(a.end(), {"-c:a", "aac", "-b:a", "128k"});
    }
    if (t.format == "mp4") a.insert(a.end(), {"-movflags", "+faststart"});
    a.insert(a.end(), {"-f", o.muxer, out});
    return a;
}

}  // namespace imagepp::video
