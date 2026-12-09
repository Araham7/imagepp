#pragma once
/* Public image ids.
   New uploads get 16 characters of base64url (96 random bits), e.g. "q3ZtV0b-8kLx_2Pa": random, so
   ids can't be guessed or counted (unlike 1, 2, 3 ...).
   Since Stage 3.5 an image can be renamed to a chosen id ("user-42-avatar"): 1..64 characters of
   letters, digits, '-' and '_'. "v" + digits is not allowed, it means a version in /img/v3/<id>.   */
#include <express/crypto.hpp>

#include <optional>
#include <string>

namespace imagepp::routes {

inline std::string newImageId() { return express::crypto::randomBytes(12).toString("base64url"); }

// "v3" -> 3 (versions start at 1); anything else -> nullopt
inline std::optional<int> parseVersionToken(const std::string &s) {
    if (s.size() < 2 || s.size() > 10 || s[0] != 'v' || s[1] == '0') return std::nullopt;
    long long n = 0;
    for (std::size_t i = 1; i < s.size(); i++) {
        if (s[i] < '0' || s[i] > '9') return std::nullopt;
        n = n * 10 + (s[i] - '0');
    }
    if (n < 1 || n > 2147483647) return std::nullopt;
    return static_cast<int>(n);
}

inline bool isImageId(const std::string &s) {
    if (s.empty() || s.size() > 64) return false;
    for (char ch : s) {
        bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
        if (!ok) return false;
    }
    // "v12" would read as a version
    if (s.size() >= 2 && s[0] == 'v') {
        bool digits = true;
        for (std::size_t i = 1; i < s.size(); i++) digits = digits && s[i] >= '0' && s[i] <= '9';
        if (digits) return false;
    }
    return true;
}

}  // namespace imagepp::routes
