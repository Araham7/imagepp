// Storage tests: key rules + LocalStorage. Run with  ctest --test-dir build --output-on-failure
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <string>
#include <unistd.h>

#include "storage/local_storage.hpp"
#include "storage/s3_storage.hpp"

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

    // ---- S3 (Stage 8b): the signature of AWS's own example (GET /test.txt with a Range header)
    {
        using namespace imagepp::storage;
        check(sha256Hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "sha256 of nothing");
        auto auth = signV4("GET", "/test.txt", "",
                           {{"host", "examplebucket.s3.amazonaws.com"},
                            {"range", "bytes=0-9"},
                            {"x-amz-content-sha256", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
                            {"x-amz-date", "20130524T000000Z"}},
                           "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "20130524T000000Z", "us-east-1",
                           "AKIAIOSFODNN7EXAMPLE", "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY");
        check(auth == "AWS4-HMAC-SHA256 Credential=AKIAIOSFODNN7EXAMPLE/20130524/us-east-1/s3/aws4_request, "
                      "SignedHeaders=host;range;x-amz-content-sha256;x-amz-date, "
                      "Signature=f0e8bdb87c964420e857bd35b5d6ed310bd44f0170aba48dd91039c6036bdb41",
              "SigV4 = AWS's example");
        check(uriEncode("a b/c~d+e", true) == "a%20b/c~d%2Be" && uriEncode("a/b", false) == "a%2Fb", "uriEncode");

        // against a real bucket when IMAGEPP_TEST_S3 is set: "endpoint|bucket|key|secret"
        if (const char *t = std::getenv("IMAGEPP_TEST_S3")) {
            std::string v = t;
            auto part = [&](int i) {
                std::size_t a = 0;
                for (int k = 0; k < i; k++) a = v.find('|', a) + 1;
                return v.substr(a, v.find('|', a) - a);
            };
            S3Options o;
            o.endpoint = part(0);
            o.bucket = part(1);
            o.accessKey = part(2);
            o.secretKey = part(3);
            o.prefix = "unit-" + std::to_string(::getpid());
            S3Storage s3(o);
            bool ok = true;
            try {
                s3.healthCheck();
            } catch (...) {
                ok = false;
            }
            check(ok, "s3 healthCheck");
            s3.put("originals/a.bin", std::string("0123456789"));
            check(s3.get("originals/a.bin") == std::string("0123456789"), "s3 put / get");
            check(s3.stat("originals/a.bin") && s3.stat("originals/a.bin")->size == 10, "s3 stat");
            check(s3.getRange("originals/a.bin", 3, 4) == std::string("3456"), "s3 range");
            check(!s3.getRange("originals/a.bin", 50, 4), "s3 range past the end");
            check(!s3.get("originals/missing.bin") && !s3.stat("originals/missing.bin"), "s3 missing");
            auto tmp = fs::temp_directory_path() / ("s3-" + std::to_string(::getpid()));
            {
                std::FILE *f = std::fopen(tmp.c_str(), "wb");
                std::string big(300000, 'x');
                std::fwrite(big.data(), 1, big.size(), f);
                std::fclose(f);
            }
            s3.putFile("derived/a/big.bin", tmp.string());
            fs::remove(tmp);
            check(s3.getToFile("derived/a/big.bin", tmp.string()) && fs::file_size(tmp) == 300000, "s3 putFile / getToFile");
            fs::remove(tmp);
            for (int i = 0; i < 5; i++) s3.put("derived/a/p" + std::to_string(i), "x");
            check(s3.removePrefix("derived/a") == 6 && !s3.stat("derived/a/p1"), "s3 removePrefix");
            check(s3.remove("originals/a.bin") && !s3.remove("originals/a.bin"), "s3 remove");
            // a big file in parts (multipart upload): 12 MB in 5 MB parts
            S3Options mo = o;
            mo.multipartThreshold = 6ull << 20;
            mo.partSize = 5ull << 20;
            S3Storage big(mo);
            {
                std::FILE *f = std::fopen(tmp.c_str(), "wb");
                std::string chunk(1 << 20, 'a');
                for (int i = 0; i < 12; i++) {
                    chunk[0] = static_cast<char>('a' + i);
                    std::fwrite(chunk.data(), 1, chunk.size(), f);
                }
                std::fclose(f);
            }
            big.putFile("originals/huge.bin", tmp.string());
            fs::remove(tmp);
            auto st = big.stat("originals/huge.bin");
            check(st && st->size == 12u << 20, "s3 multipart: the whole size");
            check(big.getRange("originals/huge.bin", 11u << 20, 1) == std::string("l"), "s3 multipart: bytes in the right order");
            check(big.remove("originals/huge.bin"), "s3 multipart: remove");
        }
    }

    std::printf("%d passed, %d failed\n", gPassed, gFailed);
    return gFailed == 0 ? 0 : 1;
}
