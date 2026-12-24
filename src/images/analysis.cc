#include "images/analysis.hpp"
#include "video/ffmpeg.hpp"

#include <vipspp/vipspp.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <set>

#include "image/media.hpp"

namespace imagepp::images {

namespace {

std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

constexpr std::size_t MAX_TAGS = 30;  // as images::normalizeTags allows

}  // namespace

std::string analysisInput(std::string_view original, int maxSide) {
    auto img = vipspp::Image::load(original, image::baseLoadOptions());  // first page / frame, EXIF rotation
    if (img.width() > maxSide || img.height() > maxSide)
        img.resize(maxSide, maxSide, vipspp::ResizeOptions{.fit = vipspp::Fit::Inside});
    return img.png({.compression = 1}).toBuffer();
}

std::string decisionFor(const AnalysisOptions &o, double score) {
    if (score >= o.rejectScore) return "rejected";
    if (score >= o.reviewScore) return "pending";
    return "approved";
}

express::Json analysisJson(const AnalysisResult &r) {
    express::Json j = express::obj("version", r.version, "at", static_cast<int64_t>(r.at));
    if (r.tagged) {
        express::Json tags(::Json::arrayValue);
        for (const auto &t : r.tags) tags.append(express::obj("tag", t.tag, "score", t.score));
        j["tags"] = tags;
    }
    if (r.read) j["text"] = express::obj("text", r.text.text, "confidence", r.text.confidence, "words", r.text.words);
    if (r.moderated) j["moderation"] = express::obj("score", r.score, "decision", r.decision, "model", "open_nsfw");
    if (!r.errors.empty()) {
        express::Json e(::Json::arrayValue);
        for (const auto &m : r.errors) e.append(m);
        j["errors"] = e;
    }
    return j;
}

std::string mergeAnalysis(const std::string &stored, const AnalysisResult &fresh, const std::vector<std::string> &addedTags) {
    express::Json old(::Json::objectValue);
    if (!stored.empty()) {
        try {
            old = express::parseJson(stored);
        } catch (const std::exception &) {
            old = express::Json(::Json::objectValue);
        }
        // another version's findings don't describe this one
        if (!old.isObject() || old.get("version", 0).asInt() != fresh.version) old = express::Json(::Json::objectValue);
    }
    express::Json now = analysisJson(fresh);
    for (const char *k : {"tags", "text", "moderation"})
        if (now.isMember(k)) old[k] = now[k];
    if (!addedTags.empty() || !old.isMember("addedTags")) {
        express::Json added = old.isMember("addedTags") ? old["addedTags"] : express::Json(::Json::arrayValue);
        std::set<std::string> have;
        for (const auto &t : added) have.insert(t.asString());
        for (const auto &t : addedTags)
            if (have.insert(t).second) added.append(t);
        old["addedTags"] = added;
    }
    old["version"] = fresh.version;
    old["at"] = static_cast<int64_t>(fresh.at);
    if (now.isMember("errors")) old["errors"] = now["errors"];
    else old.removeMember("errors");
    return express::stringify(old);
}

Analyzer::Analyzer(std::shared_ptr<metadata::MetadataStore> meta, std::shared_ptr<storage::Storage> storage, AnalysisOptions options)
    : meta_(std::move(meta)), storage_(std::move(storage)), opt_(options) {}

Analyzer::~Analyzer() {
    {
        std::lock_guard<std::mutex> lk(m_);
        stopping_ = true;
    }
    cv_.notify_all();
    for (auto &t : threads_)
        if (t.joinable()) t.join();
}

AnalysisResult Analyzer::analyze(std::string_view original, const AnalysisTasks &tasks) const {
    AnalysisResult r;
    r.at = nowSeconds();
    std::string png;
    try {
        png = analysisInput(original);
    } catch (const std::exception &e) {
        throw ai::InputError(std::string("the image could not be read for analysis: ") + e.what());
    }
    if (tasks.moderation) {
        // a missing model is not "safe": the caller decides (pending / 501)
        r.score = ai::nsfwScore(png);
        r.moderated = true;
        r.decision = decisionFor(opt_, r.score);
    }
    if (tasks.tags) {
        try {
            r.tags = ai::tagImage(png, opt_.tagMinScore, opt_.tagLimit);
            r.tagged = true;
        } catch (const ai::Unavailable &) {
            throw;
        } catch (const std::exception &e) {
            r.errors.push_back(std::string("tags: ") + e.what());
        }
    }
    if (tasks.ocr) {
        try {
            r.text = ai::readText(png);
            r.read = true;
        } catch (const ai::Unavailable &) {
            throw;
        } catch (const std::exception &e) {
            r.errors.push_back(std::string("ocr: ") + e.what());
        }
    }
    return r;
}

AnalysisResult Analyzer::analyzeStored(const metadata::ImageRecord &rec, const AnalysisTasks &tasks) const {
    std::optional<std::string> bytes;
    if (rec.isMedia()) {  // Stage 11: a video is analysed through one of its frames; audio has nothing to see
        if (rec.kind() != "video") throw express::HttpError(415, "Audio has no picture to analyse");
        auto probe = video::Probe::fromJson(rec.media, rec.format);
        std::shared_ptr<video::TempFile> tmp;
        std::string path;
        if (auto lp = storage_->localPath(rec.storageKey)) path = *lp;
        else {
            tmp = std::make_shared<video::TempFile>(probe.ext);
            if (!storage_->getToFile(rec.storageKey, tmp->path())) throw express::HttpError(410, "The original file of this video is missing");
            path = tmp->path();
        }
        try {
            bytes = video::frame(path, probe, std::min<std::int64_t>(5000, probe.durationMs / 10));
        } catch (const video::MediaError &e) {
            throw express::HttpError(e.status(), e.what());
        }
    } else {
        bytes = storage_->get(rec.storageKey);
    }
    if (!bytes) throw express::HttpError(410, "The original file of this image is missing");
    auto r = analyze(*bytes, tasks);
    r.version = rec.version;
    return r;
}

std::optional<metadata::ImageRecord> Analyzer::save(const std::string &id, const AnalysisResult &r, bool addTags) {
    auto rec = meta_->find(id);
    if (!rec || rec->version != r.version) return std::nullopt;
    std::vector<std::string> added;
    if (addTags && r.tagged) {
        std::set<std::string> have(rec->tags.begin(), rec->tags.end());
        for (const auto &t : r.tags) {
            if (have.size() >= MAX_TAGS) break;
            if (have.insert(t.tag).second) added.push_back(t.tag);
        }
        if (!added.empty()) meta_->addTags(id, added);
    }
    std::string ocr = r.read ? r.text.text : rec->ocrText;
    if (!meta_->setAnalysis(id, r.version, mergeAnalysis(rec->analysis, r, added), ocr)) return std::nullopt;
    return meta_->find(id);
}

void Analyzer::enqueue(const std::string &id, int version, const AnalysisTasks &tasks) {
    if (!tasks.any()) return;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (jobs_.size() >= 10000) return;  // a flood of uploads: the rest can be analysed by hand later
        jobs_.push_back({id, version, tasks});
    }
    cv_.notify_one();
}

std::size_t Analyzer::queued() const {
    std::lock_guard<std::mutex> lk(m_);
    return jobs_.size();
}

void Analyzer::start(OnDone onDone) {
    if (!threads_.empty()) return;
    onDone_ = std::move(onDone);
    int n = std::clamp(opt_.workers, 1, 16);
    for (int i = 0; i < n; i++) threads_.emplace_back([this] { work(); });
}

void Analyzer::work() {
    while (true) {
        Job job;
        {
            std::unique_lock<std::mutex> lk(m_);
            cv_.wait(lk, [this] { return stopping_ || !jobs_.empty(); });
            if (stopping_) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        try {
            auto rec = meta_->find(job.id);
            if (!rec || rec->version != job.version) continue;  // deleted or replaced since: its own job follows
            auto r = analyzeStored(*rec, job.tasks);
            auto saved = save(job.id, r, true);
            if (saved && onDone_) onDone_(*saved, r);
        } catch (const std::exception &e) {
            std::fprintf(stderr, "analysis of %s: %s\n", job.id.c_str(), e.what());
        }
    }
}

}  // namespace imagepp::images
