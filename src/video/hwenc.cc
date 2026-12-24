#include "video/hwenc.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>

namespace fs = std::filesystem;

namespace imagepp::video {

namespace {

EncoderOptions gEnc;
std::mutex gMu;
std::vector<Encoder> gChain = {Encoder::Cpu};  // found at startup (detectEncoders)
struct Tried {
    Encoder e;
    bool ok;
    std::string why;
};
std::vector<Tried> gTried;
struct Health {
    int failsInRow = 0;
    std::chrono::steady_clock::time_point pausedUntil{};
    long long jobs = 0, failed = 0;
    std::string lastError;
};
std::map<Encoder, Health> gHealth;
long long gFallbacks = 0;

const Encoder kHardware[] = {Encoder::Nvenc, Encoder::Vaapi, Encoder::Qsv, Encoder::V4l2m2m};

bool listed(const char *ffName) { return encoderList().find(std::string(" ") + ffName + " ") != std::string::npos; }

bool exists(const std::string &p) {
    std::error_code ec;
    return fs::exists(p, ec);
}

// is the device there at all? (auto only: a machine without it is not tried, so it starts as fast as before)
std::string deviceMissing(Encoder e) {
    switch (e) {
        case Encoder::Nvenc:
            // Linux driver, or WSL2 (the GPU through /dev/dxg)
            if (exists("/dev/nvidiactl") || exists("/proc/driver/nvidia/version") || exists("/dev/dxg")) return "";
            return "no NVIDIA driver (/dev/nvidiactl)";
        case Encoder::Vaapi:
        case Encoder::Qsv:
            return exists(gEnc.vaapiDevice) ? "" : "no " + gEnc.vaapiDevice + " (VAAPI_DEVICE)";
        case Encoder::V4l2m2m: {
            std::error_code ec;
            for (const auto &d : fs::directory_iterator("/dev", ec))
                if (d.path().filename().string().rfind("video", 0) == 0) return "";
            return "no /dev/video* device";
        }
        case Encoder::Cpu:
            return "";
    }
    return "";
}

int clampInt(double v, int lo, int hi) { return std::clamp(static_cast<int>(std::lround(v)), lo, hi); }

int gop(double fps) { return clampInt((fps > 0 ? fps : 30) * 4, 1, 1000); }

// a few frames through the same path the jobs use; "" = it works
std::string testEncode(Encoder e) {
    std::vector<std::string> a = encoderDeviceArgs(e);
    a.insert(a.end(), {"-f", "lavfi", "-i", "testsrc2=s=320x240:r=25:d=1", "-filter_complex",
                       "[0:v]scale=320:240,setsar=1,format=yuv420p" + encoderUploadFilter(e) + "[o]", "-map", "[o]"});
    auto q = encoderTranscodeArgs(e, 25, 70, 320, 240, 25, 0);
    a.insert(a.end(), q.begin(), q.end());
    a.insert(a.end(), {"-frames:v", "10", "-an", "-f", "null", "-"});
    return tryRun(a, 20000, true);
}

std::string chainText(const std::vector<Encoder> &c) {
    std::string s;
    for (auto e : c) s += (s.empty() ? "" : " -> ") + std::string(encoderName(e));
    return s;
}

}  // namespace

const char *encoderName(Encoder e) {
    switch (e) {
        case Encoder::Cpu: return "cpu";
        case Encoder::Nvenc: return "nvenc";
        case Encoder::Vaapi: return "vaapi";
        case Encoder::Qsv: return "qsv";
        case Encoder::V4l2m2m: return "v4l2m2m";
    }
    return "cpu";
}

const char *ffmpegEncoder(Encoder e) {
    switch (e) {
        case Encoder::Cpu: return "libx264";
        case Encoder::Nvenc: return "h264_nvenc";
        case Encoder::Vaapi: return "h264_vaapi";
        case Encoder::Qsv: return "h264_qsv";
        case Encoder::V4l2m2m: return "h264_v4l2m2m";
    }
    return "libx264";
}

bool parseEncoder(const std::string &name, Encoder &out) {
    for (auto e : {Encoder::Cpu, Encoder::Nvenc, Encoder::Vaapi, Encoder::Qsv, Encoder::V4l2m2m})
        if (name == encoderName(e)) {
            out = e;
            return true;
        }
    return false;
}

void setEncoderOptions(const EncoderOptions &o) {
    std::lock_guard<std::mutex> lk(gMu);
    gEnc = o;
}
const EncoderOptions &encoderOptions() { return gEnc; }

std::string detectEncoders() {
    std::vector<Encoder> chain;
    std::vector<Tried> tried;
    std::string note;
    Encoder named = Encoder::Cpu;
    bool autoMode = gEnc.mode.empty() || gEnc.mode == "auto";
    if (!autoMode && !parseEncoder(gEnc.mode, named)) named = Encoder::Cpu;  // checked in config
    if (!autoMode && named != Encoder::Cpu) {
        std::string why;
        if (!listed(ffmpegEncoder(named))) why = std::string("this ffmpeg has no ") + ffmpegEncoder(named);
        else if (gEnc.check) why = testEncode(named);
        tried.push_back({named, why.empty(), why});
        if (why.empty()) chain.push_back(named);
        else note = std::string(" (VIDEO_ENCODER=") + encoderName(named) + " does not work here: " + why + ")";
    } else if (autoMode) {
        for (auto e : kHardware) {
            if (!listed(ffmpegEncoder(e))) continue;   // this ffmpeg was built without it
            if (!deviceMissing(e).empty()) continue;    // no such hardware: not even tried
            std::string why = testEncode(e);
            tried.push_back({e, why.empty(), why});
            if (why.empty()) chain.push_back(e);
        }
    }
    chain.push_back(Encoder::Cpu);
    {
        std::lock_guard<std::mutex> lk(gMu);
        gChain = chain;
        gTried = tried;
        gHealth.clear();
        gFallbacks = 0;
    }
    std::string line = std::string(encoderName(chain.front())) + " (" + ffmpegEncoder(chain.front()) + ")";
    if (chain.size() > 1) line += ", then " + chainText(std::vector<Encoder>(chain.begin() + 1, chain.end()));
    if (autoMode && chain.size() == 1) line += tried.empty() ? ", no GPU or hardware encoder found" : ", the hardware found did not pass the test";
    return line + note;
}

std::vector<Encoder> encoderChain() {
    std::lock_guard<std::mutex> lk(gMu);
    auto now = std::chrono::steady_clock::now();
    std::vector<Encoder> out;
    for (auto e : gChain) {
        auto it = gHealth.find(e);
        if (e != Encoder::Cpu && it != gHealth.end() && it->second.pausedUntil > now) continue;
        out.push_back(e);
    }
    if (out.empty() || out.back() != Encoder::Cpu) out.push_back(Encoder::Cpu);
    return out;
}

Encoder activeEncoder() { return encoderChain().front(); }

Encoder withEncoder(const std::function<void(Encoder)> &work, const std::function<void(Encoder, const MediaError &)> &onFallback) {
    auto chain = encoderChain();
    std::vector<Encoder> failed;
    for (std::size_t i = 0; i < chain.size(); i++) {
        Encoder e = chain[i];
        try {
            work(e);
        } catch (const MediaError &err) {
            if (i + 1 == chain.size()) throw;  // the CPU too: the file itself is the problem, the hardware is not blamed
            failed.push_back(e);
            {
                std::lock_guard<std::mutex> lk(gMu);
                gHealth[e].lastError = err.what();
            }
            std::fprintf(stderr, "⚠️  Video encoder %s failed (%s); making it again with %s\n", encoderName(e), err.what(),
                         encoderName(chain[i + 1]));
            if (onFallback) onFallback(e, err);
            continue;
        }
        std::lock_guard<std::mutex> lk(gMu);
        auto now = std::chrono::steady_clock::now();
        for (auto f : failed) {  // a later encoder worked: these really failed
            auto &h = gHealth[f];
            h.failed++;
            if (++h.failsInRow >= std::max(1, gEnc.failLimit)) {
                h.failsInRow = 0;
                h.pausedUntil = now + std::chrono::seconds(std::max(0, gEnc.pauseSeconds));
                std::fprintf(stderr, "⚠️  Video encoder %s failed %d jobs in a row: left out for %d s\n", encoderName(f),
                             std::max(1, gEnc.failLimit), gEnc.pauseSeconds);
            }
        }
        if (!failed.empty()) gFallbacks++;
        auto &h = gHealth[e];
        h.jobs++;
        h.failsInRow = 0;
        return e;
    }
    return Encoder::Cpu;  // not reached: the chain ends with the CPU
}

express::Json encoderStatusJson() {
    auto chain = encoderChain();
    std::lock_guard<std::mutex> lk(gMu);
    auto now = std::chrono::steady_clock::now();
    express::Json c(::Json::arrayValue), found(::Json::arrayValue), tried(::Json::arrayValue), paused(::Json::arrayValue);
    for (auto e : chain) c.append(encoderName(e));
    for (auto e : gChain) found.append(encoderName(e));
    for (const auto &t : gTried) {
        auto j = express::obj("name", encoderName(t.e), "encoder", ffmpegEncoder(t.e), "ok", t.ok);
        if (!t.ok) j["error"] = t.why;
        tried.append(j);
    }
    express::Json jobs(::Json::objectValue), failures(::Json::objectValue);
    for (const auto &[e, h] : gHealth) {
        jobs[encoderName(e)] = static_cast<::Json::Int64>(h.jobs);
        if (h.failed) {
            failures[encoderName(e)] = express::obj("count", static_cast<::Json::Int64>(h.failed), "last", h.lastError);
        }
        if (h.pausedUntil > now)
            paused.append(express::obj(
                "name", encoderName(e), "seconds",
                static_cast<::Json::Int64>(std::chrono::duration_cast<std::chrono::seconds>(h.pausedUntil - now).count())));
    }
    return express::obj("mode", gEnc.mode.empty() ? std::string("auto") : gEnc.mode, "active", encoderName(chain.front()), "encoder",
                        ffmpegEncoder(chain.front()), "hardware", chain.front() != Encoder::Cpu, "chain", c, "found", found, "tried",
                        tried, "jobs", jobs, "failures", failures, "fallbacks", static_cast<::Json::Int64>(gFallbacks), "paused",
                        paused);
}

// ---------------------------------------------------------------- ffmpeg arguments

std::vector<std::string> encoderDeviceArgs(Encoder e) {
    switch (e) {
        case Encoder::Vaapi: return {"-init_hw_device", "vaapi=va:" + gEnc.vaapiDevice, "-filter_hw_device", "va"};
        case Encoder::Qsv:
            return {"-init_hw_device", "vaapi=va:" + gEnc.vaapiDevice, "-init_hw_device", "qsv=qs@va", "-filter_hw_device", "qs"};
        default: return {};
    }
}

std::string encoderUploadFilter(Encoder e) {
    switch (e) {
        case Encoder::Vaapi: return ",format=nv12,hwupload";
        case Encoder::Qsv: return ",format=nv12,hwupload=extra_hw_frames=64,format=qsv";
        default: return "";  // libx264, NVENC and V4L2 take the frames from memory
    }
}

std::vector<std::string> encoderTranscodeArgs(Encoder e, int crf, int q, int width, int height, double fps, std::int64_t bitrate) {
    std::string br = bitrate > 0 ? std::to_string(bitrate / 1000) + "k" : "";
    switch (e) {
        case Encoder::Cpu:  // as before 0.23.0
            return {"-c:v", "libx264", "-preset", "veryfast", "-crf", std::to_string(crf), "-profile:v", "high", "-pix_fmt", "yuv420p"};
        case Encoder::Nvenc:  // constant quality (-cq is close to libx264's crf), capped by -maxrate when br_ is given
            return {"-c:v", "h264_nvenc", "-preset", "p4", "-tune", "hq", "-rc", "vbr", "-cq", std::to_string(crf), "-b:v", "0",
                    "-profile:v", "high", "-pix_fmt", "yuv420p"};
        case Encoder::Vaapi:
            if (!br.empty()) return {"-c:v", "h264_vaapi", "-profile:v", "high", "-rc_mode", "VBR", "-b:v", br};
            return {"-c:v", "h264_vaapi", "-profile:v", "high", "-rc_mode", "CQP", "-qp", std::to_string(std::clamp(crf + 1, 1, 51))};
        case Encoder::Qsv:
            if (!br.empty()) return {"-c:v", "h264_qsv", "-preset", "faster", "-profile:v", "high", "-b:v", br};
            return {"-c:v", "h264_qsv", "-preset", "faster", "-profile:v", "high", "-global_quality", std::to_string(crf)};
        case Encoder::V4l2m2m: {
            // these encoders only know a bitrate: from the picture size, frame rate and quality (q 70, 720p30 ~ 3 Mbit/s)
            std::int64_t bps = bitrate;
            if (bps <= 0) {
                double bpp = 0.03 + std::clamp(q, 1, 100) * 0.0012;
                bps = static_cast<std::int64_t>(std::max(1, width) * static_cast<double>(std::max(1, height)) * (fps > 0 ? fps : 30) * bpp);
            }
            bps = std::clamp<std::int64_t>(bps, 200000, 50000000);
            return {"-c:v", "h264_v4l2m2m", "-b:v", std::to_string(bps / 1000) + "k", "-pix_fmt", "yuv420p"};
        }
    }
    return {};
}

std::vector<std::string> encoderLadderStream(Encoder e, std::size_t n, int kbps) {
    auto s = std::to_string(n);
    return {"-c:v:" + s,       ffmpegEncoder(e), "-b:v:" + s, std::to_string(kbps) + "k", "-maxrate:v:" + s, std::to_string(kbps * 107 / 100) + "k",
            "-bufsize:v:" + s, std::to_string(kbps * 3 / 2) + "k"};
}

std::vector<std::string> encoderLadderCommon(Encoder e, double fps) {
    auto g = std::to_string(gop(fps));
    switch (e) {
        case Encoder::Cpu: return {"-preset", "veryfast", "-profile:v", "high", "-sc_threshold", "0"};  // as before 0.23.0
        case Encoder::Nvenc:
            return {"-preset", "p4", "-tune", "hq", "-profile:v", "high", "-rc", "vbr", "-no-scenecut", "1", "-forced-idr", "1", "-g", g};
        case Encoder::Vaapi: return {"-profile:v", "high", "-rc_mode", "VBR", "-g", g};
        case Encoder::Qsv: return {"-preset", "faster", "-profile:v", "high", "-g", g};
        case Encoder::V4l2m2m: return {"-g", g};
    }
    return {};
}

void setEncoderChainForTest(const std::vector<Encoder> &chain) {
    std::lock_guard<std::mutex> lk(gMu);
    gChain = chain;
    if (gChain.empty() || gChain.back() != Encoder::Cpu) gChain.push_back(Encoder::Cpu);
    gTried.clear();
    gHealth.clear();
    gFallbacks = 0;
}

}  // namespace imagepp::video
