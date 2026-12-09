#pragma once
// Builds the imagepp Express++ app (like app.js). main.cc starts it; tests can build the very same app.
#include <express/express.hpp>

#include <memory>

#include "cache/transform_cache.hpp"
#include "images/image_service.hpp"
#include "metadata/metadata_store.hpp"
#include "storage/storage.hpp"

namespace imagepp {

// everything the routes need, created once in main.cc
struct Services {
    std::shared_ptr<storage::Storage> storage;         // image bytes
    std::shared_ptr<metadata::MetadataStore> metadata;  // what we know about each image
    std::shared_ptr<cache::TransformCache> cache;       // transformation results (Stage 3)
    std::shared_ptr<images::ImageService> images;       // trash, versions, rename (Stage 3.5)
};

void buildApp(express::App &app, const Services &services);  // config::load() must have run

}  // namespace imagepp
