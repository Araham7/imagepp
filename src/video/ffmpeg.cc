#include "video/ffmpeg.hpp"

#include <express/express.hpp>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <random>
#include <set>
#include <sstream>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace imagepp::video {

namespace {
Options gOpt;
std::string gFfmpegPath, gFfprobePath, gEncoders;
std::atomic<bool> gAvailable{false};
std::mutex gTmpMutex;
std::string gTmpRoot = "./data/tmp";

std::string findProgram(const std::string &name) {
    if (name.find('/') != std::string::npos) return access(name.c_str(), X_OK) == 0 ? name : "";
    const char *p = std::getenv("PATH");
    std::string path = p ? p : "/usr/local/bin:/usr/bin:/bin";
    std::stringstream ss(path);
    std::string dir;
    while (std::getline(ss, dir, ':')) {
        if (dir.empty()) continue;
        std::string full = dir + "/" + name;
        if (access(full.c_str(), X_OK) == 0) return full;
    }
    return "";
}

struct Result {
    int status = -1;     // exit status, -1 = killed / failed to start
    bool timedOut = false;
    std::string out, err;
};

// fork + exec with limits; stdout / stderr collected (each capped), killed after timeoutMs. With
// onLine, stdout is not kept but handed over line by line (ffmpeg -progress pipe:1)
// hardware: a GPU / hardware encoder runs in it. Its driver reserves a large address range up front
// (CUDA: often more than the whole RAM), so the memory limit counts only memory really written
// (RLIMIT_DATA) instead of the address space (RLIMIT_AS)
Result spawn(const std::string &program, const std::vector<std::string> &args, int timeoutMs, std::size_t maxOut,
             const std::function<void(std::string_view)> &onLine = {}, bool hardware = false) {
    Result r;
    std::vector<std::string> all;
    all.push_back(program);
    all.insert(all.end(), args.begin(), args.end());
    std::vector<char *> argv;
    for (auto &a : all) argv.push_back(a.data());
    argv.push_back(nullptr);
    int outPipe[2], errPipe[2];
    if (pipe2(outPipe, O_CLOEXEC) != 0) throw MediaError(500, "ffmpeg: pipe failed");
    if (pipe2(errPipe, O_CLOEXEC) != 0) {
        close(outPipe[0]);
        close(outPipe[1]);
        throw MediaError(500, "ffmpeg: pipe failed");
    }
    const rlim_t mem = gOpt.memoryBytes;
    pid_t pid = fork();
    if (pid < 0) {
        close(outPipe[0]), close(outPipe[1]), close(errPipe[0]), close(errPipe[1]);
        throw MediaError(503, "ffmpeg: cannot start a process");
    }
    if (pid == 0) {  // child: only async-signal-safe calls until exec
        setpgid(0, 0);
        dup2(outPipe[1], 1);
        dup2(errPipe[1], 2);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) dup2(devnull, 0);
        if (mem > 0) {
            struct rlimit rl{mem, mem};
            setrlimit(hardware ? RLIMIT_DATA : RLIMIT_AS, &rl);
        }
        struct rlimit core{0, 0};
        setrlimit(RLIMIT_CORE, &core);
        execv(argv[0], argv.data());
        _exit(127);
    }
    close(outPipe[1]);
    close(errPipe[1]);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs > 0 ? timeoutMs : 24 * 3600 * 1000);
    pollfd fds[2] = {{outPipe[0], POLLIN, 0}, {errPipe[0], POLLIN, 0}};
    int open = 2;
    char buf[65536];
    std::string pending;  // onLine: the start of a line not finished yet
    while (open > 0) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0) {
            r.timedOut = true;
            kill(-pid, SIGKILL);
            kill(pid, SIGKILL);
            break;
        }
        int n = poll(fds, 2, static_cast<int>(std::min<long long>(left, 1000)));
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int i = 0; i < 2; i++) {
            if (fds[i].fd < 0 || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            ssize_t got = read(fds[i].fd, buf, sizeof buf);
            if (got <= 0) {
                close(fds[i].fd);
                fds[i].fd = -1;
                open--;
                continue;
            }
            if (i == 0 && onLine) {
                pending.append(buf, static_cast<std::size_t>(got));
                std::size_t start = 0, nl;
                while ((nl = pending.find('\n', start)) != std::string::npos) {
                    onLine(std::string_view(pending).substr(start, nl - start));
                    start = nl + 1;
                }
                pending.erase(0, start);
                if (pending.size() > 4096) pending.clear();  // not ffmpeg's progress lines
                continue;
            }
            std::string &dst = i == 0 ? r.out : r.err;
            std::size_t cap = i == 0 ? maxOut : 256 * 1024;
            if (dst.size() < cap) dst.append(buf, std::min<std::size_t>(static_cast<std::size_t>(got), cap - dst.size()));
            else if (i == 0) {  // more output than allowed: stop it
                kill(-pid, SIGKILL);
                kill(pid, SIGKILL);
            }
        }
    }
    for (auto &f : fds)
        if (f.fd >= 0) close(f.fd);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    r.status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return r;
}

