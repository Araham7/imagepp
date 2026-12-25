#include "video/jobs.hpp"
#include "video/peaks.hpp"

#include <set>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <regex>
#include <sstream>

#include <vipspp/vipspp.hpp>

#include "video/focus.hpp"
#include "video/vtransform.hpp"

namespace fs = std::filesystem;

namespace imagepp::video {

express::Json JobSpec::toJson() const {
    return express::obj("key", key, "imageId", imageId, "version", version, "storageKey", storageKey, "format", format, "media", media,
                        "transformation", transformation, "overlayKey", overlayKey, "streamBase", streamBase, "streamPrefix", streamPrefix);
}

JobSpec JobSpec::fromJson(const express::Json &j) {
    JobSpec s;
    s.key = j["key"].asString();
    s.imageId = j["imageId"].asString();
    s.version = j["version"].asInt();
    s.storageKey = j["storageKey"].asString();
    s.format = j["format"].asString();
    s.media = j["media"].asString();
    s.transformation = j["transformation"].asString();
    s.overlayKey = j["overlayKey"].asString();
    s.streamBase = j["streamBase"].asString();
    s.streamPrefix = j["streamPrefix"].asString();
    return s;
}

bullmq::Connection connectionFromUrl(const std::string &url) {
    if (url.empty()) return bullmq::memory();
    static const std::regex re(R"(^redis://(?::([^@]*)@)?([^:/]+)(?::([0-9]+))?(?:/([0-9]+))?/?$)");
    std::smatch m;
    if (!std::regex_match(url, m, re)) throw std::runtime_error("REDIS_URL must look like redis://[:password@]host:6379[/db]");
    bullmq::RedisOptions o;
    o.password = m[1];
    o.host = m[2];
    if (m[3].matched) o.port = std::stoi(m[3]);
    if (m[4].matched) o.db = std::stoi(m[4]);
    o.prefix = "imagepp";
    return bullmq::redis(o);
}

namespace {

// a local copy of a stored file (or its own path on the local driver)
struct LocalCopy {
    std::shared_ptr<TempFile> tmp;
    std::string path;
};
LocalCopy localCopy(storage::Storage &st, const std::string &key, const std::string &ext) {
    LocalCopy c;
    if (auto p = st.localPath(key)) {
        c.path = *p;
        return c;
    }
    c.tmp = std::make_shared<TempFile>(ext);
    if (!st.getToFile(key, c.tmp->path())) throw MediaError(404, "The original file is missing");
    c.path = c.tmp->path();
    return c;
}

struct Rung {
    int height;
    int kbps;
};

std::vector<Rung> ladder(const Probe &p) {
    static const std::vector<Rung> all = {{360, 800}, {480, 1400}, {720, 2800}, {1080, 5000}, {1440, 8000}, {2160, 14000}};
    std::vector<Rung> out;
    int h = p.height;
    for (const auto &r : all)
        if (r.height <= h) out.push_back(r);
    if (out.empty()) out.push_back({std::max(2, h / 2 * 2), 600});
    if (out.size() > 4) out.erase(out.begin(), out.end() - 4);
    return out;
}

void storeTree(cache::TransformCache &cache, const std::string &dir, const std::string &prefix, const std::string &imageId,
               const std::string &skip) {
    for (const auto &e : fs::recursive_directory_iterator(dir)) {
        if (!e.is_regular_file()) continue;
        std::string rel = fs::relative(e.path(), dir).generic_string();
        if (rel == skip) continue;
        cache.storeFile(prefix + "/" + rel, imageId, e.path().string());
    }
}

// how long the result is (what ffmpeg's out_time grows towards): the trim, else the rest of the file
std::int64_t resultLengthMs(const VideoTransform &t, const Probe &p) {
    std::int64_t start = std::max<std::int64_t>(0, t.startMs);
    std::int64_t rest = std::max<std::int64_t>(0, p.durationMs - start);
    std::int64_t len = t.durationMs > 0 ? t.durationMs : t.endMs > 0 ? t.endMs - start : rest;
    return rest > 0 ? std::min(len, rest) : len;
}

void package(const JobSpec &s, const Probe &p, const VideoTransform &t, const std::string &in, cache::TransformCache &cache,
             const std::string &overlay, const std::function<void(double)> &onFraction, Encoder enc) {
    const std::string &mode = t.streaming;
    TempDir dir;
    auto rungs = ladder(p);
    // watermarks / layers: laid over the full-size picture once, then every size is made from it
    std::string split = overlay.empty() ? "[0:V:0]split=" + std::to_string(rungs.size())
                                        : "[0:V:0]scale=" + std::to_string(p.width / 2 * 2) + ":" + std::to_string(p.height / 2 * 2) +
                                              ",setsar=1[base];[base][1:v]overlay=0:0:format=auto,split=" + std::to_string(rungs.size());
    for (std::size_t i = 0; i < rungs.size(); i++) split += "[s" + std::to_string(i) + "]";
    for (std::size_t i = 0; i < rungs.size(); i++)
        // DASH wants one picture shape in an adaptation set: 16:9 at 480 rows is 854x480 (not quite 16:9), so the
        // display ratio is set to the source's on every size
        split += ";[s" + std::to_string(i) + "]scale=-2:" + std::to_string(rungs[i].height) +
                 (mode == "dash" && p.width > 0 && p.height > 0 ? ",setdar=" + std::to_string(p.width) + "/" + std::to_string(p.height)
                                                                  : ",setsar=1") +
                 ",format=yuv420p" + encoderUploadFilter(enc) + "[o" + std::to_string(i) + "]";
    std::vector<std::string> a = encoderDeviceArgs(enc);
    a.insert(a.end(), {"-protocol_whitelist", "file"});
    auto secs = [](std::int64_t ms) {
        char b[32];
        std::snprintf(b, sizeof b, "%.3f", ms / 1000.0);
        return std::string(b);
    };
    if (t.startMs > 0) a.insert(a.end(), {"-ss", secs(t.startMs)});  // a trim (0.21.1), like a transcode
    a.insert(a.end(), {"-f", p.demuxer, "-i", in});
    if (!overlay.empty()) a.insert(a.end(), {"-protocol_whitelist", "file", "-f", "png_pipe", "-i", overlay});
    std::int64_t len = t.durationMs > 0 ? t.durationMs : t.endMs > 0 ? t.endMs - std::max<std::int64_t>(0, t.startMs) : -1;
    if (len > 0) a.insert(a.end(), {"-t", secs(len)});
    a.insert(a.end(), {"-filter_complex", split});
    for (std::size_t i = 0; i < rungs.size(); i++) {
        auto n = std::to_string(i);
        a.insert(a.end(), {"-map", "[o" + n + "]"});
        auto st = encoderLadderStream(enc, i, rungs[i].kbps);
        a.insert(a.end(), st.begin(), st.end());
        if (mode == "hls" && p.hasAudio) a.insert(a.end(), {"-map", "0:a:0"});
    }
    if (mode == "dash" && p.hasAudio) a.insert(a.end(), {"-map", "0:a:0"});
    auto common = encoderLadderCommon(enc, p.fps);
    a.insert(a.end(), common.begin(), common.end());
    a.insert(a.end(), {"-force_key_frames", "expr:gte(t,n_forced*4)", "-map_metadata", "-1", "-sn", "-dn"});
    if (p.hasAudio) a.insert(a.end(), {"-c:a", "aac", "-b:a", "128k", "-ac", "2"});
    if (mode == "hls") {
        std::string map;
        for (std::size_t i = 0; i < rungs.size(); i++)
            map += (map.empty() ? "" : " ") + std::string("v:") + std::to_string(i) + (p.hasAudio ? ",a:" + std::to_string(i) : "");
        a.insert(a.end(), {"-f", "hls", "-hls_time", "4", "-hls_playlist_type", "vod", "-hls_flags", "independent_segments",
                           "-hls_segment_type", "mpegts", "-master_pl_name", "master.m3u8", "-hls_segment_filename",
                           dir.path() + "/v%v/seg%04d.ts", "-var_stream_map", map, dir.path() + "/v%v/index.m3u8"});
    } else {
        a.insert(a.end(), {"-f", "dash", "-seg_duration", "4", "-use_template", "1", "-use_timeline", "1", "-adaptation_sets",
                           p.hasAudio ? "id=0,streams=v id=1,streams=a" : "id=0,streams=v", "-init_seg_name",
                           "init-$RepresentationID$.m4s", "-media_seg_name", "chunk-$RepresentationID$-$Number%05d$.m4s",
                           dir.path() + "/manifest.mpd"});
    }
    runWithProgress(a, resultLengthMs(t, p), onFraction, 0, enc != Encoder::Cpu);

    // the main file points at the package's own URL path (it is served from another address)
    std::string mainName = mode == "hls" ? "master.m3u8" : "manifest.mpd";
    std::string text = readFile(dir.path() + "/" + mainName);
    std::string fixed;
    if (mode == "hls") {
        std::istringstream ss(text);
        std::string line;
        while (std::getline(ss, line)) {
            if (!line.empty() && line[0] != '#') line = s.streamBase + line;
            fixed += line + "\n";
        }
    } else {
        auto mpd = text.find("<MPD");
        auto close = mpd == std::string::npos ? std::string::npos : text.find('>', mpd);
        if (close == std::string::npos) throw MediaError(422, "ffmpeg made no DASH manifest");
        fixed = text.substr(0, close + 1) + "\n\t<BaseURL>" + s.streamBase + "</BaseURL>" + text.substr(close + 1);
    }
    storeTree(cache, dir.path(), s.streamPrefix, s.imageId, mainName);
    TempFile main(mode == "hls" ? "m3u8" : "mpd");
    writeFile(main.path(), fixed);
    cache.storeFile(s.key, s.imageId, main.path());  // last: when it is there, everything it names is too
}

}  // namespace

namespace {
std::int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}
}  // namespace

