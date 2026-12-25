#include "config/config.hpp"
#include "storage/storage.hpp"

#include <express/body.hpp>
#include <express/env.hpp>
#include <vipspp/vipspp.hpp>

#include <algorithm>
#include <cctype>
#include <set>
#include <stdexcept>
#include <thread>

namespace imagepp::config {

namespace {
Config gConfig;
bool gLoaded = false;
}  // namespace

const Config &load(const std::string &envFile) {
    namespace env = express::env;
    env::load(envFile);  // a missing .env is fine: real environment variables still work

    Config c;
    c.nodeEnv = env::get("NODE_ENV", "development");
    c.port = static_cast<int>(env::getInt("PORT", 4000));
    c.host = env::get("HOST", "0.0.0.0");
    c.clientUrl = env::get("CLIENT_URL", "*");
    c.behindProxy = env::getBool("BEHIND_PROXY", false);
    c.storageDriver = env::get("STORAGE_DRIVER", "local");
    c.storageRoot = env::get("STORAGE_ROOT", "./data/storage");
    c.s3Endpoint = env::get("S3_ENDPOINT");
    while (!c.s3Endpoint.empty() && c.s3Endpoint.back() == '/') c.s3Endpoint.pop_back();
    c.s3Region = env::get("S3_REGION", env::get("AWS_REGION", "us-east-1"));
    c.s3Bucket = env::get("S3_BUCKET");
    c.s3AccessKey = env::get("S3_ACCESS_KEY_ID", env::get("AWS_ACCESS_KEY_ID"));
    c.s3SecretKey = env::get("S3_SECRET_ACCESS_KEY", env::get("AWS_SECRET_ACCESS_KEY"));
    c.s3Prefix = env::get("S3_PREFIX");
    while (!c.s3Prefix.empty() && c.s3Prefix.back() == '/') c.s3Prefix.pop_back();
    c.s3PathStyle = env::getBool("S3_PATH_STYLE", !c.s3Endpoint.empty());
    c.tmpDir = env::get("TMP_DIR", "./data/tmp");
    c.metadataDriver = env::get("METADATA_DRIVER", "sqlite");
    c.dbPath = env::get("DB_PATH", "./data/imagepp.db");
    c.databaseUrl = env::get("DATABASE_URL");
    c.pgPoolSize = static_cast<int>(env::getInt("PG_POOL_SIZE", 4));
    c.maxUploadSize = env::get("MAX_UPLOAD_SIZE", "5mb");
    c.maxDimension = static_cast<int>(env::getInt("MAX_DIMENSION", 8000));
    c.maxTransformDimension = static_cast<int>(env::getInt("MAX_TRANSFORM_DIMENSION", 2500));
    c.transformConcurrency = static_cast<int>(env::getInt("TRANSFORM_CONCURRENCY", 0));
    // 0.28.0: two renders per core (was one): while one waits on its file or answer, the other works
    if (c.transformConcurrency == 0) c.transformConcurrency = static_cast<int>(std::max(2u, 2 * std::thread::hardware_concurrency()));
    c.transformQueueTimeoutMs = static_cast<int>(env::getInt("TRANSFORM_QUEUE_TIMEOUT", 2000));
    c.uploadConcurrency = static_cast<int>(env::getInt("UPLOAD_CONCURRENCY", 0));
    // 0.26.1: cores (was cores / 2): upload threads mostly wait for ffprobe / ffmpeg, the disk or a URL,
    // and 2 threads on a 4-core server made uploads slower than 0.24 (load test, loadtest/RESULTS.md)
    if (c.uploadConcurrency == 0) c.uploadConcurrency = static_cast<int>(std::max(2u, std::thread::hardware_concurrency()));
    // 0.26.0: libvips threads per image. VIPS_CONCURRENCY (libvips' own setting) is the fallback, as before.
    c.libvipsThreadsSetting = env::get("LIBVIPS_THREADS", env::get("VIPS_CONCURRENCY", "1"));
    c.memoryTrimSeconds = static_cast<int>(env::getInt("MEMORY_TRIM_SECONDS", 10));
    c.mallocArenas = static_cast<int>(env::getInt("MALLOC_ARENAS", 0));
    c.cacheEnabled = env::getBool("CACHE_ENABLED", true);
    c.cacheMaxSize = env::get("CACHE_MAX_SIZE", "2gb");
    c.cacheSweepInterval = static_cast<int>(env::getInt("CACHE_SWEEP_INTERVAL", 300));
    c.trashRetentionDays = static_cast<int>(env::getInt("TRASH_RETENTION_DAYS", 30));
    c.trashSweepInterval = static_cast<int>(env::getInt("TRASH_SWEEP_INTERVAL", 3600));
    c.maxVersions = static_cast<int>(env::getInt("MAX_VERSIONS", 10));
    c.deliveryMaxAge = static_cast<int>(env::getInt("DELIVERY_MAX_AGE", 300));
    c.apiKey = env::get("API_KEY");
    c.apiRateLimit = static_cast<int>(env::getInt("API_RATE_LIMIT", 600));
    c.uploadRateLimit = static_cast<int>(env::getInt("UPLOAD_RATE_LIMIT", 60));
    c.masterSecret = env::get("MASTER_SECRET");
    c.signedDelivery = env::get("SIGNED_DELIVERY", "off");
    c.uploadSignatureTtl = static_cast<int>(env::getInt("UPLOAD_SIGNATURE_TTL", 3600));
    c.stripMetadata = env::getBool("STRIP_METADATA", true);
    c.auditLog = env::getBool("AUDIT_LOG", true);
    c.auditRetentionDays = static_cast<int>(env::getInt("AUDIT_RETENTION_DAYS", 90));
    c.remoteUpload = env::getBool("REMOTE_UPLOAD", true);
    c.remoteUploadAllowPrivate = env::getBool("REMOTE_UPLOAD_ALLOW_PRIVATE", false);
    c.onDuplicate = env::get("ON_DUPLICATE", "allow");
    c.allowPdf = env::getBool("ALLOW_PDF", false);
    c.maxFrames = static_cast<int>(env::getInt("MAX_FRAMES", 300));
    c.maxAnimationPixels = env::getInt("MAX_ANIMATION_PIXELS", 100000000);
    c.maxPdfPages = static_cast<int>(env::getInt("MAX_PDF_PAGES", 500));
    c.pdfDensity = static_cast<int>(env::getInt("PDF_DENSITY", 150));
    c.maxPdfPixels = env::getInt("MAX_PDF_PIXELS", 40000000);
    c.renderTimeoutMs = static_cast<int>(env::getInt("RENDER_TIMEOUT", 30000));
    c.webhooks = env::getBool("WEBHOOKS", true);
    c.webhookAllowPrivate = env::getBool("WEBHOOK_ALLOW_PRIVATE", false);
    c.webhookAllowHttp = env::getBool("WEBHOOK_ALLOW_HTTP", !c.isProduction());
    c.webhookTimeoutMs = static_cast<int>(env::getInt("WEBHOOK_TIMEOUT", 10000));
    c.webhookMaxAttempts = static_cast<int>(env::getInt("WEBHOOK_MAX_ATTEMPTS", 8));
    c.webhookLogDays = static_cast<int>(env::getInt("WEBHOOK_LOG_DAYS", 30));
    {
        std::string delays = env::get("WEBHOOK_RETRY_DELAYS");
        if (!delays.empty()) {
            c.webhookRetryDelays.clear();
            std::size_t start = 0;
            while (start <= delays.size()) {
                auto comma = delays.find(',', start);
                std::string part = delays.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
                try {
                    std::size_t used = 0;
                    int v = std::stoi(part, &used);
                    if (used != part.size() || v < 1 || v > 7 * 24 * 3600) throw std::invalid_argument(part);
                    c.webhookRetryDelays.push_back(v);
                } catch (const std::exception &) {
                    throw std::runtime_error("WEBHOOK_RETRY_DELAYS must be seconds like 60,300,900 (each 1..604800)");
                }
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
        }
    }
    c.moderation = env::get("MODERATION", "off");
    {
        std::string folders = env::get("MODERATION_FOLDERS");
        std::size_t start = 0;
        while (start < folders.size()) {
            auto comma = folders.find(',', start);
            std::string f = folders.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
            while (!f.empty() && (f.front() == ' ' || f.front() == '/')) f.erase(f.begin());
            while (!f.empty() && (f.back() == ' ' || f.back() == '/')) f.pop_back();
            if (!f.empty()) c.moderationFolders.push_back(f);
            if (comma == std::string::npos) break;
            start = comma + 1;
        }
    }
    c.moderationRejectedTrashDays = static_cast<int>(env::getInt("MODERATION_REJECTED_TRASH_DAYS", 0));
    // Stage 10d: AI
    c.aiModelsDir = env::get("AI_MODELS_DIR", "./models");
    c.aiTagging = env::getBool("AI_TAGGING", false);
    c.aiTagMinScore = env::getDouble("AI_TAG_MIN_SCORE", 0.3);
    c.aiTagLimit = static_cast<int>(env::getInt("AI_TAG_LIMIT", 5));
    c.aiOcr = env::getBool("AI_OCR", false);
    c.ocrLanguages = env::get("OCR_LANGUAGES", "eng");
    c.aiModerationReview = env::getDouble("AI_MODERATION_REVIEW", 0.4);
    c.aiModerationReject = env::getDouble("AI_MODERATION_REJECT", 0.85);
    c.aiWorkers = static_cast<int>(env::getInt("AI_WORKERS", 1));
    c.aiThreads = static_cast<int>(env::getInt("AI_THREADS", 0));
    c.allowVideo = env::getBool("ALLOW_VIDEO", true);
    c.allowAudio = env::getBool("ALLOW_AUDIO", true);
    c.ffmpegPath = env::get("FFMPEG_PATH", "ffmpeg");
    c.ffprobePath = env::get("FFPROBE_PATH", "ffprobe");
    c.maxMediaSize = env::get("MAX_MEDIA_SIZE", "500mb");
    c.uploadChunkSize = env::get("UPLOAD_CHUNK_SIZE", "8mb");
    c.remoteRangeSize = env::get("REMOTE_RANGE_SIZE", "8mb");
    c.uploadSessionHours = static_cast<int>(env::getInt("UPLOAD_SESSION_HOURS", 24));
    c.uploadSessionsDir = env::get("UPLOAD_SESSIONS_DIR");
    c.mappingMaxMediaSize = env::get("MAPPING_MAX_MEDIA_SIZE", "100mb");
    c.clusterBus = env::get("CLUSTER_BUS", "postgres");
    c.aiModerationFrames = static_cast<int>(env::getInt("AI_MODERATION_FRAMES", 8));
    c.aiModerationAudio = env::get("AI_MODERATION_AUDIO", "pending");
    c.maxVideoDimension = static_cast<int>(env::getInt("MAX_VIDEO_DIMENSION", 4096));
    c.maxMediaDuration = static_cast<int>(env::getInt("MAX_MEDIA_DURATION", 3600));
    c.mediaTimeout = static_cast<int>(env::getInt("MEDIA_TIMEOUT", 600));
    c.ffmpegMemory = env::get("FFMPEG_MEMORY", "2gb");
    c.ffmpegThreads = static_cast<int>(env::getInt("FFMPEG_THREADS", 0));
    c.mediaWorkers = static_cast<int>(env::getInt("MEDIA_WORKERS", 1));
    c.videoEncoder = env::get("VIDEO_ENCODER", "auto");
    c.vaapiDevice = env::get("VAAPI_DEVICE", "/dev/dri/renderD128");
    c.videoEncoderCheck = env::getBool("VIDEO_ENCODER_CHECK", true);
    c.videoEncoderFails = static_cast<int>(env::getInt("VIDEO_ENCODER_FAILS", 3));
    c.videoEncoderPause = static_cast<int>(env::getInt("VIDEO_ENCODER_PAUSE", 600));
    c.mediaWait = static_cast<int>(env::getInt("MEDIA_WAIT", 20));
    c.redisUrl = env::get("REDIS_URL");
    c.adminEnabled = env::getBool("ADMIN_ENABLED", true);
    c.adminDir = env::get("ADMIN_DIR", "./admin");
    c.cdnProvider = env::get("CDN_PROVIDER", "none");
    c.cdnUrl = env::get("CDN_URL");
    while (!c.cdnUrl.empty() && c.cdnUrl.back() == '/') c.cdnUrl.pop_back();
    c.cdnTags = env::getBool("CDN_TAGS", c.cdnProvider != "none");
    c.cdnZoneId = env::get("CDN_ZONE_ID");
    c.cdnServiceId = env::get("CDN_SERVICE_ID");
    c.cdnApiToken = env::get("CDN_API_TOKEN");
    c.cdnPurgeUrl = env::get("CDN_PURGE_URL");
    c.cdnApiBase = env::get("CDN_API_BASE");
    c.cdnPurgeDelayMs = static_cast<int>(env::getInt("CDN_PURGE_DELAY", 1000));
    {
        // https://shop.example.com,http://localhost:3000 — exact origins (scheme://host[:port]), no paths
        std::string list = env::get("EMBED_ORIGINS");
        std::size_t start = 0;
        while (start < list.size()) {
            auto comma = list.find(',', start);
            std::string o = list.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
            while (!o.empty() && o.front() == ' ') o.erase(o.begin());
            while (!o.empty() && (o.back() == ' ' || o.back() == '/')) o.pop_back();
            if (!o.empty()) {
                bool scheme = o.rfind("https://", 0) == 0 || o.rfind("http://", 0) == 0;
                auto host = o.substr(o.find("://") + 3);
                if (!scheme || host.empty() || host.find('/') != std::string::npos || o == "*")
                    throw std::runtime_error("EMBED_ORIGINS: '" + o + "' is not an origin like https://shop.example.com");
                c.embedOrigins.push_back(o);
            }
            if (comma == std::string::npos) break;
            start = comma + 1;
        }
    }
    c.sessionIdleMinutes = static_cast<int>(env::getInt("SESSION_IDLE_MINUTES", 30));
    c.sessionMaxHours = static_cast<int>(env::getInt("SESSION_MAX_HOURS", 12));
    c.loginRateLimit = static_cast<int>(env::getInt("LOGIN_RATE_LIMIT", 5));
    c.usageRetentionDays = static_cast<int>(env::getInt("USAGE_RETENTION_DAYS", 90));
    c.maxEventStreams = static_cast<int>(env::getInt("MAX_EVENT_STREAMS", 20));
    c.publicUrl = env::get("PUBLIC_URL");
    while (!c.publicUrl.empty() && c.publicUrl.back() == '/') c.publicUrl.pop_back();

    if (c.port <= 0 || c.port > 65535) throw std::runtime_error("PORT must be 1..65535");
    if (c.maxFrames < 1 || c.maxFrames > 10000) throw std::runtime_error("MAX_FRAMES must be 1..10000");
    if (c.maxAnimationPixels < 1000000) throw std::runtime_error("MAX_ANIMATION_PIXELS must be at least 1000000");
    if (c.maxPdfPages < 1 || c.maxPdfPages > 10000) throw std::runtime_error("MAX_PDF_PAGES must be 1..10000");
    if (c.pdfDensity < 36 || c.pdfDensity > 600) throw std::runtime_error("PDF_DENSITY must be 36..600");
    if (c.maxPdfPixels < 1000000) throw std::runtime_error("MAX_PDF_PIXELS must be at least 1000000");
    if (c.renderTimeoutMs < 0) throw std::runtime_error("RENDER_TIMEOUT must be >= 0 (milliseconds, 0 = none)");
    if (c.webhookTimeoutMs < 500 || c.webhookTimeoutMs > 60000) throw std::runtime_error("WEBHOOK_TIMEOUT must be 500..60000 (ms)");
    if (c.webhookMaxAttempts < 1 || c.webhookMaxAttempts > 20) throw std::runtime_error("WEBHOOK_MAX_ATTEMPTS must be 1..20");
    if (c.webhookLogDays < 0) throw std::runtime_error("WEBHOOK_LOG_DAYS must be >= 0");
    if (c.moderation != "off" && c.moderation != "manual" && c.moderation != "auto")
        throw std::runtime_error("MODERATION must be off, manual or auto");
    if (!(c.aiTagMinScore > 0 && c.aiTagMinScore <= 1)) throw std::runtime_error("AI_TAG_MIN_SCORE must be 0..1 (above 0)");
    if (c.aiTagLimit < 1 || c.aiTagLimit > 30) throw std::runtime_error("AI_TAG_LIMIT must be 1..30");
    if (!(c.aiModerationReview > 0 && c.aiModerationReview <= 1) || !(c.aiModerationReject > 0 && c.aiModerationReject <= 1) ||
        c.aiModerationReview > c.aiModerationReject)
        throw std::runtime_error("AI_MODERATION_REVIEW and AI_MODERATION_REJECT must be 0..1 (above 0), REVIEW <= REJECT");
    if (c.aiWorkers < 1 || c.aiWorkers > 16) throw std::runtime_error("AI_WORKERS must be 1..16");
    for (const auto &[name, v] : {std::pair{"MAX_MEDIA_SIZE", c.maxMediaSize}, {"UPLOAD_CHUNK_SIZE", c.uploadChunkSize}, {"FFMPEG_MEMORY", c.ffmpegMemory},
                                 {"REMOTE_RANGE_SIZE", c.remoteRangeSize}}) {
        try {
            if (express::parseBytes(v) < 64 * 1024) throw std::invalid_argument("small");
        } catch (const std::exception &) {
            throw std::runtime_error(std::string(name) + " must be a size of at least 64kb, like 500mb");
        }
    }
    if (c.memoryTrimSeconds < 0 || c.memoryTrimSeconds > 3600) throw std::runtime_error("MEMORY_TRIM_SECONDS must be 0..3600");
    if (c.mallocArenas < 0 || c.mallocArenas > 1024) throw std::runtime_error("MALLOC_ARENAS must be 0..1024");
    if (c.uploadSessionHours < 1 || c.uploadSessionHours > 24 * 30) throw std::runtime_error("UPLOAD_SESSION_HOURS must be 1..720");
    if (c.maxVideoDimension < 16 || c.maxVideoDimension > 16384) throw std::runtime_error("MAX_VIDEO_DIMENSION must be 16..16384");
    if (c.maxMediaDuration < 1 || c.maxMediaDuration > 24 * 3600) throw std::runtime_error("MAX_MEDIA_DURATION must be 1..86400 (seconds)");
    if (c.mediaTimeout < 5 || c.mediaTimeout > 24 * 3600) throw std::runtime_error("MEDIA_TIMEOUT must be 5..86400 (seconds)");
    if (c.ffmpegThreads < 0 || c.ffmpegThreads > 64) throw std::runtime_error("FFMPEG_THREADS must be 0..64");
    if (c.mediaWorkers < 1 || c.mediaWorkers > 32) throw std::runtime_error("MEDIA_WORKERS must be 1..32");
    if (c.mediaWait < 0 || c.mediaWait > 120) throw std::runtime_error("MEDIA_WAIT must be 0..120 (seconds)");
    {
        static const std::set<std::string> encoders = {"auto", "cpu", "nvenc", "vaapi", "qsv", "v4l2m2m"};
        if (!encoders.count(c.videoEncoder)) throw std::runtime_error("VIDEO_ENCODER must be auto, cpu, nvenc, vaapi, qsv or v4l2m2m");
    }
    if (c.vaapiDevice.empty() || c.vaapiDevice[0] != '/') throw std::runtime_error("VAAPI_DEVICE must be a device path like /dev/dri/renderD128");
    if (c.videoEncoderFails < 1 || c.videoEncoderFails > 100) throw std::runtime_error("VIDEO_ENCODER_FAILS must be 1..100");
    if (c.videoEncoderPause < 0 || c.videoEncoderPause > 7 * 24 * 3600) throw std::runtime_error("VIDEO_ENCODER_PAUSE must be 0..604800 (seconds)");
    if (!c.redisUrl.empty() && c.redisUrl.rfind("redis://", 0) != 0) throw std::runtime_error("REDIS_URL must look like redis://[:password@]host:6379[/db]");
    if (c.aiThreads < 0 || c.aiThreads > 64) throw std::runtime_error("AI_THREADS must be 0..64 (0 = OpenCV's default)");
    for (char ch : c.ocrLanguages)
        if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '+' || ch == '_'))
            throw std::runtime_error("OCR_LANGUAGES: Tesseract language codes like eng or eng+hin");
    if (c.moderationRejectedTrashDays < 0) throw std::runtime_error("MODERATION_REJECTED_TRASH_DAYS must be >= 0");
    if (c.sessionIdleMinutes < 1 || c.sessionIdleMinutes > 24 * 60) throw std::runtime_error("SESSION_IDLE_MINUTES must be 1..1440");
    if (c.sessionMaxHours < 1 || c.sessionMaxHours > 24 * 30) throw std::runtime_error("SESSION_MAX_HOURS must be 1..720");
    if (c.loginRateLimit < 1 || c.loginRateLimit > 1000) throw std::runtime_error("LOGIN_RATE_LIMIT must be 1..1000");
    if (c.usageRetentionDays < 0) throw std::runtime_error("USAGE_RETENTION_DAYS must be >= 0 (0 = forever)");
    if (c.maxEventStreams < 0 || c.maxEventStreams > 1000) throw std::runtime_error("MAX_EVENT_STREAMS must be 0..1000 (0 = off)");
    if (c.clusterBus != "postgres" && c.clusterBus != "redis") throw std::runtime_error("CLUSTER_BUS must be postgres or redis");
    if (c.clusterBus == "redis" && c.redisUrl.empty()) throw std::runtime_error("CLUSTER_BUS=redis needs REDIS_URL");
    if (c.aiModerationFrames < 1 || c.aiModerationFrames > 32) throw std::runtime_error("AI_MODERATION_FRAMES must be 1..32");
    if (c.aiModerationAudio != "pending" && c.aiModerationAudio != "approve")
        throw std::runtime_error("AI_MODERATION_AUDIO must be pending or approve");
    if (c.cdnProvider != "none" && c.cdnProvider != "cloudflare" && c.cdnProvider != "fastly" && c.cdnProvider != "bunny" &&
        c.cdnProvider != "webhook")
        throw std::runtime_error("CDN_PROVIDER must be none, cloudflare, fastly, bunny or webhook");
    if (c.cdnProvider == "bunny" && (c.cdnZoneId.empty() || c.cdnApiToken.empty()))
        throw std::runtime_error("CDN_PROVIDER=bunny needs CDN_ZONE_ID (the pull zone's id) and CDN_API_TOKEN (an API key that may purge it)");
    if (c.cdnProvider == "cloudflare" && (c.cdnZoneId.empty() || c.cdnApiToken.empty()))
        throw std::runtime_error("CDN_PROVIDER=cloudflare needs CDN_ZONE_ID and CDN_API_TOKEN (a token with Cache Purge)");
    if (c.cdnProvider == "fastly" && (c.cdnServiceId.empty() || c.cdnApiToken.empty()))
        throw std::runtime_error("CDN_PROVIDER=fastly needs CDN_SERVICE_ID and CDN_API_TOKEN");
    if (c.cdnProvider == "webhook" && (c.cdnPurgeUrl.empty() || c.cdnApiToken.size() < 16))
        throw std::runtime_error("CDN_PROVIDER=webhook needs CDN_PURGE_URL and CDN_API_TOKEN (16+ characters, signs the calls)");
    if (!c.cdnUrl.empty() && c.cdnUrl.rfind("https://", 0) != 0 && c.cdnUrl.rfind("http://", 0) != 0)
        throw std::runtime_error("CDN_URL must start with https:// or http://");
    if (c.cdnPurgeDelayMs < 0 || c.cdnPurgeDelayMs > 60000) throw std::runtime_error("CDN_PURGE_DELAY must be 0..60000 (ms)");
    if (c.storageDriver != "local" && c.storageDriver != "s3")
        throw std::runtime_error("STORAGE_DRIVER must be local or s3 (not '" + c.storageDriver + "')");
    if (c.storageDriver == "s3") {
        if (c.s3Bucket.empty()) throw std::runtime_error("STORAGE_DRIVER=s3 needs S3_BUCKET");
        if (c.s3AccessKey.empty() || c.s3SecretKey.empty())
            throw std::runtime_error("STORAGE_DRIVER=s3 needs S3_ACCESS_KEY_ID and S3_SECRET_ACCESS_KEY");
        if (!c.s3Endpoint.empty() && c.s3Endpoint.rfind("https://", 0) != 0 && c.s3Endpoint.rfind("http://", 0) != 0)
            throw std::runtime_error("S3_ENDPOINT must start with https:// or http://");
        if (!c.s3Prefix.empty()) storage::validateKey(c.s3Prefix);
    }
    if (c.pgPoolSize < 1 || c.pgPoolSize > 64) throw std::runtime_error("PG_POOL_SIZE must be 1..64");
    if (c.metadataDriver != "sqlite" && c.metadataDriver != "postgres")
        throw std::runtime_error("METADATA_DRIVER must be sqlite or postgres (not '" + c.metadataDriver + "')");
    if (c.metadataDriver == "postgres" && c.databaseUrl.rfind("postgres://", 0) != 0 && c.databaseUrl.rfind("postgresql://", 0) != 0)
        throw std::runtime_error("METADATA_DRIVER=postgres needs DATABASE_URL=postgres://user:password@host:5432/database");
    try {
        if (express::parseBytes(c.maxUploadSize) == 0) throw std::invalid_argument("zero");
    } catch (const std::exception &) {
        throw std::runtime_error("MAX_UPLOAD_SIZE must be a size like 5mb or 500kb");
    }
    if (c.maxDimension < 16 || c.maxDimension > 65535) throw std::runtime_error("MAX_DIMENSION must be 16..65535");
    if (c.maxTransformDimension < 16 || c.maxTransformDimension > 16383)
        throw std::runtime_error("MAX_TRANSFORM_DIMENSION must be 16..16383");
    if (c.transformConcurrency < 1) throw std::runtime_error("TRANSFORM_CONCURRENCY must be at least 1 (or 0 = 2 x CPU cores)");
    if (c.uploadConcurrency < 1 || c.uploadConcurrency > 1024)
        throw std::runtime_error("UPLOAD_CONCURRENCY must be 1..1024 (or 0 = CPU cores, at least 2)");
    {
        std::string v = c.libvipsThreadsSetting;
        for (auto &ch : v) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (v == "auto") {
            c.libvipsThreads = vipspp::libvipsThreadpoolFixed() ? static_cast<int>(std::max(1u, std::thread::hardware_concurrency())) : 1;
        } else {
            int n = 0;
            try {
                std::size_t used = 0;
                n = std::stoi(v, &used);
                if (used != v.size()) n = 0;
            } catch (const std::exception &) {
                n = 0;
            }
            if (n < 1 || n > 64) throw std::runtime_error("LIBVIPS_THREADS must be 1..64 or auto (libvips threads per image)");
            c.libvipsThreads = n;
        }
    }
    if (c.transformQueueTimeoutMs < 0 || c.transformQueueTimeoutMs > 60000)
        throw std::runtime_error("TRANSFORM_QUEUE_TIMEOUT must be 0..60000 (milliseconds)");
    try {
        if (express::parseBytes(c.cacheMaxSize) < 1024 * 1024) throw std::invalid_argument("small");
    } catch (const std::exception &) {
        throw std::runtime_error("CACHE_MAX_SIZE must be a size of at least 1mb, like 500mb or 2gb");
    }
    if (c.cacheSweepInterval < 5) throw std::runtime_error("CACHE_SWEEP_INTERVAL must be at least 5 (seconds)");
    if (c.trashRetentionDays < 0 || c.trashRetentionDays > 3650)
        throw std::runtime_error("TRASH_RETENTION_DAYS must be 0..3650 (0 = no trash, delete for good at once)");
    if (c.trashSweepInterval < 5) throw std::runtime_error("TRASH_SWEEP_INTERVAL must be at least 5 (seconds)");
    if (c.maxVersions < 0 || c.maxVersions > 1000) throw std::runtime_error("MAX_VERSIONS must be 0..1000");
    if (c.deliveryMaxAge < 0 || c.deliveryMaxAge > 31536000)
        throw std::runtime_error("DELIVERY_MAX_AGE must be 0..31536000 (seconds)");
    if (c.apiRateLimit < 1 || c.uploadRateLimit < 1)
        throw std::runtime_error("API_RATE_LIMIT and UPLOAD_RATE_LIMIT must be at least 1");