std::string lastLines(const std::string &err) {
    std::vector<std::string> lines;
    std::stringstream ss(err);
    std::string l;
    while (std::getline(ss, l))
        if (!l.empty()) lines.push_back(l);
    std::string out;
    for (std::size_t i = lines.size() > 3 ? lines.size() - 3 : 0; i < lines.size(); i++) out += (out.empty() ? "" : " | ") + lines[i];
    if (out.size() > 400) out = out.substr(out.size() - 400);
    return out;
}

std::vector<std::string> baseArgs() {
    std::vector<std::string> a = {"-hide_banner", "-nostdin", "-v", "error", "-y"};
    if (gOpt.threads > 0) a.insert(a.end(), {"-threads", std::to_string(gOpt.threads)});
    return a;
}

const std::set<std::string> &videoCodecs() {
    static const std::set<std::string> s = {"h264", "hevc", "vp8", "vp9", "av1", "mpeg4", "mjpeg", "prores", "theora"};
    return s;
}
const std::set<std::string> &audioCodecs() {
    static const std::set<std::string> s = {"aac", "mp3", "opus", "vorbis", "flac", "alac", "ac3", "eac3",
                                            "pcm_s16le", "pcm_s24le", "pcm_s32le", "pcm_f32le", "pcm_u8", "pcm_s16be", "pcm_mulaw", "pcm_alaw"};
    return s;
}

double num(const express::Json &v) {
    if (v.isNumeric()) return v.asDouble();
    if (v.isString()) {
        try {
            return std::stod(v.asString());
        } catch (...) {
        }
    }
    return 0;
}

double rate(const std::string &r) {  // "30000/1001"
    auto slash = r.find('/');
    try {
        if (slash == std::string::npos) return std::stod(r);
        double a = std::stod(r.substr(0, slash)), b = std::stod(r.substr(slash + 1));
        return b > 0 ? a / b : 0;
    } catch (...) {
        return 0;
    }
}

}  // namespace

void setOptions(const Options &o) {
    gOpt = o;
    gFfmpegPath = findProgram(o.ffmpeg);
    gFfprobePath = findProgram(o.ffprobe);
}
const Options &options() { return gOpt; }

std::string checkTools() {
    if (gFfmpegPath.empty()) return "ffmpeg not found (FFMPEG_PATH=" + gOpt.ffmpeg + ")";
    if (gFfprobePath.empty()) return "ffprobe not found (FFPROBE_PATH=" + gOpt.ffprobe + ")";
    auto r = spawn(gFfmpegPath, {"-hide_banner", "-version"}, 10000, 4096);
    if (r.status != 0) return "ffmpeg does not run";
    auto e = spawn(gFfmpegPath, {"-hide_banner", "-encoders"}, 10000, 1 << 20);
    gEncoders = e.out;
    for (const char *need : {"libx264", "aac"})
        if (e.out.find(need) == std::string::npos) return std::string("ffmpeg has no ") + need + " encoder";
    gAvailable = true;
    return "";
}
bool available() { return gAvailable.load(); }
const std::string &encoderList() { return gEncoders; }

