// API key check + the production safety rules in config::load().
#include <cstdlib>
#include <functional>
#include <stdexcept>

#include "check.hpp"
#include "config/config.hpp"
#include "middlewares/api_key.middleware.hpp"

using imagepp::middlewares::hasValidApiKey;

static const std::string KEY = "0123456789abcdef0123456789abcdef";  // 32 chars

static bool loadThrows(const std::function<void()> &setEnv) {
    for (const char *k : {"NODE_ENV", "API_KEY", "API_RATE_LIMIT", "UPLOAD_RATE_LIMIT"}) unsetenv(k);
    setEnv();
    try {
        imagepp::config::load("/nonexistent/.env");
    } catch (const std::runtime_error &) {
        return true;
    }
    return false;
}

int main() {
    // ---- header check
    test::check(hasValidApiKey("Bearer " + KEY, "", KEY), "Bearer token accepted");
    test::check(hasValidApiKey("bearer " + KEY, "", KEY), "scheme is case-insensitive");
    test::check(hasValidApiKey("Bearer   " + KEY, "", KEY), "extra spaces after Bearer ok");
    test::check(hasValidApiKey("", KEY, KEY), "X-API-Key accepted");
    test::check(!hasValidApiKey("", "", KEY), "no header -> rejected");
    test::check(!hasValidApiKey("Bearer wrong", "", KEY), "wrong key -> rejected");
    test::check(!hasValidApiKey("Bearer " + KEY + "x", "", KEY), "key with extra char -> rejected");
    test::check(!hasValidApiKey("Bearer " + KEY.substr(0, 31), "", KEY), "key prefix -> rejected");
    test::check(!hasValidApiKey("Basic " + KEY, "", KEY), "other auth scheme -> rejected");
    test::check(!hasValidApiKey(KEY, "", KEY), "raw key without 'Bearer ' -> rejected");
    test::check(!hasValidApiKey("Bearer ", "", KEY), "empty bearer -> rejected");
    test::check(!hasValidApiKey("Bearer " + KEY, "", ""), "no configured key -> never valid");

    // ---- config rules
    test::check(!loadThrows([] {}), "development without API_KEY starts (open API, warning)");
    test::check(loadThrows([] { setenv("NODE_ENV", "production", 1); }), "production without API_KEY refuses to start");
    test::check(loadThrows([] {
                    setenv("NODE_ENV", "production", 1);
                    setenv("API_KEY", "change-me-change-me-change-me-12345", 1);
                }),
                "production with a 'change-me' key refuses to start");
    test::check(loadThrows([] {
                    setenv("NODE_ENV", "production", 1);
                    setenv("API_KEY", "0123456789abcdef0123", 1);
                }),
                "production with a 20-char key refuses to start");
    test::check(!loadThrows([] {
                    setenv("NODE_ENV", "production", 1);
                    setenv("API_KEY", KEY.c_str(), 1);
                }),
                "production with a 32-char key starts");
    test::check(loadThrows([] { setenv("API_KEY", "short", 1); }), "a too short key is refused in development too");
    test::check(loadThrows([] { setenv("UPLOAD_RATE_LIMIT", "0", 1); }), "UPLOAD_RATE_LIMIT=0 refused");

    return test::report();
}