    // fail fast: never run production with an open or guessable API
    if (c.isProduction() && (c.apiKey.size() < 32 || c.apiKey.rfind("change-me", 0) == 0))
        throw std::runtime_error("API_KEY must be set to a random value of at least 32 characters in production "
                                 "(generate one with: openssl rand -hex 32)");
    if (!c.apiKey.empty() && c.apiKey.size() < 16)
        throw std::runtime_error("API_KEY is too short: use at least 16 characters (openssl rand -hex 32)");

    if (c.apiKey.find(':') != std::string::npos)
        throw std::runtime_error("API_KEY must not contain ':' (that separates appId:secret)");
    if (c.signedDelivery != "off" && c.signedDelivery != "transforms" && c.signedDelivery != "all")
        throw std::runtime_error("SIGNED_DELIVERY must be off, transforms or all");
    if (!c.masterSecret.empty() && c.masterSecret.size() < 32)
        throw std::runtime_error("MASTER_SECRET is too short: use at least 32 characters (openssl rand -hex 32)");
    if (c.isProduction() && !c.masterSecret.empty() && c.masterSecret.rfind("change-me", 0) == 0)
        throw std::runtime_error("MASTER_SECRET still has the example value: generate one with openssl rand -hex 32");
    if (c.signedDelivery != "off" && c.masterSecret.empty())
        throw std::runtime_error("SIGNED_DELIVERY=" + c.signedDelivery + " needs MASTER_SECRET (signatures use app secrets)");
    if (!c.masterSecret.empty() && c.masterSecret == c.apiKey)
        throw std::runtime_error("MASTER_SECRET and API_KEY must be different values");
    if (c.uploadSignatureTtl < 10 || c.uploadSignatureTtl > 86400)
        throw std::runtime_error("UPLOAD_SIGNATURE_TTL must be 10..86400 (seconds)");
    if (c.onDuplicate != "allow" && c.onDuplicate != "reject" && c.onDuplicate != "reuse")
        throw std::runtime_error("ON_DUPLICATE must be allow, reject or reuse");
    if (c.auditRetentionDays < 0) throw std::runtime_error("AUDIT_RETENTION_DAYS must be 0 or more");

    gConfig = c;
    gLoaded = true;
    return gConfig;
}

const Config &get() {
    if (!gLoaded) throw std::logic_error("config::get() before config::load()");
    return gConfig;
}

}  // namespace imagepp::config
