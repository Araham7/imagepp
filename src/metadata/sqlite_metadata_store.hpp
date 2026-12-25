#pragma once
// SqliteMetadataStore: one SQLite file (WAL mode), one connection guarded by a mutex: plenty for
// metadata (tiny rows, microsecond queries); the heavy work is image bytes, which never touch SQLite.
// PostgreSQL (METADATA_DRIVER=postgres): a pool of PG_POOL_SIZE connections (0.22.0), so calls from
// several threads run at the same time.
#include <mutex>

#include "metadata/metadata_store.hpp"

namespace imagepp::metadata {

struct Db;  // a SQLite or PostgreSQL connection

class SqliteMetadataStore : public MetadataStore {
  public:
    // a file (SQLite) or postgres://... ; creates the tables. pgPool: most PostgreSQL connections at once
    explicit SqliteMetadataStore(const std::string &path, int pgPool = 4);
    int poolSize() const;     // PG_POOL_SIZE (1 for SQLite)
    int poolOpen() const;     // connections open now
    int poolHighest() const;  // most connections in use at once so far
    ~SqliteMetadataStore() override;
    SqliteMetadataStore(const SqliteMetadataStore &) = delete;
    SqliteMetadataStore &operator=(const SqliteMetadataStore &) = delete;

    std::string driver() const override;  // "sqlite" | "postgres"
    void insert(const ImageRecord &r) override;
    std::optional<ImageRecord> find(const std::string &id) const override;
    bool remove(const std::string &id) override;
    std::vector<ImageRecord> list(int limit, int offset) const override;
    std::int64_t count() const override;
    std::optional<ImageRecord> findAny(const std::string &id) const override;
    bool setDeleted(const std::string &id, std::int64_t when) override;
    std::vector<ImageRecord> listTrash(int limit, int offset) const override;
    std::int64_t countTrash() const override;
    std::vector<ImageRecord> trashedBefore(std::int64_t before, int limit) const override;
    void replaceCurrent(const ImageRecord &current, const VersionRecord &previous) override;
    std::vector<VersionRecord> versions(const std::string &id) const override;
    std::optional<VersionRecord> findVersion(const std::string &id, int version) const override;
    bool removeVersion(const std::string &id, int version) override;
    bool rename(const std::string &from, const std::string &to) override;
    bool setAccess(const std::string &id, const std::string &access) override;
    std::vector<ImageRecord> search(const SearchQuery &q) const override;
    std::int64_t countSearch(const SearchQuery &q) const override;
    bool setFolder(const std::string &id, const std::string &folder) override;
    std::int64_t moveFolder(const std::string &from, const std::string &to) override;
    std::vector<FolderCount> folders() const override;
    void setTags(const std::string &id, const std::vector<std::string> &tags) override;
    void addTags(const std::string &id, const std::vector<std::string> &tags) override;
    void removeTags(const std::string &id, const std::vector<std::string> &tags) override;
    std::vector<std::pair<std::string, std::int64_t>> tagCounts() const override;
    bool setContext(const std::string &id, const std::string &json) override;
    bool setPlaceholder(const std::string &id, const std::string &dataUri) override;
    std::vector<ImageRecord> findByHash(const std::string &hash, int limit = 0, int offset = 0, const std::string &except = "") const override;
    std::int64_t countByHash(const std::string &hash, const std::string &except = "") const override;
    void upsertPreset(const PresetRecord &p) override;
    std::optional<PresetRecord> findPreset(const std::string &name) const override;
    std::vector<PresetRecord> listPresets() const override;
    bool removePreset(const std::string &name) override;
    void upsertTrack(const TrackRecord &t) override;
    std::optional<TrackRecord> findTrack(const std::string &imageId, const std::string &trackId) const override;
    std::vector<TrackRecord> listTracks(const std::string &imageId, bool withBody = false) const override;
    bool removeTrack(const std::string &imageId, const std::string &trackId) override;
    void upsertMapping(const PresetRecord &m) override;
    std::optional<PresetRecord> findMapping(const std::string &name) const override;
    std::vector<PresetRecord> listMappings() const override;
    bool removeMapping(const std::string &name) override;
    void upsertNamedTransform(const NamedTransformRecord &n) override;
    std::optional<NamedTransformRecord> findNamedTransform(const std::string &name) const override;
    std::vector<NamedTransformRecord> listNamedTransforms() const override;
    bool removeNamedTransform(const std::string &name) override;
    void upsertWatermark(const WatermarkRecord &w) override;
    std::vector<WatermarkRecord> listWatermarks() const override;
    bool removeWatermark(const std::string &name) override;
    void insertApp(const AppRecord &a) override;
    std::optional<AppRecord> findApp(const std::string &id) const override;
    std::vector<AppRecord> listApps() const override;
    bool updateApp(const AppRecord &a) override;
    void touchApp(const std::string &id, std::int64_t when) override;
    void appendAudit(const std::vector<AuditEntry> &entries) override;
    std::vector<AuditEntry> listAudit(const AuditQuery &q) const override;
    std::int64_t countAudit(const AuditQuery &q) const override;
    std::int64_t pruneAudit(std::int64_t before) override;
    void upsertDerived(const DerivedRecord &r) override;
    void touchDerived(const std::vector<std::string> &keys, std::int64_t when) override;
    DerivedStats derivedStats() const override;
    std::vector<DerivedRecord> leastRecentlyUsed(int limit) const override;
    void removeDerived(const std::vector<std::string> &keys) override;
    std::int64_t removeDerivedOf(const std::string &imageId) override;
    std::int64_t removeDerivedPrefix(const std::string &prefix) override;
    std::int64_t removeAllDerived() override;
    void healthCheck() const override;

