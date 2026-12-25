#pragma once
/* Waveform data for players (0.24.0):

     /img/fl_waveform,f_json/<id>          800 points
     /img/fl_waveform,f_json,w_2000/<id>   2000 points (16..4000)

   The sound is decoded once (a media job, kept in the cache like any result) to mono 8000 Hz, then
   cut into `points` parts of (nearly) the same size; each gives its lowest and highest sample
   (samples_per_pixel is the rounded average). The answer is the JSON
   of BBC's audiowaveform tool (version 2), which wavesurfer.js and peaks.js read as it is:

     {"version": 2, "channels": 1, "sample_rate": 8000, "samples_per_pixel": 240, "bits": 8,
      "length": 800, "duration_ms": 24000, "data": [-12, 15, -30, 33, ...]}

   data holds min, max, min, max ... as 8-bit values (-128..127).                                    */
#include <cstdint>
#include <string>
#include <vector>

namespace imagepp::video {

constexpr int kPeaksRate = 8000;      // samples per second the sound is decoded to
constexpr int kPeaksDefault = 800;    // points when w_ is not given
constexpr int kPeaksMin = 16, kPeaksMax = 4000;

struct Peaks {
    int sampleRate = kPeaksRate;
    int samplesPerPixel = 1;
    std::vector<int> data;  // min, max, min, max ... (-128..127)
    int length() const { return static_cast<int>(data.size() / 2); }
};

// from a file of raw signed 16-bit little-endian mono samples (ffmpeg -f s16le -ac 1)
Peaks peaksFromPcm(const std::string &pcmPath, int points, int sampleRate = kPeaksRate);
// the same from samples in memory (tests)
Peaks peaksFromSamples(const std::vector<std::int16_t> &samples, int points, int sampleRate = kPeaksRate);
// the JSON text above
std::string peaksJson(const Peaks &p, std::int64_t durationMs);

}  // namespace imagepp::video
