#include "images/mappings.hpp"

#include <express/body.hpp>

#include <algorithm>
#include <ctime>
#include <regex>

#include "config/config.hpp"
#include "image/clean_original.hpp"
#include "image/image_info.hpp"
#include "image/media.hpp"
#include "images/image_service.hpp"
#include "images/organize.hpp"
#include "net/remote_fetch.hpp"
#include "video/ingest.hpp"

namespace imagepp::images {

bool isMappingName(const std::string &name) {
    static const std::regex re("^[a-z0-9][a-z0-9-]{0,23}$");
    return std::regex_match(name, re);
}

bool isMappingPath(const std::string &path) {
    if (path.empty() || path.size() > 512 || path.front() == '/' || path.find("//") != std::string::npos) return false;
    for (char c : path) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
                  c == '~' || c == '%' || c == '/';
        if (!ok) return false;
    }
    std::size_t start = 0;
    while (start <= path.size()) {
        auto end = path.find('/', start);
        if (end == std::string::npos) end = path.size();
        auto seg = path.substr(start, end - start);
        if (seg == "." || seg == ".." || seg.find("%2e%2e") != std::string::npos || seg.find("%2E%2E") != std::string::npos ||
            seg.find("%2f") != std::string::npos || seg.find("%2F") != std::string::npos)
            return false;
        start = end + 1;
    }
    return true;
}

std::string mappedId(const std::string &name, const std::string &path) {
    return name + "-" + ImageService::contentHash(path).substr(0, 16);
}

express::Json Mapping::toJson() const {
    return express::obj("name", name, "origin", origin, "folder", folder, "access", access, "allowPrivate", allowPrivate);
}

Mapping Mapping::fromJson(const std::string &name, const express::Json &j) {
    if (!isMappingName(name)) throw std::invalid_argument("name: 1-24 lower-case letters, digits and -");
    if (!j.isObject()) throw std::invalid_argument("Send JSON like {\"origin\": \"https://old.example.com/images/\"}");
    static const char *const known[] = {"origin", "folder", "access", "allowPrivate", "name"};
    for (const auto &k : j.getMemberNames()) {
        bool ok = false;
        for (auto *x : known) ok = ok || k == x;
        if (!ok) throw std::invalid_argument("unknown field '" + k + "' (use origin, folder, access, allowPrivate)");
    }
    Mapping m;
    m.name = name;
    if (!j["origin"].isString()) throw std::invalid_argument("origin: the URL the paths are added to, like https://old.example.com/images/");
    m.origin = j["origin"].asString();
    if (m.origin.rfind("https://", 0) != 0 && m.origin.rfind("http://", 0) != 0)
        throw std::invalid_argument("origin must start with https:// or http://");
    if (m.origin.find('?') != std::string::npos || m.origin.find('#') != std::string::npos || m.origin.size() > 500)
        throw std::invalid_argument("origin: no query or #fragment, at most 500 characters");
    if (m.origin.back() != '/') m.origin += '/';
    try {
        net::checkUrlSyntax(m.origin);
    } catch (const std::exception &e) {
        throw std::invalid_argument(std::string("origin: ") + e.what());
    }
    if (j.isMember("folder")) {
        if (!j["folder"].isString()) throw std::invalid_argument("folder: text");
        m.folder = normalizeFolder(j["folder"].asString());
    } else
        m.folder = name;
    if (j.isMember("access")) {
        if (!j["access"].isString() || (j["access"].asString() != "public" && j["access"].asString() != "private"))
            throw std::invalid_argument("access: public or private");
        m.access = j["access"].asString();
    }
    if (j.isMember("allowPrivate")) {
        if (!j["allowPrivate"].isBool()) throw std::invalid_argument("allowPrivate: true or false");
        m.allowPrivate = j["allowPrivate"].asBool();
    }
    return m;
}

// a video / sound from the origin: probed, cleaned and stored like a video upload (Stage 11)
template <class Remember>
metadata::ImageRecord Mappings::storeMedia(const Mapping &m, const std::string &path, const std::string &id, std::string bytes,
                                           const video::Sniff &sniffed, Remember &remember) {
    const auto &c = config::get();
    auto tmp = std::make_shared<video::TempFile>("mapped");
    video::writeFile(tmp->path(), bytes);
    bytes.clear();
    bytes.shrink_to_fit();
    video::Ingested in;
    try {
        in = video::ingest(tmp->path(), tmp, sniffed, c.stripMetadata);
    } catch (const video::MediaError &e) {
        throw remember(e.status(), e.what());
    }
    if ((in.probe.kind == "video" && !c.allowVideo) || (in.probe.kind == "audio" && !c.allowAudio))
        throw remember(415, in.probe.kind == "video" ? "Videos are off on this server" : "Sounds are off on this server");
    metadata::ImageRecord rec;
    rec.id = id;
    rec.format = in.probe.format;
    rec.mime = in.probe.mime;
    rec.width = in.probe.width;
    rec.height = in.probe.height;
    rec.bytes = in.size;
    rec.durationMs = in.probe.durationMs;
    rec.media = in.probe.json();
    rec.pages = 1;
    auto slash = path.find_last_of('/');
    rec.originalName = slash == std::string::npos ? path : path.substr(slash + 1);
    rec.createdAt = rec.updatedAt = static_cast<std::int64_t>(std::time(nullptr));
    rec.access = m.access;
    rec.folder = m.folder;
    rec.context = express::stringify(express::obj("source", m.origin + path));
    rec.contentHash = in.hash;
    rec.placeholder = in.poster.empty() ? "" : ImageService::placeholderFor(in.poster);
    if (moderation_ && !moderation_->mode(rec.folder, "").empty()) rec.moderation = "pending";
    rec.storageKey = ImageService::newOriginalKey(in.probe.ext);
    store_->putFile(rec.storageKey, in.path);
    try {
        meta_->insert(rec);
    } catch (const std::exception &) {
        store_->remove(rec.storageKey);
        if (auto again = meta_->findAny(id)) return *again;
        throw;
    }
    auto saved = meta_->find(id).value_or(rec);
    if (onFetched) onFetched(saved);
    return saved;
}

