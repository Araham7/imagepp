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

const char *COLUMNS =
    "id, format, mime, width, height, bytes, storage_key, original_name, created_at, version, updated_at, deleted_at, "
    "access";
const char *ACOLUMNS = "id, name, permissions, salt, created_at, last_used_at, revoked_at";
const char *VCOLUMNS = "image_id, version, format, mime, width, height, bytes, storage_key, original_name, created_at";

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
    r.version = static_cast<int>(s.int64(9));
    r.updatedAt = s.int64(10);
    r.deletedAt = s.int64(11);
    r.access = s.text(12);
    return r;
}

AppRecord readApp(const Stmt &s) {
    AppRecord a;
    a.id = s.text(0);
    a.name = s.text(1);
    a.permissions = s.text(2);
    a.salt = s.text(3);
    a.createdAt = s.int64(4);
    a.lastUsedAt = s.int64(5);
    a.revokedAt = s.int64(6);
    return a;
}

VersionRecord readVersion(const Stmt &s) {
    VersionRecord v;
    v.imageId = s.text(0);
    v.version = static_cast<int>(s.int64(1));
    v.format = s.text(2);
    v.mime = s.text(3);
    v.width = static_cast<int>(s.int64(4));
    v.height = static_cast<int>(s.int64(5));
    v.bytes = static_cast<std::uint64_t>(s.int64(6));
    v.storageKey = s.text(7);
    v.originalName = s.text(8);
    v.createdAt = s.int64(9);
    return v;
}

// BEGIN IMMEDIATE ... COMMIT, rolled back if anything throws
template <class F>
void transaction(sqlite3 *db, F &&f) {
    auto run = [db](const char *sql) {
        char *err = nullptr;
        if (sqlite3_exec(db, sql, nullptr, nullptr, &err) != SQLITE_OK) {
            std::string msg = err ? err : "unknown error";
            sqlite3_free(err);
            throw MetadataError("sqlite: " + msg);
        }
    };
    run("BEGIN IMMEDIATE");
    try {
        f();
        run("COMMIT");
    } catch (...) {
        sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        throw;
    }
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

    // Stage 3.5: versions + trash. Older databases get the new columns added in place.
    if (!hasColumn("images", "version")) exec("ALTER TABLE images ADD COLUMN version INTEGER NOT NULL DEFAULT 1");
    if (!hasColumn("images", "updated_at")) {
        exec("ALTER TABLE images ADD COLUMN updated_at INTEGER NOT NULL DEFAULT 0");
        exec("UPDATE images SET updated_at = created_at");
    }
    if (!hasColumn("images", "deleted_at")) exec("ALTER TABLE images ADD COLUMN deleted_at INTEGER NOT NULL DEFAULT 0");
    exec("CREATE INDEX IF NOT EXISTS images_deleted_at ON images(deleted_at)");
    exec("CREATE TABLE IF NOT EXISTS image_versions ("
         "  image_id      TEXT NOT NULL REFERENCES images(id) ON DELETE CASCADE ON UPDATE CASCADE,"
         "  version       INTEGER NOT NULL,"
         "  format        TEXT NOT NULL,"
         "  mime          TEXT NOT NULL,"
         "  width         INTEGER NOT NULL,"
         "  height        INTEGER NOT NULL,"
         "  bytes         INTEGER NOT NULL,"
         "  storage_key   TEXT NOT NULL,"
         "  original_name TEXT NOT NULL DEFAULT '',"
         "  created_at    INTEGER NOT NULL,"
         "  PRIMARY KEY (image_id, version)"
         ")");

    // Stage 4: private images, apps, audit log
    if (!hasColumn("images", "access")) exec("ALTER TABLE images ADD COLUMN access TEXT NOT NULL DEFAULT 'public'");
    exec("CREATE TABLE IF NOT EXISTS apps ("
         "  id           TEXT PRIMARY KEY,"
         "  name         TEXT NOT NULL,"
         "  permissions  TEXT NOT NULL,"
         "  salt         TEXT NOT NULL,"
         "  created_at   INTEGER NOT NULL,"
         "  last_used_at INTEGER NOT NULL DEFAULT 0,"
         "  revoked_at   INTEGER NOT NULL DEFAULT 0"
         ")");
    exec("CREATE TABLE IF NOT EXISTS audit_log ("
         "  id     INTEGER PRIMARY KEY AUTOINCREMENT,"
         "  at     INTEGER NOT NULL,"
         "  actor  TEXT NOT NULL,"
         "  action TEXT NOT NULL,"
         "  target TEXT NOT NULL DEFAULT '',"
         "  ip     TEXT NOT NULL DEFAULT '',"
         "  detail TEXT NOT NULL DEFAULT ''"
         ")");
    exec("CREATE INDEX IF NOT EXISTS audit_at ON audit_log(at)");
}

