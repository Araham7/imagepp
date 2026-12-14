/* imagepp entry point (like server.js): load config, open storage, start listening.
     ./build/imagepp              or   nodemonpp   (rebuild + restart on every save)                 */
#include <drogon/HttpAppFramework.h>
#include <express/body.hpp>
#include <vipspp/vipspp.hpp>

#include "image/faces.hpp"

#include <cstdio>
#include <exception>

#include "app.hpp"
#include "image/media.hpp"
#include "config/config.hpp"

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);  // line-buffered: startup lines show up in docker / systemd logs at once
    try {
        const auto &c = imagepp::config::load();

        imagepp::Services services;
        services.storage = imagepp::storage::make(c);
        services.storage->healthCheck();  // fail fast: no point starting if we cannot store images
        std::printf("🗄️  Storage: %s (%s)\n", services.storage->driver().c_str(), c.storageRoot.c_str());
        services.metadata = imagepp::metadata::make(c);
        std::printf("📇 Metadata: %s (%s)\n", services.metadata->driver().c_str(), c.dbPath.c_str());

        imagepp::image::setMediaOptions({.allowPdf = c.allowPdf,
                                         .maxFrames = c.maxFrames,
                                         .maxAnimationPixels = static_cast<std::uint64_t>(c.maxAnimationPixels),
                                         .maxPdfPages = c.maxPdfPages,
                                         .pdfDensity = c.pdfDensity,
                                         .maxPdfPixels = static_cast<std::uint64_t>(c.maxPdfPixels),
                                         .timeoutMs = c.renderTimeoutMs});
        std::printf("🎞️  Animated GIF / WebP: up to %d frames; PDF: %s\n", c.maxFrames,
                    c.allowPdf ? "ON (ALLOW_PDF=true)" : "off");
        services.cache = std::make_shared<imagepp::cache::TransformCache>(
            services.storage, services.metadata,
            imagepp::cache::CacheOptions{.enabled = c.cacheEnabled,
                                         .maxBytes = express::parseBytes(c.cacheMaxSize),
                                         .sweepIntervalSeconds = c.cacheSweepInterval});
        services.cache->startSweeper();
        services.images = std::make_shared<imagepp::images::ImageService>(
            services.storage, services.metadata, services.cache,
            imagepp::images::Options{.trashRetentionDays = c.trashRetentionDays, .maxVersions = c.maxVersions});
        services.images->startJanitor(c.trashSweepInterval);
        if (c.trashRetentionDays > 0)
            std::printf("🗑️  Trash: deleted images can be restored for %d days; %d older versions kept per image\n",
                        c.trashRetentionDays, c.maxVersions);
        else
            std::printf("🗑️  Trash: OFF (TRASH_RETENTION_DAYS=0): delete is for good; %d older versions kept per image\n",
                        c.maxVersions);
        if (c.cacheEnabled)
            std::printf("🗃️  Cache: on, up to %s (checked every %d s)\n", c.cacheMaxSize.c_str(), c.cacheSweepInterval);
        else
            std::printf("🗃️  Cache: OFF (CACHE_ENABLED=false): every transform is made again\n");
        std::printf("🎨 Transforms: vipspp %s on libvips %s (AVIF %s), up to %d at once\n", VIPSPP_VERSION,
                    vipspp::libvipsVersion().c_str(), vipspp::supports(vipspp::Format::Avif) ? "yes" : "no",
                    c.transformConcurrency);
        services.named = std::make_shared<imagepp::images::NamedTransforms>(services.metadata, c.maxTransformDimension);
        services.eager = std::make_shared<imagepp::images::EagerRenderer>(services.storage, services.cache,
                                                                          services.named->lookupFn(), c.maxTransformDimension);
        services.watermarks = std::make_shared<imagepp::images::Watermarks>(services.metadata, c.maxTransformDimension);
        {
            auto svc = services.images;
            services.eager->setLayerSources([svc](const std::string &id) { return svc->resolve(id, std::nullopt); },
                                            services.watermarks);
        }
        std::printf("💧 Watermarks: %zu saved%s\n", services.watermarks->list().size(),
                    services.watermarks->any() ? " (applied automatically to matching images)" : "");
        std::printf("🧑 Faces: %s\n", imagepp::image::FaceDetector::instance().available()
                                          ? "OpenCV detector (g_face, g_faces)"
                                          : "no detector: g_face uses the attention crop");
        services.auth = std::make_shared<imagepp::security::Authenticator>(services.metadata, c.apiKey, c.masterSecret);
        services.audit = std::make_shared<imagepp::security::AuditLog>(services.metadata, c.auditLog, c.auditRetentionDays);
        if (c.apiKey.empty())
            std::printf("⚠️  API_KEY is not set: /api/v1 is OPEN to anyone who can reach this server (development only)\n");
        else
            std::printf("🔑 /api/v1 needs a key: root API_KEY or an app (appId:secret)\n");
        if (c.masterSecret.empty())
            std::printf("🔏 Apps + signed URLs/uploads: OFF (set MASTER_SECRET to enable)\n");
        else
            std::printf("🔏 Apps + signing: on; signed delivery: %s\n", c.signedDelivery.c_str());
        std::printf("🧽 Originals: %s; audit log: %s\n",
                    c.stripMetadata ? "GPS/EXIF/XMP removed on upload (lossless)" : "kept as uploaded (STRIP_METADATA=false)",
                    c.auditLog ? "on" : "off");

        // Drogon parks big request bodies in <upload path>/tmp; keep that inside data/, not in the repo root
        drogon::app().setUploadPath(c.tmpDir);

        express::App app;
        imagepp::buildApp(app, services);

        app.listen(c.port, c.host, [&c] {
            std::printf("🖼️  imagepp %s (%s) on http://localhost:%d  —  health: /health\n", IMAGEPP_VERSION,
                        c.nodeEnv.c_str(), c.port);
        });  // blocks until Ctrl+C / SIGTERM
        std::printf("👋 bye\n");
    } catch (const std::exception &e) {
        std::fprintf(stderr, "❌ imagepp could not start: %s\n", e.what());
        return 1;
    }
}
