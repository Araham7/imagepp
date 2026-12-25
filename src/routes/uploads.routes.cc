// Resumable uploads (Stage 11): big files (videos) go up in pieces, and a broken connection only
// costs the piece that was in flight. The protocol is tus 1.0 (creation + termination), so tus
// clients work; the last step is an ordinary POST /api/v1/upload with upload=<session id>, which
// applies folder, tags, preset ... exactly like a normal upload.
//
//   POST   /api/v1/uploads          Upload-Length: <bytes>, Upload-Metadata: filename <base64>, ...
//                                   -> 201, Location: /api/v1/uploads/<id>   (key with "upload", or the
//                                   signed upload fields in Upload-Metadata: key, timestamp, signature, ...)
//   HEAD   /api/v1/uploads/<id>     -> Upload-Offset (how much arrived), Upload-Length
//   PATCH  /api/v1/uploads/<id>     Upload-Offset: <n>, Content-Type: application/offset+octet-stream, a piece
//   DELETE /api/v1/uploads/<id>     cancel
//   GET    /api/v1/uploads/<id>     the same as JSON
//
// The pieces are written straight to a file in TMP_DIR/uploads (never all in memory). Sessions are
// random 32-character ids (whoever has one may add pieces), they expire after UPLOAD_SESSION_HOURS.
#include <express/express.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <regex>
#include <thread>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <cerrno>

#include "config/config.hpp"
#include "config/pools.hpp"
#include "middlewares/auth.middleware.hpp"
#include "routes/routes.hpp"
#include "routes/uploads.hpp"

namespace fs = std::filesystem;

