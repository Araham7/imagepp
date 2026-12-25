#pragma once
/* MetadataStore: what imagepp knows about each image (id, format, size, where the bytes are).
   The bytes themselves live in Storage; this is the "database" half.

   Routes only talk to this interface, so the backend can change without touching them:
     METADATA_DRIVER=sqlite   (now: one file, nothing to install)
     later: MySQL / Postgres / nevla (MongoDB) / your own database, as one more driver.

   Like Storage, the methods block: inside a handler run them with express::offload().               */

#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace imagepp::config {
struct Config;
}

namespace imagepp::metadata {

class MetadataError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

struct ImageRecord {
    std::string id;            // public id, used in URLs: /img/<id>
    std::string format;        // "jpeg" | "png" | "webp" | "gif" | "pdf"
    std::string mime;          // "image/jpeg" ...
    int width = 0;
    int height = 0;
    std::uint64_t bytes = 0;
    std::string storageKey;    // where Storage keeps the original: "originals/<id>.jpg"
    std::string originalName;  // file name on the uploader's computer (display only, never used as a path)
    std::int64_t createdAt = 0;  // unix seconds (first upload)
    // Stage 3.5
    int version = 1;              // goes up by one on every replace: /img/v<version>/<id>
    std::int64_t updatedAt = 0;   // unix seconds of the current version (= createdAt until replaced)
    std::int64_t deletedAt = 0;   // 0 = live; otherwise in the trash since then (unix seconds)
    // Stage 4
    std::string access = "public";  // "private": delivered only through signed URLs
    // Stage 5
    std::string folder;              // "" = top level, "avatars/users"
    std::vector<std::string> tags;   // sorted
    std::string context;             // custom metadata: a JSON object of strings ("" = none)
    std::string contentHash;         // sha256 of the stored bytes (duplicate detection)
    // Stage 6
    std::string placeholder;         // tiny blurred preview, data: URI ("" = not made)
    // Stage 10b
    int pages = 1;                   // frames of an animated GIF / WebP, pages of a PDF
    std::int64_t durationMs = 0;     // animation: one loop, milliseconds (0 = still)
    int loop = 0;                    // animation: times it plays, 0 = forever
    // Stage 10c: moderation. Images from before moderation existed count as approved.
    std::string moderation = "approved";  // "approved" | "pending" | "rejected"
    std::string moderatedBy;              // actor who approved / rejected ("" = nobody yet)
    std::int64_t moderatedAt = 0;         // unix seconds of that decision
    std::string moderationReason;         // why it was rejected (optional)
    // Stage 10d: what the AI found for the current version (JSON object, "" = nothing yet) and the
    // text read from the picture (searchable with ocr=). A replace clears both.
    std::string analysis;
    std::string ocrText;
    // Stage 11: videos and audio. format is then mp4 | mov | webm | mkv | m4a | mp3 | wav | ogg | flac |
    // weba, and media is ffprobe's summary (JSON: kind, codecs, fps, rotation, bitrate ...).
    std::string media;
    bool isMedia() const { return !media.empty(); }
    std::string kind() const {  // "image" | "video" | "audio"
        if (media.empty()) return "image";
        return format == "mp4" || format == "mov" || format == "webm" || format == "mkv" ? "video" : "audio";
    }
    bool deliverable() const { return moderation.empty() || moderation == "approved"; }
    bool animated() const { return pages > 1 && (format == "gif" || format == "webp"); }

