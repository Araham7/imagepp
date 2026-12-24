#include "ai/ai.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>

#ifdef IMAGEPP_HAVE_AI
#include <opencv2/core.hpp>
#include <opencv2/dnn.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/photo.hpp>
#include <tesseract/baseapi.h>
#include <tesseract/resultiterator.h>
#include <vips/vips.h>

#include "ai/complete.hpp"
#endif

namespace imagepp::ai {

namespace fs = std::filesystem;

namespace {

// model files inside AI_MODELS_DIR (tools/fetch-models.sh)
constexpr const char *TAG_MODEL = "mobilenetv2-7.onnx";
constexpr const char *CUTOUT_MODEL = "u2netp.onnx";
constexpr const char *NSFW_PROTO = "open_nsfw.prototxt";
constexpr const char *NSFW_MODEL = "open_nsfw.caffemodel";

std::mutex optMutex;
Options opt;
std::atomic<int> generation{1};  // bumped by configure(): threads reload their models

Options currentOptions() {
    std::lock_guard<std::mutex> lock(optMutex);
    return opt;
}

std::string modelPath(const char *file) { return (fs::path(currentOptions().modelsDir) / file).string(); }

bool fileThere(const std::string &p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec) && fs::file_size(p, ec) > 0;
}

}  // namespace

std::string tagFromName(std::string_view name) {
    std::string out;
    bool dash = false;
    for (unsigned char c : name) {
        if (std::isalnum(c)) {
            if (dash && !out.empty()) out += '-';
            dash = false;
            out += static_cast<char>(std::tolower(c));
        } else if (c == '\'') {
            continue;  // "jack-o'-lantern" -> "jack-o-lantern", "carpenter's kit" -> "carpenters-kit"
        } else {
            dash = true;
        }
    }
    if (out.size() > 64) out.resize(64);
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out;
}

void configure(const Options &o) {
    {
        std::lock_guard<std::mutex> lock(optMutex);
        opt = o;
    }
    generation++;
#ifdef IMAGEPP_HAVE_AI
    if (o.threads > 0) cv::setNumThreads(o.threads);
#endif
}

#ifndef IMAGEPP_HAVE_AI

Availability availability() {
    Availability a;
    a.modelsDir = currentOptions().modelsDir;
    a.missing.push_back("imagepp was built without OpenCV dnn/photo and Tesseract (apt: libopencv-dnn-dev libopencv-photo-dev "
                        "libtesseract-dev), so no AI feature is available");
    return a;
}

namespace {
[[noreturn]] void notBuilt() { throw Unavailable("AI features need imagepp built with OpenCV dnn/photo and Tesseract"); }
}  // namespace

std::vector<TagScore> tagImage(std::string_view, double, int) { notBuilt(); }
OcrResult readText(std::string_view) { notBuilt(); }
double nsfwScore(std::string_view) { notBuilt(); }
std::string removeBackground(std::string_view) { notBuilt(); }
std::string improve(std::string_view, int) { notBuilt(); }
std::string removeObjects(std::string_view, std::string_view) { notBuilt(); }
std::string removeObjects(std::string_view, const std::vector<Box> &) { notBuilt(); }

#else  // IMAGEPP_HAVE_AI

