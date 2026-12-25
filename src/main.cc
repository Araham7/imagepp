/* imagepp entry point (like server.js): load config, open storage, start listening.
     ./build/imagepp              or   nodemonpp   (rebuild + restart on every save)                 */
#include <drogon/HttpAppFramework.h>
#include <express/body.hpp>
#include <vipspp/vipspp.hpp>

#include "ai/ai.hpp"
#include "image/faces.hpp"

#include <cstdio>
#include <regex>
#include <exception>

#include "app.hpp"
#include "video/ffmpeg.hpp"
#include "video/hwenc.hpp"
#include "video/jobs.hpp"
#include "routes/routes.hpp"
#include "image/media.hpp"
#include "config/config.hpp"
#include "config/memory.hpp"
#include "config/pools.hpp"

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);  // line-buffered: startup lines show up in docker / systemd logs at once
    try {
        const auto &c = imagepp::config::load();
        imagepp::memory::limitArenas(c.mallocArenas);  // 0.27.0: before the threads start
        imagepp::pools::init();  // 0.25.0: renders and uploads get their own threads (express::pool)
        imagepp::memory::startTrimmer(c.memoryTrimSeconds);

        imagepp::Services services;
        if (c.metadataDriver == "postgres") imagepp::cluster::expectCluster();  // Stage 8b: wait for the leader lock
        services.storage = imagepp::storage::make(c);
        services.storage->healthCheck();  // fail fast: no point starting if we cannot store images
        std::printf("🗄️  Storage: %s (%s)\n", services.storage->driver().c_str(),
                    c.storageDriver == "s3" ? ("s3://" + c.s3Bucket + (c.s3Prefix.empty() ? "" : "/" + c.s3Prefix) +
                                               (c.s3Endpoint.empty() ? "" : " at " + c.s3Endpoint)).c_str()
                                            : c.storageRoot.c_str());
        services.metadata = imagepp::metadata::make(c);
        std::printf("📇 Metadata: %s (%s)\n", services.metadata->driver().c_str(),
                    c.metadataDriver == "postgres" ? std::regex_replace(c.databaseUrl, std::regex(":[^:@/]*@"), ":***@").c_str()
                                                   : c.dbPath.c_str());

        imagepp::image::setMediaOptions({.allowPdf = c.allowPdf,
                                         .maxFrames = c.maxFrames,
                                         .maxAnimationPixels = static_cast<std::uint64_t>(c.maxAnimationPixels),
                                         .maxPdfPages = c.maxPdfPages,
                                         .pdfDensity = c.pdfDensity,
                                         .maxPdfPixels = static_cast<std::uint64_t>(c.maxPdfPixels),
                                         .timeoutMs = c.renderTimeoutMs,
                                         .libvipsThreads = c.libvipsThreads});
        std::printf("🎞️  Animated GIF / WebP: up to %d frames; PDF: %s\n", c.maxFrames,
                    c.allowPdf ? "ON (ALLOW_PDF=true)" : "off");
        services.cache = std::make_shared<imagepp::cache::TransformCache>(
            services.storage, services.metadata,
            imagepp::cache::CacheOptions{.enabled = c.cacheEnabled,
                                         .maxBytes = express::parseBytes(c.cacheMaxSize),
                                         .sweepIntervalSeconds = c.cacheSweepInterval});
        services.cache->startSweeper();
        // ---- Stage 11: video and audio (ffmpeg)
        imagepp::video::setOptions({.allowVideo = c.allowVideo,
                                    .allowAudio = c.allowAudio,
                                    .ffmpeg = c.ffmpegPath,
                                    .ffprobe = c.ffprobePath,
                                    .maxDimension = c.maxVideoDimension,
                                    .maxDurationMs = static_cast<std::int64_t>(c.maxMediaDuration) * 1000,
                                    .timeoutMs = c.mediaTimeout * 1000,
                                    .memoryBytes = express::parseBytes(c.ffmpegMemory),
                                    .threads = c.ffmpegThreads});
        imagepp::video::setTempRoot(c.tmpDir);
        if (c.allowVideo || c.allowAudio) {
            std::string why = imagepp::video::checkTools();
            if (why.empty()) {
                // 0.23.0: a GPU / hardware encoder if one works, the CPU always behind it
                imagepp::video::setEncoderOptions({.mode = c.videoEncoder,
                                                   .vaapiDevice = c.vaapiDevice,
                                                   .check = c.videoEncoderCheck,
                                                   .failLimit = c.videoEncoderFails,
                                                   .pauseSeconds = c.videoEncoderPause});
                std::printf("🎬 Video encoder: %s\n", imagepp::video::detectEncoders().c_str());
                services.media = std::make_shared<imagepp::video::MediaJobs>(services.storage, services.cache, c.redisUrl, c.mediaWorkers,
                                                                             c.maxVideoDimension);
                std::printf("🎬 Video: %s, audio: %s (up to %s, %d s; %d job(s) at once, queue in %s)\n", c.allowVideo ? "on" : "off",
                            c.allowAudio ? "on" : "off", c.maxMediaSize.c_str(), c.maxMediaDuration, c.mediaWorkers,
                            services.media->backend().c_str());
                if (c.metadataDriver == "postgres" && c.redisUrl.empty())
                    std::fprintf(stderr,
                                 "⚠️  Video jobs: METADATA_DRIVER=postgres (several servers?) but no REDIS_URL: each server has its own "
                                 "job queue, so two servers may make the same video at once and the jobs page shows only this "
                                 "server's jobs. Set REDIS_URL on every server.\n");
            } else {
                std::printf("🎬 Video / audio: OFF (%s)\n", why.c_str());
            }
        } else {
            std::printf("🎬 Video / audio: OFF (ALLOW_VIDEO=false, ALLOW_AUDIO=false)\n");
        }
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
        std::printf("🎨 Transforms: vipspp %s on libvips %s (AVIF %s, threadpool fix %s), up to %d at once, %d libvips thread%s each\n",
                    VIPSPP_VERSION, vipspp::libvipsVersion().c_str(), vipspp::supports(vipspp::Format::Avif) ? "yes" : "no",
                    vipspp::libvipsThreadpoolFixed() ? "yes" : "no", c.transformConcurrency, vipspp::concurrency(),
                    vipspp::concurrency() == 1 ? "" : "s");
        if (vipspp::concurrency() > 1 && !vipspp::libvipsThreadpoolFixed())
            std::printf("⚠️  LIBVIPS_THREADS=%d on a libvips without the threadpool fix: a corrupt upload can crash the server "
                        "(libvips/libvips#5430). Use the fixed libvips (README: Multi-threaded libvips) or LIBVIPS_THREADS=1.\n",
                        vipspp::concurrency());
        else if (c.libvipsThreadsSetting == "auto" && !vipspp::libvipsThreadpoolFixed())
            std::printf("ℹ️  LIBVIPS_THREADS=auto: 1 thread, this libvips has no threadpool fix (README: Multi-threaded libvips)\n");
        std::printf("🧵 Worker pools: render %u, upload %u, quick work (cache, database, API) %u threads\n",
                    imagepp::pools::render().threads(), imagepp::pools::upload().threads(), express::pool().threads());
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

        // Stage 10c: webhooks + moderation
        {
            std::string base = c.publicUrl.empty() ? "http://localhost:" + std::to_string(c.port) : c.publicUrl;
            std::vector<int> delays(c.webhookRetryDelays.begin(), c.webhookRetryDelays.end());
            services.webhooks = std::make_shared<imagepp::webhooks::Webhooks>(
                services.metadata, c.masterSecret,
                imagepp::webhooks::Options{.enabled = c.webhooks,
                                           .allowPrivate = c.webhookAllowPrivate,
                                           .allowHttp = c.webhookAllowHttp,
                                           .timeoutMs = c.webhookTimeoutMs,
                                           .maxAttempts = c.webhookMaxAttempts,
                                           .retryDelays = delays,
                                           .logDays = c.webhookLogDays},
                [](const imagepp::metadata::ImageRecord &r, const std::string &b) { return imagepp::routes::imageJsonAt(r, b); },
                base);
            std::weak_ptr<imagepp::webhooks::Webhooks> weak = services.webhooks;
            services.images->setOnPurged([weak](const std::string &id) {
                if (auto w = weak.lock()) w->emitPurged(id);
            });
            services.webhooks->start();
            if (!c.webhooks)
                std::printf("🪝 Webhooks: OFF (WEBHOOKS=false)\n");
            else if (c.masterSecret.empty())
                std::printf("🪝 Webhooks: need MASTER_SECRET (endpoint secrets are derived from it)\n");
            else
                std::printf("🪝 Webhooks: %zu endpoint(s)%s\n", services.metadata->listWebhooks().size(),
                            c.webhookAllowPrivate ? " (private addresses allowed: WEBHOOK_ALLOW_PRIVATE=true)" : "");

            services.moderation = std::make_shared<imagepp::images::Moderation>(
                services.metadata, services.cache, services.images,
                imagepp::images::ModerationOptions{.mode = c.moderation,
                                                   .folders = c.moderationFolders,
                                                   .rejectedTrashDays = c.moderationRejectedTrashDays});
            services.mappings = std::make_shared<imagepp::images::Mappings>(services.storage, services.metadata, services.moderation);
            {
                std::weak_ptr<imagepp::webhooks::Webhooks> weakHooks = services.webhooks;
                std::weak_ptr<imagepp::security::AuditLog> weakAudit = services.audit;
                services.mappings->onFetched = [weakHooks, weakAudit, base](const imagepp::metadata::ImageRecord &r) {
                    if (auto w = weakHooks.lock()) w->emit("image.uploaded", r, base);
                    if (auto a = weakAudit.lock()) a->record("mapping", "image.fetch", r.id, "", r.context);
                };
                auto n = services.metadata->listMappings().size();
                if (n) std::printf("🔗 Upload mappings: %zu (/img/.../@<name>/<path> fetches from the origin once)\n", n);
            }
            std::weak_ptr<imagepp::webhooks::Webhooks> weak2 = services.webhooks;
            services.moderation->startSweeper(3600, [weak2, base](const imagepp::metadata::ImageRecord &r) {
                if (auto w = weak2.lock()) w->emit("image.deleted", r, base);
            });
            std::string scope = c.moderation == "off" ? "off (presets may still ask for it)"
                                : c.moderationFolders.empty()
                                    ? (c.moderation == "auto" ? "auto: the AI score decides for every new upload"
                                                              : "manual: every new upload waits for approval")
                                    : c.moderation + ", in " + std::to_string(c.moderationFolders.size()) + " folder(s)";
            std::printf("🛡️  Moderation: %s\n", scope.c_str());
            if (c.moderation == "off" && !c.moderationFolders.empty())
                std::printf("⚠️  MODERATION_FOLDERS is set but MODERATION is off: the folders are ignored\n");
        }

        // Stage 10d: AI on the CPU (tags, text, moderation score, background removal, enhance, object removal)
        {
            imagepp::ai::configure({.modelsDir = c.aiModelsDir, .ocrLanguages = c.ocrLanguages, .threads = c.aiThreads});
            auto a = imagepp::ai::availability();
            // switched on but impossible: refuse to start rather than skip it quietly
            auto need = [&](bool on, bool have, const char *what, const char *setting) {
                if (!on || have) return;
                std::string why;
                for (const auto &m : a.missing) why += "\n   " + m;
                throw std::runtime_error(std::string(setting) + " needs " + what + ", which this server doesn't have:" + why);
            };
            need(c.moderation == "auto", a.moderation, "the moderation model", "MODERATION=auto");
            need(c.aiTagging, a.tagging, "the tagging model", "AI_TAGGING=true");
            need(c.aiOcr, a.ocr, "Tesseract with its language data", "AI_OCR=true");
            services.analyzer = std::make_shared<imagepp::images::Analyzer>(
                services.metadata, services.storage,
                imagepp::images::AnalysisOptions{.tagging = c.aiTagging,
                                                 .tagMinScore = c.aiTagMinScore,
                                                 .tagLimit = c.aiTagLimit,
                                                 .ocr = c.aiOcr,
                                                 .reviewScore = c.aiModerationReview,
                                                 .rejectScore = c.aiModerationReject,
                                                 .workers = c.aiWorkers});
            std::string base = c.publicUrl.empty() ? "http://localhost:" + std::to_string(c.port) : c.publicUrl;
            std::weak_ptr<imagepp::webhooks::Webhooks> weak = services.webhooks;
            services.analyzer->start([weak, base](const imagepp::metadata::ImageRecord &r, const imagepp::images::AnalysisResult &) {
                if (auto w = weak.lock()) w->emit("image.analyzed", r, base);
            });
            if (!a.built) {
                std::printf("🤖 AI: not built in (needs OpenCV dnn/photo + Tesseract)\n");
            } else {
                auto yn = [](bool b) { return b ? "yes" : "no"; };
                std::printf("🤖 AI (%s): tags %s%s, text %s%s, moderation %s%s, background removal %s, enhance + object removal yes\n",
                            a.modelsDir.c_str(), yn(a.tagging), c.aiTagging ? " (on upload)" : "", yn(a.ocr),
                            c.aiOcr ? " (on upload)" : "", yn(a.moderation), c.moderation == "auto" ? " (MODERATION=auto)" : "",
                            yn(a.backgroundRemoval));
                if (!a.tagging || !a.moderation || !a.backgroundRemoval)
                    std::printf("   models missing: run tools/fetch-models.sh %s\n", a.modelsDir.c_str());
            }
        }

        // Stage 9: dashboard logins, live events, usage counters
        services.sessions = std::make_shared<imagepp::security::Sessions>(
            services.metadata, services.auth,
            imagepp::security::SessionOptions{.idleSeconds = c.sessionIdleMinutes * 60,
                                              .maxSeconds = c.sessionMaxHours * 3600,
                                              .loginLimit = c.loginRateLimit});
        services.events = std::make_shared<imagepp::events::EventBus>(500, c.maxEventStreams);
        {
            imagepp::cdn::Options co;
            co.provider = c.cdnProvider;
            co.url = c.cdnUrl;
            co.tags = c.cdnTags;
            co.zoneId = c.cdnZoneId;
            co.serviceId = c.cdnServiceId;
            co.apiToken = c.cdnApiToken;
            co.purgeUrl = c.cdnPurgeUrl;
            co.apiBase = c.cdnApiBase;
            co.delayMs = c.cdnPurgeDelayMs;
            services.cdn = std::make_shared<imagepp::cdn::Cdn>(co);
            if (c.cdnProvider != "none" || c.cdnTags || !c.cdnUrl.empty())
                std::printf("🌍 CDN: %s%s%s\n", c.cdnProvider == "none" ? "no purges" : ("purges through " + c.cdnProvider).c_str(),
                            c.cdnTags ? (c.cdnProvider == "bunny" ? ", Cache-Tag / Surrogate-Key / CDN-Tag headers" : ", Cache-Tag / Surrogate-Key headers") : "", c.cdnUrl.empty() ? "" : (", URLs on " + c.cdnUrl).c_str());
        }
        services.usage = std::make_shared<imagepp::stats::Usage>(services.metadata, c.usageRetentionDays);
        services.usage->start(60);
        {
            std::weak_ptr<imagepp::events::EventBus> bus = services.events;
            std::weak_ptr<imagepp::cdn::Cdn> cdnWeak = services.cdn;
            if (c.metadataDriver == "postgres") {
                // several imagepp servers may share this database: one leader, messages between them
                std::weak_ptr<imagepp::events::EventBus> busW = services.events;
                std::weak_ptr<imagepp::images::Watermarks> wmW = services.watermarks;
                std::weak_ptr<imagepp::images::NamedTransforms> namedW = services.named;
                imagepp::cluster::Cluster::Handlers handlers{
                        .onEvent = [busW](const std::string &type, const express::Json &data) {
                            if (auto b = busW.lock()) b->publish(type, data);
                        },
                        .onReload = [wmW, namedW](const std::string &what) {
                            try {
                                if (what == "watermarks") {
                                    if (auto w = wmW.lock()) w->reload();
                                } else if (what == "transforms") {
                                    if (auto n = namedW.lock()) n->reload();
                                }
                            } catch (const std::exception &e) {
                                std::fprintf(stderr, "⚠️  cluster: reload %s failed: %s\n", what.c_str(), e.what());
                            }
                        },
                        .onLeader = {}};
                services.cluster = c.clusterBus == "redis" ? imagepp::cluster::Cluster::redis(c.redisUrl, handlers)
                                                           : std::make_shared<imagepp::cluster::Cluster>(c.databaseUrl, handlers);
                services.cluster->start();
                std::printf("🧩 Cluster: PostgreSQL shared, messages + leader lock through %s; server id %s\n",
                            c.clusterBus == "redis" ? "Redis" : "PostgreSQL", services.cluster->instanceId().c_str());
            }
            std::weak_ptr<imagepp::cluster::Cluster> clusterW = services.cluster;
            services.webhooks->setObserver(imagepp::webhooks::Webhooks::Observer{
                .onEvent =
                    [bus, cdnWeak, clusterW](const std::string &type, const std::string &id, const imagepp::metadata::ImageRecord *rec) {
                        if (auto cd = cdnWeak.lock()) cd->onEvent(type, rec ? rec->id : id);
                        auto b = bus.lock();
                        if (!b) return;
                        express::Json d = express::obj("id", rec ? rec->id : id);
                        if (rec) {
                            d["folder"] = rec->folder;
                            d["format"] = rec->format;
                            d["bytes"] = static_cast<int64_t>(rec->bytes);
                            d["version"] = rec->version;
                            d["access"] = rec->access.empty() ? "public" : rec->access;
                            d["moderation"] = rec->moderation.empty() ? "approved" : rec->moderation;
                        }
                        b->publish(type, d);
                        if (auto cl = clusterW.lock()) cl->publishEvent(type, d);  // the other servers' dashboards
                    },
                .onDelivery =
                    [bus](const imagepp::metadata::WebhookDelivery &dl) {
                        auto b = bus.lock();
                        if (!b || dl.status == "pending") return;  // only the final word: delivered / failed
                        b->publish(dl.status == "delivered" ? "webhook.delivered" : "webhook.failed",
                                   express::obj("webhookId", dl.webhookId, "deliveryId", static_cast<int64_t>(dl.id), "event",
                                                dl.type, "eventId", dl.eventId, "attempts", dl.attempts, "lastStatus", dl.lastStatus));
                    }});
        }
        {
            // expired dashboard logins are forgotten once an hour
            std::weak_ptr<imagepp::security::Sessions> weak = services.sessions;
            drogon::app().getLoop()->runEvery(3600.0, [weak] {
                if (auto s = weak.lock()) {
                    try {
                        if (imagepp::cluster::isLeader()) s->prune();
                    } catch (const std::exception &e) {
                        std::fprintf(stderr, "sessions: %s\n", e.what());
                    }
                }
            });
        }
        std::printf("🧭 Dashboard: %s; logins end after %d min idle / %d h; live events: %s\n",
                    c.adminEnabled ? ("/admin (" + c.adminDir + ")").c_str() : "OFF (ADMIN_ENABLED=false)",
                    c.sessionIdleMinutes, c.sessionMaxHours, c.maxEventStreams > 0 ? "on" : "off");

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