MediaJobs::MediaJobs(std::shared_ptr<storage::Storage> storage, std::shared_ptr<cache::TransformCache> cache, const std::string &redisUrl,
                     int workers, int maxDimension)
    : storage_(std::move(storage)), cache_(std::move(cache)), maxDim_(maxDimension), backend_(redisUrl.empty() ? "memory" : "redis") {
    auto conn = connectionFromUrl(redisUrl);
    queue_ = std::make_unique<bullmq::Queue>("media", conn);
    worker_ = std::make_unique<bullmq::Worker>(
        "media",
        [this](bullmq::Job &job) -> bullmq::Json {
            auto spec = JobSpec::fromJson(job.data);
            {
                std::lock_guard<std::mutex> lk(m_);
                known_[spec.key] = {State::Pending, "", 0, std::chrono::steady_clock::now()};
                Entry e;
                e.key = spec.key;
                e.imageId = spec.imageId;
                e.transformation = spec.transformation;
                e.state = "active";
                e.queuedAt = job.timestamp;
                e.startedAt = nowMs();
                e.spec = job.data;
                running_[spec.key] = e;
            }
            process(spec, [&](int pct) {
                {
                    std::lock_guard<std::mutex> lk(m_);
                    known_[spec.key].progress = pct;
                    if (running_.count(spec.key)) running_[spec.key].progress = pct;
                }
                try {
                    job.updateProgress(pct);  // kept with the job: other servers (REDIS_URL) see it too
                } catch (const std::exception &) {
                }
            });
            {
                std::lock_guard<std::mutex> lk(m_);
                known_[spec.key] = {State::Done, "", 100, std::chrono::steady_clock::now()};
                auto it = running_.find(spec.key);
                if (it != running_.end()) {
                    Entry e = it->second;
                    running_.erase(it);
                    e.state = "done";
                    e.progress = 100;
                    e.finishedAt = nowMs();
                    finished(std::move(e));
                }
            }
            wake(spec.key);  // the result is in the cache now
            return express::obj("key", spec.key);
        },
        bullmq::WorkerOptions{.connection = conn, .concurrency = workers, .autorun = true, .lockDurationMs = 3600 * 1000});
    worker_->on("failed", [this](const bullmq::Job &job) {
        std::string key = job.data["key"].asString();
        struct Wake {  // after m_ is let go, also on the early return
            MediaJobs *self;
            std::string key;
            bool on = false;
            ~Wake() {
                if (on) self->wake(key);
            }
        } waker{this, key};
        std::lock_guard<std::mutex> lk(m_);
        if (job.state != "failed") {
            // bullmqpp says "failed" after every failed attempt; this one will be tried again (attempts: 2,
            // 5 s later), so it is still pending: no 422, and the jobs page shows it waiting
            known_[key] = {State::Pending, "", 0, std::chrono::steady_clock::now()};
            if (auto it = running_.find(key); it != running_.end()) {
                it->second.state = "waiting";
                it->second.progress = 0;
                it->second.error = job.failedReason;
            }
            std::fprintf(stderr, "⚠️  video job %s failed (attempt %d of %d, trying again): %s\n", key.c_str(), job.attemptsMade,
                         job.opts.attempts, job.failedReason.c_str());
            return;
        }
        known_[key] = {State::Failed, job.failedReason, 0, std::chrono::steady_clock::now()};
        waker.on = true;
        Entry e;
        auto it = running_.find(key);
        if (it != running_.end()) {
            e = it->second;
            running_.erase(it);
        } else {
            e.key = key;
            e.imageId = job.data["imageId"].asString();
            e.transformation = job.data["transformation"].asString();
            e.spec = job.data;
            e.queuedAt = job.timestamp;
        }
        e.state = "failed";
        e.error = job.failedReason;
        e.finishedAt = nowMs();
        finished(std::move(e));
        std::fprintf(stderr, "⚠️  video job %s failed: %s\n", key.c_str(), job.failedReason.c_str());
    });
}

