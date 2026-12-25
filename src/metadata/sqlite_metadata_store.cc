#include "metadata/sqlite_metadata_store.hpp"

#include <libpq-fe.h>
#include <sqlite3.h>

#include <cstdlib>
#include <ctime>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <regex>
#include <unordered_map>

#include <algorithm>
#include <chrono>
#include <filesystem>

#include "config/config.hpp"

namespace imagepp::metadata {

namespace {

// ---- one connection: SQLite (a file) or PostgreSQL (Stage 8b). The SQL below is written once, for
// SQLite; pgSql() turns it into PostgreSQL ( ? -> $n, INSERT OR IGNORE -> ON CONFLICT DO NOTHING,
// LIKE -> ILIKE (SQLite's LIKE ignores case), group_concat -> string_agg, INTEGER -> BIGINT ...).
}  // namespace

struct Db {
    sqlite3 *lite = nullptr;
    PGconn *pg = nullptr;  // the first PostgreSQL connection (also says "this is PostgreSQL")
    std::string url;
    // PostgreSQL (0.22.0): a pool of up to `poolMax` connections (PG_POOL_SIZE), opened when needed.
    // Every call of the store leases one for its whole length (statements, transactions); before,
    // one connection behind one mutex ran everything one after the other.
    std::mutex poolM;
    std::condition_variable poolCv;
    std::vector<PGconn *> idle;
    std::vector<PGconn *> all;
    int poolMax = 4;
    int opened = 0;   // connections open now (idle + leased)
    int leased = 0;   // leased now (for tests / stats)
    int highest = 0;  // most leased at once
};

namespace {

bool isPg(const Db *db) { return db->pg != nullptr; }

// what this thread is using right now: one leased connection, and the rows its last statement changed
thread_local Db *tlsDb = nullptr;
thread_local PGconn *tlsConn = nullptr;
thread_local std::int64_t tlsChanges = 0;

PGconn *openPg(const std::string &url) {
    PGconn *c = PQconnectdb(url.c_str());
    if (PQstatus(c) != CONNECTION_OK) {
        std::string msg = PQerrorMessage(c);
        PQfinish(c);
        throw MetadataError("cannot connect to PostgreSQL: " + msg);
    }
    PGresult *r = PQexec(c, "SET client_min_messages = warning");
    PQclear(r);
    return c;
}

// SQLite: the store's mutex (one connection). PostgreSQL: a connection of the pool for this thread
// until the end of the call (a call inside a call keeps using the same one).
class Lease {
  public:
    Lease(Db *db, std::mutex &m) : db_(db) {
        if (!isPg(db)) {
            lock_ = std::unique_lock<std::mutex>(m);
            return;
        }
        if (tlsDb == db && tlsConn) return;  // already leased by this thread
        std::unique_lock<std::mutex> lk(db->poolM);
        db->poolCv.wait(lk, [db] { return !db->idle.empty() || db->opened < db->poolMax; });
        PGconn *c = nullptr;
        if (!db->idle.empty()) {
            c = db->idle.back();
            db->idle.pop_back();
        } else {
            db->opened++;
            lk.unlock();
            try {
                c = openPg(db->url);
            } catch (...) {
                lk.lock();
                db->opened--;
                db->poolCv.notify_one();
                throw;
            }
            lk.lock();
            db->all.push_back(c);
        }
        db->leased++;
        db->highest = std::max(db->highest, db->leased);
        lk.unlock();
        tlsDb = db;
        tlsConn = c;
        owner_ = true;
    }
    ~Lease() {
        if (!owner_) return;
        PGconn *c = tlsConn;
        tlsDb = nullptr;
        tlsConn = nullptr;
        // a connection left inside a transaction (a failed ROLLBACK) or broken is closed, not reused
        bool bad = PQstatus(c) != CONNECTION_OK || PQtransactionStatus(c) != PQTRANS_IDLE;
        if (bad && PQstatus(c) == CONNECTION_OK) {
            PQclear(PQexec(c, "ROLLBACK"));
            bad = PQtransactionStatus(c) != PQTRANS_IDLE;
        }
        std::lock_guard<std::mutex> lk(db_->poolM);
        db_->leased--;
        if (bad && c != db_->pg) {
            db_->all.erase(std::remove(db_->all.begin(), db_->all.end(), c), db_->all.end());
            db_->opened--;
            PQfinish(c);
        } else {
            db_->idle.push_back(c);  // the first one is kept (pgCheck resets it on the next use)
        }
        db_->poolCv.notify_one();
    }
    Lease(const Lease &) = delete;
    Lease &operator=(const Lease &) = delete;

  private:
    Db *db_;
    std::unique_lock<std::mutex> lock_;
    bool owner_ = false;
};

std::string pgSql(const std::string &in) {
    std::string s = in;
    auto replaceAll = [&](const std::string &from, const std::string &to) {
        std::size_t p = 0;
        while ((p = s.find(from, p)) != std::string::npos) {
            s.replace(p, from.size(), to);
            p += to.size();
        }
    };
    bool ignore = s.find("INSERT OR IGNORE INTO") != std::string::npos;
    replaceAll("INSERT OR IGNORE INTO", "INSERT INTO");
    replaceAll("group_concat(tag, ',')", "string_agg(tag, ',' ORDER BY tag)");
    replaceAll(" LIKE ", " ILIKE ");
    replaceAll("INTEGER PRIMARY KEY AUTOINCREMENT", "BIGSERIAL PRIMARY KEY");
    static const std::regex integer("\\bINTEGER\\b");
    s = std::regex_replace(s, integer, "BIGINT");
    // tables that SQLite gives a hidden rowid: an explicit one
    for (const char *t : {"webhook_attempts", "sessions"}) {
        std::string head = std::string("CREATE TABLE IF NOT EXISTS ") + t + " (";
        if (s.rfind(head, 0) == 0) s.insert(head.size(), "rowid BIGSERIAL, ");
    }
    if (ignore) s += " ON CONFLICT DO NOTHING";
    // ? -> $1, $2 ... (outside quotes)
    std::string out;
    int n = 0;
    bool quoted = false;
    for (char c : s) {
        if (c == '\'') quoted = !quoted;
        if (c == '?' && !quoted) out += "$" + std::to_string(++n);
        else out += c;
    }
    return out;
}

// the translation of a statement, made once (0.21.1: was a regex run on every statement)
std::string pgSqlCached(const char *in) {
    static std::mutex m;
    static std::unordered_map<std::string, std::string> done;
    std::string key(in);
    {
        std::lock_guard<std::mutex> lk(m);
        auto it = done.find(key);
        if (it != done.end()) return it->second;
    }
    std::string out = pgSql(key);
    std::lock_guard<std::mutex> lk(m);
    if (done.size() >= 4096) done.clear();  // statements built with values in them can't grow it forever
    done.emplace(std::move(key), out);
    return out;
}

void pgCheck(PGconn *c) {
    if (PQstatus(c) != CONNECTION_OK) {
        PQreset(c);
        if (PQstatus(c) != CONNECTION_OK) throw MetadataError(std::string("postgres: ") + PQerrorMessage(c));
    }
}

PGresult *pgRun(Db *db, const std::string &sql, const std::vector<std::string> &params) {
    std::mutex unused;
    std::optional<Lease> own;  // a statement outside a store call (the constructor): lease for it alone
    if (!(tlsDb == db && tlsConn)) own.emplace(db, unused);
    PGconn *c = tlsConn;
    pgCheck(c);
    std::vector<const char *> values;
    for (const auto &p : params) values.push_back(p.c_str());
    PGresult *r = PQexecParams(c, sql.c_str(), static_cast<int>(values.size()), nullptr, values.data(), nullptr, nullptr, 0);
    auto st = PQresultStatus(r);
    if (st != PGRES_COMMAND_OK && st != PGRES_TUPLES_OK) {
        std::string msg = PQresultErrorMessage(r);
        PQclear(r);
        throw MetadataError("postgres: " + msg);
    }
    const char *ct = PQcmdTuples(r);
    tlsChanges = ct && *ct ? std::strtoll(ct, nullptr, 10) : 0;
    return r;
}

// a prepared statement (SQLite) / a query with parameters (PostgreSQL)
class Stmt {
  public:
    Stmt(Db *db, const char *sql) : db_(db) {
        if (isPg(db)) {
            sql_ = pgSqlCached(sql);
            return;
        }
        if (sqlite3_prepare_v2(db->lite, sql, -1, &s_, nullptr) != SQLITE_OK)
            throw MetadataError(std::string("sqlite prepare failed: ") + sqlite3_errmsg(db->lite));
    }
    ~Stmt() {
        if (s_) sqlite3_finalize(s_);
        if (res_) PQclear(res_);
    }
    Stmt(const Stmt &) = delete;
    Stmt &operator=(const Stmt &) = delete;

    Stmt &bind(int i, const std::string &v) {
        if (!s_) {
            if (params_.size() < static_cast<std::size_t>(i)) params_.resize(i);
            params_[i - 1] = v;
        } else
            sqlite3_bind_text(s_, i, v.data(), static_cast<int>(v.size()), SQLITE_TRANSIENT);
        return *this;
    }
    Stmt &bind(int i, std::int64_t v) {
        if (!s_) return bind(i, std::to_string(v));
        sqlite3_bind_int64(s_, i, v);
        return *this;
    }
    bool step() {  // true: a row is ready
        if (!s_) {
            if (!res_) {
                res_ = pgRun(db_, sql_, params_);
                row_ = 0;
            } else
                row_++;
            return row_ < PQntuples(res_);
        }
        int rc = sqlite3_step(s_);
        if (rc == SQLITE_ROW) return true;
        if (rc == SQLITE_DONE) {
            tlsChanges = sqlite3_changes(db_->lite);
            return false;
        }
        throw MetadataError(std::string("sqlite: ") + sqlite3_errmsg(db_->lite));
    }
    void reset() {  // run again with new bindings
        if (s_) sqlite3_reset(s_);
        if (res_) PQclear(res_);
        res_ = nullptr;
    }
    std::string text(int col) const {
        if (!s_) return PQgetisnull(res_, row_, col) ? std::string() : std::string(PQgetvalue(res_, row_, col), PQgetlength(res_, row_, col));
        auto *p = sqlite3_column_text(s_, col);
        return p ? std::string(reinterpret_cast<const char *>(p), sqlite3_column_bytes(s_, col)) : std::string();
    }
    std::int64_t int64(int col) const {
        if (!s_) {
            if (PQgetisnull(res_, row_, col)) return 0;
            const char *v = PQgetvalue(res_, row_, col);
            if (v[0] == 't' && v[1] == 0) return 1;  // a boolean
            if (v[0] == 'f' && v[1] == 0) return 0;
            return static_cast<std::int64_t>(std::strtod(v, nullptr));  // integers, and numeric sums
        }
        return sqlite3_column_int64(s_, col);
    }

