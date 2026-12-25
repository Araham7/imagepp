#include "config/pools.hpp"

#include "config/config.hpp"

#include <algorithm>

namespace imagepp::pools {

void init() {
    const auto &c = config::get();
    express::pool("render", static_cast<unsigned>(std::clamp(c.transformConcurrency, 1, 1024)));
    express::pool("upload", static_cast<unsigned>(std::clamp(c.uploadConcurrency, 1, 1024)));
}

}  // namespace imagepp::pools