std::optional<Sniff> sniff(std::string_view h) {
    auto at = [&](std::size_t i, std::string_view s) { return h.size() >= i + s.size() && h.substr(i, s.size()) == s; };
    if (h.size() >= 12 && at(4, "ftyp")) {
        std::string brand(h.substr(8, 4));
        static const std::set<std::string> video = {"isom", "iso2", "iso3", "iso4", "iso5", "iso6", "mp41", "mp42", "avc1", "dash",
                                                    "M4V ", "M4VP", "qt  ", "mmp4", "MSNV", "3gp4", "3gp5", "3gp6", "3g2a", "f4v "};
        static const std::set<std::string> audio = {"M4A ", "M4B ", "M4P "};
        if (audio.count(brand)) return Sniff{"mov", true};
        if (video.count(brand)) return Sniff{"mov", false};
        return std::nullopt;  // avif / heic / ... are not videos
    }
    if (at(0, "\x1A\x45\xDF\xA3")) return Sniff{"matroska", false};
    if (at(0, "ID3")) return Sniff{"mp3", true};
    if (h.size() >= 2 && static_cast<unsigned char>(h[0]) == 0xFF && (static_cast<unsigned char>(h[1]) & 0xE6) == 0xE2)
        return Sniff{"mp3", true};  // MPEG audio frame sync (layer III)
    if (at(0, "RIFF") && at(8, "WAVE")) return Sniff{"wav", true};
    if (at(0, "OggS")) return Sniff{"ogg", true};
    if (at(0, "fLaC")) return Sniff{"flac", true};
    return std::nullopt;
}

bool isVideoFormat(const std::string &f) { return f == "mp4" || f == "mov" || f == "webm" || f == "mkv"; }
bool isAudioFormat(const std::string &f) {
    return f == "m4a" || f == "mp3" || f == "wav" || f == "ogg" || f == "flac" || f == "weba" || f == "aac" || f == "opus";
}
std::string mimeOf(const std::string &f) {
    if (f == "mp4") return "video/mp4";
    if (f == "mov") return "video/quicktime";
    if (f == "webm") return "video/webm";
    if (f == "mkv") return "video/x-matroska";
    if (f == "m4a" || f == "aac") return "audio/mp4";
    if (f == "mp3") return "audio/mpeg";
    if (f == "wav") return "audio/wav";
    if (f == "ogg" || f == "opus") return "audio/ogg";
    if (f == "flac") return "audio/flac";
    if (f == "weba") return "audio/webm";
    return "application/octet-stream";
}
std::string extOf(const std::string &f) {
    if (f == "aac") return "m4a";
    if (f == "opus") return "ogg";
    return f;
}

std::string Probe::json() const {
    auto j = express::obj("kind", kind, "width", width, "height", height, "rotation", rotation, "fps", std::round(fps * 1000) / 1000,
                          "durationMs", static_cast<::Json::Int64>(durationMs), "bitrate", static_cast<::Json::Int64>(bitrate));
    if (!videoCodec.empty()) j["videoCodec"] = videoCodec;
    if (!audioCodec.empty()) {
        j["audioCodec"] = audioCodec;
        j["audioChannels"] = audioChannels;
        j["sampleRate"] = sampleRate;
    }
    j["hasAudio"] = hasAudio;
    return express::stringify(j);
}