namespace {

struct ClassInfo {
    const char *name;
    const char *groups;  // "cat,mammal,animal"
};
const ClassInfo IMAGENET[] = {
#include "ai/imagenet_tags.inc"
};
constexpr int IMAGENET_CLASSES = sizeof IMAGENET / sizeof IMAGENET[0];
static_assert(IMAGENET_CLASSES == 1000, "ImageNet has 1000 classes");

// ---------------------------------------------------------------- decoding / encoding

// pictures in / out go through libvips (already there for everything else; OpenCV's own codecs would
// pull in GDAL and friends)
void vipsReady() {
    static std::once_flag once;
    std::call_once(once, [] { VIPS_INIT("imagepp-ai"); });
}

struct VipsRef {
    VipsImage *p = nullptr;
    ~VipsRef() {
        if (p) g_object_unref(p);
    }
    VipsImage **out() { return &p; }
    void reset(VipsImage *n) {
        if (p) g_object_unref(p);
        p = n;
    }
};

// 8-bit BGR or BGRA
cv::Mat decode(std::string_view bytes) {
    if (bytes.empty()) throw InputError("empty image");
    vipsReady();
    VipsRef img;
    img.p = vips_image_new_from_buffer(bytes.data(), bytes.size(), "", nullptr);
    if (!img.p) {
        vips_error_clear();
        throw InputError("the image could not be read");
    }
    auto step = [&](int rc) {
        if (rc) {
            std::string m = vips_error_buffer();
            vips_error_clear();
            throw InputError("the image could not be read: " + m);
        }
    };
    VipsRef t;
    step(vips_colourspace(img.p, t.out(), VIPS_INTERPRETATION_sRGB, nullptr));  // grey, CMYK, 16-bit ... -> sRGB
    img.reset(t.p);
    t.p = nullptr;
    if (vips_image_get_format(img.p) != VIPS_FORMAT_UCHAR) {
        step(vips_cast_uchar(img.p, t.out(), nullptr));
        img.reset(t.p);
        t.p = nullptr;
    }
    int bands = vips_image_get_bands(img.p);
    if (bands > 4 || bands == 2) {
        step(vips_extract_band(img.p, t.out(), 0, "n", bands > 4 ? 4 : 1, nullptr));
        img.reset(t.p);
        t.p = nullptr;
        bands = vips_image_get_bands(img.p);
    }
    std::size_t size = 0;
    void *mem = vips_image_write_to_memory(img.p, &size);
    if (!mem) {
        vips_error_clear();
        throw InputError("the image could not be decoded");
    }
    int w = vips_image_get_width(img.p), h = vips_image_get_height(img.p);
    cv::Mat rgb(h, w, CV_8UC(bands), mem);
    cv::Mat out;
    if (bands == 1) cv::cvtColor(rgb, out, cv::COLOR_GRAY2BGR);
    else if (bands == 3) cv::cvtColor(rgb, out, cv::COLOR_RGB2BGR);
    else cv::cvtColor(rgb, out, cv::COLOR_RGBA2BGRA);
    g_free(mem);
    return out;
}

cv::Mat bgrOf(const cv::Mat &m) {
    if (m.channels() == 3) return m;
    cv::Mat out;
    cv::cvtColor(m, out, cv::COLOR_BGRA2BGR);
    return out;
}

std::string encodePng(const cv::Mat &m) {
    vipsReady();
    cv::Mat rgb;
    if (m.channels() == 4) cv::cvtColor(m, rgb, cv::COLOR_BGRA2RGBA);
    else if (m.channels() == 3) cv::cvtColor(m, rgb, cv::COLOR_BGR2RGB);
    else rgb = m;
    if (!rgb.isContinuous()) rgb = rgb.clone();
    VipsRef img;
    img.p = vips_image_new_from_memory_copy(rgb.data, rgb.total() * rgb.elemSize(), rgb.cols, rgb.rows, rgb.channels(),
                                            VIPS_FORMAT_UCHAR);
    if (!img.p) {
        vips_error_clear();
        throw std::runtime_error("PNG encoding failed");
    }
    img.p->Type = rgb.channels() >= 3 ? VIPS_INTERPRETATION_sRGB : VIPS_INTERPRETATION_B_W;
    void *buf = nullptr;
    std::size_t len = 0;
    if (vips_pngsave_buffer(img.p, &buf, &len, "compression", 1, nullptr)) {
        vips_error_clear();
        throw std::runtime_error("PNG encoding failed");
    }
    std::string out(static_cast<const char *>(buf), len);
    g_free(buf);
    return out;
}

// shortest side to `side`, then the centre `crop` x `crop`
cv::Mat centreCrop(const cv::Mat &bgr, int side, int crop) {
    double s = double(side) / std::min(bgr.cols, bgr.rows);
    cv::Mat r;
    cv::resize(bgr, r, cv::Size(std::max(crop, int(std::lround(bgr.cols * s))), std::max(crop, int(std::lround(bgr.rows * s)))), 0, 0,
               cv::INTER_AREA);
    return r(cv::Rect((r.cols - crop) / 2, (r.rows - crop) / 2, crop, crop)).clone();
}

// RGB, 0..1, minus ImageNet mean / std
cv::Mat imagenetBlob(const cv::Mat &bgr, cv::Size size) {
    cv::Mat blob = cv::dnn::blobFromImage(bgr, 1.0 / 255.0, size, cv::Scalar(), true, false);
    const float mean[3] = {0.485f, 0.456f, 0.406f}, sd[3] = {0.229f, 0.224f, 0.225f};
    for (int c = 0; c < 3; c++) {
        cv::Mat plane(size.height, size.width, CV_32F, blob.ptr<float>(0, c));
        plane = (plane - mean[c]) / sd[c];
    }
    return blob;
}

// ---------------------------------------------------------------- models, one copy per thread

struct ThreadNets {
    int gen = 0;
    cv::dnn::Net tagger, cutout, nsfw;
    bool taggerLoaded = false, cutoutLoaded = false, nsfwLoaded = false;
};
thread_local ThreadNets nets;

void refresh() {
    int g = generation.load();
    if (nets.gen != g) nets = ThreadNets{g, {}, {}, {}, false, false, false};
}

cv::dnn::Net &tagger() {
    refresh();
    if (!nets.taggerLoaded) {
        auto p = modelPath(TAG_MODEL);
        if (!fileThere(p)) throw Unavailable("tagging needs " + p + " (run tools/fetch-models.sh)");
        nets.tagger = cv::dnn::readNetFromONNX(p);
        nets.taggerLoaded = true;
    }
    return nets.tagger;
}

cv::dnn::Net &cutoutNet() {
    refresh();
    if (!nets.cutoutLoaded) {
        auto p = modelPath(CUTOUT_MODEL);
        if (!fileThere(p)) throw Unavailable("background removal needs " + p + " (run tools/fetch-models.sh)");
        nets.cutout = cv::dnn::readNetFromONNX(p);
        nets.cutoutLoaded = true;
    }
    return nets.cutout;
}

cv::dnn::Net &nsfwNet() {
    refresh();
    if (!nets.nsfwLoaded) {
        auto proto = modelPath(NSFW_PROTO), model = modelPath(NSFW_MODEL);
        if (!fileThere(proto) || !fileThere(model))
            throw Unavailable("moderation needs " + proto + " and " + model + " (run tools/fetch-models.sh)");
        nets.nsfw = cv::dnn::readNetFromCaffe(proto, model);
        nets.nsfwLoaded = true;
    }
    return nets.nsfw;
}

struct ThreadOcr {
    int gen = 0;
    std::unique_ptr<tesseract::TessBaseAPI> api;
};
thread_local ThreadOcr ocrState;

// Tesseract prints warnings ("Estimating resolution", "Empty page") to stderr: keep the log clean
void quiet(tesseract::TessBaseAPI &api) {
    api.SetVariable("debug_file", "/dev/null");
}

tesseract::TessBaseAPI &ocrApi() {
    int g = generation.load();
    if (ocrState.gen != g || !ocrState.api) {
        auto o = currentOptions();
        auto api = std::make_unique<tesseract::TessBaseAPI>();
        const char *data = o.tessdata.empty() ? nullptr : o.tessdata.c_str();
        if (api->Init(data, o.ocrLanguages.c_str(), tesseract::OEM_LSTM_ONLY) != 0)
            throw Unavailable("OCR needs Tesseract language data for '" + o.ocrLanguages +
                              "' (apt: tesseract-ocr-eng; set TESSDATA_PREFIX or OCR_LANGUAGES)");
        quiet(*api);
        ocrState.api = std::move(api);
        ocrState.gen = g;
    }
    return *ocrState.api;
}

// Tesseract can be set up (tested once per configure())
std::mutex ocrProbeMutex;
int ocrProbeGen = 0;
bool ocrProbeOk = false;
std::string ocrProbeError;

bool ocrWorks(std::string &why) {
    std::lock_guard<std::mutex> lock(ocrProbeMutex);
    int g = generation.load();
    if (ocrProbeGen != g) {
        auto o = currentOptions();
        tesseract::TessBaseAPI api;
        const char *data = o.tessdata.empty() ? nullptr : o.tessdata.c_str();
        ocrProbeOk = api.Init(data, o.ocrLanguages.c_str(), tesseract::OEM_LSTM_ONLY) == 0;
        ocrProbeError = ocrProbeOk ? "" : "OCR: no Tesseract language data for '" + o.ocrLanguages + "' (apt: tesseract-ocr-eng)";
        api.End();
        ocrProbeGen = g;
    }
    why = ocrProbeError;
    return ocrProbeOk;
}

// ---------------------------------------------------------------- guided filter (He et al.)
// edge-aware smoothing of `p` (0..1) that follows the edges of the grey guide `I` (0..1)
cv::Mat guidedFilter(const cv::Mat &I, const cv::Mat &p, int r, double eps) {
    cv::Size k(2 * r + 1, 2 * r + 1);
    cv::Mat meanI, meanP, corrI, corrIp;
    cv::boxFilter(I, meanI, CV_32F, k);
    cv::boxFilter(p, meanP, CV_32F, k);
    cv::boxFilter(I.mul(I), corrI, CV_32F, k);
    cv::boxFilter(I.mul(p), corrIp, CV_32F, k);
    cv::Mat varI = corrI - meanI.mul(meanI);
    cv::Mat covIp = corrIp - meanI.mul(meanP);
    cv::Mat a = covIp / (varI + eps);
    cv::Mat b = meanP - a.mul(meanI);
    cv::Mat meanA, meanB;
    cv::boxFilter(a, meanA, CV_32F, k);
    cv::boxFilter(b, meanB, CV_32F, k);
    return meanA.mul(I) + meanB;
}

// one LUT per channel from a function 0..255 -> 0..255
cv::Mat lut(const std::function<double(int)> &f) {
    cv::Mat t(1, 256, CV_8U);
    for (int i = 0; i < 256; i++) t.at<uchar>(i) = cv::saturate_cast<uchar>(std::lround(f(i)));
    return t;
}

int percentile(const cv::Mat &hist, double total, double frac) {
    double acc = 0, want = total * frac;
    for (int i = 0; i < 256; i++) {
        acc += hist.at<float>(i);
        if (acc >= want) return i;
    }
    return 255;
}

cv::Mat inpaintMask(const cv::Mat &mask, cv::Size size) {
    cv::Mat m;
    cv::resize(mask, m, size, 0, 0, cv::INTER_LINEAR);
    cv::threshold(m, m, 127, 255, cv::THRESH_BINARY);
    // a little bigger than painted: the outline of an object is part of it
    int r = std::max(2, std::max(size.width, size.height) / 250);
    cv::dilate(m, m, cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(2 * r + 1, 2 * r + 1)));
    return m;
}

