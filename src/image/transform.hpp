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
     c_limit  like c_fit, but only ever shrinks (a small image is left as it is)
     c_mfit   like c_fit, but only ever enlarges (a big image is left as it is)
     c_lfill  like c_fill, but never enlarges
   Gravity (with c_fill / c_thumb / c_crop / c_lfill)
     g_center g_auto g_face g_faces g_north g_north_east g_east g_south_east g_south g_south_west g_west g_north_west
   Look
     r_<n> / r_max   rounded corners / circle (transparent corners; JPEG fills them with b_)
     bo_<n>_<color>  border n pixels wide: bo_4_ff8800, bo_2_white (follows r_)
     b_<color>       background for c_pad, a_ corners and transparent areas in JPEG: b_ffffff, b_rgb:f0f0f0, b_transparent
     b_blurred[:<n>] with c_pad: pad with a blurred, enlarged copy of the picture (n = blur 1..2000, default 400)
     a_<degrees>     rotate the picture, -360..360, clockwise; 90/180/270 are exact, other angles fill the
                     corners with b_ (transparent in PNG / WebP / AVIF without b_)
     co_<color>      letter colour of initials avatars (/img/initials:<name>)
   Effects (e_): at most 5 per URL, each at most once, applied in the order they appear (several e_ may
   be in one component or spread over several components; e_ from a t_ are replaced by the URL's own)
     e_blur[:1..2000]        blur (default 100)        e_grayscale        e_sepia        e_negate
     e_sharpen[:1..2000]     sharpen (default 100)     e_auto_contrast    stretch the tones
     e_brightness:<-100..100>  e_contrast:<-100..100>  e_saturation:<-100..100>
     e_hue:<0..360>          turn the colour wheel     e_gamma:<-50..150> 0 = unchanged, 50 = x2, -50 = x0.5
     e_tint:<0..100>:<color> towards a colour          e_vignette[:1..100]  darker corners (default 50)
     e_pixelate[:2..200]     blocks of n px (default 20)  e_median[:3..15 odd]  noise removal (default 3)
     e_trim[:0..255]         cut away a plain border (threshold, default 10)
     e_pixelate_faces[:2..200]  e_blur_faces[:1..2000]  hide faces (needs face detection: 501 without it)
     AI (Stage 10d, CPU; 501 when the server has no model for it; not on animations: add pg_1)
     e_improve[:1..100]      auto white balance, levels, local contrast, a little colour (default 70)
     e_background_removal    the subject on a transparent background (without f_, a JPEG original gives
                             PNG; f_jpg fills the background with b_, white by default)
   Output
     f_jpg | f_png | f_webp | f_avif | f_gif | f_auto (best the browser accepts)
     q_<n> quality 1..100, or q_auto
   Animated GIF / WebP and PDF (Stage 10b)
     pg_<n>          one frame of an animation / one page of a PDF, 1-based (pg_1 = the first): the
                     result is a still picture
     dn_<36..600>    PDF: render the page at this many dots per inch (default 150)
     fl_animated     the result must stay animated: f_auto picks animated WebP or GIF; with f_jpg /
                     f_png / f_avif it is an error. Without pg_, animations stay animated anyway when the
                     output is GIF / WebP (or f_auto / no f_).
   Other
     d_<id>          default image when <id> doesn't exist (same transformation applied)
     t_<name>        a named transformation (POST /api/v1/transforms); other parameters override it
     fl_accurate     the most accurate picture (0.29.0): scaled in linear light (averages light, not sRGB
                     numbers, so small bright details and fine patterns keep their brightness) and, for
                     WebP, sharp RGB -> YUV colour (truer colours at coloured edges and small text).
                     ~5% bigger WebP, roughly 1.5-2x the render time; the default stays the fast path
     fl_no_watermark skip the automatic watermark (only in a URL signed by an admin app)
     fl_animated.no_watermark   several flags in one fl_, joined with '.'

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
     e_multiply | e_screen   blend mode;  text only: e_shadow, bo_<n>_<color> (outline)
     co_<color>    text: the letter colour. Image: recolour the logo - every visible pixel becomes the
                   colour, transparency is kept (for one-colour logos; use o_ for see-through)
   At most 5 layers.

   Order: crop/resize (g_, faces) -> a_ -> e_ (in URL order) -> layers -> r_ -> bo_ -> b_ / encode.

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

enum class Crop { Scale, Fill, Fit, Thumb, Pad, Cut, Limit, MinFit, LimitFill };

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
    std::string color;            // text colour / image recolour, canonical hex ("" = none)

    std::string canonical() const;  // "l_logo,g_south_east,o_60,w_0.2"
};

// one e_ effect
struct Effect {
    std::string name;    // "blur", "sepia", "tint", "pixelate_faces" ...
    int value = 0;       // its number (the default when the URL gave none); unused for e_sepia etc.
    std::string color;   // e_tint, canonical hex
    std::string canonical() const;  // "e_blur:100", "e_sepia", "e_tint:50:ff0000ff"
    bool isFace() const { return name == "pixelate_faces" || name == "blur_faces"; }
    bool isAi() const { return name == "improve" || name == "background_removal"; }
};

inline constexpr int MAX_EFFECTS = 5;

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
    std::vector<Effect> effects;  // e_, in order
    int angle = 0;                // a_, 0..359 clockwise
    bool blurredBackground = false;  // b_blurred (with c_pad)
    int blurredStrength = 0;
    std::string defaultImage;     // d_<id>
    std::string format;  // "" = same as the original, "auto", "jpeg", "png", "webp", "avif", "gif"
    int quality = 0;     // 0 = auto
    bool noWatermark = false;     // fl_no_watermark
    bool animated = false;        // fl_animated
    bool accurate = false;        // fl_accurate (0.29.0): linear-light scaling + sharp-YUV WebP
    int page = 0;                 // pg_, 1-based; 0 = not given
    int density = 0;              // dn_ (PDF dpi); 0 = not given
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
    bool hasFaceEffects() const;
    bool removesBackground() const;  // e_background_removal: the result needs a format with transparency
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