  private:
    Db *db_;
    sqlite3_stmt *s_ = nullptr;
    std::string sql_;
    std::vector<std::string> params_;
    PGresult *res_ = nullptr;
    int row_ = 0;
};

std::int64_t changes(Db *) { return tlsChanges; }

const char *COLUMNS =
    "id, format, mime, width, height, bytes, storage_key, original_name, created_at, version, updated_at, deleted_at, "
    "access, folder, context, content_hash, placeholder, pages, duration_ms, loop_count, "
    "moderation, moderated_by, moderated_at, moderation_reason, analysis, ocr_text, media, "
    "(SELECT group_concat(tag, ',') FROM image_tags WHERE image_tags.image_id = images.id)";
const char *PCOLUMNS = "name, settings, created_at, updated_at";
const char *NCOLUMNS = "name, transformation, allow_unsigned, created_at, updated_at";

std::vector<std::string> splitTags(const std::string &csv) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start < csv.size()) {
        auto comma = csv.find(',', start);
        if (comma == std::string::npos) comma = csv.size();
        if (comma > start) out.push_back(csv.substr(start, comma - start));
        start = comma + 1;
    }
    std::sort(out.begin(), out.end());
    return out;
}
const char *ACOLUMNS = "id, name, permissions, salt, created_at, last_used_at, revoked_at";
const char *VCOLUMNS = "image_id, version, format, mime, width, height, bytes, storage_key, original_name, created_at, media";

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
    r.folder = s.text(13);
    r.context = s.text(14);
    r.contentHash = s.text(15);
    r.placeholder = s.text(16);
    r.pages = static_cast<int>(s.int64(17));
    if (r.pages < 1) r.pages = 1;
    r.durationMs = s.int64(18);
    r.loop = static_cast<int>(s.int64(19));
    r.moderation = s.text(20);
    if (r.moderation.empty()) r.moderation = "approved";
    r.moderatedBy = s.text(21);
    r.moderatedAt = s.int64(22);
    r.moderationReason = s.text(23);
    r.analysis = s.text(24);
    r.ocrText = s.text(25);
    r.media = s.text(26);
    r.tags = splitTags(s.text(27));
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
    v.media = s.text(10);
    return v;
}

void rawExec(Db *db, const std::string &sql) {
    if (isPg(db)) {
        PQclear(pgRun(db, pgSql(sql), {}));
        return;
    }
    char *err = nullptr;
    if (sqlite3_exec(db->lite, sql.c_str(), nullptr, nullptr, &err) != SQLITE_OK) {
        std::string msg = err ? err : "unknown error";
        sqlite3_free(err);
        throw MetadataError("sqlite: " + msg);
    }
}

// BEGIN IMMEDIATE ... COMMIT (PostgreSQL: BEGIN), rolled back if anything throws
template <class F>
void transaction(Db *db, F &&f) {
    rawExec(db, isPg(db) ? "BEGIN" : "BEGIN IMMEDIATE");
    try {
        f();
        rawExec(db, "COMMIT");
    } catch (...) {
        try {
            rawExec(db, "ROLLBACK");
        } catch (...) {
        }
        throw;
    }
}

}  // namespace

SqliteMetadataStore::SqliteMetadataStore(const std::string &path, int pgPool) : db_(new Db) {
    std::optional<Lease> setup;  // PostgreSQL: the first connection for the whole setup (the advisory lock is per connection)
    if (path.rfind("postgres://", 0) == 0 || path.rfind("postgresql://", 0) == 0) {
        db_->url = path;
        db_->poolMax = std::clamp(pgPool, 1, 64);
        try {
            db_->pg = openPg(path);
        } catch (...) {
            delete db_;
            db_ = nullptr;
            throw;
        }
        db_->all.push_back(db_->pg);
        db_->idle.push_back(db_->pg);
        db_->opened = 1;
        setup.emplace(db_, m_);
        // one server makes the tables at a time (several imagepp servers may start together)
        exec("SELECT pg_advisory_lock(728374)");
    } else {
        namespace fs = std::filesystem;
        fs::path p(path);
        if (p.has_parent_path()) {
            std::error_code ec;
            fs::create_directories(p.parent_path(), ec);
            if (ec) {
                delete db_;
                db_ = nullptr;
                throw MetadataError("cannot create folder for " + path + ": " + ec.message());
            }
        }
        if (sqlite3_open_v2(path.c_str(), &db_->lite, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) !=
            SQLITE_OK) {
            std::string msg = db_->lite ? sqlite3_errmsg(db_->lite) : "out of memory";
            sqlite3_close(db_->lite);
            delete db_;
            db_ = nullptr;
            throw MetadataError("cannot open database " + path + ": " + msg);
        }
        sqlite3_busy_timeout(db_->lite, 5000);
        exec("PRAGMA journal_mode=WAL");   // readers don't block the writer
        exec("PRAGMA synchronous=NORMAL");  // safe with WAL, much faster than FULL
        exec("PRAGMA foreign_keys=ON");
    }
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
    // 0.27.0: only the trash in this index. One over every row (images_deleted_at) made SQLite list a
    // folder by reading every live image (they all have deleted_at = 0): 7,500 photos 3.7 ms, 19,000
    // photos 10.7 ms and more per list (load test). Live rows: images_live / images_folder_live below.
    exec("CREATE INDEX IF NOT EXISTS images_trash ON images(deleted_at) WHERE deleted_at <> 0");
    exec("DROP INDEX IF EXISTS images_deleted_at");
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

    // Stage 5 + 6: folders, tags, custom metadata, duplicates, presets, named transforms, placeholders
    if (!hasColumn("images", "folder")) exec("ALTER TABLE images ADD COLUMN folder TEXT NOT NULL DEFAULT ''");
    if (!hasColumn("images", "context")) exec("ALTER TABLE images ADD COLUMN context TEXT NOT NULL DEFAULT ''");
    if (!hasColumn("images", "content_hash")) exec("ALTER TABLE images ADD COLUMN content_hash TEXT NOT NULL DEFAULT ''");
    if (!hasColumn("images", "placeholder")) exec("ALTER TABLE images ADD COLUMN placeholder TEXT NOT NULL DEFAULT ''");
    // Stage 10b: frames of an animation / pages of a PDF
    if (!hasColumn("images", "pages")) exec("ALTER TABLE images ADD COLUMN pages INTEGER NOT NULL DEFAULT 1");
    if (!hasColumn("images", "duration_ms")) exec("ALTER TABLE images ADD COLUMN duration_ms INTEGER NOT NULL DEFAULT 0");
    if (!hasColumn("images", "loop_count")) exec("ALTER TABLE images ADD COLUMN loop_count INTEGER NOT NULL DEFAULT 0");
    exec("CREATE INDEX IF NOT EXISTS images_folder ON images(folder)");
    exec("CREATE INDEX IF NOT EXISTS images_hash ON images(content_hash)");
    // 0.27.0: lists and their totals read these indexes only (no rows): a folder (also with its
    // sub-folders: folder = x OR x/ <= folder < x0), and everything, newest first
    exec("CREATE INDEX IF NOT EXISTS images_folder_live ON images(folder, deleted_at, created_at, id)");
    exec("CREATE INDEX IF NOT EXISTS images_live ON images(created_at, id) WHERE deleted_at = 0");
    exec("CREATE TABLE IF NOT EXISTS image_tags ("
         "  image_id TEXT NOT NULL REFERENCES images(id) ON DELETE CASCADE ON UPDATE CASCADE,"
         "  tag      TEXT NOT NULL,"
         "  PRIMARY KEY (image_id, tag)"
         ")");
    exec("CREATE INDEX IF NOT EXISTS image_tags_tag ON image_tags(tag)");
    exec("CREATE TABLE IF NOT EXISTS presets ("
         "  name TEXT PRIMARY KEY, settings TEXT NOT NULL, created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL)");
    exec("CREATE TABLE IF NOT EXISTS named_transforms ("
         "  name TEXT PRIMARY KEY, transformation TEXT NOT NULL, allow_unsigned INTEGER NOT NULL DEFAULT 1,"
         "  created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL)");
    exec("CREATE TABLE IF NOT EXISTS mappings ("
         "  name TEXT PRIMARY KEY, settings TEXT NOT NULL, created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL)");
    exec("CREATE TABLE IF NOT EXISTS watermarks ("
         "  name TEXT PRIMARY KEY, settings TEXT NOT NULL, created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL)");
    // Stage 10c: moderation (older images count as approved) + webhooks
    if (!hasColumn("images", "moderation")) exec("ALTER TABLE images ADD COLUMN moderation TEXT NOT NULL DEFAULT 'approved'");
    if (!hasColumn("images", "moderated_by")) exec("ALTER TABLE images ADD COLUMN moderated_by TEXT NOT NULL DEFAULT ''");
    if (!hasColumn("images", "moderated_at")) exec("ALTER TABLE images ADD COLUMN moderated_at INTEGER NOT NULL DEFAULT 0");
    if (!hasColumn("images", "moderation_reason"))
        exec("ALTER TABLE images ADD COLUMN moderation_reason TEXT NOT NULL DEFAULT ''");
    exec("CREATE INDEX IF NOT EXISTS images_moderation ON images(moderation, moderated_at)");
    // Stage 10d: what the AI found (JSON) + the text in the picture (searchable)
    if (!hasColumn("images", "analysis")) exec("ALTER TABLE images ADD COLUMN analysis TEXT NOT NULL DEFAULT ''");
    if (!hasColumn("images", "ocr_text")) exec("ALTER TABLE images ADD COLUMN ocr_text TEXT NOT NULL DEFAULT ''");
    // Stage 11: video / audio summary
    if (!hasColumn("images", "media")) exec("ALTER TABLE images ADD COLUMN media TEXT NOT NULL DEFAULT ''");
    if (!hasColumn("image_versions", "media")) exec("ALTER TABLE image_versions ADD COLUMN media TEXT NOT NULL DEFAULT ''");
    exec("CREATE TABLE IF NOT EXISTS webhooks ("
         "  id TEXT PRIMARY KEY, url TEXT NOT NULL, events TEXT NOT NULL DEFAULT '*', enabled INTEGER NOT NULL DEFAULT 1,"
         "  description TEXT NOT NULL DEFAULT '', salt TEXT NOT NULL, created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL)");
    exec("CREATE TABLE IF NOT EXISTS webhook_deliveries ("
         "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
         "  webhook_id TEXT NOT NULL REFERENCES webhooks(id) ON DELETE CASCADE,"
         "  event_id TEXT NOT NULL, type TEXT NOT NULL, payload TEXT NOT NULL,"
         "  status TEXT NOT NULL DEFAULT 'pending', attempts INTEGER NOT NULL DEFAULT 0,"
         "  next_attempt_at INTEGER NOT NULL DEFAULT 0, last_status INTEGER NOT NULL DEFAULT 0,"
         "  last_error TEXT NOT NULL DEFAULT '', last_duration_ms INTEGER NOT NULL DEFAULT 0,"
         "  created_at INTEGER NOT NULL, delivered_at INTEGER NOT NULL DEFAULT 0)");
    exec("CREATE INDEX IF NOT EXISTS webhook_deliveries_due ON webhook_deliveries(status, next_attempt_at)");
    exec("CREATE INDEX IF NOT EXISTS webhook_deliveries_hook ON webhook_deliveries(webhook_id, id)");
    exec("CREATE TABLE IF NOT EXISTS webhook_attempts ("
         "  delivery_id INTEGER NOT NULL REFERENCES webhook_deliveries(id) ON DELETE CASCADE,"
         "  at INTEGER NOT NULL, status INTEGER NOT NULL DEFAULT 0, error TEXT NOT NULL DEFAULT '',"
         "  duration_ms INTEGER NOT NULL DEFAULT 0)");
    exec("CREATE INDEX IF NOT EXISTS webhook_attempts_delivery ON webhook_attempts(delivery_id)");
    // Stage 9: dashboard logins + daily usage counters
    exec("CREATE TABLE IF NOT EXISTS sessions ("
         "  token_hash TEXT PRIMARY KEY, actor TEXT NOT NULL, salt TEXT NOT NULL, csrf TEXT NOT NULL,"
         "  ip TEXT NOT NULL DEFAULT '', user_agent TEXT NOT NULL DEFAULT '',"
         "  created_at INTEGER NOT NULL, last_seen_at INTEGER NOT NULL, expires_at INTEGER NOT NULL)");
    exec("CREATE INDEX IF NOT EXISTS sessions_actor ON sessions(actor, created_at)");
    // 0.21.1: Media Library widget tokens apart from dashboard logins (own limit, no idle timeout)
    if (!hasColumn("sessions", "kind")) exec("ALTER TABLE sessions ADD COLUMN kind TEXT NOT NULL DEFAULT 'login'");
    exec("CREATE TABLE IF NOT EXISTS usage_daily ("
         "  day TEXT NOT NULL, actor TEXT NOT NULL,"
         "  api_calls INTEGER NOT NULL DEFAULT 0, uploads INTEGER NOT NULL DEFAULT 0, upload_bytes INTEGER NOT NULL DEFAULT 0,"
         "  deliveries INTEGER NOT NULL DEFAULT 0, renders INTEGER NOT NULL DEFAULT 0, cache_hits INTEGER NOT NULL DEFAULT 0,"
         "  bytes_served INTEGER NOT NULL DEFAULT 0, PRIMARY KEY (day, actor))");
    // 0.24.0: subtitles / captions / chapters of a video or sound (clean WebVTT)
    exec("CREATE TABLE IF NOT EXISTS media_tracks ("
         "  image_id   TEXT NOT NULL REFERENCES images(id) ON DELETE CASCADE ON UPDATE CASCADE,"
         "  track_id   TEXT NOT NULL, kind TEXT NOT NULL DEFAULT 'subtitles', lang TEXT NOT NULL DEFAULT '',"
         "  label      TEXT NOT NULL DEFAULT '', is_default INTEGER NOT NULL DEFAULT 0, body TEXT NOT NULL,"
         "  cues       INTEGER NOT NULL DEFAULT 0, created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL,"
         "  PRIMARY KEY (image_id, track_id))");
    if (isPg(db_)) exec("SELECT pg_advisory_unlock(728374)");
}

