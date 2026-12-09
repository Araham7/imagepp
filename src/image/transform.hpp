#pragma once
/* Transform: the image operations in a delivery URL, Cloudinary style.

     /img/w_200,h_200,c_fill,f_webp,q_80/<id>

     w_<n>   width in pixels           (1 .. MAX_TRANSFORM_DIMENSION)
     h_<n>   height in pixels
     c_<m>   crop mode, needs w_ or h_:
               scale  stretch to exactly w x h (default, like Cloudinary)
               fill   keep the aspect ratio, crop to fill w x h (centre)
               fit    keep the aspect ratio, fit inside w x h, nothing cropped
               thumb  like fill, but keeps the most interesting area (smart crop)
     f_<f>   output format: jpg | png | webp | avif | auto (best the browser accepts)
     q_<n>   quality 1..100, or q_auto (the format's default)

   Anything else, a repeated parameter or a value out of range is a TransformError (HTTP 400):
   strict parsing means every image has exactly one URL per result, which keeps caches small.      */

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace imagepp::image {

class TransformError : public std::invalid_argument {
  public:
    using std::invalid_argument::invalid_argument;
};

enum class Crop { Scale, Fill, Fit, Thumb };

struct Transform {
    int width = 0;   // 0 = not given
    int height = 0;
    Crop crop = Crop::Scale;
    bool cropGiven = false;
    std::string format;  // "" = same as the original, "auto", "jpeg", "png", "webp", "avif"
    int quality = 0;     // 0 = auto

    bool resizes() const { return width > 0 || height > 0; }
    // the same transform always gives the same text, in a fixed order: "c_fill,f_webp,h_200,w_200"
    std::string canonical() const;
};

// maxDimension: the largest w_ / h_ accepted
Transform parseTransform(std::string_view text, int maxDimension);

}  // namespace imagepp::image
