#pragma once
// Builds the imagepp Express++ app (like app.js). main.cc starts it; tests can build the very same app.
#include <express/express.hpp>

#include <memory>

#include "cache/transform_cache.hpp"
#include "cdn/cdn.hpp"
#include "cluster/cluster.hpp"
#include "images/analysis.hpp"
#include "images/eager.hpp"
#include "images/image_service.hpp"
#include "images/mappings.hpp"
#include "images/moderation.hpp"
#include "images/named_transforms.hpp"
#include "images/watermarks.hpp"
#include "security/audit_log.hpp"
#include "security/auth.hpp"
#include "security/sessions.hpp"
#include "events/event_bus.hpp"
#include "stats/usage.hpp"
#include "metadata/metadata_store.hpp"
#include "storage/storage.hpp"
#include "webhooks/webhooks.hpp"
#include "video/jobs.hpp"

namespace imagepp {

// everything the routes need, created once in main.cc
struct Services {
    std::shared_ptr<storage::Storage> storage;         // image bytes
    std::shared_ptr<metadata::MetadataStore> metadata;  // what we know about each image
    std::shared_ptr<cache::TransformCache> cache;       // transformation results (Stage 3)
    std::shared_ptr<images::ImageService> images;       // trash, versions, rename (Stage 3.5)
    std::shared_ptr<security::Authenticator> auth;      // keys, apps, signatures (Stage 4)
    std::shared_ptr<security::AuditLog> audit;          // who did what (Stage 4)
    std::shared_ptr<images::NamedTransforms> named;     // t_<name> (Stage 5)
    std::shared_ptr<images::EagerRenderer> eager;       // transformations made right after upload (Stage 5)
    std::shared_ptr<images::Watermarks> watermarks;     // automatic watermarks (Stage 10)
    std::shared_ptr<webhooks::Webhooks> webhooks;       // events to other servers (Stage 10c)
    std::shared_ptr<images::Moderation> moderation;     // approve / reject (Stage 10c)
    std::shared_ptr<security::Sessions> sessions;       // dashboard logins (Stage 9)
    std::shared_ptr<events::EventBus> events;           // live events for the dashboard (Stage 9)
    std::shared_ptr<stats::Usage> usage;                // daily usage counters (Stage 9)
    std::shared_ptr<video::MediaJobs> media;            // video / audio jobs (Stage 11; null without ffmpeg)
    std::shared_ptr<images::Analyzer> analyzer;         // AI tags / text / moderation score (Stage 10d)
    std::shared_ptr<cdn::Cdn> cdn;                      // CDN tags + purges (Stage 8b)
    std::shared_ptr<images::Mappings> mappings;         // fetch from an origin on first request (Stage 8b)
    std::shared_ptr<cluster::Cluster> cluster;          // several servers: leader + messages (Stage 8b; postgres only)
};

void buildApp(express::App &app, const Services &services);  // config::load() must have run

}  // namespace imagepp
