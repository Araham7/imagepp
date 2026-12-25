#pragma once
/* render: original bytes + Transform -> result bytes (Stage 6). Blocking CPU work: call it inside
   express::offload. Used by delivery, eager transforms and incoming (preset) transforms.

   Order: crop/resize (with gravity, faces) -> a_ angle -> effects (URL order) -> layers -> rounding ->
   border -> encode.

   Animations (Stage 10b): GIF / WebP output keeps every frame (each step runs on every frame); other
   formats, or pg_<n>, give one still frame. A PDF page (pg_, dn_) is rendered to a still first.                                                                                 */

#include <map>
#include <stdexcept>
#include <string>
#include <string_view>

#include <vipspp/vipspp.hpp>

#include "image/transform.hpp"

namespace imagepp::image {

// the result would be bigger than allowed (HTTP 400)
class RenderLimitError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

// an operation this server can't do (no face detector, no AI model): HTTP 501. Never deliver the
// picture without it instead.
class FeatureUnavailable : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

// e_pixelate_faces / e_blur_faces asked for, but this server has no face detector.
// Never deliver the picture with the faces visible instead.
class FaceDetectionUnavailable : public FeatureUnavailable {
  public:
    FaceDetectionUnavailable()
        : FeatureUnavailable("e_pixelate_faces / e_blur_faces need face detection, which this server doesn't have "
                             "(build imagepp with OpenCV)") {}
};

struct RenderStats {
    bool faceDetection = false;  // a detector ran
    int facesFound = 0;
};

// the bytes of every image used as a layer (l_<id>), by id
using LayerImages = std::map<std::string, std::string>;

// 0.28.0: libvips threads for the image being written right now: CPU cores / renders running
// (at least 1, at most LIBVIPS_THREADS). One request alone uses every core; a busy server gives each
// render one thread, so the threads never fight over the cores (the cache-miss load test).
int threadsPerImage();

// t must be resolved (no w_auto / dpr). Throws vipspp::Error (bad image) or RenderLimitError.
// Every l_<id> in t.layers must be in `layers` (RenderLimitError otherwise).
std::string render(std::string_view original, const Transform &t, vipspp::Format format, int maxDimension,
                   RenderStats *stats = nullptr, const LayerImages *layers = nullptr);

// e_ effects on `img` (as it is now), in order: used by render(); exposed for tests
void applyEffects(vipspp::Image &img, const std::vector<Effect> &effects, RenderStats *stats = nullptr);

// draw t.layers on `img` (as it is now): used by render(); exposed for tests
void drawLayers(vipspp::Image &img, const std::vector<Layer> &layers, const LayerImages *images);

// /img/initials:<name>: letters + colour from the name, size from w_/h_ (default 128)
std::string renderInitials(const std::string &name, const Transform &t, vipspp::Format format, int maxDimension);
// "Araham Abeddin" -> "AA";  "jo" -> "J";  UTF-8 aware (first code point of first and last word)
std::string initialsOf(const std::string &name);
// stable colour per name (same name, same colour)
vipspp::Color colorFor(const std::string &name);

// f_auto: the best format this browser says it accepts; `animated`: the result stays an animation
// (animated WebP if accepted, else GIF)
std::string pickAutoFormat(const std::string &accept, const std::string &original, bool animated = false);
// no f_: keep PNG / WebP / GIF (animations stay animated), a PDF page becomes PNG, everything else JPEG
std::string defaultFormatOf(const std::string &original);
// the format the output choice starts from: "png" when the transform makes a transparent background
// and the original has none (JPEG ...), else the original's
std::string formatBasis(const std::string &original, const Transform &t);

// tiny blurred preview as a data: URI ("data:image/webp;base64,..."), ~200-600 bytes
std::string placeholderDataUri(std::string_view original);

}  // namespace imagepp::image
