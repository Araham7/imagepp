#pragma once
/* Watermarks (Stage 10): automatic watermarks, so the clean picture can't be had by deleting l_ from
   a URL. A watermark is one layer (the same text as a URL layer component) plus rules saying which
   images get it:

     PUT /api/v1/watermarks/shop
     {"layer": "l_<logoId>,g_south_east,o_60,w_0.2,x_0.03,y_0.03",
      "folders": ["products"], "tags": ["shop"], "all": false, "enabled": true}

   An image gets every enabled watermark whose folder (the folder or a sub-folder) or tag matches,
   or that has "all": true - on every delivery: transformed URLs and the plain /img/<id>. Initials
   avatars never. Only a URL signed by an app with the admin permission may ask for the clean
   picture with fl_no_watermark. Nothing is watermarked unless a watermark is saved and matches.

   Kept in memory (read on every delivery), written through to the MetadataStore. Changing a
   watermark changes the cache key of every image it touches (the layer is part of the key), so no
   stale picture is served from the disk cache. Browsers / CDNs may still hold old copies until
   their max-age runs out (versioned /img/v<n>/ URLs are immutable: purge your CDN).               */

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <express/express.hpp>

#include "image/transform.hpp"
#include "metadata/metadata_store.hpp"

namespace imagepp::images {

// fl_no_watermark: only in a URL signed by an app with the admin permission (perms: security::Permission bits)
inline bool mayBypassWatermark(bool signedUrl, unsigned perms) { return signedUrl && (perms & 8u /* Admin */); }

inline constexpr int MAX_AUTO_WATERMARKS = 3;  // applied to one image (the first by name)
inline constexpr int MAX_WATERMARKS = 50;      // saved

struct Watermark {
    std::string name;
    std::string layer;  // as saved: "l_logo,g_south_east,o_60"
    image::Layer parsed;
    std::vector<std::string> folders;  // normalised; "products" also matches "products/shoes"
    std::vector<std::string> tags;
    bool all = false;
    bool enabled = true;
    std::int64_t createdAt = 0, updatedAt = 0;

    bool matches(const metadata::ImageRecord &r) const;
    express::Json toJson() const;
    std::string settingsJson() const;  // what is stored
};

class Watermarks {
  public:
    Watermarks(std::shared_ptr<metadata::MetadataStore> meta, int maxDimension);

    // the layers to draw on this image (enabled + matching), in name order, at most MAX_AUTO_WATERMARKS
    std::vector<image::Layer> layersFor(const metadata::ImageRecord &r) const;
    bool any() const;  // at least one enabled watermark exists
    void reload();     // read them again from the database (another imagepp server changed them)

    // validate + save; throws std::invalid_argument or image::TransformError (bad layer).
    // A logo (l_<id>) must be a live image.
    Watermark save(const std::string &name, const express::Json &settings);
    bool remove(const std::string &name);
    std::vector<Watermark> list() const;
    std::optional<Watermark> find(const std::string &name) const;

  private:
    Watermark fromJson(const std::string &name, const express::Json &j) const;

    std::shared_ptr<metadata::MetadataStore> meta_;
    int maxDimension_;
    mutable std::mutex m_;
    std::vector<Watermark> all_;  // sorted by name
};

}  // namespace imagepp::images