    bool trashed() const { return deletedAt != 0; }
};

// GET /api/v1/images filters (Stage 5); every field optional
struct SearchQuery {
    std::optional<std::string> folder;  // exact folder ("" = top level)
    bool recursive = false;             // with folder: sub-folders too
    std::vector<std::string> allTags;   // has every one of these
    std::vector<std::string> anyTags;   // has at least one of these
    std::string format, access;
    std::string kind;                   // "image" | "video" | "audio" ("" = any) (Stage 11)
    std::string moderation;             // "approved" | "pending" | "rejected" ("" = any)
    std::string contextKey, contextValue;  // context[key] == value (value "" = key exists)
    std::string text;                      // id or original file name contains
    std::string ocr;                       // the text read from the picture contains (Stage 10d)
    std::string contentHash;
    int minWidth = 0, maxWidth = 0, minHeight = 0, maxHeight = 0;
    std::int64_t minBytes = 0, maxBytes = 0, createdAfter = 0, createdBefore = 0;
    std::string sort = "created_at";  // created_at | updated_at | bytes | width | height | id
    bool ascending = false;
    int limit = 20, offset = 0;
};

struct FolderCount {
    std::string path;
    std::int64_t images = 0;  // directly in this folder
};

// a text track of a video / sound (0.24.0): subtitles, captions or chapters, kept as clean WebVTT
struct TrackRecord {
    std::string imageId;
    std::string trackId;              // "en", "hi-sdh", "chapters" (a-z 0-9 _ -)
    std::string kind = "subtitles";   // "subtitles" | "captions" | "chapters"
    std::string lang;                 // "en", "pt-BR" ("" = not given)
    std::string label;                // what a player shows ("English")
    bool isDefault = false;           // the subtitle track a player turns on first (one per file)
    std::string body;                 // the WebVTT text
    int cues = 0;
    std::int64_t createdAt = 0, updatedAt = 0;
};

// a stored upload preset (Stage 5): settings is a JSON object, validated by the API
struct PresetRecord {
    std::string name;
    std::string settings;
    std::int64_t createdAt = 0, updatedAt = 0;
};

// a named transformation: /img/t_<name>/<id> (Stage 5)
struct NamedTransformRecord {
    std::string name;
    std::string transformation;
    bool allowUnsigned = true;  // usable without a signature when SIGNED_DELIVERY=transforms
    std::int64_t createdAt = 0, updatedAt = 0;
};

// an automatic watermark (Stage 10): settings is a JSON object, validated by images::Watermarks
struct WatermarkRecord {
    std::string name;
    std::string settings;
    std::int64_t createdAt = 0, updatedAt = 0;
};

// a webhook endpoint (Stage 10c). Its secret is never stored: derived from MASTER_SECRET + id + salt.
struct WebhookRecord {
    std::string id;           // "wh_..."
    std::string url;
    std::string events;       // "*" or "image.uploaded,image.deleted,..."
    bool enabled = true;
    std::string description;
    std::string salt;         // changed by rotate -> new secret
    std::int64_t createdAt = 0, updatedAt = 0;
};

// one event to one endpoint (Stage 10c); retried until delivered or out of attempts
struct WebhookDelivery {
    std::int64_t id = 0;       // set by the store
    std::string webhookId;
    std::string eventId;       // "evt_..." (same for every endpoint that gets this event)
    std::string type;          // "image.uploaded", ...
    std::string payload;       // the JSON body (signed again on every attempt)
    std::string status = "pending";  // "pending" | "delivered" | "failed"
    int attempts = 0;
    std::int64_t nextAttemptAt = 0;
    int lastStatus = 0;        // HTTP status of the last attempt (0 = no answer)
    std::string lastError;
    std::int64_t lastDurationMs = 0;
    std::int64_t createdAt = 0, deliveredAt = 0;
};

struct WebhookAttempt {
    std::int64_t deliveryId = 0;
    std::int64_t at = 0;
    int status = 0;
    std::string error;
    std::int64_t durationMs = 0;
};

// an app that talks to imagepp (Stage 4). Its secret is never stored: it is derived from
// MASTER_SECRET + id + salt (see security/signing.hpp), so a stolen database reveals no secrets.
struct AppRecord {
    std::string id;           // public key id, "ak_..."
    std::string name;
    std::string permissions;  // "upload,read,write,admin" (any subset)
    std::string salt;         // random; changed by rotate -> new secret
    std::int64_t createdAt = 0;
    std::int64_t lastUsedAt = 0;
    std::int64_t revokedAt = 0;  // 0 = active
};

// one line of the audit log (Stage 4)
struct AuditEntry {
    std::int64_t id = 0;   // set by the store
    std::int64_t at = 0;   // unix seconds
    std::string actor;     // "root" (API_KEY), an app id, or "signed-upload:<app id>"
    std::string action;    // "image.upload", "image.delete", "app.create", ...
    std::string target;    // image id / app id / ""
    std::string ip;
    std::string detail;    // small JSON text
};

struct AuditQuery {
    int limit = 50;
    int offset = 0;
    std::string action;  // exact match, "" = any
    std::string actor;   // exact match, "" = any
};

// an older version of an image, kept after a replace (Stage 3.5). The current one is the ImageRecord.
struct VersionRecord {
    std::string imageId;
    int version = 0;
    std::string format;
    std::string mime;
    int width = 0;
    int height = 0;
    std::uint64_t bytes = 0;
    std::string storageKey;
    std::string originalName;
    std::int64_t createdAt = 0;  // when this version was uploaded
    std::string media;           // Stage 11: as in ImageRecord
};

// one cached transformation result (Stage 3): the bytes live in Storage under `key`
struct DerivedRecord {
    std::string key;      // "derived/<image id>/<hash>.webp"
    std::string imageId;
    std::uint64_t bytes = 0;
    std::int64_t createdAt = 0;   // unix seconds
    std::int64_t lastAccess = 0;  // unix seconds, updated in batches
};

struct DerivedStats {
    std::int64_t entries = 0;
    std::int64_t bytes = 0;
};

// a dashboard login (Stage 9). The cookie carries a random token; only its SHA-256 is stored.
struct SessionRecord {
    std::string tokenHash;     // hex sha256 of the cookie value
    std::string actor;         // "root" or an app id
    std::string salt;          // the app's salt at login (a rotated / revoked app ends its sessions)
    std::string csrf;          // X-CSRF-Token for requests that change something
    std::string ip, userAgent;
    std::int64_t createdAt = 0, lastSeenAt = 0, expiresAt = 0;  // unix seconds
    std::string kind = "login";  // "login" (dashboard) | "embed" (Media Library widget token, 0.21.1)
};

// numbers for the dashboard's home screen (Stage 9)
struct LibraryStats {
    std::int64_t images = 0, bytes = 0;            // live images, their current versions
    std::int64_t privateImages = 0;
    std::int64_t pending = 0, rejected = 0;        // moderation (live images)
    std::int64_t trash = 0, trashBytes = 0;
    std::int64_t versions = 0, versionBytes = 0;   // older versions kept
    std::int64_t folders = 0, tags = 0;
    struct Format {
        std::string format;
        std::int64_t images = 0, bytes = 0;
    };
    std::vector<Format> byFormat;                  // most images first
    std::vector<std::pair<std::string, std::int64_t>> uploadsPerDay;  // "YYYY-MM-DD" (UTC) -> new images, oldest first
};

// one day of counters for one caller (Stage 9); written in batches, added to what is stored
struct UsageRow {
    std::string day;    // "YYYY-MM-DD" (UTC)
    std::string actor;  // "root", an app id, "public" (image delivery), "anonymous"
    std::int64_t apiCalls = 0, uploads = 0, uploadBytes = 0;
    std::int64_t deliveries = 0, renders = 0, cacheHits = 0, bytesServed = 0;
};

class MetadataStore {
  public:
    virtual ~MetadataStore() = default;
    virtual std::string driver() const = 0;

