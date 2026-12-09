#include "middlewares/api_key.middleware.hpp"

#include <express/crypto.hpp>

#include <cctype>

namespace imagepp::middlewares {

namespace {

// compare SHA-256 digests in constant time: same length always, so neither the content nor the
// length of the real key leaks through response timing
bool sameSecret(const std::string &given, const std::string &key) {
    namespace crypto = express::crypto;
    auto a = crypto::createHash("sha256").update(given).digest();
    auto b = crypto::createHash("sha256").update(key).digest();
    return crypto::timingSafeEqual(a, b);
}

std::string bearerToken(const std::string &header) {
    if (header.size() < 7) return "";
    std::string scheme = header.substr(0, 7);
    for (auto &ch : scheme) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (scheme != "bearer ") return "";
    size_t start = header.find_first_not_of(' ', 7);
    return start == std::string::npos ? "" : header.substr(start);
}

}  // namespace

bool hasValidApiKey(const std::string &authorizationHeader, const std::string &xApiKeyHeader, const std::string &key) {
    if (key.empty()) return false;
    std::string given = bearerToken(authorizationHeader);
    if (given.empty()) given = xApiKeyHeader;
    if (given.empty()) return false;
    return sameSecret(given, key);
}

express::Middleware requireApiKey(std::string key) {
    return [key = std::move(key)](express::Req req, express::Res, express::Next next) {
        if (key.empty()) return next();  // development without API_KEY: open (a warning was printed at startup)
        // CORS preflight carries no credentials by design; let cors() answer it
        if (req.method() == "OPTIONS") return next();
        if (hasValidApiKey(req.header("authorization"), req.header("x-api-key"), key)) return next();
        bool sentSomething = !req.header("authorization").empty() || !req.header("x-api-key").empty();
        throw express::HttpError(401, sentSomething ? "Invalid API key" : "API key required: send 'Authorization: Bearer <API_KEY>'")
            .header("WWW-Authenticate", "Bearer realm=\"imagepp\"");
    };
}

}  // namespace imagepp::middlewares
