#include "images/eager.hpp"

#include <vipspp/vipspp.hpp>

#include <cstdio>
#include <set>

#include "image/render.hpp"

namespace imagepp::images {

EagerRenderer::EagerRenderer(std::shared_ptr<storage::Storage> storage, std::shared_ptr<cache::TransformCache> cache,
                             image::NamedLookup named, int maxDimension)
    : storage_(std::move(storage)), cache_(std::move(cache)), named_(std::move(named)), maxDim_(maxDimension) {
    worker_ = std::thread([this] { loop(); });
}

EagerRenderer::~EagerRenderer() {
    {
        std::lock_guard<std::mutex> lk(m_);
        stopping_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void EagerRenderer::setLayerSources(RecordLookup lookup, std::shared_ptr<Watermarks> watermarks) {
    lookup_ = std::move(lookup);
    watermarks_ = std::move(watermarks);
}

void EagerRenderer::validate(const std::string &text) const {
    auto t = image::parseTransform(text, maxDim_, named_);
    if (t.usesHints()) throw image::TransformError("eager transformations can't use w_auto / dpr_auto");
    if (t.noWatermark) throw image::TransformError("eager transformations can't use fl_no_watermark");
}

// the transformation as delivery will make it: automatic watermarks added, layer images found
EagerRenderer::Prepared EagerRenderer::prepare(const metadata::ImageRecord &img, const std::string &text) const {
    Prepared p;
    p.t = image::parseTransform(text, maxDim_, named_).resolved({}, maxDim_);
    std::set<std::string> trusted;
    if (watermarks_ && !p.t.noWatermark)
        for (auto &l : watermarks_->layersFor(img)) {
            if (l.kind == image::LayerKind::Image) trusted.insert(l.imageId);
            p.t.layers.push_back(std::move(l));
        }
    if (p.t.hasImageLayers()) {
        if (!lookup_) throw LayerError(404, "layer images are not available here");
        p.layers = resolveLayers(p.t, lookup_, true, trusted);
    }
    return p;
}

std::vector<std::pair<std::string, std::string>> EagerRenderer::keysFor(const metadata::ImageRecord &img,
                                                                        const std::string &text) const {
    auto prepared = prepare(img, text);
    const auto &t = prepared.t;
    std::string keyText = t.canonical() + layerTag(prepared.layers);
    std::vector<std::string> formats;
    if (t.format == "auto") {
        if (vipspp::supports(vipspp::Format::Avif)) formats.push_back("avif");
        formats.push_back("webp");
        formats.push_back(image::defaultFormatOf(image::formatBasis(img.format, t)));
    } else {
        formats.push_back(t.format.empty() ? image::defaultFormatOf(image::formatBasis(img.format, t)) : t.format);
    }
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto &f : formats) {
        auto fmt = vipspp::formatFromString(f);
        if (!fmt || !vipspp::supports(*fmt)) continue;
        auto fp = cache::TransformCache::versionedFingerprint(keyText, img.version, f);
        out.emplace_back(cache::TransformCache::keyFor(img.id, fp, vipspp::extension(*fmt)), f);
    }
    return out;
}

void EagerRenderer::enqueue(const metadata::ImageRecord &image, const std::vector<std::string> &transformations) {
    if (transformations.empty() || !cache_ || !cache_->enabled()) return;
    std::lock_guard<std::mutex> lk(m_);
    if (queue_.size() > 10000) return;  // a flood of uploads must not eat memory: delivery renders on demand anyway
    queue_.push_back(Job{image, transformations});
    cv_.notify_one();
}

void EagerRenderer::drain() {
    std::unique_lock<std::mutex> lk(m_);
    idle_.wait(lk, [this] { return queue_.empty() && !busy_; });
}

void EagerRenderer::run(const Job &job) {
    std::optional<std::string> original;
    for (const auto &text : job.transformations) {
        try {
            auto prepared = prepare(job.image, text);
            std::optional<image::LayerImages> layerImages;
            for (const auto &[key, format] : keysFor(job.image, text)) {
                if (cache_->lookup(key, format)) continue;
                if (!original) {
                    original = storage_->get(job.image.storageKey);
                    if (!original) return;  // deleted meanwhile
                }
                if (!layerImages) layerImages = loadLayers(*storage_, prepared.layers);
                auto out = image::render(*original, prepared.t, *vipspp::formatFromString(format), maxDim_, nullptr, &*layerImages);
                cache_->store(key, job.image.id, out);
                made_++;
            }
        } catch (const std::exception &e) {
            std::fprintf(stderr, "⚠️  eager %s for %s: %s\n", text.c_str(), job.image.id.c_str(), e.what());
        }
    }
}

void EagerRenderer::loop() {
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lk(m_);
            cv_.wait(lk, [this] { return stopping_ || !queue_.empty(); });
            if (queue_.empty()) {
                idle_.notify_all();
                if (stopping_) return;
                continue;
            }
            job = std::move(queue_.front());
            queue_.pop_front();
            busy_ = true;
        }
        run(job);
        {
            std::lock_guard<std::mutex> lk(m_);
            busy_ = false;
        }
        idle_.notify_all();
    }
}

}  // namespace imagepp::images
