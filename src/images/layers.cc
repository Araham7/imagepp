#include "images/layers.hpp"

namespace imagepp::images {

std::vector<metadata::ImageRecord> resolveLayers(const image::Transform &t, const RecordLookup &lookup, bool signedRequest,
                                                 const std::set<std::string> &trusted) {
    std::vector<metadata::ImageRecord> out;
    std::set<std::string> seen;
    for (const auto &l : t.layers) {
        if (l.kind != image::LayerKind::Image || !seen.insert(l.imageId).second) continue;
        auto rec = lookup(l.imageId);
        if (!rec) throw LayerError(404, "Layer image " + l.imageId + " not found");
        if (rec->access == "private" && !signedRequest && !trusted.count(l.imageId))
            throw LayerError(401, "Layer image " + l.imageId + " is private: use a signed URL");
        out.push_back(*rec);
    }
    return out;
}

std::string layerTag(const std::vector<metadata::ImageRecord> &records) {
    if (records.empty()) return "";
    std::string tag = "|layers:";
    for (std::size_t i = 0; i < records.size(); i++)
        tag += (i ? "," : "") + records[i].id + ".v" + std::to_string(records[i].version);
    return tag;
}

image::LayerImages loadLayers(storage::Storage &storage, const std::vector<metadata::ImageRecord> &records) {
    image::LayerImages out;
    for (const auto &r : records) {
        auto bytes = storage.get(r.storageKey);
        if (!bytes) throw LayerError(404, "Layer image " + r.id + " not found");
        out[r.id] = std::move(*bytes);
    }
    return out;
}

}  // namespace imagepp::images
