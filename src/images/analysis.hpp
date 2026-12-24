#pragma once
/* AI analysis of stored images (Stage 10d): tags, the text in the picture, a moderation score.

   On upload / replace (when switched on):
     AI_TAGGING=true   tags like "cat", "animal" are added to the image (score >= AI_TAG_MIN_SCORE,
                       at most AI_TAG_LIMIT, never over the 30-tag limit)
     AI_OCR=true       the text in the picture is stored and searchable: GET /api/v1/images?ocr=sale
   Both run in the background (AI_WORKERS threads), so uploads don't wait; "image.analyzed" is sent
   (webhook + live event) when they are done.

     MODERATION=auto   the moderation score is worked out during the upload itself, so the upload's
                       answer already says approved / pending / rejected:
                         score >= AI_MODERATION_REJECT (0.85)  -> rejected (moderatedBy "ai")
                         score >= AI_MODERATION_REVIEW (0.4)   -> pending: a person decides
                         below                                 -> approved (moderatedBy "ai")
                       If the score can't be worked out the image stays pending (never approved
                       unchecked).

   Any time: POST /api/v1/images/:id/analyze runs any of them now and returns what it found.

   The result is kept with the image ("analysis" in the image JSON) for its current version; a new
   version starts empty again.                                                                     */

#include <express/express.hpp>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "ai/ai.hpp"
#include "metadata/metadata_store.hpp"
#include "storage/storage.hpp"

namespace imagepp::images {

struct AnalysisOptions {
    bool tagging = false;
    double tagMinScore = 0.3;
    int tagLimit = 5;
    bool ocr = false;
    double reviewScore = 0.4;   // MODERATION=auto: pending from here
    double rejectScore = 0.85;  // ... rejected from here
    int workers = 1;
};

struct AnalysisTasks {
    bool tags = false, ocr = false, moderation = false;
    bool any() const { return tags || ocr || moderation; }
};

struct AnalysisResult {
    int version = 0;
    std::int64_t at = 0;  // unix seconds
    bool tagged = false;
    std::vector<ai::TagScore> tags;
    bool read = false;
    ai::OcrResult text;
    bool moderated = false;
    double score = 0;           // 0 = safe .. 1 = not safe for work
    std::string decision;       // what the score means with these thresholds: approved | pending | rejected
    std::vector<std::string> errors;  // "ocr: ..." (the other parts are still there)
};

// the stored JSON (merged: a later partial result keeps the parts it didn't redo)
express::Json analysisJson(const AnalysisResult &r);
// `json` = the stored text ("" = nothing yet); parts in `fresh` replace the stored ones
std::string mergeAnalysis(const std::string &stored, const AnalysisResult &fresh, const std::vector<std::string> &addedTags);
// approved | pending | rejected for a score
std::string decisionFor(const AnalysisOptions &o, double score);

class Analyzer {
  public:
    using OnDone = std::function<void(const metadata::ImageRecord &, const AnalysisResult &)>;

    Analyzer(std::shared_ptr<metadata::MetadataStore> meta, std::shared_ptr<storage::Storage> storage, AnalysisOptions options);
    ~Analyzer();  // stops the workers (queued work is dropped; it runs again with /analyze)
    Analyzer(const Analyzer &) = delete;
    Analyzer &operator=(const Analyzer &) = delete;

    const AnalysisOptions &options() const { return opt_; }
    // what runs in the background after an upload / replace
    AnalysisTasks onUpload() const { return {opt_.tagging, opt_.ocr, false}; }

    // blocking: the original's bytes (any format imagepp stores) -> what the AI finds.
    // Throws ai::Unavailable when a task's model is missing; other failures go into errors.
    AnalysisResult analyze(std::string_view original, const AnalysisTasks &tasks) const;
    // the current version of a stored image (404 / 410 as HttpError when gone)
    AnalysisResult analyzeStored(const metadata::ImageRecord &rec, const AnalysisTasks &tasks) const;
    // keep it with the image (merged with what is there) and add the tags it found; nullopt when the
    // image is gone or has a newer version by now. Returns the image as it is afterwards.
    std::optional<metadata::ImageRecord> save(const std::string &id, const AnalysisResult &r, bool addTags);

    // background work (onUpload tasks) for this version of the image
    void enqueue(const std::string &id, int version, const AnalysisTasks &tasks);
    void start(OnDone onDone);
    std::size_t queued() const;

  private:
    struct Job {
        std::string id;
        int version;
        AnalysisTasks tasks;
    };
    void work();

    std::shared_ptr<metadata::MetadataStore> meta_;
    std::shared_ptr<storage::Storage> storage_;
    AnalysisOptions opt_;
    OnDone onDone_;
    std::vector<std::thread> threads_;
    mutable std::mutex m_;
    std::condition_variable cv_;
    std::deque<Job> jobs_;
    bool stopping_ = false;
};

// the picture as a PNG for the models (first page / frame, EXIF rotation applied, at most maxSide)
std::string analysisInput(std::string_view original, int maxSide = 2000);

}  // namespace imagepp::images