    virtual void insert(const ImageRecord &r) = 0;  // throws MetadataError if the id exists
    // live images only (not in the trash)
    virtual std::optional<ImageRecord> find(const std::string &id) const = 0;
    // live or in the trash
    virtual std::optional<ImageRecord> findAny(const std::string &id) const = 0;
    // deletes the row for good, with its versions and derived rows; false if it did not exist
    virtual bool remove(const std::string &id) = 0;
    // live images, newest first
    virtual std::vector<ImageRecord> list(int limit, int offset) const = 0;
    virtual std::int64_t count() const = 0;

    // ---- trash (Stage 3.5)
    // deletedAt = when (0 = take it out of the trash); false if the id does not exist
    virtual bool setDeleted(const std::string &id, std::int64_t when) = 0;
    // trashed images, most recently deleted first
    virtual std::vector<ImageRecord> listTrash(int limit, int offset) const = 0;
    virtual std::int64_t countTrash() const = 0;
    // trashed before `before` (unix seconds), oldest first
    virtual std::vector<ImageRecord> trashedBefore(std::int64_t before, int limit) const = 0;

    // ---- versions (Stage 3.5)
    // one transaction: `previous` goes to the version history, `current` replaces the images row
    virtual void replaceCurrent(const ImageRecord &current, const VersionRecord &previous) = 0;
    // older versions of an image, newest first
    virtual std::vector<VersionRecord> versions(const std::string &id) const = 0;
    virtual std::optional<VersionRecord> findVersion(const std::string &id, int version) const = 0;
    virtual bool removeVersion(const std::string &id, int version) = 0;