MediaJobs::~MediaJobs() {
    if (worker_) worker_->close();
}

void MediaJobs::process(const JobSpec &s, const std::function<void(int)> &progress) {
    auto probe = Probe::fromJson(s.media, s.format);
    auto src = localCopy(*storage_, s.storageKey, extOf(s.format));
    if (progress) progress(5);
    auto t = parseVideoTransform(s.transformation, probe, maxDim_);
    std::shared_ptr<TempFile> overlay;
    if (!s.overlayKey.empty()) {
        auto o = storage_->get(s.overlayKey);
        if (!o) throw MediaError(500, "The layer picture of this job is missing");
        overlay = std::make_shared<TempFile>("png");
        writeFile(overlay->path(), *o);
    }
    // 5 % when the file is here, then ffmpeg's own progress (its output time against the result's
    // length) up to 95 %, 100 % when the result is kept
    int lastPct = 5;
    auto onFraction = [&](double f) {
        int pct = 5 + static_cast<int>(f * 90);
        if (!progress || pct <= lastPct) return;
        lastPct = pct;
        progress(pct);
    };
    if (t.isPeaks()) {  // fl_waveform,f_json: the sound once as mono 8 kHz samples, folded into points (0.24.0)
        TempFile pcm("raw");
        std::vector<std::string> a = {"-protocol_whitelist", "file", "-f", probe.demuxer, "-i", src.path, "-map", "0:a:0", "-vn", "-sn", "-dn",
                                      "-map_metadata", "-1", "-ac", "1", "-ar", std::to_string(kPeaksRate), "-c:a", "pcm_s16le", "-f", "s16le",
                                      pcm.path()};
        runWithProgress(a, std::max<std::int64_t>(1, probe.durationMs), onFraction);
        if (progress) progress(95);
        Peaks peaks;
        try {
            peaks = peaksFromPcm(pcm.path(), t.width ? t.width : kPeaksDefault);
        } catch (const std::exception &e) {
            throw MediaError(422, std::string("The waveform could not be made: ") + e.what());
        }
        cache_->store(s.key, s.imageId, peaksJson(peaks, probe.durationMs));
        return;
    }
    if (t.isSprite()) {  // fl_sprite: every picture of the timeline in one sheet, one ffmpeg run (0.22.0)
        auto l = spriteLayout(t, probe);
        std::string chain = "[0:V:0]fps=1000/" + std::to_string(l.intervalMs) + ",scale=" + std::to_string(l.width) + ":" +
                            std::to_string(l.height) + ",setsar=1";
        std::string tile = "tile=" + std::to_string(l.columns) + "x" + std::to_string(l.rows);
        std::vector<std::string> a = {"-protocol_whitelist", "file", "-f", probe.demuxer, "-i", src.path};
        if (overlay) {
            a.insert(a.end(), {"-protocol_whitelist", "file", "-f", "png_pipe", "-i", overlay->path()});
            chain += "[v];[v][1:v]overlay=0:0:format=auto," + tile + "[o]";  // watermarks on every picture
        } else
            chain += "," + tile + "[o]";
        TempFile sheet("png");
        a.insert(a.end(), {"-filter_complex", chain, "-map", "[o]", "-frames:v", "1", "-an", "-sn", "-dn", "-map_metadata", "-1", "-f", "image2",
                           "-c:v", "png", sheet.path()});
        runWithProgress(a, std::max<std::int64_t>(1, probe.durationMs), onFraction);
        if (progress) progress(95);
        std::string bytes;
        try {
            auto img = vipspp::Image::load(readFile(sheet.path()));
            int q = t.quality ? t.quality : 70;
            if (t.format == "webp") bytes = img.webp({.quality = q}).toBuffer();
            else if (t.format == "png") bytes = img.png({.compression = 6}).toBuffer();
            else bytes = img.jpeg({.quality = q, .progressive = false}).toBuffer();
        } catch (const vipspp::Error &e) {
            throw MediaError(422, std::string("The timeline pictures could not be made: ") + e.what());
        }
        cache_->store(s.key, s.imageId, bytes);
        return;
    }
    // 0.23.0: H.264 goes to the GPU / hardware encoder when one works; a failure there is made again
    // with the next one, the CPU last (the progress then waits until the new run passes it)
    if (t.isStreaming()) {
        encodeWith(s.key, [&](Encoder e) { package(s, probe, t, src.path, *cache_, overlay ? overlay->path() : "", onFraction, e); });
        if (progress) progress(99);
        return;
    }
    if (needsFocus(t)) {  // g_face / g_faces / g_auto: find the crop's centre in a few frames (0.22.0)
        if (auto f = findFocus(src.path, probe, t)) {
            auto p = turned(*f, t.angle);
            t.focusX = p.x;
            t.focusY = p.y;
        }
    }
    auto out = outputOf(t, probe);
    TempFile result(out.ext);
    if (hardwareEncodable(t, probe)) {
        encodeWith(s.key, [&](Encoder e) {
            runWithProgress(ffmpegArgs(t, probe, src.path, overlay ? overlay->path() : "", result.path(), e), resultLengthMs(t, probe),
                            onFraction, 0, e != Encoder::Cpu);
        });
    } else {
        runWithProgress(ffmpegArgs(t, probe, src.path, overlay ? overlay->path() : "", result.path()), resultLengthMs(t, probe), onFraction);
    }
    if (progress) progress(95);
    std::error_code ec;
    if (fs::file_size(result.path(), ec) == 0) throw MediaError(422, "ffmpeg made an empty file");
    cache_->storeFile(s.key, s.imageId, result.path());
}

