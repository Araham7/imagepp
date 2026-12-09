#include "image/faces.hpp"

#include <vipspp/vipspp.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>

#ifdef IMAGEPP_HAVE_OPENCV
#include <opencv2/imgproc.hpp>
#include <opencv2/objdetect.hpp>
#endif

namespace imagepp::image {

FaceDetector &FaceDetector::instance() {
    static FaceDetector d;
    return d;
}

FaceDetector::FaceDetector() {
#ifdef IMAGEPP_HAVE_OPENCV
    const char *env = std::getenv("FACE_CASCADE");
    path_ = env && *env ? env : "/usr/share/opencv4/haarcascades/haarcascade_frontalface_default.xml";
    std::error_code ec;
    if (std::filesystem::exists(path_, ec)) {
        cv::CascadeClassifier probe;
        available_ = probe.load(path_);
    }
#endif
}

std::vector<Face> FaceDetector::detect(std::string_view bytes) const {
    std::vector<Face> out;
#ifdef IMAGEPP_HAVE_OPENCV
    if (!available_) return out;
    // CascadeClassifier is not safe to share between threads: one per worker thread
    thread_local cv::CascadeClassifier cascade;
    thread_local std::string loaded;
    if (loaded != path_) {
        if (!cascade.load(path_)) return out;
        loaded = path_;
    }
    vipspp::GrayPixels g;
    try {
        g = vipspp::analysisPixels(bytes, 512);
    } catch (const vipspp::Error &) {
        return out;
    }
    cv::Mat img(g.height, g.width, CV_8UC1, g.pixels.data());
    cv::Mat eq;
    cv::equalizeHist(img, eq);
    int minSide = std::max(20, std::min(g.width, g.height) / 12);
    std::vector<cv::Rect> found;
    cascade.detectMultiScale(eq, found, 1.1, 5, 0, cv::Size(minSide, minSide));
    for (const auto &r : found)
        out.push_back(Face{double(r.x) / g.width, double(r.y) / g.height, double(r.width) / g.width, double(r.height) / g.height});
    std::sort(out.begin(), out.end(), [](const Face &a, const Face &b) { return a.w * a.h > b.w * b.h; });
#else
    (void)bytes;
#endif
    return out;
}

Face unionOf(const std::vector<Face> &faces) {
    if (faces.empty()) return {};
    double x0 = 1, y0 = 1, x1 = 0, y1 = 0;
    for (const auto &f : faces) {
        x0 = std::min(x0, f.x);
        y0 = std::min(y0, f.y);
        x1 = std::max(x1, f.x + f.w);
        y1 = std::max(y1, f.y + f.h);
    }
    return Face{x0, y0, x1 - x0, y1 - y0};
}

}  // namespace imagepp::image