Mappings::Mappings(std::shared_ptr<storage::Storage> store, std::shared_ptr<metadata::MetadataStore> meta,
                   std::shared_ptr<Moderation> moderation)
    : store_(std::move(store)), meta_(std::move(meta)), moderation_(std::move(moderation)),
      maxBytes_(express::parseBytes(config::get().maxUploadSize)) {}

metadata::ImageRecord Mappings::resolve(const std::string &name, const std::string &path) {
    if (!isMappingName(name) || !isMappingPath(path)) throw MappingError(404, "Not found");
    std::string id = mappedId(name, path);
    if (auto rec = meta_->findAny(id)) {
        if (rec->deletedAt) throw MappingError(404, "Image not found");  // in the trash: not fetched again
        return *rec;
    }
    auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> g(m_);
        auto it = misses_.find(id);
        if (it != misses_.end()) {
            if (it->second.first > now) throw MappingError(it->second.second.first, it->second.second.second);
            misses_.erase(it);
        }
        if (misses_.size() > 10000) misses_.clear();
    }
    auto stored = meta_->findMapping(name);
    if (!stored) throw MappingError(404, "Not found");
    Mapping m = Mapping::fromJson(name, express::parseJson(stored->settings));
    auto remember = [&](int status, const std::string &msg) {
        std::lock_guard<std::mutex> g(m_);
        misses_[id] = {now + std::chrono::seconds(60), {status, msg}};
        return MappingError(status, msg);
    };

    // fetch
    net::Fetched f;
    try {
        net::FetchOptions fo;
        // videos / sounds may be bigger than pictures (they are held in memory while they come in)
        fo.maxBytes = video::available() ? std::max<std::uint64_t>(maxBytes_, express::parseBytes(config::get().mappingMaxMediaSize)) : maxBytes_;
        fo.allowPrivate = m.allowPrivate || config::get().remoteUploadAllowPrivate;
        f = net::fetchRemote(m.origin + path, fo);
    } catch (const net::FetchError &e) {
        std::string what = e.what();
        bool gone = what == "remote server answered 404" || what == "remote server answered 410";
        int st = gone ? 404 : e.status() == 413 ? 413 : 502;
        throw remember(st, st == 404 ? "Not found at the origin" : std::string("The origin: ") + e.what());
    }
    // check + clean like an upload
    auto info = image::detect(f.bytes);
    const auto &c = config::get();
    auto sniffed = info ? std::nullopt : video::sniff(std::string_view(f.bytes).substr(0, 64));
    if (!info && sniffed && video::available()) return storeMedia(m, path, id, std::move(f.bytes), *sniffed, remember);
    if (!info) throw remember(415, "The origin's file is not a picture, video or sound imagepp accepts");
    if (f.bytes.size() > maxBytes_) throw remember(413, "The origin's picture is larger than MAX_UPLOAD_SIZE");
    if (info->width > c.maxDimension || info->height > c.maxDimension) throw remember(422, "The origin's picture is too large");
    try {
        image::probeUpload(f.bytes, *info);
    } catch (const image::MediaError &e) {
        throw remember(e.status(), e.what());
    }
    std::string bytes = std::move(f.bytes);
    if (c.stripMetadata) {
        try {
            auto cleaned = image::cleanOriginal(std::move(bytes), *info);
            bytes = std::move(cleaned.bytes);
            info = cleaned.info;
        } catch (const std::exception &e) {
            throw remember(422, std::string("The origin's picture could not be cleaned: ") + e.what());
        }
    }
    metadata::ImageRecord rec;
    rec.id = id;
    rec.format = info->name;
    rec.mime = info->mime;
    rec.width = info->width;
    rec.height = info->height;
    rec.bytes = bytes.size();
    auto slash = path.find_last_of('/');
    rec.originalName = slash == std::string::npos ? path : path.substr(slash + 1);
    rec.createdAt = rec.updatedAt = static_cast<std::int64_t>(std::time(nullptr));
    rec.access = m.access;
    rec.folder = m.folder;
    rec.context = express::stringify(express::obj("source", m.origin + path));
    rec.contentHash = ImageService::contentHash(bytes);
    rec.placeholder = ImageService::placeholderFor(bytes);
    auto mi = image::mediaOf(bytes);
    rec.pages = mi.pages;
    rec.durationMs = mi.durationMs;
    rec.loop = mi.loop;
    if (moderation_ && !moderation_->mode(rec.folder, "").empty()) rec.moderation = "pending";  // a person decides
    rec.storageKey = ImageService::newOriginalKey(info->ext);
    store_->put(rec.storageKey, bytes);
    try {
        meta_->insert(rec);
    } catch (const std::exception &) {
        store_->remove(rec.storageKey);
        if (auto again = meta_->findAny(id)) return *again;  // another server / request was quicker
        throw;
    }
    auto saved = meta_->find(id).value_or(rec);
    if (onFetched) onFetched(saved);
    return saved;
}

}  // namespace imagepp::images
