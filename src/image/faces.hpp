#pragma once
/* Face detection for g_face / g_faces (Stage 6).

   Built with OpenCV (Haar cascade, frontal faces) when CMake finds it; without it available() is
   false and imagepp falls back to libvips' attention crop (skin tones, contrast), which is often
   good enough for portraits. The cascade file comes from FACE_CASCADE, else the usual Ubuntu path
   /usr/share/opencv4/haarcascades/haarcascade_frontalface_default.xml.

   Detection runs on a small greyscale copy (at most 512 px), so it costs a few milliseconds and only
   happens when a result is rendered (cached results don't run it again).                             */

#include <string>
#include <string_view>
#include <vector>

namespace imagepp::image {

// a face as fractions of the displayed image: 0..1 from the left / top
struct Face {
    double x = 0, y = 0, w = 0, h = 0;
    double cx() const { return x + w / 2; }
    double cy() const { return y + h / 2; }
};

class FaceDetector {
  public:
    static FaceDetector &instance();
    bool available() const { return available_; }
    const std::string &cascadePath() const { return path_; }
    // biggest first; empty if none (or not available)
    std::vector<Face> detect(std::string_view imageBytes) const;

  private:
    FaceDetector();
    bool available_ = false;
    std::string path_;
};

// the box around all faces
Face unionOf(const std::vector<Face> &faces);

}  // namespace imagepp::image
