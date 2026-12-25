#pragma once
// All imagepp settings in one typed place. Read from .env / the environment once at startup.
#include <cstdint>
#include <string>
#include <vector>

namespace imagepp::config {

struct Config {
    std::string nodeEnv = "development";
    int port = 4000;
    std::string host = "0.0.0.0";
    std::string clientUrl = "*";   // CORS origin of the website that uses imagepp
    bool behindProxy = false;      // true behind Nginx/Cloudflare (real client IP for logs + rate limits)

    // storage: where the image bytes live
    std::string storageDriver = "local";        // "local" | "s3" (S3, MinIO, Cloudflare R2, Backblaze B2 ...)
    std::string storageRoot = "./data/storage";  // local driver: folder for all files
    // s3 driver (Stage 8b)
    std::string s3Endpoint;      // S3_ENDPOINT: https://<account>.r2.cloudflarestorage.com, http://minio:9000; empty = AWS
    std::string s3Region = "us-east-1";
    std::string s3Bucket;
    std::string s3AccessKey, s3SecretKey;  // S3_ACCESS_KEY_ID / S3_SECRET_ACCESS_KEY (or AWS_*)
    std::string s3Prefix;        // keys under this folder of the bucket ("" = the top)
    bool s3PathStyle = true;     // bucket in the path (MinIO, R2); false: bucket.host (AWS)
    std::string tmpDir = "./data/tmp";           // Drogon's temp files for big request bodies

    // metadata: what we know about each image
    std::string metadataDriver = "sqlite";       // "sqlite" | "postgres" (several imagepp servers share one)
    std::string dbPath = "./data/imagepp.db";    // sqlite driver: database file
    std::string databaseUrl;                     // postgres driver: DATABASE_URL=postgres://user:pass@host:5432/imagepp
    int pgPoolSize = 4;                          // PG_POOL_SIZE: PostgreSQL connections one server keeps (1..64)

    // uploads
    std::string maxUploadSize = "5mb";           // biggest file POST /api/v1/upload accepts
    int maxDimension = 8000;                     // reject images wider/taller than this (pixel bombs)

    // transforms (Stage 2): /img/w_200,h_200,c_fill/<id>
    int maxTransformDimension = 2500;  // largest w_ / h_ and largest result side
    int transformConcurrency = 0;      // transforms running at once; 0 = 2 x CPU cores (0.28.0)
    int transformQueueTimeoutMs = 2000;  // how long a request waits for a free slot before 503
    int uploadConcurrency = 0;         // UPLOAD_CONCURRENCY: threads for upload work (checks, video ingest, URL fetch);
                                       // 0 = max(2, cores) (0.26.1; was cores / 2). 0.25.0: its own pool, see config/pools.hpp
    // LIBVIPS_THREADS (0.26.0): libvips worker threads per image. "1" (default, safe with any libvips),
    // a number, or "auto": one per CPU core, but only when vipspp was built on the fixed libvips
    // (github.com/Araham7/libvips/tree/fix-threadpool-stop-race, used by the Docker image); 1 otherwise.
    std::string libvipsThreadsSetting = "1";
    int libvipsThreads = 1;            // the resolved number
    // 0.27.0: memory goes back to the system after a burst (load test: 6,000 users left 1-1.7 GB behind)
    int memoryTrimSeconds = 10;        // MEMORY_TRIM_SECONDS: malloc_trim() this often while quiet; 0 = never
    int mallocArenas = 0;              // MALLOC_ARENAS: most glibc malloc arenas; 0 = imagepp's default

    // transform cache (Stage 3)
    bool cacheEnabled = true;
    std::string cacheMaxSize = "2gb";    // least recently used results are deleted above this
    int cacheSweepInterval = 300;        // seconds between size checks

    // trash + versions (Stage 3.5)
    int trashRetentionDays = 30;   // deleted images can be restored this long; 0 = delete for good at once
    int trashSweepInterval = 3600; // seconds between checks for expired trash
    int maxVersions = 10;          // older versions kept per image after a replace; 0 = none
    int deliveryMaxAge = 300;      // Cache-Control max-age for /img/<id> (can change on replace);
                                   // versioned URLs /img/v<n>/<id> never change: cached for a year

