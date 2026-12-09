#include "metadata/sqlite_metadata_store.hpp"

#include <sqlite3.h>

#include <filesystem>

#include "config/config.hpp"

namespace imagepp::metadata {

namespace {

// RAII prepared statement
class Stmt {
  public:
    Stmt(sqlite3 *db, const char *sql) : db_(db) {
        if (sqlite3_prepare_v2(db, sql, -1, &s_, nullptr) != SQLITE_OK)
            throw MetadataError(std::string("sqlite prepare failed: ") + sqlite3_errmsg(db));
    }
    ~Stmt() { sqlite3_finalize(s_); }
    Stmt(const Stmt &) = delete;
    Stmt &operator=(const Stmt &) = delete;

    Stmt &bind(int i, const std::string &v) {
        sqlite3_bind_text(s_, i, v.data(), static_cast<int>(v.size()), SQLITE_TRANSIENT);
        return *this;
    }
    Stmt &bind(int i, std::int64_t v) {
        sqlite3_bind_int64(s_, i, v);
        return *this;
    }
    bool step() {  // true: a row is ready
        int rc = sqlite3_step(s_);
        if (rc == SQLITE_ROW) return true;
        if (rc == SQLITE_DONE) return false;
        throw MetadataError(std::string("sqlite: ") + sqlite3_errmsg(db_));
    }
    std::string text(int col) const {
        auto *p = sqlite3_column_text(s_, col);
        return p ? std::string(reinterpret_cast<const char *>(p), sqlite3_column_bytes(s_, col)) : std::string();
    }
    std::int64_t int64(int col) const { return sqlite3_column_int64(s_, col); }
    sqlite3_stmt *raw() { return s_; }

  private:
    sqlite3 *db_;
    sqlite3_stmt *s_ = nullptr;
};

const char *COLUMNS = "id, format, mime, width, height, bytes, storage_key, original_name, created_at";

ImageRecord readRow(const Stmt &s) {
    ImageRecord r;
    r.id = s.text(0);
    r.format = s.text(1);
    r.mime = s.text(2);
    r.width = static_cast<int>(s.int64(3));
    r.height = static_cast<int>(s.int64(4));
    r.bytes = static_cast<std::uint64_t>(s.int64(5));
    r.storageKey = s.text(6);
    r.originalName = s.text(7);
    r.createdAt = s.int64(8);
    return r;
}

}  // namespace

SqliteMetadataStore::SqliteMetadataStore(const std::string &path) {
    namespace fs = std::filesystem;
    fs::path p(path);
    if (p.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
        if (ec) throw MetadataError("cannot create folder for " + path + ": " + ec.message());
    }
    if (sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) !=
        SQLITE_OK) {
        std::string msg = db_ ? sqlite3_errmsg(db_) : "out of memory";
        sqlite3_close(db_);
        db_ = nullptr;
        throw MetadataError("cannot open database " + path + ": " + msg);
    }
    sqlite3_busy_timeout(db_, 5000);
    exec("PRAGMA journal_mode=WAL");   // readers don't block the writer
    exec("PRAGMA synchronous=NORMAL");  // safe with WAL, much faster than FULL
    exec("PRAGMA foreign_keys=ON");
    exec("CREATE TABLE IF NOT EXISTS images ("
         "  id            TEXT PRIMARY KEY,"
         "  format        TEXT NOT NULL,"
         "  mime          TEXT NOT NULL,"
         "  width         INTEGER NOT NULL,"
         "  height        INTEGER NOT NULL,"
         "  bytes         INTEGER NOT NULL,"
         "  storage_key   TEXT NOT NULL,"
         "  original_name TEXT NOT NULL DEFAULT '',"
         "  created_at    INTEGER NOT NULL"
         ")");
    exec("CREATE INDEX IF NOT EXISTS images_created_at ON images(created_at DESC)");
    // Stage 3: cached transformation results (bytes in Storage under `key`)
    exec("CREATE TABLE IF NOT EXISTS derived ("
         "  key         TEXT PRIMARY KEY,"
         "  image_id    TEXT NOT NULL REFERENCES images(id) ON DELETE CASCADE,"
         "  bytes       INTEGER NOT NULL,"
         "  created_at  INTEGER NOT NULL,"
         "  last_access INTEGER NOT NULL"
         ")");
    exec("CREATE INDEX IF NOT EXISTS derived_last_access ON derived(last_access)");
    exec("CREATE INDEX IF NOT EXISTS derived_image ON derived(image_id)");
}

SqliteMetadataStore::~SqliteMetadataStore() {
    if (db_) sqlite3_close(db_);
}

void SqliteMetadataStore::exec(const char *sql) const {
    char *err = nullptr;
    if (sqlite3_exec(db_, sql, nullptr, nullptr, &err) != SQLITE_OK) {
        std::string msg = err ? err : "unknown error";
        sqlite3_free(err);
        throw MetadataError("sqlite: " + msg);
    }
}

