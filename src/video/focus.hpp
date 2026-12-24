#pragma once
/* g_face / g_faces / g_auto on a video crop (0.22.0; before, they acted as center).

   A few frames of the part that is kept (so_ / eo_ / du_) are looked at once, when the result is made:
     g_face   the biggest face of each frame (OpenCV, as for pictures)
     g_faces  the box around all faces of each frame
     g_auto   libvips' attention point (skin tones, contrast, saturation) of each frame
   g_face / g_faces fall back to the attention point when a frame has no face or the server has no
   face detector. The middle (median) of the frames' points is the crop's centre for the whole clip:
   one steady crop, no moving window (a crop that follows a face would jump from frame to frame).  */
#include <optional>
#include <string>
#include <vector>

#include "video/ffmpeg.hpp"
#include "video/vtransform.hpp"

namespace imagepp::video {

struct FocusPoint {
    double x = 0.5, y = 0.5;  // fractions of the frame as shown (rotation applied, before a_)
    int frames = 0;           // frames that gave a point
    bool faces = false;       // the point came from faces (not the attention point)
};

// does this transformation crop around a point that only the frames can tell? (c_fill + g_face / g_faces / g_auto)
bool needsFocus(const VideoTransform &t);

// the times (ms in the source) of the frames looked at: `count` evenly over the part that is kept
std::vector<std::int64_t> focusTimes(const VideoTransform &t, const Probe &p, int count = 5);

// look at the frames of `path` (blocking, a few ffmpeg runs); nullopt = nothing found (center is used)
std::optional<FocusPoint> findFocus(const std::string &path, const Probe &p, const VideoTransform &t);

// the point of one picture (PNG / JPEG bytes): faces (biggest / all) or the attention point; nullopt if none
std::optional<FocusPoint> focusOfPicture(const std::string &bytes, const std::string &gravity, double aspect);

// a point of the frame as shown -> the same point after turning by a_ (90 / 180 / 270 clockwise)
FocusPoint turned(FocusPoint f, int angle);

}  // namespace imagepp::video
