#include <map>
#include "images/named_transforms.hpp"

#include <stdexcept>

namespace imagepp::images {

bool isTransformName(const std::string &n) {
    if (n.empty() || n.size() > 64) return false;
    for (char c : n)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
    return true;
}

NamedTransforms::NamedTransforms(std::shared_ptr<metadata::MetadataStore> meta, int maxDimension)
    : meta_(std::move(meta)), maxDimension_(maxDimension) {
    reload();
}

void NamedTransforms::reload() {
    std::map<std::string, metadata::NamedTransformRecord> fresh;
    for (auto &n : meta_->listNamedTransforms()) fresh[n.name] = n;
    std::lock_guard<std::mutex> lk(m_);
    byName_.clear();
    for (auto &[k, v] : fresh) byName_[k] = v;
}

std::optional<std::string> NamedTransforms::lookup(const std::string &name) const {
    std::lock_guard<std::mutex> lk(m_);
    auto it = byName_.find(name);
    if (it == byName_.end()) return std::nullopt;
    return it->second.transformation;
}

bool NamedTransforms::openWithoutSignature(const std::string &segment) const {
    if (segment.rfind("t_", 0) != 0 || segment.find(',') != std::string::npos) return false;
    std::lock_guard<std::mutex> lk(m_);
    auto it = byName_.find(segment.substr(2));
    return it != byName_.end() && it->second.allowUnsigned;
}

image::NamedLookup NamedTransforms::lookupFn() const {
    return [this](const std::string &name) { return lookup(name); };
}

metadata::NamedTransformRecord NamedTransforms::save(const std::string &name, const std::string &transformation,
                                                     bool allowUnsigned) {
    if (!isTransformName(name)) throw std::invalid_argument("name: 1-64 lower-case letters, digits, '-' or '_'");
    // parse it the way delivery will (no nested t_): bad ones are refused now, not at request time
    auto t = image::parseTransform(transformation, maxDimension_, [](const std::string &) -> std::optional<std::string> {
        throw image::TransformError("a named transformation can't use t_");
    });
    (void)t;
    metadata::NamedTransformRecord rec{name, transformation, allowUnsigned, 0, 0};
    meta_->upsertNamedTransform(rec);
    auto stored = meta_->findNamedTransform(name);
    std::lock_guard<std::mutex> lk(m_);
    byName_[name] = stored ? *stored : rec;
    return byName_[name];
}

bool NamedTransforms::remove(const std::string &name) {
    bool ok = meta_->removeNamedTransform(name);
    std::lock_guard<std::mutex> lk(m_);
    byName_.erase(name);
    return ok;
}

std::vector<metadata::NamedTransformRecord> NamedTransforms::list() const { return meta_->listNamedTransforms(); }

}  // namespace imagepp::images