int SqliteMetadataStore::poolSize() const { return db_ && isPg(db_) ? db_->poolMax : 1; }
int SqliteMetadataStore::poolHighest() const {
    if (!db_ || !isPg(db_)) return 1;
    std::lock_guard<std::mutex> lk(db_->poolM);
    return db_->highest;
}
int SqliteMetadataStore::poolOpen() const {
    if (!db_ || !isPg(db_)) return 1;
    std::lock_guard<std::mutex> lk(db_->poolM);
    return db_->opened;
}

std::string SqliteMetadataStore::driver() const { return isPg(db_) ? "postgres" : "sqlite"; }

bool SqliteMetadataStore::hasColumn(const char *table, const char *column) const {
    if (isPg(db_)) {
        Stmt s(db_, "SELECT 1 FROM information_schema.columns WHERE table_schema = current_schema() AND table_name = ? AND column_name = ?");
        s.bind(1, std::string(table)).bind(2, std::string(column));
        return s.step();
    }
    Stmt s(db_, (std::string("SELECT 1 FROM pragma_table_info('") + table + "') WHERE name = ?").c_str());
    s.bind(1, std::string(column));
    return s.step();
}

SqliteMetadataStore::~SqliteMetadataStore() {
    if (!db_) return;
    if (db_->lite) sqlite3_close(db_->lite);
    for (auto *c : db_->all) PQfinish(c);  // the pool (the first connection is one of them)
    delete db_;
}

void SqliteMetadataStore::exec(const char *sql) const { rawExec(db_, sql); }

void SqliteMetadataStore::insert(const ImageRecord &r) {
    Lease lk(db_, m_);
    Stmt s(db_,
           "INSERT INTO images (id, format, mime, width, height, bytes, storage_key, original_name, created_at, version, "
           "updated_at, deleted_at, access, folder, context, content_hash, placeholder, pages, duration_ms, loop_count, "
           "moderation, moderated_by, moderated_at, moderation_reason, analysis, ocr_text, media) "
           "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    s.bind(1, r.id).bind(2, r.format).bind(3, r.mime).bind(4, std::int64_t{r.width}).bind(5, std::int64_t{r.height});
    s.bind(6, static_cast<std::int64_t>(r.bytes)).bind(7, r.storageKey).bind(8, r.originalName).bind(9, r.createdAt);
    s.bind(10, std::int64_t{r.version}).bind(11, r.updatedAt ? r.updatedAt : r.createdAt).bind(12, r.deletedAt);
    s.bind(13, r.access.empty() ? std::string("public") : r.access);
    s.bind(14, r.folder).bind(15, r.context).bind(16, r.contentHash).bind(17, r.placeholder);
    s.bind(18, std::int64_t{std::max(1, r.pages)}).bind(19, r.durationMs).bind(20, std::int64_t{r.loop});
    s.bind(21, r.moderation.empty() ? std::string("approved") : r.moderation).bind(22, r.moderatedBy);
    s.bind(23, r.moderatedAt).bind(24, r.moderationReason).bind(25, r.analysis).bind(26, r.ocrText).bind(27, r.media);
    transaction(db_, [&] {
        s.step();
        for (const auto &t : r.tags) {
            Stmt tg(db_, "INSERT OR IGNORE INTO image_tags (image_id, tag) VALUES (?, ?)");
            tg.bind(1, r.id).bind(2, t);
            tg.step();
        }
    });
}

std::optional<ImageRecord> SqliteMetadataStore::findWhere(const std::string &id, const char *extra) const {
    Lease lk(db_, m_);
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
    Lease lk(db_, m_);
    Stmt s(db_, "DELETE FROM images WHERE id = ?");
    s.bind(1, id);
    s.step();
    return changes(db_) > 0;
}

std::vector<ImageRecord> SqliteMetadataStore::list(int limit, int offset) const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + COLUMNS + " FROM images WHERE deleted_at = 0 ORDER BY created_at DESC, id DESC LIMIT ? OFFSET ?").c_str());
    s.bind(1, std::int64_t{limit}).bind(2, std::int64_t{offset});
    std::vector<ImageRecord> out;
    while (s.step()) out.push_back(readRow(s));
    return out;
}

std::int64_t SqliteMetadataStore::count() const {
    Lease lk(db_, m_);
    Stmt s(db_, "SELECT COUNT(*) FROM images WHERE deleted_at = 0");
    s.step();
    return s.int64(0);
}

bool SqliteMetadataStore::setDeleted(const std::string &id, std::int64_t when) {
    Lease lk(db_, m_);
    Stmt s(db_, "UPDATE images SET deleted_at = ? WHERE id = ?");
    s.bind(1, when).bind(2, id);
    s.step();
    return changes(db_) > 0;
}

std::vector<ImageRecord> SqliteMetadataStore::listTrash(int limit, int offset) const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + COLUMNS +
                 " FROM images WHERE deleted_at != 0 ORDER BY deleted_at DESC, id DESC LIMIT ? OFFSET ?")
                    .c_str());
    s.bind(1, std::int64_t{limit}).bind(2, std::int64_t{offset});
    std::vector<ImageRecord> out;
    while (s.step()) out.push_back(readRow(s));
    return out;
}

std::int64_t SqliteMetadataStore::countTrash() const {
    Lease lk(db_, m_);
    Stmt s(db_, "SELECT COUNT(*) FROM images WHERE deleted_at != 0");
    s.step();
    return s.int64(0);
}

std::vector<ImageRecord> SqliteMetadataStore::trashedBefore(std::int64_t before, int limit) const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + COLUMNS +
                 " FROM images WHERE deleted_at != 0 AND deleted_at < ? ORDER BY deleted_at ASC, id LIMIT ?")
                    .c_str());
    s.bind(1, before).bind(2, std::int64_t{limit});
    std::vector<ImageRecord> out;
    while (s.step()) out.push_back(readRow(s));
    return out;
}