Probe Probe::fromJson(const std::string &json, const std::string &format) {
    Probe p;
    p.format = format;
    p.mime = mimeOf(format);
    p.ext = extOf(format);
    p.kind = isVideoFormat(format) ? "video" : "audio";
    p.demuxer = format == "webm" || format == "mkv" || format == "weba" ? "matroska"
                : format == "mp4" || format == "mov" || format == "m4a" ? "mov"
                                                                        : format;
    try {
        auto j = express::parseJson(json);
        if (!j.isObject()) return p;
        p.width = j["width"].asInt();
        p.height = j["height"].asInt();
        p.rotation = j["rotation"].asInt();
        p.fps = j["fps"].asDouble();
        p.durationMs = j["durationMs"].asInt64();
        p.bitrate = j["bitrate"].asInt64();
        p.videoCodec = j["videoCodec"].asString();
        p.audioCodec = j["audioCodec"].asString();
        p.audioChannels = j["audioChannels"].asInt();
        p.sampleRate = j["sampleRate"].asInt();
        p.hasAudio = j["hasAudio"].asBool();
    } catch (...) {
    }
    return p;
}

Probe probe(const std::string &path, const Sniff &s) {
    if (!available()) throw MediaError(415, "Video and audio need ffmpeg on the server (not found)");
    auto r = spawn(gFfprobePath,
                   {"-hide_banner", "-v", "error", "-protocol_whitelist", "file", "-f", s.demuxer, "-print_format", "json", "-show_format",
                    "-show_streams", "-i", path},
                   std::min(gOpt.timeoutMs > 0 ? gOpt.timeoutMs : 60000, 60000), 4 << 20);
    if (r.timedOut) throw MediaError(422, "The file took too long to read");
    if (r.status != 0) throw MediaError(422, "Not a readable video or audio file" + (r.err.empty() ? "" : ": " + lastLines(r.err)));
    express::Json j;
    try {
        j = express::parseJson(r.out);
    } catch (...) {
        throw MediaError(422, "Not a readable video or audio file");
    }
    Probe p;
    p.demuxer = s.demuxer;
    const auto &streams = j["streams"];
    const express::Json *v = nullptr, *a = nullptr;
    int videos = 0;
    for (const auto &st : streams) {
        std::string type = st["codec_type"].asString();
        bool cover = st["disposition"]["attached_pic"].asInt() == 1;
        if (type == "video" && !cover) {
            videos++;
            if (!v) v = &st;
        } else if (type == "audio" && !a)
            a = &st;
    }
    if (!v && !a) throw MediaError(422, "The file has no video or sound");
    if (videos > 4) throw MediaError(422, "Too many video tracks");
    p.kind = v ? "video" : "audio";
    if (p.kind == "video" && !gOpt.allowVideo) throw MediaError(415, "Video uploads are switched off on this server (ALLOW_VIDEO)");
    if (p.kind == "audio" && !gOpt.allowAudio) throw MediaError(415, "Audio uploads are switched off on this server (ALLOW_AUDIO)");
    if (v) {
        p.videoCodec = (*v)["codec_name"].asString();
        if (!videoCodecs().count(p.videoCodec)) throw MediaError(415, "Video codec '" + p.videoCodec + "' is not supported");
        int w = (*v)["width"].asInt(), h = (*v)["height"].asInt();
        if (w <= 0 || h <= 0) throw MediaError(422, "The video has no picture size");
        for (const auto &sd : (*v)["side_data_list"])
            if (sd.isMember("rotation")) p.rotation = ((static_cast<int>(std::lround(num(sd["rotation"]))) % 360) + 360) % 360;
        if ((*v)["tags"].isMember("rotate")) p.rotation = ((static_cast<int>(num((*v)["tags"]["rotate"])) % 360) + 360) % 360;
        if (p.rotation % 90) p.rotation = 0;
        // ffprobe's rotation is counter-clockwise: as shown, 90 / 270 swap the sides either way
        if (p.rotation == 90 || p.rotation == 270) std::swap(w, h);
        p.width = w;
        p.height = h;
        if (w > gOpt.maxDimension || h > gOpt.maxDimension)
            throw MediaError(422, "Video is " + std::to_string(w) + "x" + std::to_string(h) + "; the limit is " +
                                      std::to_string(gOpt.maxDimension) + "x" + std::to_string(gOpt.maxDimension));
        p.fps = rate((*v)["avg_frame_rate"].asString());
        if (p.fps <= 0 || p.fps > 1000) p.fps = rate((*v)["r_frame_rate"].asString());
        if (p.fps > 1000) p.fps = 0;
    }
    if (a) {
        p.audioCodec = (*a)["codec_name"].asString();
        if (!audioCodecs().count(p.audioCodec)) throw MediaError(415, "Audio codec '" + p.audioCodec + "' is not supported");
        p.hasAudio = true;
        p.audioChannels = (*a)["channels"].asInt();
        p.sampleRate = static_cast<int>(num((*a)["sample_rate"]));
    }
    double dur = num(j["format"]["duration"]);
    if (dur <= 0 && v) dur = num((*v)["duration"]);
    if (dur <= 0 && a) dur = num((*a)["duration"]);
    p.durationMs = static_cast<std::int64_t>(std::llround(dur * 1000));
    if (p.durationMs <= 0) throw MediaError(422, "The file has no length (duration)");
    if (gOpt.maxDurationMs > 0 && p.durationMs > gOpt.maxDurationMs)
        throw MediaError(422, "The file is " + std::to_string(p.durationMs / 1000) + " s long; the limit is " +
                                  std::to_string(gOpt.maxDurationMs / 1000) + " s");
    p.bitrate = static_cast<std::int64_t>(num(j["format"]["bit_rate"]));

    std::string fmt = j["format"]["format_name"].asString();
    if (s.demuxer == "mov") {
        std::string brand = j["format"]["tags"]["major_brand"].asString();
        if (p.kind == "audio") p.format = "m4a";
        else p.format = brand == "qt  " ? "mov" : "mp4";
    } else if (s.demuxer == "matroska") {
        static const std::set<std::string> webmV = {"vp8", "vp9", "av1"}, webmA = {"opus", "vorbis"};
        bool webm = (!v || webmV.count(p.videoCodec)) && (!a || webmA.count(p.audioCodec));
        p.format = p.kind == "audio" ? (webm ? "weba" : "") : (webm ? "webm" : "mkv");
        if (p.format.empty()) throw MediaError(415, "Matroska audio with " + p.audioCodec + " is not supported (use M4A, MP3, Ogg or FLAC)");
    } else if (s.demuxer == "ogg") {
        if (v) throw MediaError(415, "Ogg video is not supported (use MP4 or WebM)");
        p.format = "ogg";
    } else {
        if (v) throw MediaError(415, "Unsupported file");
        p.format = s.demuxer;  // mp3 | wav | flac
    }
    if (fmt.empty()) throw MediaError(422, "Not a readable video or audio file");
    p.mime = mimeOf(p.format);
    p.ext = extOf(p.format);
    return p;
}

