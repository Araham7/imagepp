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
     fl_no_watermark skip the automatic watermark (only in a URL signed by an admin app)

   Layers (overlays, watermarks): a component of its own, separated by "/", e.g.
     /img/w_800/l_logo123,g_south_east,o_60,w_0.2,x_0.03,y_0.03/<id>
     /img/l_text:arial_40_bold:%C2%A9%20Araham,co_white,e_shadow,g_south/<id>
     l_<imageId>                        another image of this server (a private one only in a signed URL)
     l_text:<font>_<size>[_bold][_italic]:<text>
                                        font: arial helvetica sans | times georgia serif | courier mono
                                        monospace; size 4..500 px; text percent-encoded, at most 200
                                        bytes (in the URL write , / % as %252C %252F %2525)
     g_<gravity>   center north north_east east south_east south south_west west north_west
     x_ / y_       offset from that edge: pixels (x_20, x_-20) or a fraction of the image (x_0.03)
     o_<0..100>    opacity                w_<px> or w_<0.001..1.0> (fraction of the image width)
     a_<-360..360> angle (clockwise)      fl_tiled  repeat over the whole image
     e_multiply | e_screen   blend mode;  text only: co_<color>, e_shadow, bo_<n>_<color> (outline)
   At most 5 layers. Layers are drawn on the resized picture, after e_, before r_ and bo_.

   Colours: 3/4/6/8 hex digits, "rgb:" prefix allowed, or white black transparent red green blue
   yellow orange purple pink gray. Anything else, a repeated parameter or a value out of range is a
   TransformError (HTTP 400).                                                                         */

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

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

enum class LayerKind { Image, Text };

// one l_ component
struct Layer {
    LayerKind kind = LayerKind::Image;
    std::string imageId;          // l_<id>
    std::string text;             // l_text: decoded UTF-8
    std::string font = "sans";    // sans | serif | monospace
    int fontSize = 0;
    bool bold = false, italic = false;
    Gravity gravity = Gravity::Center;  // one of the 9 compass points / centre
    int x = 0, y = 0;             // pixels, or thousandths of the image size when *Relative
    bool xRelative = false, yRelative = false;
    int width = 0;                // pixels, or thousandths of the image width when widthRelative
    bool widthRelative = false;
    int opacity = 100;            // 0..100
    int angle = 0;                // -360..360, clockwise
    bool tiled = false;
    std::string blend;            // "" | "multiply" | "screen"
    bool shadow = false;          // text
    int outlineWidth = 0;         // text
    std::string outlineColor;     // canonical hex
    std::string color;            // text colour, canonical hex ("" = white)

    std::string canonical() const;  // "l_logo,g_south_east,o_60,w_0.2"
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
    bool noWatermark = false;     // fl_no_watermark
    std::vector<Layer> layers;    // l_ components, drawn in order

    bool resizes() const { return width > 0 || height > 0 || widthAuto; }
    bool usesHints() const { return widthAuto || dprAuto; }
    // w_auto / dpr_auto from the request's client hints, then dpr folded into the pixel sizes.
    // The result has neither (its canonical() is what a cache key needs). May throw (limits).
    Transform resolved(const ClientHints &hints, int maxDimension) const;
    // the same transform always gives the same text, in a fixed order: "c_fill,f_webp,h_200,w_200"
    // (d_ is left out: it picks which image, not what is done to it)
    // layers follow as "/"-separated components: "w_200/l_logo,g_south_east"
    std::string canonical() const;
    bool hasImageLayers() const;
};

inline constexpr int MAX_LAYERS = 5;

// one layer component on its own ("l_logo,g_south_east,o_50"); throws TransformError
Layer parseLayer(std::string_view component, int maxDimension);

// t_<name> -> its transformation text, nullopt if unknown
using NamedLookup = std::function<std::optional<std::string>(const std::string &name)>;

// maxDimension: the largest w_ / h_ accepted
Transform parseTransform(std::string_view text, int maxDimension, const NamedLookup &named = {});

// canonical hex "rrggbbaa" for a colour parameter, or throws TransformError
std::string canonicalColor(std::string_view value, const std::string &param);

}  // namespace imagepp::image