void SqliteMetadataStore::replaceCurrent(const ImageRecord &c, const VersionRecord &p) {
    Lease lk(db_, m_);
    transaction(db_, [&] {
        Stmt v(db_, (std::string("INSERT INTO image_versions (") + VCOLUMNS + ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)").c_str());
        v.bind(11, p.media);
        v.bind(1, p.imageId).bind(2, std::int64_t{p.version}).bind(3, p.format).bind(4, p.mime);
        v.bind(5, std::int64_t{p.width}).bind(6, std::int64_t{p.height}).bind(7, static_cast<std::int64_t>(p.bytes));
        v.bind(8, p.storageKey).bind(9, p.originalName).bind(10, p.createdAt);
        v.step();
        Stmt u(db_,
               "UPDATE images SET format = ?, mime = ?, width = ?, height = ?, bytes = ?, storage_key = ?, "
               "original_name = ?, version = ?, updated_at = ?, content_hash = ?, placeholder = ?, pages = ?, duration_ms = ?, "
               "loop_count = ?, analysis = ?, ocr_text = ?, media = ? WHERE id = ?");
        u.bind(1, c.format).bind(2, c.mime).bind(3, std::int64_t{c.width}).bind(4, std::int64_t{c.height});
        u.bind(5, static_cast<std::int64_t>(c.bytes)).bind(6, c.storageKey).bind(7, c.originalName);
        u.bind(8, std::int64_t{c.version}).bind(9, c.updatedAt).bind(10, c.contentHash).bind(11, c.placeholder);
        u.bind(12, std::int64_t{std::max(1, c.pages)}).bind(13, c.durationMs).bind(14, std::int64_t{c.loop});
        u.bind(15, c.analysis).bind(16, c.ocrText).bind(17, c.media).bind(18, c.id);
        u.step();
        if (changes(db_) == 0) throw MetadataError("replace: image " + c.id + " does not exist");
    });
}

std::vector<VersionRecord> SqliteMetadataStore::versions(const std::string &id) const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + VCOLUMNS + " FROM image_versions WHERE image_id = ? ORDER BY version DESC").c_str());
    s.bind(1, id);
    std::vector<VersionRecord> out;
    while (s.step()) out.push_back(readVersion(s));
    return out;
}

std::optional<VersionRecord> SqliteMetadataStore::findVersion(const std::string &id, int version) const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + VCOLUMNS + " FROM image_versions WHERE image_id = ? AND version = ?").c_str());
    s.bind(1, id).bind(2, std::int64_t{version});
    if (!s.step()) return std::nullopt;
    return readVersion(s);
}

bool SqliteMetadataStore::removeVersion(const std::string &id, int version) {
    Lease lk(db_, m_);
    Stmt s(db_, "DELETE FROM image_versions WHERE image_id = ? AND version = ?");
    s.bind(1, id).bind(2, std::int64_t{version});
    s.step();
    return changes(db_) > 0;
}

bool SqliteMetadataStore::rename(const std::string &from, const std::string &to) {
    Lease lk(db_, m_);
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
        changed = changes(db_) > 0;
    });
    return changed;
}

void SqliteMetadataStore::upsertDerived(const DerivedRecord &r) {
    Lease lk(db_, m_);
    Stmt s(db_,
           "INSERT INTO derived (key, image_id, bytes, created_at, last_access) VALUES (?, ?, ?, ?, ?) "
           "ON CONFLICT(key) DO UPDATE SET bytes = excluded.bytes, last_access = excluded.last_access");
    s.bind(1, r.key).bind(2, r.imageId).bind(3, static_cast<std::int64_t>(r.bytes)).bind(4, r.createdAt).bind(5, r.lastAccess);
    s.step();
}

void SqliteMetadataStore::touchDerived(const std::vector<std::string> &keys, std::int64_t when) {
    if (keys.empty()) return;
    Lease lk(db_, m_);
    exec("BEGIN");
    try {
        Stmt s(db_, "UPDATE derived SET last_access = ? WHERE key = ?");
        for (const auto &k : keys) {
            s.reset();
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
    Lease lk(db_, m_);
    Stmt s(db_, "SELECT COUNT(*), COALESCE(SUM(bytes), 0) FROM derived");
    s.step();
    return {s.int64(0), s.int64(1)};
}

std::vector<DerivedRecord> SqliteMetadataStore::leastRecentlyUsed(int limit) const {
    Lease lk(db_, m_);
    Stmt s(db_, "SELECT key, image_id, bytes, created_at, last_access FROM derived ORDER BY last_access ASC, key LIMIT ?");
    s.bind(1, std::int64_t{limit});
    std::vector<DerivedRecord> out;
    while (s.step())
        out.push_back({s.text(0), s.text(1), static_cast<std::uint64_t>(s.int64(2)), s.int64(3), s.int64(4)});
    return out;
}

void SqliteMetadataStore::removeDerived(const std::vector<std::string> &keys) {
    if (keys.empty()) return;
    Lease lk(db_, m_);
    exec("BEGIN");
    try {
        Stmt s(db_, "DELETE FROM derived WHERE key = ?");
        for (const auto &k : keys) {
            s.reset();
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
    Lease lk(db_, m_);
    Stmt s(db_, "DELETE FROM derived WHERE image_id = ?");
    s.bind(1, imageId);
    s.step();
    return changes(db_);
}

std::int64_t SqliteMetadataStore::removeDerivedPrefix(const std::string &prefix) {
    if (prefix.empty()) return 0;
    Lease lk(db_, m_);
    // substr (not LIKE): ids and tokens may hold '_', which LIKE reads as a wildcard
    std::int64_t bytes = 0;
    {
        Stmt s(db_, "SELECT COALESCE(SUM(bytes), 0) FROM derived WHERE substr(key, 1, ?) = ?");
        s.bind(1, static_cast<std::int64_t>(prefix.size())).bind(2, prefix);
        if (s.step()) bytes = s.int64(0);
    }
    Stmt s(db_, "DELETE FROM derived WHERE substr(key, 1, ?) = ?");
    s.bind(1, static_cast<std::int64_t>(prefix.size())).bind(2, prefix);
    s.step();
    return bytes;
}

std::int64_t SqliteMetadataStore::removeAllDerived() {
    Lease lk(db_, m_);
    Stmt s(db_, "DELETE FROM derived");
    s.step();
    return changes(db_);
}

void SqliteMetadataStore::healthCheck() const {
    Lease lk(db_, m_);
    Stmt s(db_, "SELECT 1");
    s.step();
}

std::shared_ptr<MetadataStore> make(const config::Config &c) {
    if (c.metadataDriver == "sqlite") return std::make_shared<SqliteMetadataStore>(c.dbPath);
    if (c.metadataDriver == "postgres") return std::make_shared<SqliteMetadataStore>(c.databaseUrl, c.pgPoolSize);
    throw MetadataError("unknown metadata driver '" + c.metadataDriver + "'");
}

bool SqliteMetadataStore::setAccess(const std::string &id, const std::string &access) {
    Lease lk(db_, m_);
    Stmt s(db_, "UPDATE images SET access = ? WHERE id = ?");
    s.bind(1, access).bind(2, id);
    s.step();
    return changes(db_) > 0;
}

void SqliteMetadataStore::insertApp(const AppRecord &a) {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("INSERT INTO apps (") + ACOLUMNS + ") VALUES (?, ?, ?, ?, ?, ?, ?)").c_str());
    s.bind(1, a.id).bind(2, a.name).bind(3, a.permissions).bind(4, a.salt).bind(5, a.createdAt).bind(6, a.lastUsedAt);
    s.bind(7, a.revokedAt);
    s.step();
}

std::optional<AppRecord> SqliteMetadataStore::findApp(const std::string &id) const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + ACOLUMNS + " FROM apps WHERE id = ?").c_str());
    s.bind(1, id);
    if (!s.step()) return std::nullopt;
    return readApp(s);
}

std::vector<AppRecord> SqliteMetadataStore::listApps() const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + ACOLUMNS + " FROM apps ORDER BY created_at DESC, id").c_str());
    std::vector<AppRecord> out;
    while (s.step()) out.push_back(readApp(s));
    return out;
}

bool SqliteMetadataStore::updateApp(const AppRecord &a) {
    Lease lk(db_, m_);
    Stmt s(db_, "UPDATE apps SET name = ?, permissions = ?, salt = ?, revoked_at = ? WHERE id = ?");
    s.bind(1, a.name).bind(2, a.permissions).bind(3, a.salt).bind(4, a.revokedAt).bind(5, a.id);
    s.step();
    return changes(db_) > 0;
}

void SqliteMetadataStore::touchApp(const std::string &id, std::int64_t when) {
    Lease lk(db_, m_);
    Stmt s(db_, "UPDATE apps SET last_used_at = ? WHERE id = ?");
    s.bind(1, when).bind(2, id);
    s.step();
}

void SqliteMetadataStore::appendAudit(const std::vector<AuditEntry> &entries) {
    if (entries.empty()) return;
    Lease lk(db_, m_);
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
    Lease lk(db_, m_);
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
    Lease lk(db_, m_);
    Stmt s(db_, ("SELECT COUNT(*) FROM audit_log" + auditWhere(q)).c_str());
    bindAudit(s, q);
    s.step();
    return s.int64(0);
}

std::int64_t SqliteMetadataStore::pruneAudit(std::int64_t before) {
    Lease lk(db_, m_);
    Stmt s(db_, "DELETE FROM audit_log WHERE at < ?");
    s.bind(1, before);
    s.step();
    return changes(db_);
}

// ---------------------------------------------------------------- Stage 5

