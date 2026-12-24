#pragma once
/* Image completion for object removal: fills a hole with texture copied from the rest of the picture
   (multi-scale PatchMatch + voting, Wexler et al. 2007 / Barnes et al. 2009). No model, CPU only,
   deterministic (fixed random seed). Only compiled with OpenCV (IMAGEPP_HAVE_AI).                   */

#ifdef IMAGEPP_HAVE_AI
#include <opencv2/core.hpp>

namespace imagepp::ai {

// img: 8-bit, 3 or 4 channels. hole: 8-bit, same size, 255 = fill. Returns the completed picture
// (pixels outside the hole are unchanged). The hole must leave enough picture to copy from.
cv::Mat completeImage(const cv::Mat &img, const cv::Mat &hole);

}  // namespace imagepp::ai
#endif