std::string inpaintWith(const cv::Mat &img, const cv::Mat &maskIn) {
    cv::Mat mask = inpaintMask(maskIn, img.size());
    double covered = cv::countNonZero(mask) / double(mask.total());
    if (covered == 0) throw InputError("the mask marks nothing to remove (paint the object white)");
    if (covered > 0.4) throw InputError("the mask covers more than 40% of the picture; remove smaller parts one at a time");

    return encodePng(completeImage(img, mask));
}

}  // namespace

Availability availability() {
    Availability a;
    a.built = true;
    a.modelsDir = currentOptions().modelsDir;
    auto need = [&](bool &flag, const std::string &feature, std::vector<const char *> files) {
        flag = true;
        for (auto f : files) {
            auto p = modelPath(f);
            if (!fileThere(p)) {
                flag = false;
                a.missing.push_back(feature + ": " + p + " not found (run tools/fetch-models.sh)");
            }
        }
    };
    need(a.tagging, "tagging", {TAG_MODEL});
    need(a.backgroundRemoval, "background removal", {CUTOUT_MODEL});
    need(a.moderation, "moderation", {NSFW_PROTO, NSFW_MODEL});
    std::string why;
    a.ocr = ocrWorks(why);
    if (!a.ocr) a.missing.push_back(why);
    a.objectRemoval = true;
    a.enhance = true;
    return a;
}