bool SqliteMetadataStore::hasColumn(const char *table, const char *column) const {
    Stmt s(db_, (std::string("SELECT 1 FROM pragma_table_info('") + table + "') WHERE name = ?").c_str());
    s.bind(1, std::string(column));
    return s.step();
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
           "INSERT INTO images (id, format, mime, width, height, bytes, storage_key, original_name, created_at, version, "
           "updated_at, deleted_at, access) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    s.bind(1, r.id).bind(2, r.format).bind(3, r.mime).bind(4, std::int64_t{r.width}).bind(5, std::int64_t{r.height});
    s.bind(6, static_cast<std::int64_t>(r.bytes)).bind(7, r.storageKey).bind(8, r.originalName).bind(9, r.createdAt);
    s.bind(10, std::int64_t{r.version}).bind(11, r.updatedAt ? r.updatedAt : r.createdAt).bind(12, r.deletedAt);
    s.bind(13, r.access.empty() ? std::string("public") : r.access);
    s.step();
}

std::optional<ImageRecord> SqliteMetadataStore::findWhere(const std::string &id, const char *extra) const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, (std::string("SELECT ") + COLUMNS + " FROM images WHERE id = ?" + extra).c_str());
    s.bind(1, id);
    if (!s.step()) return std::nullopt;
    return readRow(s);
}

std::optional<ImageRecord> SqliteMetadataStore::find(const std::string &id) const {
    return findWhere(id, " AND deleted_at = 0");
}

std::optional<ImageRecord> SqliteMetadataStore::findAny(const std::string &id) const { return findWhere(id, ""); }

bool SqliteMetadataStore::remove(const std::string &id) {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, "DELETE FROM images WHERE id = ?");
    s.bind(1, id);
    s.step();
    return sqlite3_changes(db_) > 0;
}

std::vector<ImageRecord> SqliteMetadataStore::list(int limit, int offset) const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, (std::string("SELECT ") + COLUMNS + " FROM images WHERE deleted_at = 0 ORDER BY created_at DESC, id DESC LIMIT ? OFFSET ?").c_str());
    s.bind(1, std::int64_t{limit}).bind(2, std::int64_t{offset});
    std::vector<ImageRecord> out;
    while (s.step()) out.push_back(readRow(s));
    return out;
}

std::int64_t SqliteMetadataStore::count() const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, "SELECT COUNT(*) FROM images WHERE deleted_at = 0");
    s.step();
    return s.int64(0);
}

bool SqliteMetadataStore::setDeleted(const std::string &id, std::int64_t when) {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, "UPDATE images SET deleted_at = ? WHERE id = ?");
    s.bind(1, when).bind(2, id);
    s.step();
    return sqlite3_changes(db_) > 0;
}

std::vector<ImageRecord> SqliteMetadataStore::listTrash(int limit, int offset) const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, (std::string("SELECT ") + COLUMNS +
                 " FROM images WHERE deleted_at != 0 ORDER BY deleted_at DESC, id DESC LIMIT ? OFFSET ?")
                    .c_str());
    s.bind(1, std::int64_t{limit}).bind(2, std::int64_t{offset});
    std::vector<ImageRecord> out;
    while (s.step()) out.push_back(readRow(s));
    return out;
}

std::int64_t SqliteMetadataStore::countTrash() const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, "SELECT COUNT(*) FROM images WHERE deleted_at != 0");
    s.step();
    return s.int64(0);
}

