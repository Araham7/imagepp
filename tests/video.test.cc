// Stage 11: video and sound - container sniffing, URL transformations, outputs, and (when ffmpeg is
// installed) probing and metadata removal of the fixtures.
#include <unistd.h>

#include <filesystem>

#include "check.hpp"
#include "video/ffmpeg.hpp"
#include "video/vtransform.hpp"

using namespace imagepp::video;

static std::string fixture(const char *name) { return test::readFile(std::string(IMAGEPP_FIXTURES) + "/" + name); }

static Probe clip() {
    Probe p;
    p.kind = "video";
    p.format = "mp4";
    p.width = 320;
    p.height = 240;
    p.fps = 25;
    p.durationMs = 3000;
    p.videoCodec = "h264";
    p.audioCodec = "aac";
    p.hasAudio = true;
    return p;
}
static Probe song() {
    Probe p;
    p.kind = "audio";
    p.format = "mp3";
    p.durationMs = 3000;
    p.audioCodec = "mp3";
    p.hasAudio = true;
    return p;
}

template <class F>
static bool refused(F &&f) {
    try {
        f();
    } catch (const VideoTransformError &) {
        return true;
    } catch (const MediaError &) {
        return true;
    }
    return false;
}

int main() {
    using test::check;

    // ---- sniff: container from the first bytes
    std::string ftyp("\0\0\0\x20" "ftypisom", 12), qt("\0\0\0\x20" "ftypqt  ", 12), m4a("\0\0\0\x20" "ftypM4A ", 12);
    check(sniff(ftyp) && sniff(ftyp)->demuxer == "mov" && !sniff(ftyp)->audioOnlyHint, "sniff mp4");
    check(sniff(qt) && sniff(qt)->demuxer == "mov", "sniff mov");
    check(sniff(m4a) && sniff(m4a)->audioOnlyHint, "sniff m4a (audio brand)");
    check(sniff(std::string("\x1a\x45\xdf\xa3\x9f\x42\x82\x84webm", 12)) && sniff(std::string("\x1a\x45\xdf\xa3", 4))->demuxer == "matroska", "sniff webm / mkv");
    check(sniff("ID3\x04") && sniff("ID3\x04")->demuxer == "mp3", "sniff mp3 (ID3)");
    check(sniff(std::string("RIFF\0\0\0\0WAVE", 12)) && sniff(std::string("RIFF\0\0\0\0WAVE", 12))->demuxer == "wav", "sniff wav");
    check(sniff("OggS\0") && sniff("fLaC\0"), "sniff ogg / flac");
    check(!sniff(std::string("RIFF\0\0\0\0WEBP", 12)), "a WebP is no video");
    check(!sniff("#EXTM3U\n#EXTINF:1,"), "a playlist is no video");
    check(!sniff(std::string("\0\0\0\x20" "ftypavif", 12)), "AVIF is a picture");
    check(isVideoFormat("webm") && isAudioFormat("flac") && !isVideoFormat("png"), "isVideoFormat / isAudioFormat");

    // ---- URL transformations
    auto v = parseVideoTransform("w_160,so_1,du_1.5,f_mp4", clip(), 4096);
    check(v.width == 160 && v.startMs == 1000 && v.durationMs == 1500 && v.format == "mp4" && !v.isPicture(), "trim + size");
    auto o = outputOf(v, clip());
    check(o.width == 160 && o.height == 120 && o.mime == "video/mp4", "output 160x120 mp4");
    auto odd = outputOf(parseVideoTransform("w_101,f_mp4", clip(), 4096), clip());
    check(odd.width % 2 == 0 && odd.height % 2 == 0, "even output sizes");
    check(parseVideoTransform("w_160,so_1,du_1.5,f_mp4", clip(), 4096).canonical() ==
              parseVideoTransform("f_mp4,du_1.5,so_1,w_160", clip(), 4096).canonical(),
          "canonical text ignores the order");
    auto poster = parseVideoTransform("so_2,w_200,r_max,f_png", clip(), 4096);
    check(poster.isPicture() && posterTimeMs(poster, clip()) == 2000, "poster at so_");
    check(posterTimeMs(parseVideoTransform("f_jpg", clip(), 4096), clip()) == 300, "poster default: a tenth in");
    auto wave = parseVideoTransform("fl_waveform,w_600,h_100,co_ff0000", song(), 4096);
    check(wave.waveform && wave.isPicture() && wave.format == "png" && wave.color == "ff0000", "waveform of a sound");
    auto mp3 = parseVideoTransform("f_mp3,br_96k", clip(), 4096);
    check(mp3.isAudioOut() && mp3.bitrate == 96000, "the sound of a video, 96k");
    auto hls = parseVideoTransform("sp_hls", clip(), 4096);
    check(hls.isStreaming() && hls.streaming == "hls", "sp_hls");
    auto trimmed = parseVideoTransform("so_1,du_1.5,sp_hls/l_logo,g_south_east", clip(), 4096);
    check(trimmed.isStreaming() && trimmed.startMs == 1000 && trimmed.durationMs == 1500 && trimmed.layerComponents.size() == 1,
          "sp_ with a trim and a layer (0.21.1)");
    check(trimmed.canonical() != hls.canonical(), "a trimmed stream is another package");
    check(refused([&] { parseVideoTransform("sp_hls,w_320", clip(), 4096); }), "sp_ refuses a size");
    check(refused([&] { parseVideoTransform("sp_hls,so_99", clip(), 4096); }), "sp_ refuses so_ after the end");
    check(refused([&] { parseVideoTransform("r_20,fl_no_watermark,f_mp4", clip(), 4096); }),
          "fl_ is no layer: r_ with fl_no_watermark on a video is refused, not ignored");
    auto l = parseVideoTransform("w_320,f_mp4/l_logo,g_north_west,w_0.25", clip(), 4096);
    check(l.layerComponents.size() == 1 && l.layerComponents[0].rfind("l_logo", 0) == 0, "a layer component");
    check(parseVideoTransform("a_90,e_grayscale,ac_none,fps_15,e_volume:50,f_mp4", clip(), 4096).angle == 90, "turn, grey, mute, fps, volume");

    const char *bad[] = {"f_jpg", "w_100", "sp_hls"};  // on a sound
    for (auto *b : bad) check(refused([&] { parseVideoTransform(b, song(), 4096); }), std::string("sound refuses ") + b);
    const char *badVideo[] = {"so_99,f_mp4", "w_99999", "r_20,f_mp4", "vc_vp9,f_mp4", "t_x", "f_gif", "a_45", "fps_99",
                              "br_1k", "e_volume:999", "sp_rtmp", "ac_left", "so_abc", "du_0", "pg_2", "b_blurred"};
    for (auto *b : badVideo) check(refused([&] { parseVideoTransform(b, clip(), 4096); }), std::string("video refuses ") + b);

    // ---- with ffmpeg: probe the fixtures, remove their metadata
    Options opt;
    setOptions(opt);
    auto tmp = std::filesystem::temp_directory_path() / ("imagepp-video-test-" + std::to_string(::getpid()));
    std::filesystem::create_directories(tmp);
    setTempRoot(tmp.string());
    bool tools = false;
    try {
        checkTools();
        tools = available();
    } catch (...) {
    }
    if (tools) {
        auto path = std::string(IMAGEPP_FIXTURES) + "/clip.mp4";
        auto p = probe(path, *sniff(fixture("clip.mp4").substr(0, 64)));
        check(p.kind == "video" && p.format == "mp4" && p.width == 320 && p.height == 240 && p.durationMs == 3000, "probe clip.mp4");
        check(p.videoCodec == "h264" && p.audioCodec == "aac" && p.hasAudio, "codecs");
        auto out = (tmp / "clean.mp4").string();
        clean(path, p, out);
        auto cleaned = test::readFile(out);
        check(!cleaned.empty() && cleaned.find("SECRET-TITLE") == std::string::npos && cleaned.find("PrivacyCam") == std::string::npos,
              "clean: title / comment gone");
        check(fixture("clip.mp4").find("SECRET-TITLE") != std::string::npos, "the fixture has the title");
        auto portrait = std::string(IMAGEPP_FIXTURES) + "/portrait.mp4";
        auto pp = probe(portrait, *sniff(fixture("portrait.mp4").substr(0, 64)));
        check(pp.width == 180 && pp.height == 320 && pp.rotation == 90, "turned phone video: shown size");
        auto tone = std::string(IMAGEPP_FIXTURES) + "/tone.mp3";
        auto tp = probe(tone, *sniff(fixture("tone.mp3").substr(0, 64)));
        check(tp.kind == "audio" && tp.format == "mp3", "probe tone.mp3");
        auto png = frame(path, p, 1000);
        check(png.size() > 100 && png.compare(1, 3, "PNG") == 0, "a frame as PNG");
        bool refusedFake = false;
        try {
            std::filesystem::path f = tmp / "fake.mp4";
            std::string head("\0\0\0\x20" "ftypisom", 12);
            {
                std::ofstream w(f, std::ios::binary);
                w << head << "this is not a video at all";
            }
            probe(f.string(), *sniff(head));
        } catch (const MediaError &) {
            refusedFake = true;
        }
        check(refusedFake, "probe refuses a broken file");
    } else {
        std::printf("(ffmpeg not found: probe / clean checks skipped)\n");
    }
    std::filesystem::remove_all(tmp);
    return test::report();
}