namespace {

// "a%b_" -> "a\%b\_" for LIKE ... ESCAPE '\'
std::string likeEscape(const std::string &s) {
    std::string out;
    for (char c : s) {
        if (c == '%' || c == '_' || c == '\\') out += '\\';
        out += c;
    }
    return out;
}

struct Where {
    std::string sql;
    std::vector<std::string> texts;     // bound in order (texts and ints interleaved via kinds)
    std::vector<std::int64_t> ints;
    std::vector<char> kinds;            // 't' / 'i'
    void text(const std::string &clause, const std::string &v) {
        sql += clause;
        texts.push_back(v);
        kinds.push_back('t');
    }
    void num(const std::string &clause, std::int64_t v) {
        sql += clause;
        ints.push_back(v);
        kinds.push_back('i');
    }
    int bind(Stmt &s) const {
        int i = 1;
        std::size_t ti = 0, ii = 0;
        for (char k : kinds) {
            if (k == 't') s.bind(i++, texts[ti++]);
            else s.bind(i++, ints[ii++]);
        }
        return i;
    }
};

Where searchWhere(const SearchQuery &q, bool pg) {
    Where w;
    w.sql = " WHERE deleted_at = 0";
    if (q.folder) {
        if (q.recursive && !q.folder->empty()) {
            w.text(" AND (folder = ?", *q.folder);
            if (pg)  // a locale collation does not sort "/" bytewise
                w.text(" OR folder LIKE ? ESCAPE '\\')", likeEscape(*q.folder) + "/%");
            else {  // SQLite (0.27.0): a range the index can read; "0" is the byte after "/"
                w.text(" OR (folder >= ?", *q.folder + "/");
                w.text(" AND folder < ?))", *q.folder + "0");
            }
        } else if (!q.recursive) {
            w.text(" AND folder = ?", *q.folder);
        }
    }
    for (const auto &t : q.allTags) w.text(" AND EXISTS (SELECT 1 FROM image_tags x WHERE x.image_id = images.id AND x.tag = ?)", t);
    if (!q.anyTags.empty()) {
        w.sql += " AND EXISTS (SELECT 1 FROM image_tags x WHERE x.image_id = images.id AND x.tag IN (";
        for (std::size_t i = 0; i < q.anyTags.size(); i++) w.text(i ? ", ?" : "?", q.anyTags[i]);
        w.sql += "))";
    }
    if (!q.format.empty()) w.text(" AND format = ?", q.format);
    if (!q.access.empty()) w.text(" AND access = ?", q.access);
    if (q.kind == "image") w.sql += (" AND COALESCE(media, '') = ''");
    else if (q.kind == "video") w.sql += (" AND COALESCE(media, '') <> '' AND format IN ('mp4', 'mov', 'webm', 'mkv')");
    else if (q.kind == "audio") w.sql += (" AND COALESCE(media, '') <> '' AND format NOT IN ('mp4', 'mov', 'webm', 'mkv')");
    if (!q.moderation.empty()) w.text(" AND moderation = ?", q.moderation);
    if (!q.contentHash.empty()) w.text(" AND content_hash = ?", q.contentHash);
    if (!q.contextKey.empty()) {
        std::string path = pg ? q.contextKey : "$.\"" + q.contextKey + "\"";
        const char *field = pg ? "(context::jsonb ->> ?)" : "json_extract(context, ?)";
        if (q.contextValue.empty()) w.text((std::string(" AND context != '' AND ") + field + " IS NOT NULL").c_str(), path);
        else {
            w.text((std::string(" AND context != '' AND ") + field + " = ?").c_str(), path);
            w.texts.push_back(q.contextValue);
            w.kinds.push_back('t');
        }
    }
    if (!q.text.empty()) {
        std::string pat = "%" + likeEscape(q.text) + "%";
        w.text(" AND (id LIKE ? ESCAPE '\\'", pat);
        w.text(" OR original_name LIKE ? ESCAPE '\\')", pat);
    }
    if (!q.ocr.empty()) w.text(" AND ocr_text LIKE ? ESCAPE '\\'", "%" + likeEscape(q.ocr) + "%");
    if (q.minWidth) w.num(" AND width >= ?", q.minWidth);
    if (q.maxWidth) w.num(" AND width <= ?", q.maxWidth);
    if (q.minHeight) w.num(" AND height >= ?", q.minHeight);
    if (q.maxHeight) w.num(" AND height <= ?", q.maxHeight);
    if (q.minBytes) w.num(" AND bytes >= ?", q.minBytes);
    if (q.maxBytes) w.num(" AND bytes <= ?", q.maxBytes);
    if (q.createdAfter) w.num(" AND created_at >= ?", q.createdAfter);
    if (q.createdBefore) w.num(" AND created_at < ?", q.createdBefore);
    return w;
}

std::int64_t nowSecs() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

}  // namespace

std::vector<ImageRecord> SqliteMetadataStore::search(const SearchQuery &q) const {
    static const char *const sorts[] = {"created_at", "updated_at", "bytes", "width", "height", "id"};
    std::string sort = "created_at";
    for (const char *c : sorts)
        if (q.sort == c) sort = c;
    Lease lk(db_, m_);
    Where w = searchWhere(q, isPg(db_));
    std::string dir = q.ascending ? " ASC" : " DESC";
    std::string order = " ORDER BY " + sort + dir + ", id" + dir;
    // SQLite (0.27.0): the page's ids first, from an index alone, then only those 20 rows (before, every
    // matching row was read and sorted to keep 20)
    std::string sql = isPg(db_) ? std::string("SELECT ") + COLUMNS + " FROM images" + w.sql + order + " LIMIT ? OFFSET ?"
                                : std::string("SELECT ") + COLUMNS + " FROM images WHERE id IN (SELECT id FROM images" + w.sql + order +
                                      " LIMIT ? OFFSET ?)" + order;
    Stmt s(db_, sql.c_str());
    int i = w.bind(s);
    s.bind(i, std::int64_t{q.limit}).bind(i + 1, std::int64_t{q.offset});
    std::vector<ImageRecord> out;
    while (s.step()) out.push_back(readRow(s));
    return out;
}

std::int64_t SqliteMetadataStore::countSearch(const SearchQuery &q) const {
    Lease lk(db_, m_);
    Where w = searchWhere(q, isPg(db_));
    Stmt s(db_, ("SELECT COUNT(*) FROM images" + w.sql).c_str());
    w.bind(s);
    s.step();
    return s.int64(0);
}

bool SqliteMetadataStore::setFolder(const std::string &id, const std::string &folder) {
    Lease lk(db_, m_);
    Stmt s(db_, "UPDATE images SET folder = ? WHERE id = ?");
    s.bind(1, folder).bind(2, id);
    s.step();
    return changes(db_) > 0;
}

std::int64_t SqliteMetadataStore::moveFolder(const std::string &from, const std::string &to) {
    Lease lk(db_, m_);
    std::int64_t n = 0;
    transaction(db_, [&] {
        Stmt a(db_, "UPDATE images SET folder = ? WHERE folder = ?");
        a.bind(1, to).bind(2, from);
        a.step();
        n += changes(db_);
        if (!from.empty()) {
            // sub-folders: "from/x/y" -> "to/x/y"
            Stmt b(db_, "UPDATE images SET folder = ? || substr(folder, ?) WHERE folder LIKE ? ESCAPE '\\'");
            b.bind(1, to).bind(2, static_cast<std::int64_t>(from.size() + 1)).bind(3, likeEscape(from) + "/%");
            b.step();
            n += changes(db_);
        }
    });
    return n;
}

std::vector<FolderCount> SqliteMetadataStore::folders() const {
    Lease lk(db_, m_);
    Stmt s(db_, "SELECT folder, COUNT(*) FROM images WHERE deleted_at = 0 GROUP BY folder ORDER BY folder");
    std::vector<FolderCount> out;
    while (s.step()) out.push_back(FolderCount{s.text(0), s.int64(1)});
    return out;
}

void SqliteMetadataStore::setTags(const std::string &id, const std::vector<std::string> &tags) {
    Lease lk(db_, m_);
    transaction(db_, [&] {
        Stmt d(db_, "DELETE FROM image_tags WHERE image_id = ?");
        d.bind(1, id);
        d.step();
        for (const auto &t : tags) {
            Stmt a(db_, "INSERT OR IGNORE INTO image_tags (image_id, tag) VALUES (?, ?)");
            a.bind(1, id).bind(2, t);
            a.step();
        }
    });
}

void SqliteMetadataStore::addTags(const std::string &id, const std::vector<std::string> &tags) {
    Lease lk(db_, m_);
    transaction(db_, [&] {
        for (const auto &t : tags) {
            Stmt a(db_, "INSERT OR IGNORE INTO image_tags (image_id, tag) VALUES (?, ?)");
            a.bind(1, id).bind(2, t);
            a.step();
        }
    });
}

void SqliteMetadataStore::removeTags(const std::string &id, const std::vector<std::string> &tags) {
    Lease lk(db_, m_);
    transaction(db_, [&] {
        for (const auto &t : tags) {
            Stmt d(db_, "DELETE FROM image_tags WHERE image_id = ? AND tag = ?");
            d.bind(1, id).bind(2, t);
            d.step();
        }
    });
}

std::vector<std::pair<std::string, std::int64_t>> SqliteMetadataStore::tagCounts() const {
    Lease lk(db_, m_);
    Stmt s(db_, "SELECT t.tag, COUNT(*) FROM image_tags t JOIN images i ON i.id = t.image_id WHERE i.deleted_at = 0 "
                "GROUP BY t.tag ORDER BY t.tag");
    std::vector<std::pair<std::string, std::int64_t>> out;
    while (s.step()) out.emplace_back(s.text(0), s.int64(1));
    return out;
}

bool SqliteMetadataStore::setContext(const std::string &id, const std::string &json) {
    Lease lk(db_, m_);
    Stmt s(db_, "UPDATE images SET context = ? WHERE id = ?");
    s.bind(1, json).bind(2, id);
    s.step();
    return changes(db_) > 0;
}

bool SqliteMetadataStore::setPlaceholder(const std::string &id, const std::string &dataUri) {
    Lease lk(db_, m_);
    Stmt s(db_, "UPDATE images SET placeholder = ? WHERE id = ?");
    s.bind(1, dataUri).bind(2, id);
    s.step();
    return changes(db_) > 0;
}

std::vector<ImageRecord> SqliteMetadataStore::findByHash(const std::string &hash, int limit, int offset, const std::string &except) const {
    if (hash.empty()) return {};
    Lease lk(db_, m_);
    bool page = limit > 0 || offset > 0;  // PostgreSQL takes no LIMIT -1: no LIMIT at all for "all"
    Stmt s(db_, (std::string("SELECT ") + COLUMNS + " FROM images WHERE content_hash = ? AND deleted_at = 0 AND id <> ? ORDER BY created_at, id" +
                 (page ? " LIMIT ? OFFSET ?" : ""))
                    .c_str());
    s.bind(1, hash).bind(2, except);
    if (page) s.bind(3, std::int64_t{limit > 0 ? limit : 1000000000}).bind(4, std::int64_t{std::max(0, offset)});
    std::vector<ImageRecord> out;
    while (s.step()) out.push_back(readRow(s));
    return out;
}