std::vector<ImageRecord> SqliteMetadataStore::trashedBefore(std::int64_t before, int limit) const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, (std::string("SELECT ") + COLUMNS +
                 " FROM images WHERE deleted_at != 0 AND deleted_at < ? ORDER BY deleted_at ASC, id LIMIT ?")
                    .c_str());
    s.bind(1, before).bind(2, std::int64_t{limit});
    std::vector<ImageRecord> out;
    while (s.step()) out.push_back(readRow(s));
    return out;
}

void SqliteMetadataStore::replaceCurrent(const ImageRecord &c, const VersionRecord &p) {
    std::lock_guard<std::mutex> lk(m_);
    transaction(db_, [&] {
        Stmt v(db_, (std::string("INSERT INTO image_versions (") + VCOLUMNS + ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)").c_str());
        v.bind(1, p.imageId).bind(2, std::int64_t{p.version}).bind(3, p.format).bind(4, p.mime);
        v.bind(5, std::int64_t{p.width}).bind(6, std::int64_t{p.height}).bind(7, static_cast<std::int64_t>(p.bytes));
        v.bind(8, p.storageKey).bind(9, p.originalName).bind(10, p.createdAt);
        v.step();
        Stmt u(db_,
               "UPDATE images SET format = ?, mime = ?, width = ?, height = ?, bytes = ?, storage_key = ?, "
               "original_name = ?, version = ?, updated_at = ? WHERE id = ?");
        u.bind(1, c.format).bind(2, c.mime).bind(3, std::int64_t{c.width}).bind(4, std::int64_t{c.height});
        u.bind(5, static_cast<std::int64_t>(c.bytes)).bind(6, c.storageKey).bind(7, c.originalName);
        u.bind(8, std::int64_t{c.version}).bind(9, c.updatedAt).bind(10, c.id);
        u.step();
        if (sqlite3_changes(db_) == 0) throw MetadataError("replace: image " + c.id + " does not exist");
    });
}

std::vector<VersionRecord> SqliteMetadataStore::versions(const std::string &id) const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, (std::string("SELECT ") + VCOLUMNS + " FROM image_versions WHERE image_id = ? ORDER BY version DESC").c_str());
    s.bind(1, id);
    std::vector<VersionRecord> out;
    while (s.step()) out.push_back(readVersion(s));
    return out;
}

std::optional<VersionRecord> SqliteMetadataStore::findVersion(const std::string &id, int version) const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, (std::string("SELECT ") + VCOLUMNS + " FROM image_versions WHERE image_id = ? AND version = ?").c_str());
    s.bind(1, id).bind(2, std::int64_t{version});
    if (!s.step()) return std::nullopt;
    return readVersion(s);
}

bool SqliteMetadataStore::removeVersion(const std::string &id, int version) {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, "DELETE FROM image_versions WHERE image_id = ? AND version = ?");
    s.bind(1, id).bind(2, std::int64_t{version});
    s.step();
    return sqlite3_changes(db_) > 0;
}

bool SqliteMetadataStore::rename(const std::string &from, const std::string &to) {
    std::lock_guard<std::mutex> lk(m_);
    bool changed = false;
    transaction(db_, [&] {
        {
            Stmt d(db_, "DELETE FROM derived WHERE image_id = ?");
            d.bind(1, from);
            d.step();
        }
        Stmt u(db_, "UPDATE images SET id = ? WHERE id = ?");  // image_versions follow (ON UPDATE CASCADE)
        u.bind(1, to).bind(2, from);
        try {
            u.step();
        } catch (const MetadataError &) {
            throw MetadataError("an image with id '" + to + "' already exists");
        }
        changed = sqlite3_changes(db_) > 0;
    });
    return changed;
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

bool SqliteMetadataStore::setAccess(const std::string &id, const std::string &access) {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, "UPDATE images SET access = ? WHERE id = ?");
    s.bind(1, access).bind(2, id);
    s.step();
    return sqlite3_changes(db_) > 0;
}