namespace imagepp::routes {

namespace {

std::int64_t now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// UPLOAD_SESSIONS_DIR: several servers behind a load balancer share one folder (NFS ...), or the
// balancer keeps a client on one server (sticky sessions)
std::string dir() {
    const auto &c = config::get();
    return c.uploadSessionsDir.empty() ? c.tmpDir + "/uploads" : c.uploadSessionsDir;
}

bool validSid(const std::string &s) {
    static const std::regex re("^[A-Za-z0-9]{32}$");
    return std::regex_match(s, re);
}

std::string b64decode(const std::string &in) {
    static const std::string abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    int val = 0, bits = -8;
    for (char c : in) {
        if (c == '=') break;
        auto p = abc.find(c);
        if (p == std::string::npos) {
            if (c == '-') p = 62;
            else if (c == '_') p = 63;
            else throw express::HttpError(400, "Upload-Metadata: values must be base64");
        }
        val = (val << 6) + static_cast<int>(p);
        bits += 6;
        if (bits >= 0) {
            out += static_cast<char>((val >> bits) & 0xFF);
            bits -= 8;
        }
    }
    return out;
}

std::map<std::string, std::string> parseMetadata(const std::string &h) {
    std::map<std::string, std::string> m;
    if (h.size() > 8192) throw express::HttpError(400, "Upload-Metadata is too long");
    std::size_t start = 0;
    while (start < h.size()) {
        auto comma = h.find(',', start);
        std::string pair = h.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        while (!pair.empty() && pair.front() == ' ') pair.erase(pair.begin());
        auto sp = pair.find(' ');
        std::string k = pair.substr(0, sp), v = sp == std::string::npos ? "" : b64decode(pair.substr(sp + 1));
        if (!k.empty()) m[k] = v;
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return m;
}

// 0.27.0: no global lock any more. Before, one mutex (gMutex) was held while every 1 MB piece of every
// upload was written and while each new session scanned the whole folder, so 8-64 parallel uploads
// all ended at ~4 files/s with half the CPU idle (load test). One piece at a time per session is the
// per-session file lock (lockUploadSession, since 0.22.0); the old sessions are swept at most once
// a minute, by one thread, and nobody waits for it.
std::mutex gSweepMutex;
std::atomic<std::int64_t> gLastSweep{0};

void sweep() {
    std::error_code ec;
    if (!fs::exists(dir(), ec)) return;
    auto maxAge = static_cast<std::int64_t>(config::get().uploadSessionHours) * 3600;
    for (const auto &e : fs::directory_iterator(dir(), ec)) {
        if (e.path().extension() != ".json") continue;
        try {
            auto j = express::parseJson(video::readFile(e.path().string()));
            if (now() - j["createdAt"].asInt64() > maxAge) {
                fs::remove(e.path(), ec);
                fs::path part = e.path();
                part.replace_extension(".part");
                fs::remove(part, ec);
                part.replace_extension(".lock");
                fs::remove(part, ec);
            }
        } catch (...) {
        }
    }
}

// called on session creation: sweeps when the last sweep was a minute ago or more
void maybeSweep() {
    auto t = now();
    auto last = gLastSweep.load();
    if (t - last < 60) return;
    std::unique_lock<std::mutex> lk(gSweepMutex, std::try_to_lock);
    if (!lk.owns_lock()) return;  // another thread sweeps right now
    if (!gLastSweep.compare_exchange_strong(last, t)) return;
    sweep();
}

// fcntl lock on a whole file, held by this open file (OFD locks: also between threads of one
// process); kernels / file systems without them: classic flock
bool tryLock(int fd) {
#ifdef F_OFD_SETLK
    struct flock fl {};
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    if (fcntl(fd, F_OFD_SETLK, &fl) == 0) return true;
    if (errno != EINVAL) return false;  // EAGAIN / EACCES: someone else has it
#endif
    return flock(fd, LOCK_EX | LOCK_NB) == 0;
}

void tusHeaders(express::Res &res) {
    res.set("Tus-Resumable", "1.0.0");
    res.set("Cache-Control", "no-store");
}

}  // namespace

std::optional<UploadSession> loadUploadSession(const std::string &sid) {
    if (!validSid(sid)) return std::nullopt;
    std::error_code ec;
    std::string base = dir() + "/" + sid;
    if (!fs::exists(base + ".json", ec)) return std::nullopt;
    UploadSession s;
    try {
        auto j = express::parseJson(video::readFile(base + ".json"));
        s.id = sid;
        s.length = j["length"].asUInt64();
        s.name = j["name"].asString();
        s.actor = j["actor"].asString();
        s.actorName = j["actorName"].asString();
        s.perms = j["perms"].asUInt();
        s.createdAt = j["createdAt"].asInt64();
        s.isSigned = j["signed"].asBool();
        for (const auto &k : j["fields"].getMemberNames()) s.fields[k] = j["fields"][k].asString();
    } catch (...) {
        return std::nullopt;
    }
    s.path = base + ".part";
    s.offset = fs::exists(s.path, ec) ? fs::file_size(s.path, ec) : 0;
    if (now() - s.createdAt > static_cast<std::int64_t>(config::get().uploadSessionHours) * 3600) return std::nullopt;
    return s;
}

void dropUploadSession(const std::string &sid) {
    if (!validSid(sid)) return;
    std::error_code ec;
    fs::remove(dir() + "/" + sid + ".json", ec);
    fs::remove(dir() + "/" + sid + ".part", ec);
    fs::remove(dir() + "/" + sid + ".lock", ec);  // whoever waits on it finds the session gone (404)
}

class UploadSessionLock {
  public:
    explicit UploadSessionLock(int fd) : fd_(fd) {}
    ~UploadSessionLock() { ::close(fd_); }  // closing the file lets go of the lock
    UploadSessionLock(const UploadSessionLock &) = delete;
    UploadSessionLock &operator=(const UploadSessionLock &) = delete;