std::vector<TagScore> tagImage(std::string_view bytes, double minScore, int limit) {
    auto &net = tagger();
    cv::Mat img = bgrOf(decode(bytes));
    net.setInput(imagenetBlob(centreCrop(img, 256, 224), cv::Size(224, 224)));
    cv::Mat out = net.forward().reshape(1, 1);
    if (out.cols != IMAGENET_CLASSES) throw std::runtime_error("tagging model: unexpected output size");
    // softmax
    double mx;
    cv::minMaxLoc(out, nullptr, &mx);
    cv::Mat e;
    cv::exp(out - mx, e);
    e /= cv::sum(e)[0];

    std::map<std::string, double> score;
    for (int i = 0; i < IMAGENET_CLASSES; i++) {
        double p = e.at<float>(i);
        if (p < 0.005) continue;
        auto own = tagFromName(IMAGENET[i].name);
        if (!own.empty()) score[own] = std::max(score[own], p);
        std::string_view groups = IMAGENET[i].groups;
        while (!groups.empty()) {
            auto comma = groups.find(',');
            auto g = std::string(groups.substr(0, comma));
            if (!g.empty() && g != own) score[g] += p;
            groups = comma == std::string_view::npos ? std::string_view{} : groups.substr(comma + 1);
        }
    }
    std::vector<TagScore> tags;
    for (auto &[t, s] : score)
        if (s >= minScore) tags.push_back({t, std::min(1.0, std::round(s * 1000) / 1000)});
    std::sort(tags.begin(), tags.end(), [](const TagScore &a, const TagScore &b) { return a.score != b.score ? a.score > b.score : a.tag < b.tag; });
    if (limit >= 0 && int(tags.size()) > limit) tags.resize(limit);
    return tags;
}

