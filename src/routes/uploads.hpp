#pragma once
// resumable upload sessions (uploads.routes.cc), used by POST /api/v1/upload with upload=<id>
#include <cstdint>
#include <map>
#include <optional>
#include <string>

#include "video/ffmpeg.hpp"

namespace imagepp::routes {

struct UploadSession {
    std::string id, name, path;
    std::uint64_t length = 0, offset = 0;
    std::string actor, actorName;
    unsigned perms = 0;
    bool isSigned = false;                      // created with signed upload fields: those are used, no others
    std::map<std::string, std::string> fields;  // folder, tags ... given when it was created
    std::int64_t createdAt = 0;
    bool complete() const { return offset == length; }
};

std::optional<UploadSession> loadUploadSession(const std::string &sid);  // blocking
void dropUploadSession(const std::string &sid);                          // blocking

}  // namespace imagepp::routes
