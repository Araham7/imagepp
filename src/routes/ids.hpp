#pragma once
// Public image ids: 16 characters of base64url (96 random bits), e.g. "q3ZtV0b-8kLx_2Pa".
// Random, so ids can't be guessed or counted (unlike 1, 2, 3 ...), and safe in URLs and storage keys.
#include <express/crypto.hpp>

#include <string>

namespace imagepp::routes {

inline std::string newImageId() { return express::crypto::randomBytes(12).toString("base64url"); }

inline bool isImageId(const std::string &s) {
    if (s.size() != 16) return false;
    for (char ch : s) {
        bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
        if (!ok) return false;
    }
    return true;
}

}  // namespace imagepp::routes
