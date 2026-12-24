#pragma once
/* NamedTransforms (Stage 5): /img/t_avatar/<id> instead of /img/w_128,h_128,c_thumb,g_face,r_max/<id>.
   Kept in memory (they are read on every delivery), written through to the MetadataStore.

   Names: lower-case letters, digits, '-', '_' (1-64). The transformation is checked when saved and
   may not contain t_ itself. allowUnsigned: with SIGNED_DELIVERY=transforms, "/img/t_<name>/<id>"
   (exactly that one parameter) works without a signature - publish a few sizes, nothing else.     */

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "image/transform.hpp"
#include "metadata/metadata_store.hpp"

namespace imagepp::images {

bool isTransformName(const std::string &name);

class NamedTransforms {
  public:
    NamedTransforms(std::shared_ptr<metadata::MetadataStore> meta, int maxDimension);

    std::optional<std::string> lookup(const std::string &name) const;
    // "t_avatar" alone, and that one allows unsigned use
    bool openWithoutSignature(const std::string &transformSegment) const;
    image::NamedLookup lookupFn() const;

    // validate + save (throws std::invalid_argument / image::TransformError)
    metadata::NamedTransformRecord save(const std::string &name, const std::string &transformation, bool allowUnsigned);
    bool remove(const std::string &name);
    void reload();  // read them again from the database (another imagepp server changed them)
    std::vector<metadata::NamedTransformRecord> list() const;

  private:
    std::shared_ptr<metadata::MetadataStore> meta_;
    int maxDimension_;
    mutable std::mutex m_;
    std::unordered_map<std::string, metadata::NamedTransformRecord> byName_;
};

}  // namespace imagepp::images