    bool setAnalysis(const std::string &id, int version, const std::string &analysis, const std::string &ocrText) override;
    bool setModeration(const std::string &id, const std::string &status, const std::string &by, std::int64_t at,
                       const std::string &reason) override;
    std::vector<ImageRecord> moderatedBefore(const std::string &status, std::int64_t before, int limit) const override;
    void upsertWebhook(const WebhookRecord &w) override;
    std::optional<WebhookRecord> findWebhook(const std::string &id) const override;
    std::vector<WebhookRecord> listWebhooks() const override;
    bool removeWebhook(const std::string &id) override;
    void insertDeliveries(std::vector<WebhookDelivery> &deliveries) override;
    std::vector<WebhookDelivery> dueDeliveries(std::int64_t now, int limit) const override;
    void recordAttempt(const WebhookDelivery &updated, const WebhookAttempt &attempt) override;
    std::optional<WebhookDelivery> findDelivery(std::int64_t id) const override;
    std::vector<WebhookDelivery> listDeliveries(const std::string &webhookId, int limit, int offset) const override;
    std::int64_t countDeliveries(const std::string &webhookId) const override;
    std::vector<WebhookAttempt> listAttempts(std::int64_t deliveryId) const override;
    bool resetDelivery(std::int64_t id, std::int64_t when) override;
    std::int64_t pruneDeliveries(std::int64_t before) override;

    void insertSession(const SessionRecord &s) override;
    std::optional<SessionRecord> findSession(const std::string &tokenHash) const override;
    void touchSession(const std::string &tokenHash, std::int64_t when) override;
    bool removeSession(const std::string &tokenHash) override;
    std::int64_t removeSessionsOf(const std::string &actor) override;
    std::int64_t pruneSessions(std::int64_t now, std::int64_t idleBefore) override;
    void trimSessions(const std::string &actor, int keep, const std::string &kind) override;
    LibraryStats libraryStats(std::int64_t since) const override;
    std::vector<std::string> renameTag(const std::string &from, const std::string &to) override;
    std::vector<std::string> removeTag(const std::string &tag) override;
    void addUsage(const std::vector<UsageRow> &rows) override;
    std::vector<UsageRow> usageSince(const std::string &day) const override;
    std::int64_t pruneUsage(const std::string &beforeDay) override;

  private:
    void exec(const char *sql) const;
    bool hasColumn(const char *table, const char *column) const;
    std::optional<ImageRecord> findWhere(const std::string &id, const char *extra) const;
    Db *db_ = nullptr;
    mutable std::mutex m_;
};

}  // namespace imagepp::metadata