void MediaJobs::encodeWith(const std::string &key, const std::function<void(Encoder)> &work) {
    std::string failedOn;
    auto used = withEncoder(work, [&](Encoder f, const MediaError &) { failedOn += (failedOn.empty() ? "" : ",") + std::string(encoderName(f)); });
    std::lock_guard<std::mutex> lk(m_);
    if (auto it = running_.find(key); it != running_.end()) {
        it->second.encoder = encoderName(used);
        it->second.fallbackFrom = failedOn;
    }
}

MediaJobs::Status MediaJobs::status(const std::string &key) {
    std::lock_guard<std::mutex> lk(m_);
    auto it = known_.find(key);
    if (it == known_.end()) return {State::Pending, "", 0};
    return {it->second.state, it->second.error, it->second.progress};
}

std::uint64_t MediaJobs::whenSettled(const std::string &key, std::function<void()> fn) {
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = known_.find(key);
        bool settled = it != known_.end() && it->second.state != State::Pending;
        if (!settled) {
            auto id = nextWaiter_++;
            waiters_[key].emplace_back(id, std::move(fn));
            return id;
        }
    }
    fn();
    return 0;
}

void MediaJobs::forget(const std::string &key, std::uint64_t id) {
    if (!id) return;
    std::lock_guard<std::mutex> lk(m_);
    auto it = waiters_.find(key);
    if (it == waiters_.end()) return;
    std::erase_if(it->second, [id](const auto &w) { return w.first == id; });
    if (it->second.empty()) waiters_.erase(it);
}