  private:
    int fd_;
};

std::shared_ptr<UploadSessionLock> lockUploadSession(const std::string &sid, int waitMs) {
    if (!validSid(sid)) return nullptr;
    std::error_code ec;
    std::string base = dir() + "/" + sid;
    if (!fs::exists(base + ".json", ec)) return nullptr;
    int fd = ::open((base + ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) throw express::HttpError(500, "Cannot open the upload's lock file");
    auto lock = std::make_shared<UploadSessionLock>(fd);  // closes fd on every way out
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, waitMs));
    while (!tryLock(fd)) {
        if (std::chrono::steady_clock::now() >= deadline)
            throw express::HttpError(423, "Another request is adding to this upload right now; try again").header("Retry-After", "1");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return lock;
}

void uploadRoutes(express::Router &r, const Services &services, express::Middleware createLimit) {
    auto auth = services.auth;
    const auto &c = config::get();
    std::uint64_t maxSize = express::parseBytes(c.maxMediaSize);
    std::uint64_t maxChunk = std::min<std::uint64_t>(express::parseBytes(c.uploadChunkSize), express::parseBytes(c.maxUploadSize) + 32 * 1024);

    r.options("/uploads", [maxSize](express::Req, express::Res res) {
        tusHeaders(res);
        res.set("Tus-Version", "1.0.0");
        res.set("Tus-Extension", "creation,termination");
        res.set("Tus-Max-Size", std::to_string(maxSize));
        res.sendStatus(204);
    });

    r.post("/uploads", createLimit, [auth, maxSize, maxChunk](express::Req req, express::Res res) -> express::Task<> {
        std::string len = req.header("upload-length");
        if (len.empty() && req.is("json")) {
            const auto &b = req.json();
            if (b.isObject() && b["size"].isNumeric()) len = std::to_string(b["size"].asUInt64());
        }
        static const std::regex digits("^[0-9]{1,15}$");
        if (!std::regex_match(len, digits)) throw express::HttpError(400, "Upload-Length (the file size in bytes) is required");
        std::uint64_t length = std::stoull(len);
        if (length == 0) throw express::HttpError(400, "The file is empty");
        if (length > maxSize) throw express::HttpError(413, "The file is larger than MAX_MEDIA_SIZE (" + std::to_string(maxSize) + " bytes)");
        auto meta = parseMetadata(req.header("upload-metadata"));
        if (req.is("json")) {
            const auto &b = req.json();
            if (b.isObject() && b["metadata"].isObject())
                for (const auto &k : b["metadata"].getMemberNames()) meta[k] = b["metadata"][k].asString();
        }
        std::string name = meta.count("filename") ? meta["filename"] : meta.count("name") ? meta["name"] : "";
        meta.erase("filename");
        meta.erase("name");
        meta.erase("filetype");
        meta.erase("type");

        // who: a key / login with "upload", or a signed upload (its fields are kept and applied at the end)
        UploadSession s;
        const auto *p = middlewares::principal(req);
        if (p) {
            if (!p->can(security::Upload)) throw express::HttpError(403, "This key may not upload (needs the 'upload' permission)");
            s.actor = p->actor;
            s.actorName = p->name;
            s.perms = p->perms;
        } else {
            if (!meta.count("signature")) throw express::HttpError(401, "Send an API key, or the signed upload fields in Upload-Metadata");
            auto fields = meta;
            auto ttl = config::get().uploadSignatureTtl;
            auto t = now();
            auto who = co_await express::offload([auth, fields, t, ttl] { return auth->verifyUpload(fields, t, ttl); });
            s.actor = "signed-upload:" + who.actor;
            s.actorName = who.name;
            s.perms = security::Upload | (who.can(security::Write) ? security::Write : 0u);
            s.isSigned = true;
            s.fields = meta;
        }
        if (!s.isSigned)  // a key may also give the fields now (they can be given again at the end)
            for (const auto &[k, v] : meta)
                if (k != "key" && k != "signature" && k != "timestamp") s.fields[k] = v;

        s.id = express::crypto::randomBytes(24).toString("base64url").substr(0, 32);
        for (auto &ch : s.id)
            if (ch == '-' || ch == '_') ch = 'x';
        s.length = length;
        s.name = name.substr(0, 255);
        s.createdAt = now();
        co_await express::offload(pools::upload(), [s] {
            std::error_code ec;
            fs::create_directories(dir(), ec);
            maybeSweep();
            express::Json f(::Json::objectValue);
            for (const auto &[k, v] : s.fields) f[k] = v;
            auto j = express::obj("length", static_cast<::Json::UInt64>(s.length), "name", s.name, "actor", s.actor, "actorName",
                                  s.actorName, "perms", s.perms, "createdAt", static_cast<::Json::Int64>(s.createdAt), "signed",
                                  s.isSigned, "fields", f);
            video::writeFile(dir() + "/" + s.id + ".json", express::stringify(j));
            video::writeFile(dir() + "/" + s.id + ".part", "");
        });
        tusHeaders(res);
        res.location("/api/v1/uploads/" + s.id);
        res.set("Upload-Offset", "0");
        res.status(201).json(express::obj("id", s.id, "url", "/api/v1/uploads/" + s.id, "offset", 0, "length",
                                          static_cast<::Json::UInt64>(length), "chunkSize", static_cast<::Json::UInt64>(maxChunk)));
    });

    auto status = [](express::Req req, express::Res res) -> express::Task<> {
        std::string sid = req.param("sid");
        auto s = co_await express::offload([sid] { return loadUploadSession(sid); });
        if (!s) throw express::HttpError(404, "Upload not found (finished, cancelled or expired)");
        tusHeaders(res);
        res.set("Upload-Offset", std::to_string(s->offset));
        res.set("Upload-Length", std::to_string(s->length));
        if (req.method() == "HEAD") {
            res.status(200).send("");
            co_return;
        }
        res.json(express::obj("id", s->id, "offset", static_cast<::Json::UInt64>(s->offset), "length",
                              static_cast<::Json::UInt64>(s->length), "complete", s->offset == s->length, "name", s->name));
    };
    r.head("/uploads/:sid", status);
    r.get("/uploads/:sid", status);

    r.patch("/uploads/:sid", [maxChunk](express::Req req, express::Res res) -> express::Task<> {
        std::string sid = req.param("sid");
        std::string ct = req.header("content-type");
        if (ct.rfind("application/offset+octet-stream", 0) != 0)
            throw express::HttpError(415, "Content-Type must be application/offset+octet-stream");
        std::string off = req.header("upload-offset");
        static const std::regex digits("^[0-9]{1,15}$");
        if (!std::regex_match(off, digits)) throw express::HttpError(400, "Upload-Offset is required");
        std::uint64_t offset = std::stoull(off);
        auto body = std::make_shared<std::string>(req.body());
        if (body->size() > maxChunk) throw express::HttpError(413, "A piece may be at most " + std::to_string(maxChunk) + " bytes");
        auto newOffset = co_await express::offload(pools::upload(), [sid, offset, body]() -> std::uint64_t {
            // 0.22.0: one piece at a time per session, also between servers sharing UPLOAD_SESSIONS_DIR
            // (before, two servers could both append at the same offset)
            auto held = lockUploadSession(sid);
            if (!held) throw express::HttpError(404, "Upload not found (finished, cancelled or expired)");
            auto s = loadUploadSession(sid);
            if (!s) throw express::HttpError(404, "Upload not found (finished, cancelled or expired)");
            if (offset != s->offset)
                throw express::HttpError(409, "Upload-Offset is " + std::to_string(offset) + " but the server has " +
                                                  std::to_string(s->offset) + " bytes (HEAD to resume)")
                    .header("Upload-Offset", std::to_string(s->offset));
            if (s->offset + body->size() > s->length) throw express::HttpError(413, "More bytes than Upload-Length");
            std::ofstream f(s->path, std::ios::binary | std::ios::app);
            f.write(body->data(), static_cast<std::streamsize>(body->size()));
            f.flush();
            if (!f) throw express::HttpError(507, "The server could not store the piece (disk full?)");
            return s->offset + body->size();
        });
        tusHeaders(res);
        res.set("Upload-Offset", std::to_string(newOffset));
        res.sendStatus(204);
    });

    r.del("/uploads/:sid", [](express::Req req, express::Res res) -> express::Task<> {
        std::string sid = req.param("sid");
        bool found = co_await express::offload([sid] {
            auto held = lockUploadSession(sid);  // not while a piece is being written
            bool f = loadUploadSession(sid).has_value();
            dropUploadSession(sid);
            return f;
        });
        if (!found) throw express::HttpError(404, "Upload not found");
        tusHeaders(res);
        res.sendStatus(204);
    });
}

}  // namespace imagepp::routes