void run(const std::vector<std::string> &args, int timeoutMs, bool hardware) { runOutput(args, timeoutMs, hardware); }

std::optional<std::int64_t> progressTimeUs(std::string_view line) {
    // "out_time_us=1234567" (newer ffmpeg) or "out_time_ms=1234567" (also microseconds, the old name)
    for (std::string_view k : {std::string_view("out_time_us="), std::string_view("out_time_ms=")}) {
        if (line.substr(0, k.size()) != k) continue;
        auto v = line.substr(k.size());
        if (v.empty() || v.size() > 18) return std::nullopt;
        std::int64_t n = 0;
        for (char c : v) {
            if (c < '0' || c > '9') return std::nullopt;  // "N/A" before the first frame
            n = n * 10 + (c - '0');
        }
        return n;
    }
    return std::nullopt;
}

void runWithProgress(const std::vector<std::string> &args, std::int64_t lengthMs, const std::function<void(double)> &onFraction,
                     int timeoutMs, bool hardware) {
    if (!available()) throw MediaError(501, "Video and audio need ffmpeg on the server (not found)");
    auto all = baseArgs();
    all.insert(all.end(), {"-progress", "pipe:1", "-nostats"});
    all.insert(all.end(), args.begin(), args.end());
    double last = -1;
    auto onLine = [&](std::string_view line) {
        if (!onFraction || lengthMs <= 0) return;
        auto us = progressTimeUs(line);
        if (!us) return;
        double f = std::clamp(static_cast<double>(*us) / 1000.0 / static_cast<double>(lengthMs), 0.0, 1.0);
        if (f - last < 0.01 && f < 1.0) return;  // whole percents are enough
        last = f;
        onFraction(f);
    };
    auto r = spawn(gFfmpegPath, all, timeoutMs > 0 ? timeoutMs : gOpt.timeoutMs, 64 << 20, onLine, hardware);
    if (r.timedOut) throw MediaError(503, "The video took too long to process (MEDIA_TIMEOUT)");
    if (r.status != 0) throw MediaError(422, "ffmpeg could not process the file" + (r.err.empty() ? "" : ": " + lastLines(r.err)));
}

