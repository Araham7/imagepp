#pragma once
/* Transformations of a video or audio file (Stage 11), the same URL style as images:

     /img/w_640,c_fill,so_2,du_10/<id>            640 px wide, 2 s to 12 s, MP4 (H.264 + AAC)
     /img/h_360,f_webm,q_60/<id>                  WebM (VP9 + Opus)
     /img/f_mp3,br_128k/<id>                      the sound only, MP3
     /img/so_3,w_400,f_jpg/<id>                   a poster: the picture at 3 s, then any image option
     /img/fl_waveform,w_800,h_120,co_4f46e5/<id>  the sound wave as a PNG
     /img/fl_waveform,f_json,w_1000/<id>          the sound wave as data: 1000 min / max points (0.24.0)
     /img/sp_hls/<id>   /img/sp_dash/<id>         adaptive streaming (HLS playlist / DASH manifest)

   Video options: w_ h_ c_(scale|fit|fill|pad|limit) g_ (with fill) b_ (pad colour) f_ q_(1..100|auto)
   br_ (bitrate: 800k, 2m) fps_ so_ eo_ du_ (seconds) a_(90|180|270) e_grayscale e_volume:<-100..400>
   ac_none (no sound) vc_(h264|h265|vp9|av1) and layers (l_<id>, l_text:..., in their own components).
   An image f_ (jpg, png, webp, avif) or fl_waveform turns it into a picture: everything but the
   video-only options then goes to the normal image renderer.                                       */
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "video/ffmpeg.hpp"
#include "video/hwenc.hpp"

namespace imagepp::video {

class VideoTransformError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

struct VideoTransform {
    int width = 0, height = 0;
    std::string crop;            // "" | scale | fit | fill | pad | limit
    std::string gravity;         // fill: center (default) | north | south | east | west | north_east ...
    std::string background;      // pad colour rrggbb (default 000000)
    std::string format;          // output: mp4 webm | mp3 m4a ogg opus wav flac | jpg png webp avif | hls dash ("" = like the source)
    std::string videoCodec;      // "" | h264 | h265 | vp9 | av1
    int quality = 0;             // 0 = default
    bool qualityAuto = false;
    std::int64_t bitrate = 0;    // bits per second (br_)
    double fps = 0;
    std::int64_t startMs = -1, endMs = -1, durationMs = -1;
    int angle = 0;               // 0 / 90 / 180 / 270 clockwise
    bool grayscale = false;
    int volume = 0;              // percent change: -100 (silent) .. 400
    bool mute = false;           // ac_none
    bool waveform = false;       // fl_waveform
    bool sprite = false;         // fl_sprite: a sheet of small pictures for a player's timeline (0.22.0)
    std::string color;           // waveform colour
    std::string streaming;       // "" | hls | dash
    bool noWatermark = false;    // fl_no_watermark
    std::vector<std::string> layerComponents;  // "l_logo,g_south_east,o_60" ... (image layer syntax)
    std::string imageText;       // poster / waveform: the options for the image renderer
    // c_fill with g_face / g_faces / g_auto: the crop's centre found in the frames (0..1 of the frame
    // after a_; -1 = none, then center). Set by the job (video/focus.hpp), not part of canonical():
    // it follows from the file and the text.
    double focusX = -1, focusY = -1;

    bool isPicture() const {
        return !sprite && !isPeaks() && (waveform || format == "jpg" || format == "png" || format == "webp" || format == "avif");
    }
    bool isPeaks() const { return waveform && format == "json"; }  // fl_waveform,f_json (0.24.0)
    bool isSprite() const { return sprite; }
    bool isAudioOut() const;
    bool isStreaming() const { return !streaming.empty(); }
    std::string canonical() const;  // stable text: same result -> same text (cache key)
};

// parse for a stored file of kind "video" / "audio" (its format decides the defaults)
VideoTransform parseVideoTransform(const std::string &text, const Probe &source, int maxDimension);

struct Output {
    std::string format, ext, mime, muxer;
    int width = 0, height = 0;  // video outputs: final frame size
};
Output outputOf(const VideoTransform &t, const Probe &source);

// fl_sprite (0.22.0): pictures every intervalMs, `columns` side by side, as many rows as needed
//   /img/fl_sprite/<id>          the sheet (JPEG; f_webp / f_png, q_, w_ = width of one picture, 40..480)
//   /img/fl_sprite,f_vtt/<id>    WebVTT: which part of the sheet shows which time (#xywh=), for players
// One ffmpeg run makes the whole sheet, so a timeline preview costs one request, not one per position.
struct SpriteLayout {
    std::int64_t intervalMs = 1000;
    int count = 1, columns = 1, rows = 1;
    int width = 160, height = 90;  // one picture
    std::string header() const;    // X-Sprite: interval=2000;count=28;columns=10;rows=3;width=160;height=90
};
SpriteLayout spriteLayout(const VideoTransform &t, const Probe &source);
// the WebVTT text: one cue per picture, pointing at spriteUrl#xywh=x,y,w,h
std::string spriteVtt(const SpriteLayout &l, std::int64_t durationMs, const std::string &spriteUrl);

// time of the poster frame: so_, else a tenth of the way in (at most 5 s)
std::int64_t posterTimeMs(const VideoTransform &t, const Probe &source);

// ffmpeg arguments: input `in` -> `out`; `overlayPng` (if not empty) is a picture of the final frame
// size with the layers / watermarks on a transparent background. encoder: who makes the H.264
// (0.23.0; other codecs and sound always use the CPU, whatever is asked)
std::vector<std::string> ffmpegArgs(const VideoTransform &t, const Probe &source, const std::string &in, const std::string &overlayPng,
                                    const std::string &out, Encoder encoder = Encoder::Cpu);
// is this transform an H.264 video that a GPU / hardware encoder may make? (MP4 transcodes)
bool hardwareEncodable(const VideoTransform &t, const Probe &source);

// is this encoder in this ffmpeg? (vc_h265 / vc_av1 need it)
bool hasEncoder(const std::string &name);

}  // namespace imagepp::video