std::int64_t SqliteMetadataStore::countByHash(const std::string &hash, const std::string &except) const {
    if (hash.empty()) return 0;
    Lease lk(db_, m_);
    Stmt s(db_, "SELECT COUNT(*) FROM images WHERE content_hash = ? AND deleted_at = 0 AND id <> ?");
    s.bind(1, hash).bind(2, except);
    s.step();
    return s.int64(0);
}

void SqliteMetadataStore::upsertPreset(const PresetRecord &p) {
    Lease lk(db_, m_);
    std::int64_t now = nowSecs();
    Stmt s(db_, "INSERT INTO presets (name, settings, created_at, updated_at) VALUES (?, ?, ?, ?) "
                "ON CONFLICT(name) DO UPDATE SET settings = excluded.settings, updated_at = excluded.updated_at");
    s.bind(1, p.name).bind(2, p.settings).bind(3, now).bind(4, now);
    s.step();
}

std::optional<PresetRecord> SqliteMetadataStore::findPreset(const std::string &name) const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + PCOLUMNS + " FROM presets WHERE name = ?").c_str());
    s.bind(1, name);
    if (!s.step()) return std::nullopt;
    return PresetRecord{s.text(0), s.text(1), s.int64(2), s.int64(3)};
}

std::vector<PresetRecord> SqliteMetadataStore::listPresets() const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + PCOLUMNS + " FROM presets ORDER BY name").c_str());
    std::vector<PresetRecord> out;
    while (s.step()) out.push_back(PresetRecord{s.text(0), s.text(1), s.int64(2), s.int64(3)});
    return out;
}

// ---- text tracks (0.24.0)

namespace {
constexpr const char *TCOLUMNS = "image_id, track_id, kind, lang, label, is_default, cues, created_at, updated_at";
TrackRecord readTrack(Stmt &s, bool withBody) {
    TrackRecord t;
    t.imageId = s.text(0);
    t.trackId = s.text(1);
    t.kind = s.text(2);
    t.lang = s.text(3);
    t.label = s.text(4);
    t.isDefault = s.int64(5) != 0;
    t.cues = static_cast<int>(s.int64(6));
    t.createdAt = s.int64(7);
    t.updatedAt = s.int64(8);
    if (withBody) t.body = s.text(9);
    return t;
}
}  // namespace

void SqliteMetadataStore::upsertTrack(const TrackRecord &t) {
    Lease lk(db_, m_);
    std::int64_t now = nowSecs();
    Stmt s(db_, "INSERT INTO media_tracks (image_id, track_id, kind, lang, label, is_default, body, cues, created_at, updated_at) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                "ON CONFLICT(image_id, track_id) DO UPDATE SET kind = excluded.kind, lang = excluded.lang, label = excluded.label, "
                "is_default = excluded.is_default, body = excluded.body, cues = excluded.cues, updated_at = excluded.updated_at");
    s.bind(1, t.imageId).bind(2, t.trackId).bind(3, t.kind).bind(4, t.lang).bind(5, t.label).bind(6, std::int64_t{t.isDefault ? 1 : 0});
    s.bind(7, t.body).bind(8, std::int64_t{t.cues}).bind(9, now).bind(10, now);
    transaction(db_, [&] {
        if (t.isDefault) {  // one default per kind (subtitles and captions share it: a player turns on one)
            Stmt u(db_, t.kind == "chapters" ? "UPDATE media_tracks SET is_default = 0 WHERE image_id = ? AND track_id <> ? AND kind = 'chapters'"
                                             : "UPDATE media_tracks SET is_default = 0 WHERE image_id = ? AND track_id <> ? AND kind <> 'chapters'");
            u.bind(1, t.imageId).bind(2, t.trackId);
            u.step();
        }
        s.step();
    });
}

std::optional<TrackRecord> SqliteMetadataStore::findTrack(const std::string &imageId, const std::string &trackId) const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + TCOLUMNS + ", body FROM media_tracks WHERE image_id = ? AND track_id = ?").c_str());
    s.bind(1, imageId).bind(2, trackId);
    if (!s.step()) return std::nullopt;
    return readTrack(s, true);
}

std::vector<TrackRecord> SqliteMetadataStore::listTracks(const std::string &imageId, bool withBody) const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + TCOLUMNS + (withBody ? ", body" : "") +
                 " FROM media_tracks WHERE image_id = ? ORDER BY CASE kind WHEN 'chapters' THEN 1 ELSE 0 END, track_id")
                    .c_str());
    s.bind(1, imageId);
    std::vector<TrackRecord> out;
    while (s.step()) out.push_back(readTrack(s, withBody));
    return out;
}

bool SqliteMetadataStore::removeTrack(const std::string &imageId, const std::string &trackId) {
    Lease lk(db_, m_);
    Stmt s(db_, "DELETE FROM media_tracks WHERE image_id = ? AND track_id = ?");
    s.bind(1, imageId).bind(2, trackId);
    s.step();
    return changes(db_) > 0;
}

void SqliteMetadataStore::upsertMapping(const PresetRecord &p) {
    Lease lk(db_, m_);
    std::int64_t now = nowSecs();
    Stmt s(db_, "INSERT INTO mappings (name, settings, created_at, updated_at) VALUES (?, ?, ?, ?) "
                "ON CONFLICT(name) DO UPDATE SET settings = excluded.settings, updated_at = excluded.updated_at");
    s.bind(1, p.name).bind(2, p.settings).bind(3, now).bind(4, now);
    s.step();
}

std::optional<PresetRecord> SqliteMetadataStore::findMapping(const std::string &name) const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + PCOLUMNS + " FROM mappings WHERE name = ?").c_str());
    s.bind(1, name);
    if (!s.step()) return std::nullopt;
    return PresetRecord{s.text(0), s.text(1), s.int64(2), s.int64(3)};
}

std::vector<PresetRecord> SqliteMetadataStore::listMappings() const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + PCOLUMNS + " FROM mappings ORDER BY name").c_str());
    std::vector<PresetRecord> out;
    while (s.step()) out.push_back(PresetRecord{s.text(0), s.text(1), s.int64(2), s.int64(3)});
    return out;
}

bool SqliteMetadataStore::removeMapping(const std::string &name) {
    Lease lk(db_, m_);
    Stmt s(db_, "DELETE FROM mappings WHERE name = ?");
    s.bind(1, name);
    s.step();
    return changes(db_) > 0;
}

bool SqliteMetadataStore::removePreset(const std::string &name) {
    Lease lk(db_, m_);
    Stmt s(db_, "DELETE FROM presets WHERE name = ?");
    s.bind(1, name);
    s.step();
    return changes(db_) > 0;
}

void SqliteMetadataStore::upsertNamedTransform(const NamedTransformRecord &n) {
    Lease lk(db_, m_);
    std::int64_t now = nowSecs();
    Stmt s(db_, "INSERT INTO named_transforms (name, transformation, allow_unsigned, created_at, updated_at) VALUES (?, ?, ?, ?, ?) "
                "ON CONFLICT(name) DO UPDATE SET transformation = excluded.transformation, "
                "allow_unsigned = excluded.allow_unsigned, updated_at = excluded.updated_at");
    s.bind(1, n.name).bind(2, n.transformation).bind(3, std::int64_t{n.allowUnsigned ? 1 : 0}).bind(4, now).bind(5, now);
    s.step();
}

std::optional<NamedTransformRecord> SqliteMetadataStore::findNamedTransform(const std::string &name) const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + NCOLUMNS + " FROM named_transforms WHERE name = ?").c_str());
    s.bind(1, name);
    if (!s.step()) return std::nullopt;
    return NamedTransformRecord{s.text(0), s.text(1), s.int64(2) != 0, s.int64(3), s.int64(4)};
}

std::vector<NamedTransformRecord> SqliteMetadataStore::listNamedTransforms() const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + NCOLUMNS + " FROM named_transforms ORDER BY name").c_str());
    std::vector<NamedTransformRecord> out;
    while (s.step()) out.push_back(NamedTransformRecord{s.text(0), s.text(1), s.int64(2) != 0, s.int64(3), s.int64(4)});
    return out;
}

bool SqliteMetadataStore::removeNamedTransform(const std::string &name) {
    Lease lk(db_, m_);
    Stmt s(db_, "DELETE FROM named_transforms WHERE name = ?");
    s.bind(1, name);
    s.step();
    return changes(db_) > 0;
}

void SqliteMetadataStore::upsertWatermark(const WatermarkRecord &w) {
    Lease lk(db_, m_);
    std::int64_t now = nowSecs();
    Stmt s(db_, "INSERT INTO watermarks (name, settings, created_at, updated_at) VALUES (?, ?, ?, ?) "
                "ON CONFLICT(name) DO UPDATE SET settings = excluded.settings, updated_at = excluded.updated_at");
    s.bind(1, w.name).bind(2, w.settings).bind(3, now).bind(4, now);
    s.step();
}

std::vector<WatermarkRecord> SqliteMetadataStore::listWatermarks() const {
    Lease lk(db_, m_);
    Stmt s(db_, "SELECT name, settings, created_at, updated_at FROM watermarks ORDER BY name");
    std::vector<WatermarkRecord> out;
    while (s.step()) out.push_back(WatermarkRecord{s.text(0), s.text(1), s.int64(2), s.int64(3)});
    return out;
}

bool SqliteMetadataStore::removeWatermark(const std::string &name) {
    Lease lk(db_, m_);
    Stmt s(db_, "DELETE FROM watermarks WHERE name = ?");
    s.bind(1, name);
    s.step();
    return changes(db_) > 0;
}

// ---------------------------------------------------------------- AI analysis (Stage 10d)

bool SqliteMetadataStore::setAnalysis(const std::string &id, int version, const std::string &analysis, const std::string &ocrText) {
    Lease lk(db_, m_);
    Stmt s(db_, "UPDATE images SET analysis = ?, ocr_text = ? WHERE id = ? AND version = ?");
    s.bind(1, analysis).bind(2, ocrText).bind(3, id).bind(4, std::int64_t{version});
    s.step();
    return changes(db_) > 0;
}

