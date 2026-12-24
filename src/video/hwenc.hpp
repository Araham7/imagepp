#pragma once
/* Video encoders (0.23.0): the GPU or another hardware encoder when one works, the CPU (libx264)
   always as the last step.

   VIDEO_ENCODER=auto (default) tries, in this order, at startup:
     nvenc    NVIDIA GPU               h264_nvenc
     vaapi    Intel / AMD GPU (Linux)   h264_vaapi   (VAAPI_DEVICE, default /dev/dri/renderD128)
     qsv      Intel Quick Sync          h264_qsv     (through the same VAAPI device)
     v4l2m2m  ARM boards (Raspberry Pi, Rockchip ...): the chip's own video encoder, h264_v4l2m2m
   and keeps every one that passes a small test encode. A machine without any of them does exactly
   what it did before 0.23.0: libx264. VIDEO_ENCODER=cpu | nvenc | vaapi | qsv | v4l2m2m picks one
   (with the CPU behind it).

   Only H.264 work goes to the hardware (MP4 transcodes and the HLS / DASH ladders); H.265, VP9, AV1,
   sound, posters and sprites stay on the CPU. Decoding and the filters (turn, scale, crop, watermark)
   stay on the CPU too: the finished frames are handed to the encoder.

   A job that fails on the hardware is made again with the next encoder, the CPU last
   (withEncoder). An encoder that failed VIDEO_ENCODER_FAILS (3) jobs in a row, where a later encoder
   then worked, is left out for VIDEO_ENCODER_PAUSE (600) seconds and then tried again.           */
#include <express/express.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "video/ffmpeg.hpp"

namespace imagepp::video {

enum class Encoder { Cpu, Nvenc, Vaapi, Qsv, V4l2m2m };

const char *encoderName(Encoder e);    // "cpu" | "nvenc" | "vaapi" | "qsv" | "v4l2m2m"
const char *ffmpegEncoder(Encoder e);  // "libx264" | "h264_nvenc" | ...
bool parseEncoder(const std::string &name, Encoder &out);  // the names above (not "auto")

struct EncoderOptions {
    std::string mode = "auto";                       // VIDEO_ENCODER: auto | cpu | nvenc | vaapi | qsv | v4l2m2m
    std::string vaapiDevice = "/dev/dri/renderD128";  // VAAPI_DEVICE (vaapi and qsv)
    bool check = true;                               // VIDEO_ENCODER_CHECK=false: a named encoder is used without the test encode
    int failLimit = 3;                               // VIDEO_ENCODER_FAILS
    int pauseSeconds = 600;                          // VIDEO_ENCODER_PAUSE
};
void setEncoderOptions(const EncoderOptions &o);
const EncoderOptions &encoderOptions();

// at startup, after checkTools(): test the hardware encoders. One line for the log.
std::string detectEncoders();

// the encoders a job may use now, best first; the CPU is always the last one
std::vector<Encoder> encoderChain();
// the first of encoderChain()
Encoder activeEncoder();

// runs work(encoder) with each encoder of the chain until one works and returns that one. A failure
// on the last one (the CPU) is thrown as it is. onFallback is told about each failed try.
Encoder withEncoder(const std::function<void(Encoder)> &work,
                    const std::function<void(Encoder failed, const MediaError &why)> &onFallback = {});

// for /api/v1/system and /health: mode, active, chain, what was tried and why it failed, counts
express::Json encoderStatusJson();

// ---- the ffmpeg arguments for one encoder (H.264)
// global options, before the inputs (the hardware device)
std::vector<std::string> encoderDeviceArgs(Encoder e);
// added at the end of a filter chain that ends in yuv420p frames (uploads them to the GPU)
std::string encoderUploadFilter(Encoder e);
// one MP4 transcode: quality q (1..100, crf for libx264 as before), size + frame rate of the result,
// bitrate in bits per second (0 = by quality)
std::vector<std::string> encoderTranscodeArgs(Encoder e, int crf, int q, int width, int height, double fps, std::int64_t bitrate);
// an HLS / DASH ladder: stream n at kbps, and the options shared by all streams
std::vector<std::string> encoderLadderStream(Encoder e, std::size_t n, int kbps);
std::vector<std::string> encoderLadderCommon(Encoder e, double fps);

// tests: use this chain as if it had been found at startup (the CPU is added at the end)
void setEncoderChainForTest(const std::vector<Encoder> &chain);

}  // namespace imagepp::video
