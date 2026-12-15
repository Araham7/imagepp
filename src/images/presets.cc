#include "images/presets.hpp"

#include <stdexcept>

#include "images/organize.hpp"

namespace imagepp::images {

bool isPresetName(const std::string &n) {
    if (n.empty() || n.size() > 64) return false;
    for (char c : n)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
    return true;
}

std::vector<std::string> splitEager(const std::string &text) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= text.size()) {
        auto sep = text.find_first_of("|;", start);
        if (sep == std::string::npos) sep = text.size();
        std::string part = text.substr(start, sep - start);
        if (!part.empty()) out.push_back(part);
        start = sep + 1;
    }
    return out;
}

Preset Preset::fromJson(const std::string &name, const express::Json &j,
                        const std::function<void(const std::string &)> &check) {
    if (!isPresetName(name)) throw std::invalid_argument("preset name: 1-64 lower-case letters, digits, '-' or '_'");
    if (!j.isObject()) throw std::invalid_argument("preset settings: a JSON object");
    static const char *const known[] = {"folder", "tags", "context", "access", "transformation", "eager",
                                        "onDuplicate", "allowedFormats", "maxBytes", "unsigned", "name", "moderation"};
    for (const auto &k : j.getMemberNames()) {
        bool ok = false;
        for (const char *n : known) ok = ok || k == n;
        if (!ok) throw std::invalid_argument("unknown preset setting '" + k + "'");
    }
    Preset p;
    p.name = name;
    if (j.isMember("folder")) {
        if (!j["folder"].isString()) throw std::invalid_argument("folder: text");
        p.folder = normalizeFolder(j["folder"].asString());
    }
    if (j.isMember("tags")) p.tags = tagsFromJson(j["tags"]);
    if (j.isMember("context")) p.context = contextFromJson(j["context"]);
    if (j.isMember("access")) {
        std::string a = j["access"].isString() ? j["access"].asString() : "";
        if (a != "public" && a != "private") throw std::invalid_argument("access: public or private");
        p.access = a;
    }
    if (j.isMember("transformation")) {
        if (!j["transformation"].isString()) throw std::invalid_argument("transformation: text like w_1024,h_1024,c_fit");
        p.transformation = j["transformation"].asString();
        if (!p.transformation.empty()) check(p.transformation);
    }
    if (j.isMember("eager")) {
        const auto &e = j["eager"];
        if (e.isString()) p.eager = splitEager(e.asString());
        else if (e.isArray()) {
            for (const auto &x : e) {
                if (!x.isString()) throw std::invalid_argument("eager: a list of transformations");
                p.eager.push_back(x.asString());
            }
        } else throw std::invalid_argument("eager: a list of transformations");
        if (p.eager.size() > 10) throw std::invalid_argument("eager: at most 10");
        for (const auto &t : p.eager) check(t);
    }
    if (j.isMember("moderation") && !j["moderation"].isNull()) {
        std::string m = j["moderation"].isString() ? j["moderation"].asString() : "";
        if (m == "auto") throw std::invalid_argument("moderation: \"auto\" comes with a later version; use manual or none");
        if (m != "manual" && m != "none") throw std::invalid_argument("moderation: manual or none");
        p.moderation = m;
    }
    if (j.isMember("onDuplicate")) {
        std::string d = j["onDuplicate"].isString() ? j["onDuplicate"].asString() : "";
        if (d != "allow" && d != "reject" && d != "reuse") throw std::invalid_argument("onDuplicate: allow, reject or reuse");
        p.onDuplicate = d;
    }
    if (j.isMember("allowedFormats")) {
        if (!j["allowedFormats"].isArray()) throw std::invalid_argument("allowedFormats: e.g. [\"jpeg\", \"png\"]");
        for (const auto &f : j["allowedFormats"]) {
            std::string v = f.isString() ? f.asString() : "";
            if (v == "jpg") v = "jpeg";
            if (v != "jpeg" && v != "png" && v != "webp" && v != "gif" && v != "pdf")
                throw std::invalid_argument("allowedFormats: jpeg, png, webp, gif, pdf");
            p.allowedFormats.push_back(v);
        }
    }
    if (j.isMember("maxBytes")) {
        if (!j["maxBytes"].isUInt64() || j["maxBytes"].asUInt64() == 0) throw std::invalid_argument("maxBytes: a positive number");
        p.maxBytes = j["maxBytes"].asUInt64();
    }
    if (j.isMember("unsigned")) {
        if (!j["unsigned"].isBool()) throw std::invalid_argument("unsigned: true or false");
        p.allowUnsigned = j["unsigned"].asBool();
    }
    return p;
}

express::Json Preset::toJson() const {
    express::Json j(::Json::objectValue);
    j["name"] = name;
    if (folder) j["folder"] = *folder;
    if (!tags.empty()) {
        express::Json t(::Json::arrayValue);
        for (const auto &x : tags) t.append(x);
        j["tags"] = t;
    }
    if (!context.empty()) j["context"] = contextToJson(context);
    if (access) j["access"] = *access;
    if (!transformation.empty()) j["transformation"] = transformation;
    if (!eager.empty()) {
        express::Json e(::Json::arrayValue);
        for (const auto &x : eager) e.append(x);
        j["eager"] = e;
    }
    if (!onDuplicate.empty()) j["onDuplicate"] = onDuplicate;
    if (!moderation.empty()) j["moderation"] = moderation;
    if (!allowedFormats.empty()) {
        express::Json f(::Json::arrayValue);
        for (const auto &x : allowedFormats) f.append(x);
        j["allowedFormats"] = f;
    }
    if (maxBytes) j["maxBytes"] = static_cast<Json::UInt64>(maxBytes);
    j["unsigned"] = allowUnsigned;
    return j;
}

}  // namespace imagepp::images