void SqliteMetadataStore::insert(const ImageRecord &r) {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_,
           "INSERT INTO images (id, format, mime, width, height, bytes, storage_key, original_name, created_at) "
           "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)");
    s.bind(1, r.id).bind(2, r.format).bind(3, r.mime).bind(4, std::int64_t{r.width}).bind(5, std::int64_t{r.height});
    s.bind(6, static_cast<std::int64_t>(r.bytes)).bind(7, r.storageKey).bind(8, r.originalName).bind(9, r.createdAt);
    s.step();
}

std::optional<ImageRecord> SqliteMetadataStore::find(const std::string &id) const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, (std::string("SELECT ") + COLUMNS + " FROM images WHERE id = ?").c_str());
    s.bind(1, id);
    if (!s.step()) return std::nullopt;
    return readRow(s);
}

bool SqliteMetadataStore::remove(const std::string &id) {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, "DELETE FROM images WHERE id = ?");
    s.bind(1, id);
    s.step();
    return sqlite3_changes(db_) > 0;
}

std::vector<ImageRecord> SqliteMetadataStore::list(int limit, int offset) const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, (std::string("SELECT ") + COLUMNS + " FROM images ORDER BY created_at DESC, id DESC LIMIT ? OFFSET ?").c_str());
    s.bind(1, std::int64_t{limit}).bind(2, std::int64_t{offset});
    std::vector<ImageRecord> out;
    while (s.step()) out.push_back(readRow(s));
    return out;
}

std::int64_t SqliteMetadataStore::count() const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, "SELECT COUNT(*) FROM images");
    s.step();
    return s.int64(0);
}

void SqliteMetadataStore::upsertDerived(const DerivedRecord &r) {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_,
           "INSERT INTO derived (key, image_id, bytes, created_at, last_access) VALUES (?, ?, ?, ?, ?) "
           "ON CONFLICT(key) DO UPDATE SET bytes = excluded.bytes, last_access = excluded.last_access");
    s.bind(1, r.key).bind(2, r.imageId).bind(3, static_cast<std::int64_t>(r.bytes)).bind(4, r.createdAt).bind(5, r.lastAccess);
    s.step();
}

void SqliteMetadataStore::touchDerived(const std::vector<std::string> &keys, std::int64_t when) {
    if (keys.empty()) return;
    std::lock_guard<std::mutex> lk(m_);
    exec("BEGIN");
    try {
        Stmt s(db_, "UPDATE derived SET last_access = ? WHERE key = ?");
        for (const auto &k : keys) {
            sqlite3_reset(s.raw());
            s.bind(1, when).bind(2, k);
            s.step();
        }
        exec("COMMIT");
    } catch (...) {
        exec("ROLLBACK");
        throw;
    }
}

DerivedStats SqliteMetadataStore::derivedStats() const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, "SELECT COUNT(*), COALESCE(SUM(bytes), 0) FROM derived");
    s.step();
    return {s.int64(0), s.int64(1)};
}

std::vector<DerivedRecord> SqliteMetadataStore::leastRecentlyUsed(int limit) const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, "SELECT key, image_id, bytes, created_at, last_access FROM derived ORDER BY last_access ASC, key LIMIT ?");
    s.bind(1, std::int64_t{limit});
    std::vector<DerivedRecord> out;
    while (s.step())
        out.push_back({s.text(0), s.text(1), static_cast<std::uint64_t>(s.int64(2)), s.int64(3), s.int64(4)});
    return out;
}

void SqliteMetadataStore::removeDerived(const std::vector<std::string> &keys) {
    if (keys.empty()) return;
    std::lock_guard<std::mutex> lk(m_);
    exec("BEGIN");
    try {
        Stmt s(db_, "DELETE FROM derived WHERE key = ?");
        for (const auto &k : keys) {
            sqlite3_reset(s.raw());
            s.bind(1, k);
            s.step();
        }
        exec("COMMIT");
    } catch (...) {
        exec("ROLLBACK");
        throw;
    }
}

std::int64_t SqliteMetadataStore::removeDerivedOf(const std::string &imageId) {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, "DELETE FROM derived WHERE image_id = ?");
    s.bind(1, imageId);
    s.step();
    return sqlite3_changes(db_);
}

std::int64_t SqliteMetadataStore::removeAllDerived() {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, "DELETE FROM derived");
    s.step();
    return sqlite3_changes(db_);
}

void SqliteMetadataStore::healthCheck() const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, "SELECT 1");
    s.step();
}

std::shared_ptr<MetadataStore> make(const config::Config &c) {
    if (c.metadataDriver == "sqlite") return std::make_shared<SqliteMetadataStore>(c.dbPath);
    throw MetadataError("unknown metadata driver '" + c.metadataDriver + "'");
}

}  // namespace imagepp::metadata