OcrResult readText(std::string_view bytes) {
    auto &api = ocrApi();
    cv::Mat grey;
    cv::cvtColor(bgrOf(decode(bytes)), grey, cv::COLOR_BGR2GRAY);
    // Tesseract reads letters ~20-40 px high best: enlarge small pictures, shrink huge ones
    int side = std::max(grey.cols, grey.rows);
    double s = side < 1200 ? std::min(2.5, 1600.0 / side) : side > 3500 ? 3500.0 / side : 1.0;
    if (s != 1.0) cv::resize(grey, grey, cv::Size(), s, s, s > 1 ? cv::INTER_CUBIC : cv::INTER_AREA);
    api.SetPageSegMode(tesseract::PSM_AUTO);
    api.SetImage(grey.data, grey.cols, grey.rows, 1, static_cast<int>(grey.step));
    api.SetSourceResolution(300);
    OcrResult r;
    if (api.Recognize(nullptr) != 0) {
        api.Clear();
        return r;
    }
    std::unique_ptr<tesseract::ResultIterator> it(api.GetIterator());
    double confSum = 0;
    std::string line;
    auto flush = [&] {
        if (line.empty()) return;
        if (!r.text.empty()) r.text += '\n';
        r.text += line;
        line.clear();
    };
    if (it) {
        do {
            if (it->IsAtBeginningOf(tesseract::RIL_TEXTLINE)) flush();
            std::unique_ptr<char[]> w(it->GetUTF8Text(tesseract::RIL_WORD));
            if (!w) continue;
            float conf = it->Confidence(tesseract::RIL_WORD);
            std::string word(w.get());
            int alnum = 0, letters = 0;
            for (unsigned char c : word) {
                alnum += std::isalnum(c) || c >= 0x80;
                letters += std::isalpha(c) || c >= 0x80;
            }
            // photos without text give scattered "words" with low confidence: keep only clear ones
            bool keep = conf >= 60 && alnum > 0 && (word.size() >= 2 || std::isdigit(static_cast<unsigned char>(word[0])));
            if (keep && letters == 0 && word.size() == 1) keep = false;
            if (!keep) continue;
            if (!line.empty()) line += ' ';
            line += word;
            confSum += conf;
            r.words++;
        } while (it->Next(tesseract::RIL_WORD) && r.text.size() + line.size() < 10000);
    }
    flush();
    api.Clear();
    r.confidence = r.words ? std::round(confSum / r.words * 10) / 10 : 0;
    return r;
}