    // ---- organize (Stage 5)
    virtual std::vector<ImageRecord> search(const SearchQuery &q) const = 0;
    virtual std::int64_t countSearch(const SearchQuery &q) const = 0;
    virtual bool setFolder(const std::string &id, const std::string &folder) = 0;
    // every image in `from` (and its sub-folders) moves under `to`; returns how many
    virtual std::int64_t moveFolder(const std::string &from, const std::string &to) = 0;
    virtual std::vector<FolderCount> folders() const = 0;  // live images
    virtual void setTags(const std::string &id, const std::vector<std::string> &tags) = 0;
    virtual void addTags(const std::string &id, const std::vector<std::string> &tags) = 0;
    virtual void removeTags(const std::string &id, const std::vector<std::string> &tags) = 0;
    virtual std::vector<std::pair<std::string, std::int64_t>> tagCounts() const = 0;
    virtual bool setContext(const std::string &id, const std::string &json) = 0;
    virtual bool setPlaceholder(const std::string &id, const std::string &dataUri) = 0;
    // live images with these bytes, oldest first, without `except` (an id); limit 0 = all (0.27.0:
    // uploads ask for 10 at most, GET /images/:id/duplicates pages)
    virtual std::vector<ImageRecord> findByHash(const std::string &hash, int limit = 0, int offset = 0, const std::string &except = "") const = 0;
    virtual std::int64_t countByHash(const std::string &hash, const std::string &except = "") const = 0;
    virtual void upsertPreset(const PresetRecord &p) = 0;
    virtual std::optional<PresetRecord> findPreset(const std::string &name) const = 0;
    virtual std::vector<PresetRecord> listPresets() const = 0;
    virtual bool removePreset(const std::string &name) = 0;

    // ---- text tracks (0.24.0). They follow the file: a permanent delete removes them, a rename moves them.
    // upsertTrack with isDefault takes the mark from the file's other tracks of the same kind.
    virtual void upsertTrack(const TrackRecord &t) = 0;
    virtual std::optional<TrackRecord> findTrack(const std::string &imageId, const std::string &trackId) const = 0;
    virtual std::vector<TrackRecord> listTracks(const std::string &imageId, bool withBody = false) const = 0;  // kind, then id
    virtual bool removeTrack(const std::string &imageId, const std::string &trackId) = 0;

    // Stage 8b: upload mappings (fetch from an origin on first request); same shape: name + JSON settings
    virtual void upsertMapping(const PresetRecord &m) = 0;
    virtual std::optional<PresetRecord> findMapping(const std::string &name) const = 0;
    virtual std::vector<PresetRecord> listMappings() const = 0;
    virtual bool removeMapping(const std::string &name) = 0;
    virtual void upsertNamedTransform(const NamedTransformRecord &n) = 0;
    virtual std::optional<NamedTransformRecord> findNamedTransform(const std::string &name) const = 0;
    virtual std::vector<NamedTransformRecord> listNamedTransforms() const = 0;
    virtual bool removeNamedTransform(const std::string &name) = 0;

    // ---- automatic watermarks (Stage 10)
    virtual void upsertWatermark(const WatermarkRecord &w) = 0;
    virtual std::vector<WatermarkRecord> listWatermarks() const = 0;
    virtual bool removeWatermark(const std::string &name) = 0;

    // ---- AI analysis (Stage 10d): only if the image still has this version; false otherwise
    virtual bool setAnalysis(const std::string &id, int version, const std::string &analysis, const std::string &ocrText) = 0;

    // ---- moderation (Stage 10c); false if the id does not exist
    virtual bool setModeration(const std::string &id, const std::string &status, const std::string &by, std::int64_t at,
                               const std::string &reason) = 0;
    // rejected (status) images decided before `before`, oldest first
    virtual std::vector<ImageRecord> moderatedBefore(const std::string &status, std::int64_t before, int limit) const = 0;

    // ---- webhooks (Stage 10c)
    virtual void upsertWebhook(const WebhookRecord &w) = 0;
    virtual std::optional<WebhookRecord> findWebhook(const std::string &id) const = 0;
    virtual std::vector<WebhookRecord> listWebhooks() const = 0;  // oldest first
    virtual bool removeWebhook(const std::string &id) = 0;         // and its deliveries
    // sets each delivery's id
    virtual void insertDeliveries(std::vector<WebhookDelivery> &deliveries) = 0;
    // pending deliveries whose time has come, oldest first
    virtual std::vector<WebhookDelivery> dueDeliveries(std::int64_t now, int limit) const = 0;
    // the attempt goes to the history; the delivery gets its new status / attempts / next time
    virtual void recordAttempt(const WebhookDelivery &updated, const WebhookAttempt &attempt) = 0;
    virtual std::optional<WebhookDelivery> findDelivery(std::int64_t id) const = 0;
    // newest first; webhookId "" = every endpoint
    virtual std::vector<WebhookDelivery> listDeliveries(const std::string &webhookId, int limit, int offset) const = 0;
    virtual std::int64_t countDeliveries(const std::string &webhookId) const = 0;
    virtual std::vector<WebhookAttempt> listAttempts(std::int64_t deliveryId) const = 0;  // oldest first
    // back to pending, due at `when` (manual redeliver); false if unknown
    virtual bool resetDelivery(std::int64_t id, std::int64_t when) = 0;
    // delivered / failed deliveries created before `before` (with their attempts); returns rows removed
    virtual std::int64_t pruneDeliveries(std::int64_t before) = 0;

