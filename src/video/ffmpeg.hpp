#pragma once
/* Video and audio (Stage 11) through the ffmpeg / ffprobe programs.

   Every call runs ffmpeg as a separate process: a crash or a hang in a decoder can never take the
   server down. Untrusted files are read with
     - the demuxer chosen from the file's magic bytes (-f mov | matroska | mp3 | wav | ogg | flac),
       so ffmpeg never guesses a format (no playlists, no concat lists, no image sequences),
     - -protocol_whitelist file (nothing is fetched from the network),
     - a time limit (MEDIA_TIMEOUT) and a memory limit (FFMPEG_MEMORY) per process.

     auto kind = video::sniff(firstBytes);           // nullopt: not video / audio
     auto p = video::probe("/tmp/upload.mp4", *kind); // throws video::MediaError (415 / 422)
     video::clean(in, p, out);                         // metadata removed, moov atom first (faststart)
     auto png = video::frame(path, p, 1500);           // one picture at 1.5 s
*/
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace imagepp::video {

class MediaError : public std::runtime_error {
  public:
    MediaError(int status, const std::string &msg) : std::runtime_error(msg), status_(status) {}
    int status() const { return status_; }

  private:
    int status_;
};

struct Options {
    bool allowVideo = true;              // ALLOW_VIDEO
    bool allowAudio = true;              // ALLOW_AUDIO
    std::string ffmpeg = "ffmpeg";       // FFMPEG_PATH
    std::string ffprobe = "ffprobe";     // FFPROBE_PATH
    int maxDimension = 4096;             // MAX_VIDEO_DIMENSION: width and height of a video
    std::int64_t maxDurationMs = 3600000;  // MAX_MEDIA_DURATION (seconds in .env)
    int timeoutMs = 600000;              // MEDIA_TIMEOUT: one ffmpeg run
    std::uint64_t memoryBytes = 2ull << 30;  // FFMPEG_MEMORY: address space of one ffmpeg process
    int threads = 0;                     // FFMPEG_THREADS (0 = ffmpeg decides)
};
void setOptions(const Options &o);
const Options &options();
// are ffmpeg and ffprobe there and working? (checked once at startup; "" = yes, else why not)
std::string checkTools();
bool available();  // checkTools() was "" at startup
const std::string &encoderList();  // ffmpeg -encoders

// what the first bytes say: the demuxer to force, and a first guess of video / audio
struct Sniff {
    std::string demuxer;  // "mov" | "matroska" | "mp3" | "wav" | "ogg" | "flac"
    bool audioOnlyHint = false;  // M4A / MP3 / WAV / FLAC brands
};
std::optional<Sniff> sniff(std::string_view head);

// is this stored format a video / audio (not an image)?
bool isVideoFormat(const std::string &format);
bool isAudioFormat(const std::string &format);
inline bool isMediaFormat(const std::string &format) { return isVideoFormat(format) || isAudioFormat(format); }
std::string mimeOf(const std::string &format);
std::string extOf(const std::string &format);

struct Probe {
    std::string kind;    // "video" | "audio"
    std::string format;  // mp4 | mov | webm | mkv | m4a | mp3 | wav | ogg | flac | weba
    std::string demuxer;
    std::string mime, ext;
    int width = 0, height = 0;  // as shown (rotation applied); 0 for audio
    int rotation = 0;           // 0 / 90 / 180 / 270 (display matrix)
    double fps = 0;
    std::int64_t durationMs = 0;
    std::int64_t bitrate = 0;   // bits per second, whole file
    std::string videoCodec, audioCodec;
    int audioChannels = 0, sampleRate = 0;
    bool hasAudio = false;
    std::string json() const;   // stored with the image ("media" column)
    static Probe fromJson(const std::string &json, const std::string &format);
};

// checks a file: allowed container + codecs, size and duration limits. Throws MediaError.
Probe probe(const std::string &path, const Sniff &s);

// STRIP_METADATA: a copy without tags, GPS (©xyz), chapters, cover art and data streams; MP4 /
// MOV / M4A get their index at the front (+faststart) so they play while downloading. No re-encode.
void clean(const std::string &in, const Probe &p, const std::string &out);

// one frame (PNG bytes) at atMs (clamped to the video)
std::string frame(const std::string &path, const Probe &p, std::int64_t atMs);
// a sound wave picture (PNG): width x height, colours as rrggbb
std::string waveform(const std::string &path, const Probe &p, int width, int height, const std::string &color, const std::string &background);

// run ffmpeg with these arguments (after the fixed safety ones); throws MediaError(422) with the
// last lines of ffmpeg's messages when it fails. hardware: a GPU / hardware encoder is used (the
// memory limit then counts written memory, not the address space its driver reserves)
void run(const std::vector<std::string> &args, int timeoutMs = 0, bool hardware = false);
std::string runOutput(const std::vector<std::string> &args, int timeoutMs = 0, bool hardware = false);  // stdout
// runs ffmpeg and says why it failed ("" = it worked): its first error lines (0.23.0, the encoder test)
std::string tryRun(const std::vector<std::string> &args, int timeoutMs = 0, bool hardware = false);
// the same with ffmpeg's -progress: onFraction(0..1) as the output time grows towards lengthMs (the
// length of the result), at most once per whole percent. The output must not be stdout.
void runWithProgress(const std::vector<std::string> &args, std::int64_t lengthMs, const std::function<void(double)> &onFraction,
                     int timeoutMs = 0, bool hardware = false);
// one line of -progress output: the output time in microseconds (out_time_us= / out_time_ms=)
std::optional<std::int64_t> progressTimeUs(std::string_view line);

// a temporary file name in TMP_DIR (removed by TempFile's destructor)
class TempFile {
  public:
    explicit TempFile(const std::string &ext);
    ~TempFile();
    TempFile(const TempFile &) = delete;
    TempFile &operator=(const TempFile &) = delete;
    const std::string &path() const { return path_; }

  private:
    std::string path_;
};
class TempDir {
  public:
    TempDir();
    ~TempDir();
    TempDir(const TempDir &) = delete;
    TempDir &operator=(const TempDir &) = delete;
    const std::string &path() const { return path_; }

  private:
    std::string path_;
};
void setTempRoot(const std::string &dir);
void writeFile(const std::string &path, std::string_view bytes);
std::string readFile(const std::string &path);

}  // namespace imagepp::video