// ---------------------------------------------------------------- moderation (Stage 10c)

bool SqliteMetadataStore::setModeration(const std::string &id, const std::string &status, const std::string &by,
                                        std::int64_t at, const std::string &reason) {
    Lease lk(db_, m_);
    Stmt s(db_, "UPDATE images SET moderation = ?, moderated_by = ?, moderated_at = ?, moderation_reason = ? WHERE id = ?");
    s.bind(1, status).bind(2, by).bind(3, at).bind(4, reason).bind(5, id);
    s.step();
    return changes(db_) > 0;
}

std::vector<ImageRecord> SqliteMetadataStore::moderatedBefore(const std::string &status, std::int64_t before, int limit) const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + COLUMNS +
                 " FROM images WHERE deleted_at = 0 AND moderation = ? AND moderated_at < ? ORDER BY moderated_at, id LIMIT ?")
                    .c_str());
    s.bind(1, status).bind(2, before).bind(3, std::int64_t{limit});
    std::vector<ImageRecord> out;
    while (s.step()) out.push_back(readRow(s));
    return out;
}

// ---------------------------------------------------------------- webhooks (Stage 10c)

namespace {
const char *WCOLUMNS = "id, url, events, enabled, description, salt, created_at, updated_at";
const char *DCOLUMNS =
    "id, webhook_id, event_id, type, payload, status, attempts, next_attempt_at, last_status, last_error, "
    "last_duration_ms, created_at, delivered_at";

WebhookRecord readWebhook(const Stmt &s) {
    WebhookRecord w;
    w.id = s.text(0);
    w.url = s.text(1);
    w.events = s.text(2);
    w.enabled = s.int64(3) != 0;
    w.description = s.text(4);
    w.salt = s.text(5);
    w.createdAt = s.int64(6);
    w.updatedAt = s.int64(7);
    return w;
}

WebhookDelivery readDelivery(const Stmt &s) {
    WebhookDelivery d;
    d.id = s.int64(0);
    d.webhookId = s.text(1);
    d.eventId = s.text(2);
    d.type = s.text(3);
    d.payload = s.text(4);
    d.status = s.text(5);
    d.attempts = static_cast<int>(s.int64(6));
    d.nextAttemptAt = s.int64(7);
    d.lastStatus = static_cast<int>(s.int64(8));
    d.lastError = s.text(9);
    d.lastDurationMs = s.int64(10);
    d.createdAt = s.int64(11);
    d.deliveredAt = s.int64(12);
    return d;
}
}  // namespace

void SqliteMetadataStore::upsertWebhook(const WebhookRecord &w) {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("INSERT INTO webhooks (") + WCOLUMNS +
                 ") VALUES (?, ?, ?, ?, ?, ?, ?, ?) ON CONFLICT(id) DO UPDATE SET url = excluded.url, events = excluded.events, "
                 "enabled = excluded.enabled, description = excluded.description, salt = excluded.salt, "
                 "updated_at = excluded.updated_at")
                    .c_str());
    s.bind(1, w.id).bind(2, w.url).bind(3, w.events).bind(4, std::int64_t{w.enabled ? 1 : 0}).bind(5, w.description);
    s.bind(6, w.salt).bind(7, w.createdAt).bind(8, w.updatedAt);
    s.step();
}

std::optional<WebhookRecord> SqliteMetadataStore::findWebhook(const std::string &id) const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + WCOLUMNS + " FROM webhooks WHERE id = ?").c_str());
    s.bind(1, id);
    if (!s.step()) return std::nullopt;
    return readWebhook(s);
}

std::vector<WebhookRecord> SqliteMetadataStore::listWebhooks() const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + WCOLUMNS + " FROM webhooks ORDER BY created_at, id").c_str());
    std::vector<WebhookRecord> out;
    while (s.step()) out.push_back(readWebhook(s));
    return out;
}

bool SqliteMetadataStore::removeWebhook(const std::string &id) {
    Lease lk(db_, m_);
    bool changed = false;
    transaction(db_, [&] {
        {
            Stmt a(db_, "DELETE FROM webhook_attempts WHERE delivery_id IN (SELECT id FROM webhook_deliveries WHERE webhook_id = ?)");
            a.bind(1, id);
            a.step();
        }
        {
            Stmt d(db_, "DELETE FROM webhook_deliveries WHERE webhook_id = ?");
            d.bind(1, id);
            d.step();
        }
        Stmt w(db_, "DELETE FROM webhooks WHERE id = ?");
        w.bind(1, id);
        w.step();
        changed = changes(db_) > 0;
    });
    return changed;
}

void SqliteMetadataStore::insertDeliveries(std::vector<WebhookDelivery> &deliveries) {
    if (deliveries.empty()) return;
    Lease lk(db_, m_);
    transaction(db_, [&] {
        for (auto &d : deliveries) {
            Stmt s(db_,
                   "INSERT INTO webhook_deliveries (webhook_id, event_id, type, payload, status, attempts, next_attempt_at, "
                   "created_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?)");
            s.bind(1, d.webhookId).bind(2, d.eventId).bind(3, d.type).bind(4, d.payload).bind(5, d.status);
            s.bind(6, std::int64_t{d.attempts}).bind(7, d.nextAttemptAt).bind(8, d.createdAt);
            if (isPg(db_)) {
                // PostgreSQL: the new id comes back with RETURNING
                Stmt r(db_, "SELECT currval(pg_get_serial_sequence('webhook_deliveries', 'id'))");
                s.step();
                r.step();
                d.id = r.int64(0);
            } else {
                s.step();
                d.id = sqlite3_last_insert_rowid(db_->lite);
            }
        }
    });
}

std::vector<WebhookDelivery> SqliteMetadataStore::dueDeliveries(std::int64_t now, int limit) const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + DCOLUMNS +
                 " FROM webhook_deliveries WHERE status = 'pending' AND next_attempt_at <= ? ORDER BY next_attempt_at, id LIMIT ?")
                    .c_str());
    s.bind(1, now).bind(2, std::int64_t{limit});
    std::vector<WebhookDelivery> out;
    while (s.step()) out.push_back(readDelivery(s));
    return out;
}

void SqliteMetadataStore::recordAttempt(const WebhookDelivery &d, const WebhookAttempt &a) {
    Lease lk(db_, m_);
    transaction(db_, [&] {
        Stmt u(db_,
               "UPDATE webhook_deliveries SET status = ?, attempts = ?, next_attempt_at = ?, last_status = ?, last_error = ?, "
               "last_duration_ms = ?, delivered_at = ? WHERE id = ?");
        u.bind(1, d.status).bind(2, std::int64_t{d.attempts}).bind(3, d.nextAttemptAt).bind(4, std::int64_t{d.lastStatus});
        u.bind(5, d.lastError).bind(6, d.lastDurationMs).bind(7, d.deliveredAt).bind(8, d.id);
        u.step();
        Stmt i(db_, "INSERT INTO webhook_attempts (delivery_id, at, status, error, duration_ms) VALUES (?, ?, ?, ?, ?)");
        i.bind(1, a.deliveryId).bind(2, a.at).bind(3, std::int64_t{a.status}).bind(4, a.error).bind(5, a.durationMs);
        i.step();
        // keep the history short: the newest 20 attempts per delivery
        Stmt p(db_,
               "DELETE FROM webhook_attempts WHERE delivery_id = ? AND rowid NOT IN "
               "(SELECT rowid FROM webhook_attempts WHERE delivery_id = ? ORDER BY at DESC, rowid DESC LIMIT 20)");
        p.bind(1, a.deliveryId).bind(2, a.deliveryId);
        p.step();
    });
}

std::optional<WebhookDelivery> SqliteMetadataStore::findDelivery(std::int64_t id) const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + DCOLUMNS + " FROM webhook_deliveries WHERE id = ?").c_str());
    s.bind(1, id);
    if (!s.step()) return std::nullopt;
    return readDelivery(s);
}

std::vector<WebhookDelivery> SqliteMetadataStore::listDeliveries(const std::string &webhookId, int limit, int offset) const {
    Lease lk(db_, m_);
    std::string where = webhookId.empty() ? "" : " WHERE webhook_id = ?";
    Stmt s(db_, (std::string("SELECT ") + DCOLUMNS + " FROM webhook_deliveries" + where + " ORDER BY id DESC LIMIT ? OFFSET ?").c_str());
    int i = 1;
    if (!webhookId.empty()) s.bind(i++, webhookId);
    s.bind(i, std::int64_t{limit}).bind(i + 1, std::int64_t{offset});
    std::vector<WebhookDelivery> out;
    while (s.step()) out.push_back(readDelivery(s));
    return out;
}

std::int64_t SqliteMetadataStore::countDeliveries(const std::string &webhookId) const {
    Lease lk(db_, m_);
    std::string where = webhookId.empty() ? "" : " WHERE webhook_id = ?";
    Stmt s(db_, ("SELECT COUNT(*) FROM webhook_deliveries" + where).c_str());
    if (!webhookId.empty()) s.bind(1, webhookId);
    s.step();
    return s.int64(0);
}

std::vector<WebhookAttempt> SqliteMetadataStore::listAttempts(std::int64_t deliveryId) const {
    Lease lk(db_, m_);
    Stmt s(db_, "SELECT delivery_id, at, status, error, duration_ms FROM webhook_attempts WHERE delivery_id = ? ORDER BY at, rowid");
    s.bind(1, deliveryId);
    std::vector<WebhookAttempt> out;
    while (s.step()) out.push_back({s.int64(0), s.int64(1), static_cast<int>(s.int64(2)), s.text(3), s.int64(4)});
    return out;
}

bool SqliteMetadataStore::resetDelivery(std::int64_t id, std::int64_t when) {
    Lease lk(db_, m_);
    Stmt s(db_, "UPDATE webhook_deliveries SET status = 'pending', next_attempt_at = ?, attempts = 0 WHERE id = ?");
    s.bind(1, when).bind(2, id);
    s.step();
    return changes(db_) > 0;
}

std::int64_t SqliteMetadataStore::pruneDeliveries(std::int64_t before) {
    Lease lk(db_, m_);
    std::int64_t removed = 0;
    transaction(db_, [&] {
        {
            Stmt a(db_,
                   "DELETE FROM webhook_attempts WHERE delivery_id IN (SELECT id FROM webhook_deliveries "
                   "WHERE status != 'pending' AND created_at < ?)");
            a.bind(1, before);
            a.step();
        }
        Stmt d(db_, "DELETE FROM webhook_deliveries WHERE status != 'pending' AND created_at < ?");
        d.bind(1, before);
        d.step();
        removed = changes(db_);
    });
    return removed;
}

