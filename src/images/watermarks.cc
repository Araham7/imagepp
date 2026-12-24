#include "images/watermarks.hpp"

#include <algorithm>
#include <cstdio>
#include <stdexcept>

#include "images/named_transforms.hpp"
#include "images/organize.hpp"

namespace imagepp::images {

bool Watermark::matches(const metadata::ImageRecord &r) const {
    if (!enabled) return false;
    if (all) return true;
    for (const auto &f : folders)
        if (r.folder == f || r.folder.rfind(f + "/", 0) == 0) return true;
    for (const auto &t : tags)
        if (std::binary_search(r.tags.begin(), r.tags.end(), t)) return true;
    return false;
}

express::Json Watermark::toJson() const {
    express::Json f(::Json::arrayValue), t(::Json::arrayValue);
    for (const auto &x : folders) f.append(x);
    for (const auto &x : tags) t.append(x);
    return express::obj("name", name, "layer", layer, "folders", f, "tags", t, "all", all, "enabled", enabled, "createdAt",
                        static_cast<int64_t>(createdAt), "updatedAt", static_cast<int64_t>(updatedAt));
}

std::string Watermark::settingsJson() const {
    express::Json f(::Json::arrayValue), t(::Json::arrayValue);
    for (const auto &x : folders) f.append(x);
    for (const auto &x : tags) t.append(x);
    return express::stringify(express::obj("layer", layer, "folders", f, "tags", t, "all", all, "enabled", enabled));
}

Watermarks::Watermarks(std::shared_ptr<metadata::MetadataStore> meta, int maxDimension)
    : meta_(std::move(meta)), maxDimension_(maxDimension) {
    reload();
}

void Watermarks::reload() {
    std::vector<Watermark> fresh;
    for (const auto &rec : meta_->listWatermarks()) {
        try {
            auto w = fromJson(rec.name, express::parseJson(rec.settings));
            w.createdAt = rec.createdAt;
            w.updatedAt = rec.updatedAt;
            fresh.push_back(std::move(w));
        } catch (const std::exception &e) {
            // never silently drop protection: a broken stored watermark is reported loudly
            std::fprintf(stderr, "⚠️  watermark %s could not be read: %s\n", rec.name.c_str(), e.what());
        }
    }
    std::lock_guard<std::mutex> lk(m_);
    all_ = std::move(fresh);
}

Watermark Watermarks::fromJson(const std::string &name, const express::Json &j) const {
    if (!isTransformName(name)) throw std::invalid_argument("watermark name: 1-64 lower-case letters, digits, '-' or '_'");
    if (!j.isObject()) throw std::invalid_argument("send a JSON object with layer and folders / tags / all");
    static const char *const known[] = {"layer", "folders", "tags", "all", "enabled"};
    for (const auto &k : j.getMemberNames())
        if (std::find_if(std::begin(known), std::end(known), [&](const char *n) { return k == n; }) == std::end(known))
            throw std::invalid_argument("unknown field '" + k + "' (use layer, folders, tags, all, enabled)");
    Watermark w;
    w.name = name;
    if (!j["layer"].isString() || j["layer"].asString().empty())
        throw std::invalid_argument("layer: a layer like \"l_<logoId>,g_south_east,o_60,w_0.2\" or \"l_text:arial_40:%C2%A9%20Me\"");
    w.layer = j["layer"].asString();
    if (w.layer.find('/') != std::string::npos) throw std::invalid_argument("layer: exactly one layer component (no /)");
    w.parsed = image::parseLayer(w.layer, maxDimension_);
    auto list = [](const express::Json &v, const char *what) {
        std::vector<std::string> out;
        if (v.isNull()) return out;
        if (v.isString()) {
            std::string s = v.asString(), cur;
            for (char c : s + ",") {
                if (c == ',') {
                    if (!cur.empty()) out.push_back(cur);
                    cur.clear();
                } else if (c != ' ') cur += c;
            }
        } else if (v.isArray()) {
            for (const auto &x : v) {
                if (!x.isString()) throw std::invalid_argument(std::string(what) + ": a list of text");
                out.push_back(x.asString());
            }
        } else {
            throw std::invalid_argument(std::string(what) + ": a list of text");
        }
        if (out.size() > 50) throw std::invalid_argument(std::string(what) + ": at most 50");
        return out;
    };
    for (const auto &f : list(j["folders"], "folders")) {
        std::string n = normalizeFolder(f);
        if (n.empty()) throw std::invalid_argument("folders: \"\" is not a folder (use \"all\": true for every image)");
        w.folders.push_back(n);
    }
    std::sort(w.folders.begin(), w.folders.end());
    w.folders.erase(std::unique(w.folders.begin(), w.folders.end()), w.folders.end());
    w.tags = normalizeTags(list(j["tags"], "tags"));
    if (j.isMember("all")) {
        if (!j["all"].isBool()) throw std::invalid_argument("all: true or false");
        w.all = j["all"].asBool();
    }
    if (j.isMember("enabled")) {
        if (!j["enabled"].isBool()) throw std::invalid_argument("enabled: true or false");
        w.enabled = j["enabled"].asBool();
    }
    if (!w.all && w.folders.empty() && w.tags.empty())
        throw std::invalid_argument("say which images get it: folders, tags, or \"all\": true");
    return w;
}

std::vector<image::Layer> Watermarks::layersFor(const metadata::ImageRecord &r) const {
    std::vector<image::Layer> out;
    std::lock_guard<std::mutex> lk(m_);
    for (const auto &w : all_) {
        if (static_cast<int>(out.size()) >= MAX_AUTO_WATERMARKS) break;
        if (w.matches(r)) out.push_back(w.parsed);
    }
    return out;
}

bool Watermarks::any() const {
    std::lock_guard<std::mutex> lk(m_);
    return std::any_of(all_.begin(), all_.end(), [](const Watermark &w) { return w.enabled; });
}

Watermark Watermarks::save(const std::string &name, const express::Json &settings) {
    Watermark w = fromJson(name, settings);
    if (w.parsed.kind == image::LayerKind::Image) {
        auto logo = meta_->find(w.parsed.imageId);
        if (!logo) throw std::invalid_argument("layer: image " + w.parsed.imageId + " not found (upload the logo first)");
    }
    {
        std::lock_guard<std::mutex> lk(m_);
        bool exists = std::any_of(all_.begin(), all_.end(), [&](const Watermark &x) { return x.name == name; });
        if (!exists && static_cast<int>(all_.size()) >= MAX_WATERMARKS)
            throw std::invalid_argument("at most " + std::to_string(MAX_WATERMARKS) + " watermarks");
    }
    meta_->upsertWatermark(metadata::WatermarkRecord{name, w.settingsJson(), 0, 0});
    for (const auto &rec : meta_->listWatermarks())
        if (rec.name == name) w.createdAt = rec.createdAt, w.updatedAt = rec.updatedAt;
    std::lock_guard<std::mutex> lk(m_);
    all_.erase(std::remove_if(all_.begin(), all_.end(), [&](const Watermark &x) { return x.name == name; }), all_.end());
    all_.push_back(w);
    std::sort(all_.begin(), all_.end(), [](const Watermark &a, const Watermark &b) { return a.name < b.name; });
    return w;
}

bool Watermarks::remove(const std::string &name) {
    bool ok = meta_->removeWatermark(name);
    std::lock_guard<std::mutex> lk(m_);
    all_.erase(std::remove_if(all_.begin(), all_.end(), [&](const Watermark &x) { return x.name == name; }), all_.end());
    return ok;
}

std::vector<Watermark> Watermarks::list() const {
    std::lock_guard<std::mutex> lk(m_);
    return all_;
}

std::optional<Watermark> Watermarks::find(const std::string &name) const {
    std::lock_guard<std::mutex> lk(m_);
    for (const auto &w : all_)
        if (w.name == name) return w;
    return std::nullopt;
}

}  // namespace imagepp::images
