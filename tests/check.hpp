#pragma once
// Tiny test helpers (no framework needed): check(cond, name), then return report() from main().
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

namespace test {

inline int failed = 0, passed = 0;

inline void check(bool cond, const std::string &name) {
    if (cond) {
        passed++;
    } else {
        failed++;
        std::fprintf(stderr, "FAIL: %s\n", name.c_str());
    }
}

inline int report() {
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}

inline std::string readFile(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

}  // namespace test
