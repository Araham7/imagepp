// Stage 11: video and sound - container sniffing, URL transformations, outputs, and (when ffmpeg is
// installed) probing and metadata removal of the fixtures.
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <functional>

#include "check.hpp"
#include "video/ffmpeg.hpp"
#include "video/focus.hpp"
#include "video/hwenc.hpp"
#include "video/vtransform.hpp"
#include "video/peaks.hpp"
#include "video/tracks.hpp"
#include "image/faces.hpp"
#include <vips/vips.h>
#include <cmath>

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

// 0.24.0: subtitles / chapters (WebVTT + SubRip in, clean WebVTT out) and the waveform as data
static bool throwsTrack(const std::function<void()> &f, const std::string &part = "") {
    try {
        f();
    } catch (const TrackError &e) {
        return part.empty() || std::string(e.what()).find(part) != std::string::npos;
    }
    return false;
}

static void trackTests() {
    using test::check;
    check(parseStamp("00:01.500") == 1500 && parseStamp("01:02:03.004") == 3723004 && parseStamp("00:00:01,250") == 1250 &&
              parseStamp("1:05") == 65000 && parseStamp("00:01.5") == 1500,
          "parseStamp: mm:ss.mmm, hh:mm:ss.mmm, SubRip commas, no decimals, short decimals");
    check(!parseStamp("00:61.000") && !parseStamp("abc") && !parseStamp("1:2:3:4") && !parseStamp(""), "parseStamp: bad times refused");
    check(stamp(3723004) == "01:02:03.004" && stamp(0) == "00:00:00.000", "stamp: always hh:mm:ss.mmm");

    auto v = parseCaptions("\xEF\xBB\xBFWEBVTT - a title\r\n\r\nNOTE some note\r\nmore\r\n\r\nSTYLE\r\n::cue { color: red }\r\n\r\n"
                           "intro\r\n00:02.000 --> 00:03.000 align:start position:10% evil:1 line:90%\r\nSecond\r\n\r\n"
                           "00:00:00.500 --> 00:00:01.500\r\n<v Ana>Hello</v> --> there\r\nline two\r\n");
    check(v.size() == 2 && v[0].startMs == 500 && v[0].text == "<v Ana>Hello</v> --&gt; there\nline two" && v[1].id == "intro" &&
              v[1].settings == "align:start position:10% line:90%",
          "parseCaptions WebVTT: BOM, CRLF, NOTE / STYLE dropped, sorted, ids, only standard settings, no --> in text");
    auto out = toVtt(v);
    check(out.rfind("WEBVTT\n\n00:00:00.500 --> 00:00:01.500\n", 0) == 0 && out.find("intro\n00:00:02.000 --> 00:00:03.000 align:start") != std::string::npos &&
              out.find("STYLE") == std::string::npos && out.find("\r") == std::string::npos,
          "toVtt: clean WebVTT");
    auto again = parseCaptions(out);
    check(again.size() == 2 && toVtt(again) == out, "toVtt output reads back the same");
    auto srt = parseCaptions("1\n00:00:01,000 --> 00:00:02,500\n<font color=\"red\">Namaste</font>\n\n2\n00:00:03,000 --> 00:00:04,000 X1:10\n{\\an8}Upar\n");
    check(srt.size() == 2 && srt[0].endMs == 2500 && srt[0].text == "Namaste" && srt[1].text == "Upar", "parseCaptions SubRip: numbers, commas, <font> / {\\an8} removed");
    check(throwsTrack([] { parseCaptions("WEBVTT\n\n00:02.000 --> 00:01.000\nx\n"); }, "end must come after"), "a cue that ends before it starts is refused");
    check(throwsTrack([] { parseCaptions("WEBVTT\n\nhello\nworld\n"); }, "time line"), "a cue without times is refused (with its line)");
    check(throwsTrack([] { parseCaptions("just some text"); }), "text that is neither WebVTT nor SubRip is refused");
    check(throwsTrack([] { parseCaptions("WEBVTT\n"); }, "no cues"), "WebVTT without cues is refused");
    check(throwsTrack([] { parseCaptions(std::string("WEBVTT\n\n00:00.000 --> 00:01.000\n\xFF\xFE\n")); }, "UTF-8"), "text that is not UTF-8 is refused");
    check(throwsTrack([] { parseCaptions("WEBVTT\n\n" + std::string(kMaxTrackBytes, 'a')); }, "KB"), "a track over 512 KB is refused");
    std::string many = "WEBVTT\n";
    for (int i = 0; i < 12; i++) many += "\n00:00:0" + std::to_string(i % 10) + ".000 --> 00:00:0" + std::to_string(i % 10) + ".500\nx\n";
    check(throwsTrack([&] { parseCaptions(many, 10); }, "cues"), "too many cues are refused");

    auto ch = chaptersFromJson(express::parseJson(R"([{"start": "1:30", "title": "Two <b>B</b>"}, {"start": 0, "title": " One\n &amp; only "}, {"start": 150, "end": 170, "title": "Three"}])"), 200000);
    check(ch.size() == 3 && ch[0].startMs == 0 && ch[0].endMs == 90000 && ch[0].text == "One & only" && ch[1].text == "Two B" && ch[1].endMs == 150000 &&
              ch[2].endMs == 170000,
          "chaptersFromJson: sorted, '1:30' and seconds, missing ends = next start, titles plain text");
    auto last = chaptersFromJson(express::parseJson(R"({"chapters": [{"start": 0, "title": "All"}]})"), 42000);
    check(last.size() == 1 && last[0].endMs == 42000, "chaptersFromJson: the last chapter ends at the end of the file");
    check(throwsTrack([] { chaptersFromJson(express::parseJson(R"([{"start": 0, "title": ""}])"), 1000); }, "no title"), "a chapter without a title is refused");
    check(throwsTrack([] { chaptersFromJson(express::parseJson(R"([{"start": 5, "title": "a"}, {"start": 5, "title": "b"}])"), 9000); }, "two chapters"),
          "two chapters at the same time are refused");
    check(throwsTrack([] { chaptersFromJson(express::parseJson(R"([{"start": 50, "title": "late"}])"), 9000); }, "after the end"), "a chapter after the end is refused");
    auto chv = chaptersFromText("WEBVTT\n\n00:00.000 --> 00:05.000\n<b>Intro</b>\n\n00:05.000 --> 00:09.000\nMain\n", 9000);
    check(chv.size() == 2 && chv[0].text == "Intro", "chaptersFromText: WebVTT chapters, titles plain");
    auto js = chaptersJson(ch);
    check(js["chapters"].size() == 3 && js["chapters"][1]["start"].asDouble() == 90.0 && js["chapters"][1]["title"].asString() == "Two B",
          "chaptersJson: seconds + titles");

    check(validTrackId("en") && validTrackId("hi-sdh") && validTrackId("chapters") && !validTrackId("") && !validTrackId("EN") &&
              !validTrackId("-x") && !validTrackId("a/b") && !validTrackId(std::string(33, 'a')),
          "validTrackId");
    check(validLang("") && validLang("en") && validLang("pt-BR") && validLang("zh-Hant-TW") && !validLang("e") && !validLang("en_US") && !validLang("<x>"),
          "validLang");
    auto r1 = parseTrackRequest("fl_subtitles");
    auto r2 = parseTrackRequest("fl_subtitles:hi-sdh,f_vtt");
    auto r3 = parseTrackRequest("fl_chapters,f_json");
    check(r1 && !r1->chapters && r1->trackId.empty() && r2 && r2->trackId == "hi-sdh" && r3 && r3->chapters && r3->format == "json" &&
              !parseTrackRequest("w_100,f_mp4") && !parseTrackRequest("fl_sprite,f_vtt"),
          "parseTrackRequest: subtitles (default / named), chapters JSON; other transformations are no track request");
    check(throwsTrack([] { parseTrackRequest("fl_subtitles,w_100"); }) && throwsTrack([] { parseTrackRequest("fl_subtitles/w_100"); }) &&
              throwsTrack([] { parseTrackRequest("fl_subtitles,f_json"); }) && throwsTrack([] { parseTrackRequest("fl_subtitles:BAD"); }),
          "parseTrackRequest: other options, JSON subtitles and bad names are refused");
}