std::size_t MediaJobs::waiting() const {
    std::lock_guard<std::mutex> lk(m_);
    std::size_t n = 0;
    for (const auto &[k, v] : waiters_) n += v.size();
    return n;
}

void MediaJobs::wake(const std::string &key) {
    std::vector<std::pair<std::uint64_t, std::function<void()>>> list;
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = waiters_.find(key);
        if (it == waiters_.end()) return;
        list = std::move(it->second);
        waiters_.erase(it);
    }
    for (auto &[id, fn] : list) {
        try {
            fn();
        } catch (...) {
        }
    }
}

MediaJobs::Status MediaJobs::request(const JobSpec &spec) {
    if (cache_->lookupAny(spec.key)) return {State::Done, "", 100};
    bool recheck = false, peek = false;
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = known_.find(spec.key);
        auto now = std::chrono::steady_clock::now();
        auto age = it == known_.end() ? std::chrono::hours(1) : now - it->second.at;
        if (it != known_.end() && it->second.state == State::Failed && age < std::chrono::seconds(60))
            return {State::Failed, it->second.error, 0};
        if (it != known_.end() && it->second.state == State::Pending && age < std::chrono::hours(2)) {
            if (age < std::chrono::seconds(60)) {
                // shared Redis queue: the job may run on another server, whose progress only the queue knows
                // (asked at most every 2 s per key)
                if (backend_ != "redis" || running_.count(spec.key) || now - it->second.peekedAt < std::chrono::seconds(2))
                    return {State::Pending, "", it->second.progress};
                it->second.peekedAt = now;
                peek = true;
            } else
                recheck = true;  // a minute on: is the job really still in the queue?
        } else {
            if (it != known_.end() && it->second.state == State::Done) known_.erase(it);  // evicted from the cache since
            known_[spec.key] = {State::Pending, "", 0, std::chrono::steady_clock::now()};
        }
    }
    if (peek) {
        int pct = 0;
        try {
            auto j = queue_->getJob(spec.key);
            if (j && j->progress.isNumeric()) pct = std::clamp(j->progress.asInt(), 0, 99);
        } catch (const std::exception &) {
        }
        std::lock_guard<std::mutex> lk(m_);
        auto &k = known_[spec.key];
        k.progress = std::max(k.progress, pct);
        return {State::Pending, "", k.progress};
    }
    if (recheck) {
        // several servers share a Redis queue, but each one only hears of its own jobs: a job that failed on
        // another server is gone from the queue while this one still thinks it is pending (0.21.1). Look
        // at most once a minute per key, and add it again when it is gone.
        std::optional<bullmq::Job> j;
        try {
            j = queue_->getJob(spec.key);
        } catch (const std::exception &) {
            std::lock_guard<std::mutex> lk(m_);
            return {State::Pending, "", known_[spec.key].progress};
        }
        bool queued = j && j->state != "completed" && j->state != "failed";
        bool done = !queued && cache_->lookupAny(spec.key);  // finished on another server meanwhile
        std::lock_guard<std::mutex> lk(m_);
        auto &k = known_[spec.key];
        auto now = std::chrono::steady_clock::now();
        if (queued) {
            k.at = now;
            return {State::Pending, "", k.progress};
        }
        if (done) {
            k = {State::Done, "", 100, now};
            return {State::Done, "", 100};
        }
        k = {State::Pending, "", 0, now};
    }
    bullmq::JobOptions o;
    o.jobId = spec.key;
    o.attempts = 2;
    o.backoff = {.type = "fixed", .delayMs = 5000};
    o.removeOnComplete = true;
    o.removeOnFail = true;
    queue_->add("render", spec.toJson(), o);
    return {State::Pending, "", 0};
}