    // security (Stage 1.5): one admin key for /api/v1, and per-IP rate limits (requests per 15 minutes)
    std::string apiKey;             // empty = API open (development only; production refuses to start)
    int apiRateLimit = 600;         // all /api/v1 requests
    int uploadRateLimit = 60;       // POST /api/v1/upload

    // Stage 4: apps, signing, metadata, audit
    std::string masterSecret;       // derives app secrets; needed for apps, signed URLs and signed uploads
    std::string signedDelivery = "off";  // off | transforms (any transformation needs a signature) | all
    int uploadSignatureTtl = 3600;  // seconds a signed upload stays valid
    bool stripMetadata = true;      // remove EXIF/GPS/XMP/comments from originals on upload (lossless)
    bool auditLog = true;
    int auditRetentionDays = 90;    // 0 = keep forever

    // Stage 5
    bool remoteUpload = true;              // upload from a URL ("url" field)
    bool remoteUploadAllowPrivate = false; // allow URLs that resolve to private / local addresses
    std::string onDuplicate = "allow";     // default for uploads: allow | reject | reuse

    // Stage 10b: animated GIF / WebP and PDF
    bool allowPdf = false;              // accept PDF uploads (libvips' PDF loader, poppler, is switched on)
    int maxFrames = 300;                // frames of an animation (upload and render)
    std::int64_t maxAnimationPixels = 100000000;  // width x height x frames, upload and result
    int maxPdfPages = 500;
    int pdfDensity = 150;               // dpi of a PDF page when the URL has no dn_
    std::int64_t maxPdfPixels = 40000000;  // one rendered PDF page (at its dn_)
    int renderTimeoutMs = 30000;        // one render gives up after this (0 = never)

    // Stage 10c: webhooks
    bool webhooks = true;                      // send events to the endpoints saved with /api/v1/webhooks
    bool webhookAllowPrivate = false;          // allow endpoints on private / local addresses (dev, trusted LANs)
    bool webhookAllowHttp = true;              // plain http:// endpoints (default: only outside production)
    int webhookTimeoutMs = 10000;              // one delivery attempt
    int webhookMaxAttempts = 8;                // then the delivery is "failed" (redeliver by hand)
    std::vector<int> webhookRetryDelays = {60, 300, 900, 3600, 10800, 21600, 43200};  // seconds after attempt 1, 2, ...
    int webhookLogDays = 30;                   // delivered / failed deliveries kept this long (0 = forever)

    // Stage 10c: moderation
    std::string moderation = "off";            // off | manual: every new upload waits for approval | auto: the AI decides (10d)
    std::vector<std::string> moderationFolders;  // manual moderation only for uploads into these folders (and below)
    int moderationRejectedTrashDays = 0;       // rejected images go to the trash after this many days (0 = stay hidden)

    // Stage 10d: AI on the CPU (models from tools/fetch-models.sh)
    std::string aiModelsDir = "./models";
    bool aiTagging = false;              // add tags like "cat", "animal" after an upload
    double aiTagMinScore = 0.3;
    int aiTagLimit = 5;
    bool aiOcr = false;                  // read the text in pictures after an upload (searchable: ?ocr=)
    std::string ocrLanguages = "eng";    // Tesseract languages, "eng+hin"
    double aiModerationReview = 0.4;     // MODERATION=auto: a person looks from this score
    double aiModerationReject = 0.85;    // ... rejected from this score
    int aiWorkers = 1;                   // background analysis threads
    int aiThreads = 0;                   // OpenCV threads per AI call (0 = its default)

