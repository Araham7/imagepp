#pragma once
/* Transform: the image operations in a delivery URL, Cloudinary style.

     /img/w_200,h_200,c_fill,g_face,r_max,f_auto/<id>

   Size
     w_<n> / h_<n>   width / height in pixels (1 .. MAX_TRANSFORM_DIMENSION)
     w_auto[:<n>]    width from the browser's client hint (Sec-CH-Width / Width), rounded up to 50 px;
                     <n> when the browser sends none (default 400)
     dpr_<x>         device pixel ratio 1.0 .. 4.0 (w, h, r, bo are multiplied): dpr_2.0
     dpr_auto        from Sec-CH-DPR / DPR, rounded to 1, 1.5, 2 or 3
   Crop (needs a size)
     c_scale  stretch to exactly w x h (default, like Cloudinary)
     c_fill   keep the aspect ratio, crop to fill w x h
     c_fit    keep the aspect ratio, fit inside w x h, nothing cropped
     c_thumb  like fill but smart: the interesting area (with g_face: zoomed in on the face)
     c_pad    fit inside, then pad to exactly w x h with b_ (white by default)
     c_crop   cut a w x h piece out of the original, no scaling
   Gravity (with c_fill / c_thumb / c_crop)
     g_center g_auto g_face g_faces g_north g_north_east g_east g_south_east g_south g_south_west g_west g_north_west
   Look
     r_<n> / r_max   rounded corners / circle (transparent corners; JPEG fills them with b_)
     bo_<n>_<color>  border n pixels wide: bo_4_ff8800, bo_2_white (follows r_)
     b_<color>       background for c_pad and transparent areas in JPEG: b_ffffff, b_rgb:f0f0f0, b_transparent
     co_<color>      letter colour of initials avatars (/img/initials:<name>)
     e_blur[:<n>]    blur, n = 1..2000 (default 100);   e_grayscale
   Output
     f_jpg | f_png | f_webp | f_avif | f_auto (best the browser accepts)
     q_<n> quality 1..100, or q_auto
   Other
     d_<id>          default image when <id> doesn't exist (same transformation applied)
     t_<name>        a named transformation (POST /api/v1/transforms); other parameters override it

   Colours: 3/4/6/8 hex digits, "rgb:" prefix allowed, or white black transparent red green blue
   yellow orange purple pink gray. Anything else, a repeated parameter or a value out of range is a
   TransformError (HTTP 400).                                                                         */

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace imagepp::image {

class TransformError : public std::invalid_argument {
  public:
    using std::invalid_argument::invalid_argument;
};

enum class Crop { Scale, Fill, Fit, Thumb, Pad, Cut };

enum class Gravity {
    None, Center, Auto, Face, Faces,
    North, NorthEast, East, SouthEast, South, SouthWest, West, NorthWest,
};

struct ClientHints {
    int width = 0;      // Sec-CH-Width / Width (CSS px x DPR, as the browser sends it); 0 = none
    double dpr = 0;     // Sec-CH-DPR / DPR; 0 = none
};

struct Transform {
    int width = 0;   // 0 = not given
    int height = 0;
    bool widthAuto = false;
    int widthAutoFallback = 400;
    int dpr100 = 0;  // dpr x 100 (200 = 2.0); 0 = not given
    bool dprAuto = false;
    Crop crop = Crop::Scale;
    bool cropGiven = false;
    Gravity gravity = Gravity::None;
    int radius = 0;  // 0 = none, -1 = max (circle)
    int borderWidth = 0;
    std::string borderColor;      // canonical hex rrggbbaa
    std::string background;       // canonical hex, "" = none
    std::string color;            // co_, canonical hex
    std::string effect;           // "" | "blur" | "grayscale"
    int effectStrength = 0;       // e_blur:<n>
    std::string defaultImage;     // d_<id>
    std::string format;  // "" = same as the original, "auto", "jpeg", "png", "webp", "avif"
    int quality = 0;     // 0 = auto

    bool resizes() const { return width > 0 || height > 0 || widthAuto; }
    bool usesHints() const { return widthAuto || dprAuto; }
    // w_auto / dpr_auto from the request's client hints, then dpr folded into the pixel sizes.
    // The result has neither (its canonical() is what a cache key needs). May throw (limits).
    Transform resolved(const ClientHints &hints, int maxDimension) const;
    // the same transform always gives the same text, in a fixed order: "c_fill,f_webp,h_200,w_200"
    // (d_ is left out: it picks which image, not what is done to it)
    std::string canonical() const;
};

// t_<name> -> its transformation text, nullopt if unknown
using NamedLookup = std::function<std::optional<std::string>(const std::string &name)>;

// maxDimension: the largest w_ / h_ accepted
Transform parseTransform(std::string_view text, int maxDimension, const NamedLookup &named = {});

// canonical hex "rrggbbaa" for a colour parameter, or throws TransformError
std::string canonicalColor(std::string_view value, const std::string &param);

}  // namespace imagepp::image
