#pragma once
/* A video / audio upload on its way in (Stage 11): checked with ffprobe, cleaned of metadata
   (STRIP_METADATA), hashed, and a poster frame taken (placeholder, AI moderation, tags). Works on
   files: nothing is held in memory but the poster.                                                  */
#include <memory>
#include <string>

#include "video/ffmpeg.hpp"

namespace imagepp::video {

struct Ingested {
    std::shared_ptr<TempFile> file;  // the file to store (cleaned copy, or the upload itself)
    std::string path;
    Probe probe;
    std::string hash;               // sha256 hex of the stored bytes
    std::uint64_t size = 0;
    std::string poster;             // PNG of one frame (videos; "" for audio)
};

// `path` is the upload on disk; `keep` holds it alive when it is used as is
Ingested ingest(const std::string &path, std::shared_ptr<TempFile> keep, const Sniff &s, bool stripMetadata);

std::string sha256File(const std::string &path, std::uint64_t *size = nullptr);

// up to `count` frames spread over the video (AI moderation looks at all of them)
std::vector<std::string> sampleFrames(const std::string &path, const Probe &p, int count);

}  // namespace imagepp::video