void MediaJobs::finished(Entry e) {  // m_ held
    for (auto it = history_.begin(); it != history_.end(); ++it)
        if (it->key == e.key) {
            history_.erase(it);
            break;
        }
    history_.push_front(std::move(e));
    while (history_.size() > 100) history_.pop_back();
}

std::vector<MediaJobs::Entry> MediaJobs::list(std::size_t recent) {
    std::vector<Entry> out;
    std::set<std::string> seen;
    for (const char *state : {"active", "waiting"}) {
        for (const auto &j : queue_->getJobs(state, 0, 199)) {
            if (!seen.insert(j.id).second) continue;
            Entry e;
            e.key = j.data["key"].asString();
            e.imageId = j.data["imageId"].asString();
            e.transformation = j.data["transformation"].asString();
            e.state = state;
            e.queuedAt = j.timestamp;
            e.startedAt = j.processedOn;
            e.spec = j.data;
            if (j.progress.isNumeric()) e.progress = std::clamp(j.progress.asInt(), 0, 100);  // any server's
            std::lock_guard<std::mutex> lk(m_);
            auto k = known_.find(e.key);
            if (k != known_.end()) e.progress = std::max(e.progress, k->second.progress);
            out.push_back(std::move(e));
        }
    }
    std::lock_guard<std::mutex> lk(m_);
    for (const auto &[key, e] : running_)  // started here, maybe not reported as active yet
        if (seen.insert(key).second) out.push_back(e);
    for (std::size_t i = 0; i < history_.size() && i < recent; i++)
        if (!seen.count(history_[i].key)) out.push_back(history_[i]);
    return out;
}