    // Stage 11: video and audio (ffmpeg)
    bool allowVideo = true;              // ALLOW_VIDEO: MP4 / MOV / WebM / MKV uploads (needs ffmpeg)
    bool allowAudio = true;              // ALLOW_AUDIO: MP3 / M4A / WAV / Ogg / FLAC uploads
    std::string ffmpegPath = "ffmpeg", ffprobePath = "ffprobe";
    std::string maxMediaSize = "500mb";  // biggest video / audio (resumable uploads); multipart stays MAX_UPLOAD_SIZE
    std::string uploadChunkSize = "8mb"; // biggest piece of a resumable upload
    std::string remoteRangeSize = "8mb"; // REMOTE_RANGE_SIZE: most bytes one video answer reads from S3 into memory
    int uploadSessionHours = 24;
    std::string mappingMaxMediaSize = "100mb";  // MAPPING_MAX_MEDIA_SIZE: biggest video / sound an upload mapping fetches
    std::string uploadSessionsDir;       // UPLOAD_SESSIONS_DIR: unfinished resumable uploads ("" = TMP_DIR/uploads)         // unfinished resumable uploads are removed after this
    int maxVideoDimension = 4096;        // width / height of an uploaded video
    int maxMediaDuration = 3600;         // seconds
    int mediaTimeout = 600;              // seconds one ffmpeg run may take
    std::string ffmpegMemory = "2gb";    // address space of one ffmpeg process
    int ffmpegThreads = 0;               // 0 = ffmpeg decides
    int mediaWorkers = 1;                // video jobs at once (per server)
    // 0.23.0: who makes H.264 video. auto = the first that works of nvenc, vaapi, qsv, v4l2m2m, then cpu
    std::string videoEncoder = "auto";   // VIDEO_ENCODER: auto | cpu | nvenc | vaapi | qsv | v4l2m2m
    std::string vaapiDevice = "/dev/dri/renderD128";  // VAAPI_DEVICE (vaapi, qsv)
    bool videoEncoderCheck = true;       // VIDEO_ENCODER_CHECK=false: a named encoder is used without the test encode
    int videoEncoderFails = 3;           // VIDEO_ENCODER_FAILS: failed jobs in a row before an encoder is left out
    int videoEncoderPause = 600;         // VIDEO_ENCODER_PAUSE: seconds it is left out, then tried again
    int mediaWait = 20;                  // seconds a request waits for a video job before 202 Processing
    int aiModerationFrames = 8;          // AI_MODERATION_FRAMES: video frames the AI looks at (1..32)
    std::string aiModerationAudio = "pending";  // AI_MODERATION_AUDIO: pending (a person listens) | approve
    std::string clusterBus = "postgres"; // CLUSTER_BUS: postgres (LISTEN / NOTIFY) | redis (needs REDIS_URL)
    std::string redisUrl;                // REDIS_URL: shared job queue (several servers); empty = in memory

    // Stage 8b: CDN in front of imagepp
    std::string cdnProvider = "none";    // CDN_PROVIDER: none | cloudflare | fastly | webhook
    std::string cdnUrl;                  // CDN_URL: base of delivery URLs in API answers
    bool cdnTags = false;                // CDN_TAGS: Cache-Tag / Surrogate-Key headers (on with a provider)
    std::string cdnZoneId, cdnServiceId, cdnApiToken, cdnPurgeUrl, cdnApiBase;
    int cdnPurgeDelayMs = 1000;

    // Stage 9: dashboard (/admin) + its API helpers
    bool adminEnabled = true;                  // serve the dashboard at /admin
    std::string adminDir = "./admin";          // its built files (index.html, assets/)
    std::vector<std::string> embedOrigins;     // EMBED_ORIGINS: sites whose Media Library widget may receive picks
    int sessionIdleMinutes = 30;               // a dashboard login ends after this long without a request
    int sessionMaxHours = 12;                  // ... and after this long in any case
    int loginRateLimit = 5;                    // failed logins per IP per 15 minutes, then 429
    int usageRetentionDays = 90;               // daily usage counters kept this long (0 = forever)
    int maxEventStreams = 20;                  // open GET /api/v1/events connections at once

    // public base URL for links in API responses ("https://img.example.com"); empty = from the request
    std::string publicUrl;

    bool isProduction() const { return nodeEnv == "production"; }
};

const Config &load(const std::string &envFile = ".env");  // call once at startup
const Config &get();                                       // after load()

}  // namespace imagepp::config