double nsfwScore(std::string_view bytes) {
    auto &net = nsfwNet();
    cv::Mat img = bgrOf(decode(bytes));
    cv::Mat r;
    cv::resize(img, r, cv::Size(256, 256), 0, 0, cv::INTER_AREA);
    r = r(cv::Rect(16, 16, 224, 224)).clone();
    net.setInput(cv::dnn::blobFromImage(r, 1.0, cv::Size(224, 224), cv::Scalar(104, 117, 123), false, false));
    cv::Mat out = net.forward();
    double s = out.at<float>(1);
    return std::clamp(std::round(s * 10000) / 10000, 0.0, 1.0);
}

std::string removeBackground(std::string_view bytes) {
    auto &net = cutoutNet();
    cv::Mat img = decode(bytes);
    cv::Mat bgr = bgrOf(img);
    net.setInput(imagenetBlob(bgr, cv::Size(320, 320)));
    cv::Mat out = net.forward();  // 1 x 1 x 320 x 320, the first (finest) output
    cv::Mat pred(320, 320, CV_32F, out.ptr<float>());
    double lo, hi;
    cv::minMaxLoc(pred, &lo, &hi);
    cv::Mat p = hi - lo > 1e-6 ? (pred - lo) / (hi - lo) : cv::Mat::zeros(320, 320, CV_32F);

    // refine the coarse mask along the picture's own edges, at up to 1600 px
    int side = std::max(bgr.cols, bgr.rows);
    double s = std::min(1.0, 1600.0 / side);
    cv::Size work(std::max(1, int(std::lround(bgr.cols * s))), std::max(1, int(std::lround(bgr.rows * s))));
    cv::Mat guide, pw;
    cv::resize(bgr, guide, work, 0, 0, cv::INTER_AREA);
    cv::cvtColor(guide, guide, cv::COLOR_BGR2GRAY);
    guide.convertTo(guide, CV_32F, 1.0 / 255.0);
    cv::resize(p, pw, work, 0, 0, cv::INTER_LINEAR);
    int r = std::max(2, std::max(work.width, work.height) / 60);
    cv::Mat q = guidedFilter(guide, pw, r, 1e-4);
    q = (q - 0.25) / 0.5;  // firmer: the soft halo of the coarse mask goes, edges stay smooth
    cv::Mat a8;
    q.convertTo(a8, CV_8U, 255.0);  // saturates to 0..255
    if (work != bgr.size()) cv::resize(a8, a8, bgr.size(), 0, 0, cv::INTER_LINEAR);
    if (img.channels() == 4) {
        cv::Mat old;
        cv::extractChannel(img, old, 3);
        cv::min(a8, old, a8);
    }
    std::vector<cv::Mat> ch;
    cv::split(bgr, ch);
    ch.push_back(a8);
    cv::Mat outImg;
    cv::merge(ch, outImg);
    return encodePng(outImg);
}

