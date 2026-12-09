#pragma once
// SqliteMetadataStore: one SQLite file (WAL mode). One connection guarded by a mutex: plenty for
// metadata (tiny rows, microsecond queries); the heavy work is image bytes, which never touch SQLite.
#include <mutex>

#include "metadata/metadata_store.hpp"

struct sqlite3;

namespace imagepp::metadata {

class SqliteMetadataStore : public MetadataStore {
  public:
    explicit SqliteMetadataStore(const std::string &path);  // creates the file, folder and table
    ~SqliteMetadataStore() override;
    SqliteMetadataStore(const SqliteMetadataStore &) = delete;
    SqliteMetadataStore &operator=(const SqliteMetadataStore &) = delete;

    std::string driver() const override { return "sqlite"; }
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
    std::int64_t removeAllDerived() override;
    void healthCheck() const override;

  private:
    void exec(const char *sql) const;
    bool hasColumn(const char *table, const char *column) const;
    std::optional<ImageRecord> findWhere(const std::string &id, const char *extra) const;
    sqlite3 *db_ = nullptr;
    mutable std::mutex m_;
};

}  // namespace imagepp::metadata