// ---- Stage 9: dashboard

namespace {
const char *SCOLUMNS = "token_hash, actor, salt, csrf, ip, user_agent, created_at, last_seen_at, expires_at, kind";
SessionRecord readSession(const Stmt &s) {
    SessionRecord r;
    r.tokenHash = s.text(0);
    r.actor = s.text(1);
    r.salt = s.text(2);
    r.csrf = s.text(3);
    r.ip = s.text(4);
    r.userAgent = s.text(5);
    r.createdAt = s.int64(6);
    r.lastSeenAt = s.int64(7);
    r.expiresAt = s.int64(8);
    r.kind = s.text(9);
    if (r.kind.empty()) r.kind = "login";
    return r;
}
}  // namespace

void SqliteMetadataStore::insertSession(const SessionRecord &r) {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("INSERT INTO sessions (") + SCOLUMNS + ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)").c_str());
    s.bind(1, r.tokenHash).bind(2, r.actor).bind(3, r.salt).bind(4, r.csrf).bind(5, r.ip).bind(6, r.userAgent);
    s.bind(7, r.createdAt).bind(8, r.lastSeenAt).bind(9, r.expiresAt).bind(10, r.kind.empty() ? std::string("login") : r.kind);
    s.step();
}

std::optional<SessionRecord> SqliteMetadataStore::findSession(const std::string &tokenHash) const {
    Lease lk(db_, m_);
    Stmt s(db_, (std::string("SELECT ") + SCOLUMNS + " FROM sessions WHERE token_hash = ?").c_str());
    s.bind(1, tokenHash);
    if (!s.step()) return std::nullopt;
    return readSession(s);
}

void SqliteMetadataStore::touchSession(const std::string &tokenHash, std::int64_t when) {
    Lease lk(db_, m_);
    Stmt s(db_, "UPDATE sessions SET last_seen_at = ? WHERE token_hash = ? AND last_seen_at < ?");
    s.bind(1, when).bind(2, tokenHash).bind(3, when);
    s.step();
}

bool SqliteMetadataStore::removeSession(const std::string &tokenHash) {
    Lease lk(db_, m_);
    Stmt s(db_, "DELETE FROM sessions WHERE token_hash = ?");
    s.bind(1, tokenHash);
    s.step();
    return changes(db_) > 0;
}

std::int64_t SqliteMetadataStore::removeSessionsOf(const std::string &actor) {
    Lease lk(db_, m_);
    Stmt s(db_, "DELETE FROM sessions WHERE actor = ?");
    s.bind(1, actor);
    s.step();
    return changes(db_);
}

std::int64_t SqliteMetadataStore::pruneSessions(std::int64_t now, std::int64_t idleBefore) {
    Lease lk(db_, m_);
    Stmt s(db_, "DELETE FROM sessions WHERE expires_at <= ? OR (kind = 'login' AND last_seen_at < ?)");
    s.bind(1, now).bind(2, idleBefore);
    s.step();
    return changes(db_);
}

void SqliteMetadataStore::trimSessions(const std::string &actor, int keep, const std::string &kind) {
    Lease lk(db_, m_);
    Stmt s(db_,
           "DELETE FROM sessions WHERE actor = ? AND kind = ? AND token_hash NOT IN "
           "(SELECT token_hash FROM sessions WHERE actor = ? AND kind = ? ORDER BY created_at DESC, rowid DESC LIMIT ?)");
    s.bind(1, actor).bind(2, kind).bind(3, actor).bind(4, kind).bind(5, std::int64_t{keep});
    s.step();
}

LibraryStats SqliteMetadataStore::libraryStats(std::int64_t since) const {
    Lease lk(db_, m_);
    LibraryStats st;
    {
        Stmt s(db_,
               "SELECT count(*), coalesce(sum(bytes), 0), coalesce(sum(CASE WHEN access = 'private' THEN 1 ELSE 0 END), 0), "
               "coalesce(sum(CASE WHEN moderation = 'pending' THEN 1 ELSE 0 END), 0), coalesce(sum(CASE WHEN moderation = 'rejected' THEN 1 ELSE 0 END), 0) "
               "FROM images WHERE deleted_at = 0");
        s.step();
        st.images = s.int64(0);
        st.bytes = s.int64(1);
        st.privateImages = s.int64(2);
        st.pending = s.int64(3);
        st.rejected = s.int64(4);
    }
    {
        Stmt s(db_, "SELECT count(*), coalesce(sum(bytes), 0) FROM images WHERE deleted_at != 0");
        s.step();
        st.trash = s.int64(0);
        st.trashBytes = s.int64(1);
    }
    {
        Stmt s(db_, "SELECT count(*), coalesce(sum(bytes), 0) FROM image_versions");
        s.step();
        st.versions = s.int64(0);
        st.versionBytes = s.int64(1);
    }
    {
        Stmt s(db_, "SELECT count(DISTINCT folder) FROM images WHERE deleted_at = 0 AND folder != ''");
        s.step();
        st.folders = s.int64(0);
    }
    {
        Stmt s(db_, "SELECT count(DISTINCT t.tag) FROM image_tags t JOIN images i ON i.id = t.image_id WHERE i.deleted_at = 0");
        s.step();
        st.tags = s.int64(0);
    }
    {
        Stmt s(db_,
               "SELECT format, count(*), coalesce(sum(bytes), 0) FROM images WHERE deleted_at = 0 "
               "GROUP BY format ORDER BY count(*) DESC, format");
        while (s.step()) st.byFormat.push_back({s.text(0), s.int64(1), s.int64(2)});
    }
    {
        Stmt s(db_,
               "SELECT created_at / 86400 AS d, count(*) FROM images WHERE created_at >= ? "
               "GROUP BY created_at / 86400 ORDER BY d");
        s.bind(1, since);
        while (s.step()) {  // days since 1970 -> "YYYY-MM-DD" (UTC), the same in SQLite and PostgreSQL
            std::time_t t = static_cast<std::time_t>(s.int64(0) * 86400);
            std::tm tm{};
            gmtime_r(&t, &tm);
            char buf[16];
            std::strftime(buf, sizeof buf, "%Y-%m-%d", &tm);
            st.uploadsPerDay.emplace_back(buf, s.int64(1));
        }
    }
    return st;
}

std::vector<std::string> SqliteMetadataStore::renameTag(const std::string &from, const std::string &to) {
    Lease lk(db_, m_);
    std::vector<std::string> ids;
    transaction(db_, [&] {
        {
            Stmt s(db_, "SELECT image_id FROM image_tags WHERE tag = ? ORDER BY image_id");
            s.bind(1, from);
            while (s.step()) ids.push_back(s.text(0));
        }
        if (ids.empty() || from == to) return;
        {
            Stmt s(db_, "INSERT OR IGNORE INTO image_tags (image_id, tag) SELECT image_id, ? FROM image_tags WHERE tag = ?");
            s.bind(1, to).bind(2, from);
            s.step();
        }
        Stmt d(db_, "DELETE FROM image_tags WHERE tag = ?");
        d.bind(1, from);
        d.step();
    });
    return ids;
}

std::vector<std::string> SqliteMetadataStore::removeTag(const std::string &tag) {
    Lease lk(db_, m_);
    std::vector<std::string> ids;
    transaction(db_, [&] {
        {
            Stmt s(db_, "SELECT image_id FROM image_tags WHERE tag = ? ORDER BY image_id");
            s.bind(1, tag);
            while (s.step()) ids.push_back(s.text(0));
        }
        Stmt d(db_, "DELETE FROM image_tags WHERE tag = ?");
        d.bind(1, tag);
        d.step();
    });
    return ids;
}

void SqliteMetadataStore::addUsage(const std::vector<UsageRow> &rows) {
    if (rows.empty()) return;
    Lease lk(db_, m_);
    transaction(db_, [&] {
        for (const auto &r : rows) {
            Stmt s(db_,
                   "INSERT INTO usage_daily (day, actor, api_calls, uploads, upload_bytes, deliveries, renders, cache_hits, bytes_served) "
                   "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?) ON CONFLICT(day, actor) DO UPDATE SET "
                   "api_calls = usage_daily.api_calls + excluded.api_calls, uploads = usage_daily.uploads + excluded.uploads, "
                   "upload_bytes = usage_daily.upload_bytes + excluded.upload_bytes, deliveries = usage_daily.deliveries + excluded.deliveries, "
                   "renders = usage_daily.renders + excluded.renders, cache_hits = usage_daily.cache_hits + excluded.cache_hits, "
                   "bytes_served = usage_daily.bytes_served + excluded.bytes_served");
            s.bind(1, r.day).bind(2, r.actor).bind(3, r.apiCalls).bind(4, r.uploads).bind(5, r.uploadBytes);
            s.bind(6, r.deliveries).bind(7, r.renders).bind(8, r.cacheHits).bind(9, r.bytesServed);
            s.step();
        }
    });
}

std::vector<UsageRow> SqliteMetadataStore::usageSince(const std::string &day) const {
    Lease lk(db_, m_);
    Stmt s(db_,
           "SELECT day, actor, api_calls, uploads, upload_bytes, deliveries, renders, cache_hits, bytes_served "
           "FROM usage_daily WHERE day >= ? ORDER BY day, actor");
    s.bind(1, day);
    std::vector<UsageRow> out;
    while (s.step()) {
        UsageRow r;
        r.day = s.text(0);
        r.actor = s.text(1);
        r.apiCalls = s.int64(2);
        r.uploads = s.int64(3);
        r.uploadBytes = s.int64(4);
        r.deliveries = s.int64(5);
        r.renders = s.int64(6);
        r.cacheHits = s.int64(7);
        r.bytesServed = s.int64(8);
        out.push_back(std::move(r));
    }
    return out;
}

std::int64_t SqliteMetadataStore::pruneUsage(const std::string &beforeDay) {
    Lease lk(db_, m_);
    Stmt s(db_, "DELETE FROM usage_daily WHERE day < ?");
    s.bind(1, beforeDay);
    s.step();
    return changes(db_);
}

}  // namespace imagepp::metadata
