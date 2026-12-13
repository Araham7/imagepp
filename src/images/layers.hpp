#pragma once
/* Layers (Stage 10): find the images a transformation draws on top (l_<id>), for delivery, eager
   renders and preset transformations. Two steps, so a cache key can be made without reading bytes:

     auto found = resolveLayers(t, lookup, signedRequest, trusted);   // records (cheap)
     key text   = t.canonical() + layerTag(found)                     // ids + versions
     bytes      = loadLayers(storage, found)                          // only on a cache miss

   Rules: the layer image must be live (not trashed). A private image may be a layer only in a signed
   URL - except the logo of an automatic watermark (`trusted`), which the admin chose. Layers are
   drawn from the original bytes: a layer never gets layers or watermarks of its own.              */

#include <functional>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "image/render.hpp"
#include "image/transform.hpp"
#include "metadata/metadata_store.hpp"
#include "storage/storage.hpp"

namespace imagepp::images {

class LayerError : public std::runtime_error {
  public:
    LayerError(int status, const std::string &msg) : std::runtime_error(msg), status(status) {}
    int status;  // 404 missing, 401 private in an unsigned URL
};

using RecordLookup = std::function<std::optional<metadata::ImageRecord>(const std::string &id)>;

// one record per distinct l_<id>, in order of first use; throws LayerError
std::vector<metadata::ImageRecord> resolveLayers(const image::Transform &t, const RecordLookup &lookup, bool signedRequest,
                                                 const std::set<std::string> &trusted = {});
// "|layers:logo.v2,stamp.v1" ("" without image layers): goes into the cache key
std::string layerTag(const std::vector<metadata::ImageRecord> &records);
// the bytes of every record; throws LayerError(404) when one is gone
image::LayerImages loadLayers(storage::Storage &storage, const std::vector<metadata::ImageRecord> &records);

}  // namespace imagepp::images
