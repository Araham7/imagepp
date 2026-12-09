#include "security/signing.hpp"

#include <express/crypto.hpp>

namespace imagepp::security {

namespace crypto = express::crypto;

std::string deriveSecret(const std::string &masterSecret, const std::string &appId, const std::string &salt) {
    return crypto::createHmac("sha256", masterSecret).update("imagepp:app:v1:" + appId + ":" + salt).digest("base64url");
}

bool looksLikeUrlToken(const std::string &s) {
    return s.size() > 5 && s.compare(0, 3, "s--") == 0 && s.compare(s.size() - 2, 2, "--") == 0;
}

std::optional<UrlToken> parseUrlToken(const std::string &segment) {
    if (!looksLikeUrlToken(segment) || segment.size() > 200) return std::nullopt;
    std::string body = segment.substr(3, segment.size() - 5);
    std::size_t first = body.find('.');
    std::size_t last = body.rfind('.');
    if (first == std::string::npos || first == 0 || last + 1 >= body.size()) return std::nullopt;
    UrlToken t;
    t.appId = body.substr(0, first);
    t.mac = body.substr(last + 1);
    if (first != last) {
        std::string exp = body.substr(first + 1, last - first - 1);
        if (exp.empty() || exp.size() > 12) return std::nullopt;
        for (char c : exp)
            if (c < '0' || c > '9') return std::nullopt;
        t.expires = std::stoll(exp);
        if (t.expires <= 0) return std::nullopt;
    }
    return t;
}

std::string urlMac(const std::string &secret, const std::string &rest, std::int64_t expires) {
    std::string exp = expires > 0 ? std::to_string(expires) : "";
    return crypto::createHmac("sha256", secret).update("url:" + exp + ":" + rest).digest("base64url").substr(0, 24);
}

std::string urlToken(const std::string &appId, const std::string &secret, const std::string &rest, std::int64_t expires) {
    std::string t = "s--" + appId + ".";
    if (expires > 0) t += std::to_string(expires) + ".";
    return t + urlMac(secret, rest, expires) + "--";
}

std::string canonicalParams(const std::map<std::string, std::string> &fields) {
    std::string out;
    for (const auto &[k, v] : fields) {  // std::map: already sorted
        if (k == "file" || k == "key" || k == "signature") continue;
        if (!out.empty()) out += "&";
        out += k + "=" + v;
    }
    return out;
}

std::string uploadSignature(const std::string &secret, const std::map<std::string, std::string> &fields) {
    return crypto::createHmac("sha256", secret).update("upload:" + canonicalParams(fields)).digest("hex");
}

bool safeEqual(const std::string &a, const std::string &b) {
    if (a.size() != b.size()) return false;
    return crypto::timingSafeEqual(a, b);
}

}  // namespace imagepp::security
