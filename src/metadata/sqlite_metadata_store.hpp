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
    sqlite3 *db_ = nullptr;
    mutable std::mutex m_;
};

}  // namespace imagepp::metadata
