#pragma once
/* Text tracks of a video or a sound (0.24.0): subtitles / captions and chapters.

     PUT  /api/v1/images/<id>/tracks/<track>   {"kind": "subtitles", "lang": "en", "label": "English", "text": "WEBVTT ..."}
     GET  /img/fl_subtitles:<track>/<id>        the track as WebVTT (fl_subtitles alone: the default one)
     GET  /img/fl_chapters/<id>                 the chapters as WebVTT (kind="chapters" in <track>)
     GET  /img/fl_chapters,f_json/<id>          {"chapters": [{"start": 0, "end": 12.5, "title": "Intro"}]}

   Uploads may be WebVTT or SubRip (.srt); they are checked and kept as clean WebVTT: cues sorted by
   start, times written the same way, NOTE / STYLE / REGION blocks dropped, only the standard cue
   settings (line, position, size, align, vertical) kept, "-->" never inside a cue's text. Chapters may
   also come as JSON: [{"start": 0, "title": "Intro"}, {"start": "1:30", "end": "4:00", "title": "Part 2"}].
   Nothing here touches the disk or the network (pure functions, tested in tests/video.test.cc).       */
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <express/express.hpp>

namespace imagepp::video {

class TrackError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

struct Cue {
    std::int64_t startMs = 0, endMs = 0;
    std::string id;        // the cue's own name line ("" = none)
    std::string settings;  // "line:90% align:center" (only the standard ones)
    std::string text;      // lines joined with "\n"
};

constexpr std::size_t kMaxTrackBytes = 512 * 1024;  // one uploaded track
constexpr std::size_t kMaxCues = 10000;             // cues in one subtitle track
constexpr std::size_t kMaxChapters = 500;
constexpr std::size_t kMaxCueText = 2000;           // characters of one cue
constexpr std::size_t kMaxChapterTitle = 200;
constexpr int kMaxTracks = 20;                      // tracks of one file

// "subtitles" | "captions" | "chapters" ?
bool validTrackKind(const std::string &kind);
// a track's name in URLs: a-z 0-9 _ -, 1..32 characters, starting with a letter or digit ("en", "hi-sdh")
bool validTrackId(const std::string &id);
// a language tag like en, hi, pt-BR, zh-Hant-TW ("" = not given)
bool validLang(const std::string &lang);

// "01:02:03.500", "02:03.500", "00:00:01,000" (SRT) -> milliseconds
std::optional<std::int64_t> parseStamp(std::string_view s);
// milliseconds -> "01:02:03.500" (always with hours: the form every player reads)
std::string stamp(std::int64_t ms);

// a WebVTT or SubRip text (told apart by the "WEBVTT" line) -> its cues, sorted by start.
// TrackError says what is wrong and where (cue number / line).
std::vector<Cue> parseCaptions(std::string_view text, std::size_t maxCues = kMaxCues);
// cues -> clean WebVTT
std::string toVtt(const std::vector<Cue> &cues);

// chapters: from WebVTT / SubRip text (each cue's text is the title) or from JSON (an array, or an
// object with "chapters"). Missing ends are the next chapter's start, the last one's is durationMs
// (or start + 1 s when the length is not known). Titles: plain text, one line.
std::vector<Cue> chaptersFromText(std::string_view text, std::int64_t durationMs);
std::vector<Cue> chaptersFromJson(const express::Json &j, std::int64_t durationMs);
// {"chapters": [{"start": 0, "end": 12.5, "title": "Intro"}, ...]} (seconds)
express::Json chaptersJson(const std::vector<Cue> &cues);

// what a /img request asks for when it names a track (std::nullopt: not a track request)
//   fl_subtitles            -> {subtitles, "", vtt}      fl_subtitles:en -> {subtitles, "en", vtt}
//   fl_chapters             -> {chapters, "", vtt}       fl_chapters,f_json -> {chapters, "", json}
struct TrackRequest {
    bool chapters = false;
    std::string trackId;  // "" = the default subtitle track / the chapters track
    std::string format = "vtt";  // vtt | json (chapters only)
};
// TrackError when it names a track but in a wrong way (other options, a bad name ...)
std::optional<TrackRequest> parseTrackRequest(const std::string &transforms);

}  // namespace imagepp::video