std::string tryRun(const std::vector<std::string> &args, int timeoutMs, bool hardware) {
    if (!available()) return "ffmpeg not found";
    auto all = baseArgs();
    all.insert(all.end(), args.begin(), args.end());
    auto r = spawn(gFfmpegPath, all, timeoutMs > 0 ? timeoutMs : gOpt.timeoutMs, 1 << 20, {}, hardware);
    if (r.timedOut) return "timed out";
    if (r.status == 0) return "";
    // the first lines say why (a missing driver / device), the last ones only that nothing was written
    std::vector<std::string> lines;
    std::stringstream ss(r.err);
    std::string l;
    while (std::getline(ss, l) && lines.size() < 2)
        if (!l.empty()) lines.push_back(l);
    std::string out;
    for (const auto &x : lines) out += (out.empty() ? "" : " | ") + x;
    if (out.size() > 300) out = out.substr(0, 300);
    return out.empty() ? "ffmpeg exited with " + std::to_string(r.status) : out;
}

std::string runOutput(const std::vector<std::string> &args, int timeoutMs, bool hardware) {
    if (!available()) throw MediaError(501, "Video and audio need ffmpeg on the server (not found)");
    auto all = baseArgs();
    all.insert(all.end(), args.begin(), args.end());
    auto r = spawn(gFfmpegPath, all, timeoutMs > 0 ? timeoutMs : gOpt.timeoutMs, 64 << 20, {}, hardware);
    if (r.timedOut) throw MediaError(503, "The video took too long to process (MEDIA_TIMEOUT)");
    if (r.status != 0) throw MediaError(422, "ffmpeg could not process the file" + (r.err.empty() ? "" : ": " + lastLines(r.err)));
    return r.out;
}

namespace {
std::vector<std::string> input(const std::string &path, const std::string &demuxer, std::int64_t seekMs = -1) {
    std::vector<std::string> a = {"-protocol_whitelist", "file"};
    if (seekMs >= 0) {
        char t[32];
        std::snprintf(t, sizeof t, "%.3f", static_cast<double>(seekMs) / 1000.0);
        a.insert(a.end(), {"-ss", t});
    }
    a.insert(a.end(), {"-f", demuxer, "-i", path});
    return a;
}
std::string muxerOf(const std::string &format) {
    if (format == "mp4") return "mp4";
    if (format == "mov") return "mov";
    if (format == "m4a") return "ipod";
    if (format == "webm" || format == "weba") return "webm";
    if (format == "mkv") return "matroska";
    return format;  // mp3 wav ogg flac
}
}  // namespace

void clean(const std::string &in, const Probe &p, const std::string &out) {
    auto a = input(in, p.demuxer);
    if (p.kind == "video") a.insert(a.end(), {"-map", "0:V:0", "-map", "0:a:0?"});
    else a.insert(a.end(), {"-map", "0:a:0", "-vn"});
    a.insert(a.end(), {"-c", "copy", "-map_metadata", "-1", "-map_chapters", "-1", "-dn", "-sn"});
    if (p.format == "mp4" || p.format == "mov" || p.format == "m4a") a.insert(a.end(), {"-movflags", "+faststart"});
    if (p.format == "mp3") a.insert(a.end(), {"-write_id3v1", "0", "-id3v2_version", "0"});
    a.insert(a.end(), {"-f", muxerOf(p.format), out});
    run(a);
}

