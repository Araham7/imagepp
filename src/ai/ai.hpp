#pragma once
/* AI features (Stage 10d), all on the CPU, no outside service, no paid API.

     tagging       MobileNetV2 (ImageNet, ONNX)        -> tags like "cat", "animal", "egyptian-cat"
     OCR           Tesseract                           -> the text written in a picture
     background    U^2-Net-p (salient object, ONNX)    -> e_background_removal (transparent background)
     moderation    Yahoo open_nsfw (Caffe)             -> a 0..1 "not safe for work" score (MODERATION=auto)
     object removal OpenCV inpainting (no model)       -> POST /api/v1/images/:id/remove-object
     enhance       OpenCV, plain maths (no model)      -> e_improve (white balance, levels, local contrast)

   Models are files in AI_MODELS_DIR (tools/fetch-models.sh downloads them and checks their SHA-256;
   the Docker image has them). A feature whose model is missing is "not available": the API says so
   (501), it is never silently skipped. Built without OpenCV dnn/photo or Tesseract, nothing here is
   available (availability().built == false).

   Every function blocks (CPU work, 50 ms .. 2 s): call it inside express::offload or a worker thread.
   They take image bytes libvips can read: imagepp hands them a PNG it made itself
   (images::analysisInput), so EXIF rotation, CMYK, AVIF, PDF pages ... are already dealt with.      */

#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace imagepp::ai {

// the feature exists in this build, but its model file isn't there (HTTP 501)
class Unavailable : public std::runtime_error {
  public:
    explicit Unavailable(const std::string &what) : std::runtime_error(what) {}
};

// the input can't be used (bad mask, unreadable image ...): HTTP 400
class InputError : public std::invalid_argument {
  public:
    using std::invalid_argument::invalid_argument;
};

struct Options {
    std::string modelsDir = "./models";
    std::string ocrLanguages = "eng";  // Tesseract languages, "eng+hin"
    std::string tessdata;              // "" = Tesseract's own default (TESSDATA_PREFIX)
    int threads = 0;                   // OpenCV threads per call; 0 = OpenCV's default
};

// once at startup, before any call (later calls replace the options; models load on first use)
void configure(const Options &o);

struct Availability {
    bool built = false;      // compiled with OpenCV dnn + photo + Tesseract
    bool tagging = false;
    bool ocr = false;
    bool backgroundRemoval = false;
    bool moderation = false;
    bool objectRemoval = false;
    bool enhance = false;
    std::string modelsDir;
    std::vector<std::string> missing;  // "tagging: models/mobilenetv2-7.onnx not found", ...
};
Availability availability();

struct TagScore {
    std::string tag;   // valid imagepp tag: lowercase letters, digits, '-'
    double score = 0;  // 0..1
};

// tags with score >= minScore, best first, at most `limit`. The class name ("egyptian-cat") and its
// broader groups ("cat", "mammal", "animal"; a group's score is the sum of its classes)
std::vector<TagScore> tagImage(std::string_view bytes, double minScore = 0.3, int limit = 8);

struct OcrResult {
    std::string text;       // words Tesseract is sure about (confidence >= 60), lines kept
    double confidence = 0;  // mean word confidence 0..100 of those words
    int words = 0;
};
OcrResult readText(std::string_view bytes);

// 0 = safe .. 1 = not safe for work
double nsfwScore(std::string_view bytes);

// the picture with a transparent background (RGBA PNG); the subject's edges follow the picture
std::string removeBackground(std::string_view bytes);

// e_improve: white balance, levels, local contrast, a little colour. strength 1..100 (100 = all of it).
// Transparency is kept. Returns PNG.
std::string improve(std::string_view bytes, int strength);

// paint over what the mask marks (white = remove), from the pixels around it. `mask` is any image
// (scaled to the picture); black/transparent = keep. Returns PNG. InputError when the mask is empty
// or covers more than 40% of the picture.
std::string removeObjects(std::string_view bytes, std::string_view mask);

// the same, with boxes as fractions of the picture: {left, top, width, height}, each 0..1
struct Box {
    double x = 0, y = 0, w = 0, h = 0;
};
std::string removeObjects(std::string_view bytes, const std::vector<Box> &boxes);

// "Egyptian cat" -> "egyptian-cat" (used for the ImageNet names; exposed for tests)
std::string tagFromName(std::string_view name);

}  // namespace imagepp::ai