void SqliteMetadataStore::insertApp(const AppRecord &a) {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, (std::string("INSERT INTO apps (") + ACOLUMNS + ") VALUES (?, ?, ?, ?, ?, ?, ?)").c_str());
    s.bind(1, a.id).bind(2, a.name).bind(3, a.permissions).bind(4, a.salt).bind(5, a.createdAt).bind(6, a.lastUsedAt);
    s.bind(7, a.revokedAt);
    s.step();
}

std::optional<AppRecord> SqliteMetadataStore::findApp(const std::string &id) const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, (std::string("SELECT ") + ACOLUMNS + " FROM apps WHERE id = ?").c_str());
    s.bind(1, id);
    if (!s.step()) return std::nullopt;
    return readApp(s);
}

std::vector<AppRecord> SqliteMetadataStore::listApps() const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, (std::string("SELECT ") + ACOLUMNS + " FROM apps ORDER BY created_at DESC, id").c_str());
    std::vector<AppRecord> out;
    while (s.step()) out.push_back(readApp(s));
    return out;
}

bool SqliteMetadataStore::updateApp(const AppRecord &a) {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, "UPDATE apps SET name = ?, permissions = ?, salt = ?, revoked_at = ? WHERE id = ?");
    s.bind(1, a.name).bind(2, a.permissions).bind(3, a.salt).bind(4, a.revokedAt).bind(5, a.id);
    s.step();
    return sqlite3_changes(db_) > 0;
}

void SqliteMetadataStore::touchApp(const std::string &id, std::int64_t when) {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, "UPDATE apps SET last_used_at = ? WHERE id = ?");
    s.bind(1, when).bind(2, id);
    s.step();
}

void SqliteMetadataStore::appendAudit(const std::vector<AuditEntry> &entries) {
    if (entries.empty()) return;
    std::lock_guard<std::mutex> lk(m_);
    transaction(db_, [&] {
        for (const auto &e : entries) {
            Stmt s(db_, "INSERT INTO audit_log (at, actor, action, target, ip, detail) VALUES (?, ?, ?, ?, ?, ?)");
            s.bind(1, e.at).bind(2, e.actor).bind(3, e.action).bind(4, e.target).bind(5, e.ip).bind(6, e.detail);
            s.step();
        }
    });
}

namespace {
std::string auditWhere(const AuditQuery &q) {
    std::string w = " WHERE 1 = 1";
    if (!q.action.empty()) w += " AND action = ?";
    if (!q.actor.empty()) w += " AND actor = ?";
    return w;
}
int bindAudit(Stmt &s, const AuditQuery &q) {
    int i = 1;
    if (!q.action.empty()) s.bind(i++, q.action);
    if (!q.actor.empty()) s.bind(i++, q.actor);
    return i;
}
}  // namespace

std::vector<AuditEntry> SqliteMetadataStore::listAudit(const AuditQuery &q) const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, ("SELECT id, at, actor, action, target, ip, detail FROM audit_log" + auditWhere(q) +
                 " ORDER BY id DESC LIMIT ? OFFSET ?")
                    .c_str());
    int i = bindAudit(s, q);
    s.bind(i, std::int64_t{q.limit}).bind(i + 1, std::int64_t{q.offset});
    std::vector<AuditEntry> out;
    while (s.step()) {
        AuditEntry e;
        e.id = s.int64(0);
        e.at = s.int64(1);
        e.actor = s.text(2);
        e.action = s.text(3);
        e.target = s.text(4);
        e.ip = s.text(5);
        e.detail = s.text(6);
        out.push_back(std::move(e));
    }
    return out;
}

std::int64_t SqliteMetadataStore::countAudit(const AuditQuery &q) const {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, ("SELECT COUNT(*) FROM audit_log" + auditWhere(q)).c_str());
    bindAudit(s, q);
    s.step();
    return s.int64(0);
}

std::int64_t SqliteMetadataStore::pruneAudit(std::int64_t before) {
    std::lock_guard<std::mutex> lk(m_);
    Stmt s(db_, "DELETE FROM audit_log WHERE at < ?");
    s.bind(1, before);
    s.step();
    return sqlite3_changes(db_);
}

}  // namespace imagepp::metadata