std::string frame(const std::string &path, const Probe &p, std::int64_t atMs) {
    if (p.kind != "video") throw MediaError(400, "Audio has no pictures (use fl_waveform)");
    std::int64_t last = std::max<std::int64_t>(0, p.durationMs - 100);
    std::int64_t at = std::clamp<std::int64_t>(atMs, 0, last);
    auto a = input(path, p.demuxer, at);
    a.insert(a.end(), {"-map", "0:V:0", "-frames:v", "1", "-f", "image2pipe", "-c:v", "png", "pipe:1"});
    auto png = runOutput(a, 60000);
    if (png.empty() && at > 0) {  // past the last decodable frame: take the first one
        auto b = input(path, p.demuxer, 0);
        b.insert(b.end(), {"-map", "0:V:0", "-frames:v", "1", "-f", "image2pipe", "-c:v", "png", "pipe:1"});
        png = runOutput(b, 60000);
    }
    if (png.empty()) throw MediaError(422, "No picture could be taken from the video");
    return png;
}

std::string waveform(const std::string &path, const Probe &p, int width, int height, const std::string &color, const std::string &background) {
    if (!p.hasAudio) throw MediaError(400, "This file has no sound to draw");
    std::string bg = background.empty() ? "" : background;
    std::string filter = "[0:a:0]aformat=channel_layouts=mono,showwavespic=s=" + std::to_string(width) + "x" + std::to_string(height) +
                         ":colors=0x" + color + "[w]";
    auto a = input(path, p.demuxer);
    if (!bg.empty()) {
        a.insert(a.end(), {"-f", "lavfi", "-i", "color=c=0x" + bg + ":s=" + std::to_string(width) + "x" + std::to_string(height)});
        filter += ";[1:v][w]overlay=format=auto[o]";
        a.insert(a.end(), {"-filter_complex", filter, "-map", "[o]"});
    } else {
        a.insert(a.end(), {"-filter_complex", filter, "-map", "[w]"});
    }
    a.insert(a.end(), {"-frames:v", "1", "-f", "image2pipe", "-c:v", "png", "pipe:1"});
    auto png = runOutput(a, 120000);
    if (png.empty()) throw MediaError(422, "No sound wave could be drawn");
    return png;
}

// ---------------------------------------------------------------- temp files

void setTempRoot(const std::string &dir) {
    std::lock_guard<std::mutex> lk(gTmpMutex);
    gTmpRoot = dir + "/media";
    fs::create_directories(gTmpRoot);
}

namespace {
std::string randomName() {
    static thread_local std::mt19937_64 rng{std::random_device{}()};
    static const char *abc = "abcdefghijklmnopqrstuvwxyz0123456789";
    std::string s;
    for (int i = 0; i < 20; i++) s += abc[rng() % 36];
    return s;
}
std::string tmpRoot() {
    std::lock_guard<std::mutex> lk(gTmpMutex);
    fs::create_directories(gTmpRoot);
    return gTmpRoot;
}
}  // namespace

TempFile::TempFile(const std::string &ext) : path_(tmpRoot() + "/" + randomName() + (ext.empty() ? "" : "." + ext)) {}
TempFile::~TempFile() {
    std::error_code ec;
    fs::remove(path_, ec);
}
TempDir::TempDir() : path_(tmpRoot() + "/" + randomName()) { fs::create_directories(path_); }
TempDir::~TempDir() {
    std::error_code ec;
    fs::remove_all(path_, ec);
}

void writeFile(const std::string &path, std::string_view bytes) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!f) throw MediaError(500, "Cannot write a temporary file");
}

std::string readFile(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw MediaError(500, "Cannot read " + fs::path(path).filename().string());
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

}  // namespace imagepp::video
