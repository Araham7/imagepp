#pragma once
// resumable upload sessions (uploads.routes.cc), used by POST /api/v1/upload with upload=<id>
#include <cstdint>
#include <map>
#include <memory>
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

// one request at a time per session (0.22.0): a lock on <sid>.lock in the sessions folder, so it also
// holds between servers that share UPLOAD_SESSIONS_DIR (an open-file-description fcntl lock: works on
// NFS too). Waits up to waitMs, then throws HttpError 423 (Locked; tus clients try again). nullptr when
// there is no such session. Released when the last copy of the pointer goes.
class UploadSessionLock;
std::shared_ptr<UploadSessionLock> lockUploadSession(const std::string &sid, int waitMs = 2000);  // blocking

}  // namespace imagepp::routes
