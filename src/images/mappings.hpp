#pragma once
/* Upload mappings (Stage 8b): imagepp fetches a picture from your old server the first time it is
   asked for, keeps it, and from then on serves it like any upload (cached, transformed, CDN-tagged).

     PUT /api/v1/mappings/shop  {"origin": "https://old-shop.example.com/media/", "folder": "shop"}
     GET /img/w_400,f_auto/@shop/products/shoe-12.jpg
         -> first time: fetches https://old-shop.example.com/media/products/shoe-12.jpg, stores it as
            image "shop-<16 hex of sha256(path)>" in folder "shop" (context source = the URL)
         -> after that: served from imagepp, the origin is never asked again

   Rules: the path is 1-512 characters of letters, digits and - _ . ~ % / (no "..", no query); the
   fetch is SSRF-safe (private addresses refused unless the mapping says allowPrivate), as big as
   MAX_UPLOAD_SIZE, checked, cleaned of GPS / EXIF and moderated like an upload. A missing file (404)
   or an origin error is remembered for 60 s, so a broken link does not hammer the origin.        */

#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include <express/json.hpp>

#include "images/moderation.hpp"
#include "metadata/metadata_store.hpp"
#include "storage/storage.hpp"
#include "video/ffmpeg.hpp"

namespace imagepp::images {

struct Mapping {
    std::string name;    // 1-24: a-z 0-9 -
    std::string origin;  // https://host/path/ (ends with '/')
    std::string folder;  // where the fetched images go ("" = the mapping's name)
    std::string access = "public";
    bool allowPrivate = false;  // origins on private / local addresses (an intranet server)
    express::Json toJson() const;
    // validates; throws std::invalid_argument with a message for people
    static Mapping fromJson(const std::string &name, const express::Json &j);
};

bool isMappingName(const std::string &name);
bool isMappingPath(const std::string &path);
// the image id a mapped path gets: "<name>-<16 hex>"
std::string mappedId(const std::string &name, const std::string &path);

class MappingError : public std::runtime_error {
  public:
    MappingError(int status, const std::string &msg) : std::runtime_error(msg), status_(status) {}
    int status() const { return status_; }

  private:
    int status_;
};

class Mappings {
  public:
    Mappings(std::shared_ptr<storage::Storage> store, std::shared_ptr<metadata::MetadataStore> meta,
             std::shared_ptr<Moderation> moderation);

    // the image for a mapped path, fetched now if it is not there yet (blocking: call in offload).
    // Throws MappingError (404 unknown mapping / missing file, 415 / 422 not a picture, 502 origin trouble).
    metadata::ImageRecord resolve(const std::string &name, const std::string &path);
    // 0 = unlimited; tests
    void setMaxBytes(std::uint64_t n) { maxBytes_ = n; }

    // a fetched image appears: events / audit (set by main)
    std::function<void(const metadata::ImageRecord &)> onFetched;

  private:
    template <class Remember>
    metadata::ImageRecord storeMedia(const Mapping &m, const std::string &path, const std::string &id, std::string bytes,
                                     const video::Sniff &sniffed, Remember &remember);
    std::shared_ptr<storage::Storage> store_;
    std::shared_ptr<metadata::MetadataStore> meta_;
    std::shared_ptr<Moderation> moderation_;
    std::uint64_t maxBytes_;
    std::mutex m_;
    std::unordered_map<std::string, std::pair<std::chrono::steady_clock::time_point, std::pair<int, std::string>>> misses_;
};

}  // namespace imagepp::images