static void peaksTests() {
    using test::check;
    std::vector<std::int16_t> s;
    for (int i = 0; i < 1000; i++) s.push_back(static_cast<std::int16_t>(i < 500 ? (i % 2 ? 16384 : -16384) : (i % 2 ? 32767 : -32768)));
    auto p = peaksFromSamples(s, 16);
    check(p.samplesPerPixel == 63 && p.length() == 16 && p.data[0] == -64 && p.data[1] == 64 && p.data.back() == 127 && p.data[30] == -128,
          "peaksFromSamples: min / max per part, 16 -> 8 bits");
    auto none = peaksFromSamples({}, 800);
    check(none.length() == 0 && peaksJson(none, 0).find("\"data\":[]") != std::string::npos, "no samples: no points");
    auto json = express::parseJson(peaksJson(p, 125));
    check(json["version"].asInt() == 2 && json["channels"].asInt() == 1 && json["bits"].asInt() == 8 && json["sample_rate"].asInt() == 8000 &&
              json["length"].asInt() == 16 && json["data"].size() == 32 && json["duration_ms"].asInt() == 125,
          "peaksJson: audiowaveform version 2");
    auto tmp = std::filesystem::temp_directory_path() / ("ipp-peaks-" + std::to_string(::getpid()) + ".raw");
    {
        std::ofstream f(tmp, std::ios::binary);
        for (auto v : s) {
            unsigned char b[2] = {static_cast<unsigned char>(static_cast<std::uint16_t>(v) & 0xFF), static_cast<unsigned char>(static_cast<std::uint16_t>(v) >> 8)};
            f.write(reinterpret_cast<const char *>(b), 2);
        }
    }
    auto fromFile = peaksFromPcm(tmp.string(), 16);
    check(fromFile.data == p.data && fromFile.samplesPerPixel == p.samplesPerPixel, "peaksFromPcm: the same as from memory (little-endian s16)");
    std::filesystem::remove(tmp);

    auto song = [] {
        Probe q;
        q.kind = "audio";
        q.format = "mp3";
        q.durationMs = 3000;
        q.audioCodec = "mp3";
        q.hasAudio = true;
        return q;
    }();
    auto t = parseVideoTransform("fl_waveform,f_json,w_500", song, 4096);
    check(t.isPeaks() && !t.isPicture() && t.width == 500 && outputOf(t, song).ext == "json" && outputOf(t, song).mime == "application/json",
          "fl_waveform,f_json: the waveform as data, w_ = points");
    check(parseVideoTransform("fl_waveform,f_json", song, 4096).canonical() != t.canonical(), "fl_waveform,f_json: the points are in the cache key");
    check(parseVideoTransform("fl_waveform,w_500", song, 4096).isPicture(), "fl_waveform without f_json is still the PNG");
    auto bad = [&](const std::string &tx) {
        try {
            parseVideoTransform(tx, song, 4096);
        } catch (const VideoTransformError &) {
            return true;
        }
        return false;
    };
    check(bad("fl_waveform,f_json,h_100") && bad("fl_waveform,f_json,w_8") && bad("fl_waveform,f_json,w_4001") && bad("f_json") &&
              bad("fl_waveform,f_json,co_ff0000") && bad("fl_waveform,f_json,so_1"),
          "fl_waveform,f_json takes only w_ (16..4000) and needs fl_waveform");
    Probe silent;
    silent.kind = "video";
    silent.format = "mp4";
    silent.width = 320;
    silent.height = 240;
    silent.durationMs = 3000;
    silent.videoCodec = "h264";
    silent.hasAudio = false;
    try {
        parseVideoTransform("fl_waveform,f_json", silent, 4096);
        check(false, "fl_waveform,f_json on a video without sound is refused");
    } catch (const VideoTransformError &) {
        check(true, "fl_waveform,f_json on a video without sound is refused");
    }
}