bool MediaJobs::retry(const std::string &key) {
    express::Json spec;
    {
        std::lock_guard<std::mutex> lk(m_);
        for (const auto &e : history_)
            if (e.key == key && e.state == "failed") spec = e.spec;
        if (spec.isNull()) return false;
        known_.erase(key);
        // out of the list: it shows up again as waiting / running, then done or failed
        for (auto it = history_.begin(); it != history_.end();)
            it = it->key == key ? history_.erase(it) : std::next(it);
    }
    queue_->removeJob(key);
    request(JobSpec::fromJson(spec));
    return true;
}

bool MediaJobs::cancel(const std::string &key) {
    auto j = queue_->getJob(key);
    if (!j || (j->state != "waiting" && j->state != "delayed" && j->state != "prioritized")) return false;
    if (!queue_->removeJob(key)) return false;
    std::lock_guard<std::mutex> lk(m_);
    known_.erase(key);
    return true;
}

JobCounts MediaJobs::counts() {
    auto c = queue_->getJobCounts();
    // failed jobs are taken out of the queue (removeOnFail), so the queue alone says 0: count the ones this
    // server still remembers as failed (the last 100 finished)
    long long failed = 0;
    {
        std::lock_guard<std::mutex> lk(m_);
        for (const auto &e : history_)
            if (e.state == "failed") failed++;
    }
    return {c.waiting + c.delayed, c.active, c.completed, std::max<long long>(c.failed, failed), backend_};
}

}  // namespace imagepp::video