std::string improve(std::string_view bytes, int strength) {
    strength = std::clamp(strength, 1, 100);
    cv::Mat img = decode(bytes);
    cv::Mat bgr = bgrOf(img);
    cv::Mat work = bgr.clone();

    // 1. white balance: grey world over the mid tones, gently (a sunset stays warm)
    {
        cv::Mat grey;
        cv::cvtColor(work, grey, cv::COLOR_BGR2GRAY);
        cv::Mat mid = (grey > 20) & (grey < 235);
        if (cv::countNonZero(mid) > int(mid.total() / 20)) {
            cv::Scalar m = cv::mean(work, mid);
            double g = (m[0] + m[1] + m[2]) / 3;
            std::vector<cv::Mat> ch;
            cv::split(work, ch);
            for (int c = 0; c < 3; c++) {
                double gain = m[c] > 1 ? g / m[c] : 1.0;
                gain = 1 + (std::clamp(gain, 0.8, 1.25) - 1) * 0.6;
                cv::LUT(ch[c], lut([gain](int v) { return v * gain; }), ch[c]);
            }
            cv::merge(ch, work);
        }
    }
    // 2. levels: the darkest / brightest 0.5% become black / white, but never stretch much
    {
        cv::Mat grey;
        cv::cvtColor(work, grey, cv::COLOR_BGR2GRAY);
        cv::Mat hist;
        int ch0 = 0, bins = 256;
        float range[] = {0, 256};
        const float *ranges = range;
        cv::calcHist(&grey, 1, &ch0, cv::Mat(), hist, 1, &bins, &ranges);
        int lo = std::min(percentile(hist, double(grey.total()), 0.005), 40);
        int hi = std::max(percentile(hist, double(grey.total()), 0.995), 200);
        if (hi - lo > 10 && (lo > 0 || hi < 255)) {
            double scale = 255.0 / (hi - lo);
            cv::LUT(work, lut([lo, scale](int v) { return (v - lo) * scale; }), work);
        }
    }
    // 3. local contrast (CLAHE on lightness, half of it) + 4. a little more colour
    {
        cv::Mat lab;
        cv::cvtColor(work, lab, cv::COLOR_BGR2Lab);
        std::vector<cv::Mat> ch;
        cv::split(lab, ch);
        auto clahe = cv::createCLAHE(1.6, cv::Size(8, 8));
        cv::Mat l2;
        clahe->apply(ch[0], l2);
        cv::addWeighted(ch[0], 0.5, l2, 0.5, 0, ch[0]);
        // chroma: dull pictures get more than colourful ones
        cv::Mat da, db;
        cv::absdiff(ch[1], cv::Scalar(128), da);
        cv::absdiff(ch[2], cv::Scalar(128), db);
        double chroma = (cv::mean(da)[0] + cv::mean(db)[0]) / 2;
        double boost = chroma < 8 ? 1.15 : chroma < 16 ? 1.10 : 1.04;
        auto t = lut([boost](int v) { return 128 + (v - 128) * boost; });
        cv::LUT(ch[1], t, ch[1]);
        cv::LUT(ch[2], t, ch[2]);
        cv::merge(ch, lab);
        cv::cvtColor(lab, work, cv::COLOR_Lab2BGR);
    }
    cv::Mat out;
    cv::addWeighted(bgr, 1.0 - strength / 100.0, work, strength / 100.0, 0, out);
    if (img.channels() == 4) {
        cv::Mat a;
        cv::extractChannel(img, a, 3);
        std::vector<cv::Mat> ch;
        cv::split(out, ch);
        ch.push_back(a);
        cv::merge(ch, out);
    }
    return encodePng(out);
}

std::string removeObjects(std::string_view bytes, std::string_view maskBytes) {
    cv::Mat img = decode(bytes);
    cv::Mat m;
    try {
        m = decode(maskBytes);
    } catch (const InputError &) {
        throw InputError("the mask could not be read (send a PNG: white = remove)");
    }
    cv::Mat grey;
    cv::cvtColor(bgrOf(m), grey, cv::COLOR_BGR2GRAY);
    cv::Mat marked = grey > 127;
    if (m.channels() == 4) {
        cv::Mat a;
        cv::extractChannel(m, a, 3);
        marked &= (a > 127);
    }
    return inpaintWith(img, marked);
}

std::string removeObjects(std::string_view bytes, const std::vector<Box> &boxes) {
    if (boxes.empty()) throw InputError("no boxes to remove");
    if (boxes.size() > 20) throw InputError("at most 20 boxes");
    cv::Mat img = decode(bytes);
    cv::Mat mask = cv::Mat::zeros(img.size(), CV_8U);
    for (const auto &b : boxes) {
        if (!(b.x >= 0 && b.y >= 0 && b.w > 0 && b.h > 0 && b.x + b.w <= 1.0001 && b.y + b.h <= 1.0001))
            throw InputError("a box is [left, top, width, height] as fractions 0..1 of the picture");
        cv::Rect r(int(b.x * img.cols), int(b.y * img.rows), std::max(1, int(std::ceil(b.w * img.cols))),
                   std::max(1, int(std::ceil(b.h * img.rows))));
        r &= cv::Rect(0, 0, img.cols, img.rows);
        mask(r).setTo(255);
    }
    return inpaintWith(img, mask);
}

#endif  // IMAGEPP_HAVE_AI

}  // namespace imagepp::ai