int main() {
    trackTests();
    peaksTests();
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

        // ---- 0.22: real progress from ffmpeg's -progress (was only 5 / 95 / 100)
        check(progressTimeUs("out_time_us=1500000") == 1500000, "progress line: out_time_us");
        check(progressTimeUs("out_time_ms=250000") == 250000, "progress line: out_time_ms (microseconds too)");
        check(!progressTimeUs("out_time_us=N/A") && !progressTimeUs("frame=12") && !progressTimeUs("out_time=00:00:01.0"),
              "progress line: others ignored");
        {
            std::vector<double> seen;
            auto t = parseVideoTransform("w_160,fps_10", p, 4096);
            auto out2 = (tmp / "progress.mp4").string();
            runWithProgress(ffmpegArgs(t, p, path, "", out2), 3000, [&](double f) { seen.push_back(f); });
            bool rising = !seen.empty();
            for (std::size_t i = 1; i < seen.size(); i++) rising = rising && seen[i] >= seen[i - 1];
            check(rising && seen.back() > 0.9 && seen.back() <= 1.0, "runWithProgress: fractions rise to the end (" +
                                                                       std::to_string(seen.size()) + " reports)");
            check(std::filesystem::file_size(out2) > 1000, "runWithProgress: the file is made");
            bool threw = false;
            try {
                runWithProgress({"-f", "lavfi", "-i", "nullsrc", "-frames:v", "1", "-f", "no-such-muxer", (tmp / "x").string()}, 1000, {});
            } catch (const MediaError &e) {
                threw = e.status() == 422;
            }
            check(threw, "runWithProgress: a failing ffmpeg is a 422");
        }

        // ---- 0.23: GPU / hardware encoders with the CPU behind them (this machine has none of them)
        {
            Encoder e = Encoder::Cpu;
            check(parseEncoder("nvenc", e) && e == Encoder::Nvenc && parseEncoder("v4l2m2m", e) && e == Encoder::V4l2m2m &&
                      !parseEncoder("auto", e) && !parseEncoder("cuda", e),
                  "encoder names");
            check(std::string(ffmpegEncoder(Encoder::Vaapi)) == "h264_vaapi" && std::string(ffmpegEncoder(Encoder::Cpu)) == "libx264",
                  "ffmpeg encoder names");
            // the CPU arguments are the ones from before 0.23.0
            auto cpu = encoderTranscodeArgs(Encoder::Cpu, 25, 70, 640, 360, 30, 0);
            check(cpu == std::vector<std::string>{"-c:v", "libx264", "-preset", "veryfast", "-crf", "25", "-profile:v", "high", "-pix_fmt", "yuv420p"},
                  "cpu transcode arguments unchanged");
            check(encoderLadderCommon(Encoder::Cpu, 30) == std::vector<std::string>{"-preset", "veryfast", "-profile:v", "high", "-sc_threshold", "0"},
                  "cpu ladder arguments unchanged");
            check(encoderDeviceArgs(Encoder::Cpu).empty() && encoderUploadFilter(Encoder::Cpu).empty() && encoderUploadFilter(Encoder::Nvenc).empty(),
                  "cpu / nvenc need no device or upload");
            setEncoderOptions({.mode = "vaapi", .vaapiDevice = "/dev/dri/renderD129"});
            auto dev = encoderDeviceArgs(Encoder::Vaapi);
            check(dev.size() == 4 && dev[1] == "vaapi=va:/dev/dri/renderD129" && encoderUploadFilter(Encoder::Vaapi) == ",format=nv12,hwupload",
                  "vaapi device + upload");
            auto v4 = encoderTranscodeArgs(Encoder::V4l2m2m, 25, 70, 1280, 720, 30, 0);
            check(v4.size() == 6 && v4[1] == "h264_v4l2m2m" && v4[3] == "3151k", "v4l2m2m: a bitrate from size, fps, quality (" + v4[3] + ")");
            check(encoderTranscodeArgs(Encoder::Nvenc, 25, 70, 640, 360, 30, 2000000)[1] == "h264_nvenc", "nvenc transcode");
            check(encoderLadderStream(Encoder::Qsv, 2, 1400) ==
                      std::vector<std::string>{"-c:v:2", "h264_qsv", "-b:v:2", "1400k", "-maxrate:v:2", "1498k", "-bufsize:v:2", "2100k"},
                  "ladder stream with another encoder");

            // auto on a machine without hardware: only the CPU, as before (nothing is even tried)
            setEncoderOptions({.mode = "auto", .vaapiDevice = "/dev/no-such-gpu"});
            auto line = detectEncoders();
            check(encoderChain() == std::vector<Encoder>{Encoder::Cpu} && activeEncoder() == Encoder::Cpu, "auto without hardware: cpu (" + line + ")");
            // a named encoder that does not work: told why, the CPU is used
            setEncoderOptions({.mode = "vaapi", .vaapiDevice = "/dev/no-such-gpu"});
            line = detectEncoders();
            auto st = encoderStatusJson();
            check(encoderChain() == std::vector<Encoder>{Encoder::Cpu} && st["tried"].size() == 1 && !st["tried"][0]["ok"].asBool() &&
                      !st["tried"][0]["error"].asString().empty() && line.find("does not work here") != std::string::npos,
                  "VIDEO_ENCODER=vaapi without the device: cpu, with the reason (" + line + ")");
            // without the test it is trusted
            setEncoderOptions({.mode = "nvenc", .check = false, .failLimit = 2, .pauseSeconds = 600});
            detectEncoders();
            check((encoderChain() == std::vector<Encoder>{Encoder::Nvenc, Encoder::Cpu}), "VIDEO_ENCODER_CHECK=false: nvenc trusted");

            // a real transcode: NVENC / VAAPI / V4L2 fail here, the CPU makes the same file
            auto t = parseVideoTransform("w_160,f_mp4", p, 4096);
            check(hardwareEncodable(t, p) && !hardwareEncodable(parseVideoTransform("f_webm", p, 4096), p) &&
                      !hardwareEncodable(parseVideoTransform("vc_h265,f_mp4", p, 4096), p) &&
                      !hardwareEncodable(parseVideoTransform("sp_hls", p, 4096), p),
                  "only H.264 MP4 transcodes go to the hardware encoder here");
            for (auto hw : {Encoder::Nvenc, Encoder::Vaapi, Encoder::V4l2m2m}) {
                setEncoderChainForTest({hw});
                auto out3 = (tmp / "hw.mp4").string();
                std::filesystem::remove(out3);
                std::vector<std::string> tries, failedOn;
                auto used = withEncoder(
                    [&](Encoder e) {
                        tries.push_back(encoderName(e));
                        runWithProgress(ffmpegArgs(t, p, path, "", out3, e), 3000, {}, 0, e != Encoder::Cpu);
                    },
                    [&](Encoder f, const MediaError &) { failedOn.push_back(encoderName(f)); });
                Sniff sn{"mov", false};
                auto op = probe(out3, sn);
                check(used == Encoder::Cpu && tries.size() == 2 && failedOn == std::vector<std::string>{encoderName(hw)} &&
                          op.videoCodec == "h264" && op.width == 160 && op.hasAudio,
                      std::string("fallback ") + encoderName(hw) + " -> cpu: an H.264 file");
                auto js = encoderStatusJson();
                check(js["fallbacks"].asInt() == 1 && js["failures"][encoderName(hw)]["count"].asInt() == 1 && js["jobs"]["cpu"].asInt() == 1,
                      std::string("status counts after the ") + encoderName(hw) + " fallback");
            }
            // two failures in a row (VIDEO_ENCODER_FAILS=2): left out, the next job goes straight to the CPU
            setEncoderChainForTest({Encoder::Nvenc});
            for (int i = 0; i < 2; i++)
                withEncoder([&](Encoder e) {
                    if (e != Encoder::Cpu) throw MediaError(422, "no GPU");
                });
            check(encoderChain() == std::vector<Encoder>{Encoder::Cpu} && encoderStatusJson()["paused"].size() == 1, "left out after 2 failures");
            int calls = 0;
            withEncoder([&](Encoder e) { calls += e == Encoder::Cpu ? 1 : 100; });
            check(calls == 1, "while left out, only the CPU runs");
            // a broken file fails on every encoder: thrown, and the hardware is not blamed
            setEncoderChainForTest({Encoder::Nvenc});
            bool thrown = false;
            try {
                withEncoder([&](Encoder) { throw MediaError(422, "broken file"); });
            } catch (const MediaError &e) {
                thrown = std::string(e.what()) == "broken file";
            }
            check(thrown && encoderStatusJson()["failures"].size() == 0 && encoderChain().size() == 2,
                  "all encoders fail: the error is thrown, the hardware keeps its place");
            setEncoderOptions({});
            setEncoderChainForTest({});
        }

        // ---- 0.22: g_face / g_faces / g_auto on a video crop follow the frames (were center)
        {
            auto wide = (tmp / "wide.mp4").string();
            run({"-f", "lavfi", "-i", "color=c=black:s=640x240:d=2:r=10", "-protocol_whitelist", "file", "-i",
                 std::string(IMAGEPP_FIXTURES) + "/face.jpg", "-filter_complex", "[1:v]scale=-2:120[f];[0:v][f]overlay=420:60,format=yuv420p",
                 "-c:v", "libx264", "-preset", "veryfast", "-t", "2", "-f", "mp4", wide});
            Sniff sn{"mov", false};
            auto wp = probe(wide, sn);
            auto pick = [&](const std::string &tx) {
                auto t = parseVideoTransform(tx, wp, 4096);
                if (auto f = findFocus(wide, wp, t)) {
                    auto q = turned(*f, t.angle);
                    t.focusX = q.x;
                    t.focusY = q.y;
                }
                auto o = (tmp / "crop.mp4").string();
                run(ffmpegArgs(t, wp, wide, "", o));
                Sniff s2{"mov", false};
                auto op = probe(o, s2);
                auto png = frame(o, op, 500);
                double avg = 0;
                if (VipsImage *im = vips_image_new_from_buffer(png.data(), png.size(), "", nullptr)) {
                    vips_avg(im, &avg, nullptr);
                    g_object_unref(im);
                }
                return std::make_pair(t, avg);
            };
            auto t0 = parseVideoTransform("w_120,h_240,c_fill,g_face", wp, 4096);
            check(needsFocus(t0) && !needsFocus(parseVideoTransform("w_120,h_240,c_fill,g_north", wp, 4096)) &&
                      !needsFocus(parseVideoTransform("w_120,g_face", wp, 4096)),
                  "needsFocus: c_fill with g_face / g_faces / g_auto only");
            auto times = focusTimes(parseVideoTransform("so_1,du_1,w_120,h_240,c_fill,g_auto", wp, 4096), wp, 5);
            check(times.size() == 5 && times.front() >= 1000 && times.back() < 2000, "focusTimes: inside the kept part");
            auto r90 = turned({0.9, 0.2, 1, false}, 90);
            check(std::abs(r90.x - 0.8) < 1e-9 && std::abs(r90.y - 0.9) < 1e-9, "turned: 90 degrees clockwise");
            auto r270 = turned({0.9, 0.2, 1, false}, 270);
            check(std::abs(r270.x - 0.2) < 1e-9 && std::abs(r270.y - 0.1) < 1e-9, "turned: 270 degrees");
            auto [tc, center] = pick("w_120,h_240,c_fill");
            auto [ta, attentionAvg] = pick("w_120,h_240,c_fill,g_auto");
            check(ta.focusX > 0.6, "g_auto on a video: the attention point is on the right (" + std::to_string(ta.focusX) + ")");
            check(attentionAvg > center + 20, "g_auto on a video: the crop shows the picture, not the black middle");
            if (imagepp::image::FaceDetector::instance().available()) {
                auto [tf, faceAvg] = pick("w_120,h_240,c_fill,g_face");
                check(tf.focusX > 0.6, "g_face on a video: the face is found on the right (" + std::to_string(tf.focusX) + ")");
                check(faceAvg > center + 20, "g_face on a video: the crop shows the face");
            } else {
                std::printf("(no face detector: g_face video check skipped)\n");
            }
        }
    } else {
        std::printf("(ffmpeg not found: probe / clean checks skipped)\n");
    }
    std::filesystem::remove_all(tmp);
    return test::report();
}