    // ---- access (Stage 4): "public" | "private"
    virtual bool setAccess(const std::string &id, const std::string &access) = 0;

    // ---- apps (Stage 4)
    virtual void insertApp(const AppRecord &a) = 0;  // throws MetadataError if the id exists
    virtual std::optional<AppRecord> findApp(const std::string &id) const = 0;
    virtual std::vector<AppRecord> listApps() const = 0;  // newest first, revoked included
    virtual bool updateApp(const AppRecord &a) = 0;        // name, permissions, salt, revokedAt
    virtual void touchApp(const std::string &id, std::int64_t when) = 0;

    // ---- audit log (Stage 4)
    virtual void appendAudit(const std::vector<AuditEntry> &entries) = 0;
    virtual std::vector<AuditEntry> listAudit(const AuditQuery &q) const = 0;  // newest first
    virtual std::int64_t countAudit(const AuditQuery &q) const = 0;
    virtual std::int64_t pruneAudit(std::int64_t before) = 0;  // returns rows removed

    // ---- rename (Stage 3.5): the row, its versions and its trash state move to `to`.
    // Its derived (cached) rows are dropped: purge their files first. Throws MetadataError if `to` exists.
    virtual bool rename(const std::string &from, const std::string &to) = 0;

    // ---- transform cache bookkeeping. Removing an image also removes its derived rows.
    virtual void upsertDerived(const DerivedRecord &r) = 0;
    // last_access = `when` for each key that exists (one transaction)
    virtual void touchDerived(const std::vector<std::string> &keys, std::int64_t when) = 0;
    virtual DerivedStats derivedStats() const = 0;
    virtual std::vector<DerivedRecord> leastRecentlyUsed(int limit) const = 0;  // oldest last_access first
    virtual void removeDerived(const std::vector<std::string> &keys) = 0;
    virtual std::int64_t removeDerivedOf(const std::string &imageId) = 0;  // rows removed
    // every row whose key starts with `prefix` (an HLS / DASH package folder): bytes removed
    virtual std::int64_t removeDerivedPrefix(const std::string &prefix) = 0;
    virtual std::int64_t removeAllDerived() = 0;

    // ---- Stage 9: dashboard
    virtual void insertSession(const SessionRecord &s) = 0;
    virtual std::optional<SessionRecord> findSession(const std::string &tokenHash) const = 0;
    virtual void touchSession(const std::string &tokenHash, std::int64_t when) = 0;
    virtual bool removeSession(const std::string &tokenHash) = 0;
    virtual std::int64_t removeSessionsOf(const std::string &actor) = 0;
    // sessions past expiresAt, and dashboard logins not seen since idleBefore (embed tokens have no idle
    // timeout); returns rows removed
    virtual std::int64_t pruneSessions(std::int64_t now, std::int64_t idleBefore) = 0;
    // keep only the `keep` newest sessions of an actor of this kind ("login" | "embed")
    virtual void trimSessions(const std::string &actor, int keep, const std::string &kind) = 0;
    // uploadsPerDay counts images created at or after `since` (unix seconds)
    virtual LibraryStats libraryStats(std::int64_t since) const = 0;
    // every live or trashed image with tag `from` gets `to` instead; returns the image ids changed
    virtual std::vector<std::string> renameTag(const std::string &from, const std::string &to) = 0;
    virtual std::vector<std::string> removeTag(const std::string &tag) = 0;  // ids changed
    virtual void addUsage(const std::vector<UsageRow> &rows) = 0;             // added to the stored counters
    virtual std::vector<UsageRow> usageSince(const std::string &day) const = 0;  // day >= `day`, oldest first
    virtual std::int64_t pruneUsage(const std::string &beforeDay) = 0;

    virtual void healthCheck() const = 0;  // throws MetadataError if the database cannot be used
};

// the driver chosen by METADATA_DRIVER
std::shared_ptr<MetadataStore> make(const config::Config &c);

}  // namespace imagepp::metadata
