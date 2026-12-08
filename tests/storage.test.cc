// Storage tests: key rules + LocalStorage. Run with  ctest --test-dir build --output-on-failure
#include <cstdio>
#include <filesystem>
#include <functional>
#include <string>
#include <unistd.h>

#include "storage/local_storage.hpp"

using namespace imagepp::storage;
namespace fs = std::filesystem;

static int gFailed = 0, gPassed = 0;

static void check(bool cond, const std::string &name) {
    if (cond) {
        gPassed++;
    } else {
        gFailed++;
        std::fprintf(stderr, "FAIL: %s\n", name.c_str());
    }
}

static bool throwsInvalidKey(const std::function<void()> &fn) {
    try {
        fn();
    } catch (const InvalidKeyError &) {
        return true;
    } catch (...) {
    }
    return false;
}

int main() {
    // ---- key rules
    for (const char *good : {"a", "avatar.jpg", "originals/u42/avatar.jpg", "a-b_c.d/e", "derived/ab12/w200.webp"})
        check(!throwsInvalidKey([&] { validateKey(good); }), std::string("valid key: ") + good);
    for (const char *bad : {"", "/abs", "end/", "a//b", "../x", "a/../b", ".env", "a/.hidden", "a b", "a\\b",
                            "naïve.jpg", "a/./b"})
        check(throwsInvalidKey([&] { validateKey(bad); }), std::string("invalid key rejected: ") + bad);
    check(throwsInvalidKey([] { validateKey(std::string(513, 'a')); }), "key longer than 512 rejected");
    check(throwsInvalidKey([] { validateKey("x,y"); }), "comma rejected (transform params never become keys)");

    // ---- LocalStorage
    fs::path root = fs::temp_directory_path() / ("imagepp-test-" + std::to_string(::getpid()));
    fs::remove_all(root);
    {
        LocalStorage s(root.string());
        check(fs::is_directory(root), "root folder created");
        check(s.driver() == "local", "driver name");

        check(!s.get("missing.jpg").has_value(), "get missing -> nullopt");
        check(!s.stat("missing.jpg").has_value(), "stat missing -> nullopt");
        check(!s.remove("missing.jpg"), "remove missing -> false");

        std::string bytes("\x89PNG\r\n\x1a\n\0binary", 15);
        s.put("originals/u1/a.png", bytes);
        auto got = s.get("originals/u1/a.png");
        check(got.has_value() && *got == bytes, "put/get roundtrip keeps binary bytes");
        auto info = s.stat("originals/u1/a.png");
        check(info && info->size == bytes.size() && info->modifiedAt > 0, "stat size + mtime");
        check(s.localPath("originals/u1/a.png").has_value(), "localPath for existing file");

        s.put("originals/u1/a.png", "v2");
        check(s.get("originals/u1/a.png") == std::optional<std::string>("v2"), "put replaces existing object");

        int leftovers = 0;
        for (auto &e : fs::recursive_directory_iterator(root))
            if (e.path().filename().string().find(".tmp-") != std::string::npos) leftovers++;
        check(leftovers == 0, "no temp files left behind");

        check(throwsInvalidKey([&] { s.put("../escape.txt", "x"); }), "put cannot escape root");
        check(!fs::exists(root.parent_path() / "escape.txt"), "nothing written outside root");

        check(s.remove("originals/u1/a.png"), "remove existing -> true");
        check(!s.get("originals/u1/a.png").has_value(), "gone after remove");

        bool healthy = true;
        try {
            s.healthCheck();
        } catch (...) {
            healthy = false;
        }
        check(healthy, "healthCheck passes on a writable folder");
        check(!fs::exists(root / ".healthcheck"), "healthCheck cleans up its probe file");
    }
    fs::remove_all(root);

    std::printf("%d passed, %d failed\n", gPassed, gFailed);
    return gFailed == 0 ? 0 : 1;
}
