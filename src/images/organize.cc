#include "images/organize.hpp"

#include <algorithm>
#include <stdexcept>

namespace imagepp::images {

namespace {

bool segmentChar(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'; }

std::string trim(const std::string &s) {
    auto a = s.find_first_not_of(" \t");
    if (a == std::string::npos) return "";
    return s.substr(a, s.find_last_not_of(" \t") - a + 1);
}

void checkKey(const std::string &k) {
    if (k.empty() || k.size() > 64) throw std::invalid_argument("context keys must be 1-64 characters");
    for (char c : k)
        if (!segmentChar(c) && c != '.') throw std::invalid_argument("context key '" + k + "': letters, digits, '-', '_', '.' only");
}

void checkValue(const std::string &k, const std::string &v) {
    if (v.size() > 1000) throw std::invalid_argument("context value of '" + k + "' is over 1000 characters");
    for (unsigned char c : v)
        if (c < 0x20 && c != '\t') throw std::invalid_argument("context value of '" + k + "' has control characters");
}

}  // namespace

std::string normalizeFolder(const std::string &raw) {
    std::string f = raw;
    while (!f.empty() && f.front() == '/') f.erase(f.begin());
    while (!f.empty() && f.back() == '/') f.pop_back();
    if (f.empty()) return "";
    if (f.size() > 255) throw std::invalid_argument("folder is over 255 characters");
    int levels = 1;
    std::size_t segStart = 0;
    for (std::size_t i = 0; i <= f.size(); i++) {
        if (i == f.size() || f[i] == '/') {
            if (i == segStart) throw std::invalid_argument("folder has an empty part ('//')");
            if (i - segStart > 64) throw std::invalid_argument("folder parts are at most 64 characters");
            if (i < f.size()) levels++;
            segStart = i + 1;
        } else if (!segmentChar(f[i])) {
            throw std::invalid_argument("folder: letters, digits, '-', '_' and '/' only");
        }
    }
    if (levels > 10) throw std::invalid_argument("folder: at most 10 levels");
    return f;
}

std::vector<std::string> normalizeTags(const std::vector<std::string> &tags) {
    std::vector<std::string> out;
    for (const auto &raw : tags) {
        std::string t = trim(raw);
        if (t.empty()) continue;
        if (t.size() > 64) throw std::invalid_argument("tag '" + t.substr(0, 20) + "...' is over 64 characters");
        for (char c : t)
            if (!segmentChar(c) && c != '.' && c != ':') throw std::invalid_argument("tag '" + t + "': letters, digits, '-', '_', '.', ':' only");
        out.push_back(t);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    if (out.size() > 30) throw std::invalid_argument("at most 30 tags per image");
    return out;
}

std::vector<std::string> tagsFromCsv(const std::string &csv) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= csv.size()) {
        auto comma = csv.find(',', start);
        if (comma == std::string::npos) comma = csv.size();
        parts.push_back(csv.substr(start, comma - start));
        start = comma + 1;
    }
    return normalizeTags(parts);
}

std::vector<std::string> tagsFromJson(const express::Json &v) {
    if (v.isString()) return tagsFromCsv(v.asString());
    if (!v.isArray()) throw std::invalid_argument("tags: a list of strings");
    std::vector<std::string> parts;
    for (const auto &t : v) {
        if (!t.isString()) throw std::invalid_argument("tags: a list of strings");
        parts.push_back(t.asString());
    }
    return normalizeTags(parts);
}

std::string contextFromJson(const express::Json &v) {
    if (v.isNull()) return "";
    if (!v.isObject()) throw std::invalid_argument("context: an object of strings, like {\"alt\": \"...\"}");
    if (v.size() > 30) throw std::invalid_argument("context: at most 30 keys");
    express::Json clean(::Json::objectValue);
    for (const auto &k : v.getMemberNames()) {
        checkKey(k);
        const auto &val = v[k];
        std::string s = val.isString() ? val.asString() : val.isNumeric() || val.isBool() ? val.asString() : "";
        if (!val.isString() && !val.isNumeric() && !val.isBool()) throw std::invalid_argument("context value of '" + k + "' must be text");
        checkValue(k, s);
        clean[k] = s;
    }
    if (clean.empty()) return "";
    return express::stringify(clean);
}

std::string contextFromText(const std::string &text) {
    std::string t = trim(text);
    if (t.empty()) return "";
    if (t.front() == '{') {
        express::Json j;
        try {
            j = express::parseJson(t);
        } catch (const std::exception &) {
            throw std::invalid_argument("context: invalid JSON");
        }
        return contextFromJson(j);
    }
    express::Json obj(::Json::objectValue);
    std::size_t start = 0;
    while (start <= t.size()) {
        auto bar = t.find('|', start);
        if (bar == std::string::npos) bar = t.size();
        std::string pair = t.substr(start, bar - start);
        if (!pair.empty()) {
            auto eq = pair.find('=');
            if (eq == std::string::npos) throw std::invalid_argument("context: use key=value|key2=value2 or JSON");
            obj[trim(pair.substr(0, eq))] = pair.substr(eq + 1);
        }
        start = bar + 1;
    }
    return contextFromJson(obj);
}

express::Json contextToJson(const std::string &stored) {
    if (stored.empty()) return express::Json(::Json::objectValue);
    try {
        return express::parseJson(stored);
    } catch (const std::exception &) {
        return express::Json(::Json::objectValue);
    }
}

}  // namespace imagepp::images
