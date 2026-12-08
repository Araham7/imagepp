#pragma once
// Builds the imagepp Express++ app (like app.js). main.cc starts it; tests can build the very same app.
#include <express/express.hpp>

#include <memory>

#include "metadata/metadata_store.hpp"
#include "storage/storage.hpp"

namespace imagepp {

// everything the routes need, created once in main.cc
struct Services {
    std::shared_ptr<storage::Storage> storage;         // image bytes
    std::shared_ptr<metadata::MetadataStore> metadata;  // what we know about each image
};

void buildApp(express::App &app, const Services &services);  // config::load() must have run

}  // namespace imagepp
