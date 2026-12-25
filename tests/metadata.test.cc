// SqliteMetadataStore: insert / find / list / count / remove, duplicate ids, reopening the file.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>
#include <vector>
#include <unistd.h>

#include "check.hpp"
#include "metadata/sqlite_metadata_store.hpp"

using namespace imagepp::metadata;
namespace fs = std::filesystem;

static ImageRecord rec(const std::string &id, std::int64_t created) {
    ImageRecord r;
    r.id = id;
    r.format = "png";
    r.mime = "image/png";
    r.width = 64;
    r.height = 48;
    r.bytes = 144;
    r.storageKey = "originals/" + id + ".png";
    r.originalName = "my photo (1).png";
    r.createdAt = created;
    return r;
}

// 0.24.0: subtitles / chapters follow their file (rename, permanent delete); one default per kind
static void trackChecks(SqliteMetadataStore &m, const std::string &who) {
    m.insert(rec("trk0000000000001", 50));
    TrackRecord en;
    en.imageId = "trk0000000000001";
    en.trackId = "en";
    en.lang = "en";
    en.label = "English";
    en.isDefault = true;
    en.body = "WEBVTT\n\n00:00:00.000 --> 00:00:01.000\nHi\n";
    en.cues = 1;
    m.upsertTrack(en);
    auto hi = en;
    hi.trackId = "hi";
    hi.lang = "hi";
    hi.label = "Hindi";
    hi.isDefault = false;
    m.upsertTrack(hi);
    auto ch = en;
    ch.trackId = "chapters";
    ch.kind = "chapters";
    ch.isDefault = true;
    m.upsertTrack(ch);
    auto list = m.listTracks("trk0000000000001");
    test::check(list.size() == 3 && list[0].trackId == "en" && list[1].trackId == "hi" && list[2].trackId == "chapters" && list[0].body.empty(),
                who + "tracks: listed subtitles first, then chapters, without their text");
    auto full = m.findTrack("trk0000000000001", "en");
    test::check(full && full->label == "English" && full->lang == "en" && full->isDefault && full->cues == 1 && full->body.find("Hi") != std::string::npos &&
                    full->createdAt > 0,
                who + "tracks: findTrack returns every field");
    hi.isDefault = true;
    hi.label = "Hindi (new)";
    m.upsertTrack(hi);  // takes the mark from en; chapters keep theirs
    auto en2 = m.findTrack("trk0000000000001", "en"), hi2 = m.findTrack("trk0000000000001", "hi"), ch2 = m.findTrack("trk0000000000001", "chapters");
    test::check(en2 && !en2->isDefault && hi2 && hi2->isDefault && hi2->label == "Hindi (new)" && ch2 && ch2->isDefault,
                who + "tracks: one default subtitle track; replacing keeps one row");
    test::check(m.rename("trk0000000000001", "trk0000000000002") && m.listTracks("trk0000000000002").size() == 3 &&
                    m.listTracks("trk0000000000001").empty(),
                who + "tracks: a rename moves them");
    test::check(m.removeTrack("trk0000000000002", "hi") && !m.removeTrack("trk0000000000002", "hi") && m.listTracks("trk0000000000002").size() == 2,
                who + "tracks: removeTrack true, then false");
    m.remove("trk0000000000002");
    test::check(!m.findTrack("trk0000000000002", "en").has_value(), who + "tracks: deleting the file deletes them");
}

int main() {
    fs::path dir = fs::temp_directory_path() / ("imagepp-meta-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    std::string db = (dir / "sub" / "test.db").string();
    {
        SqliteMetadataStore m(db);
        test::check(fs::exists(db), "database file + folders created");
        test::check(m.driver() == "sqlite", "driver name");
        test::check(m.count() == 0, "empty at start");
        test::check(!m.find("aaaaaaaaaaaaaaaa").has_value(), "find unknown -> nullopt");

        m.insert(rec("aaaaaaaaaaaaaaaa", 100));
        m.insert(rec("bbbbbbbbbbbbbbbb", 300));
        m.insert(rec("cccccccccccccccc", 200));
        test::check(m.count() == 3, "count after 3 inserts");

        auto a = m.find("aaaaaaaaaaaaaaaa");
        test::check(a && a->format == "png" && a->width == 64 && a->height == 48 && a->bytes == 144 &&
                        a->storageKey == "originals/aaaaaaaaaaaaaaaa.png" && a->originalName == "my photo (1).png" &&
                        a->createdAt == 100,
                    "find returns every field");

        bool dup = false;
        try {
            m.insert(rec("aaaaaaaaaaaaaaaa", 999));
        } catch (const MetadataError &) {
            dup = true;
        }
        test::check(dup, "duplicate id throws MetadataError");

        auto all = m.list(10, 0);
        test::check(all.size() == 3 && all[0].id == "bbbbbbbbbbbbbbbb" && all[1].id == "cccccccccccccccc" &&
                        all[2].id == "aaaaaaaaaaaaaaaa",
                    "list is newest first");
        auto page = m.list(1, 1);
        test::check(page.size() == 1 && page[0].id == "cccccccccccccccc", "limit + offset");

        test::check(m.remove("cccccccccccccccc"), "remove existing -> true");
        test::check(!m.remove("cccccccccccccccc"), "remove again -> false");
        test::check(m.count() == 2, "count after remove");

        bool healthy = true;
        try {
            m.healthCheck();
        } catch (...) {
            healthy = false;
        }
        test::check(healthy, "healthCheck ok");

        // SQL injection attempt is just a strange id
        test::check(!m.find("x' OR '1'='1").has_value(), "injection-looking id finds nothing");
        test::check(m.count() == 2, "table untouched by injection attempt");
    }
    {
        SqliteMetadataStore again(db);  // reopen: data persisted
        test::check(again.count() == 2, "data survives reopening the file");
        trackChecks(again, "");
    }
    // 0.22.0: PostgreSQL with a pool of connections (IMAGEPP_TEST_PG=postgres://... an empty database)
    if (const char *pg = std::getenv("IMAGEPP_TEST_PG"); pg && *pg) {
        {
            SqliteMetadataStore m(pg, 4);
            test::check(m.driver() == "postgres" && m.poolSize() == 4, "postgres: pool of 4");
            trackChecks(m, "postgres ");
            std::atomic<int> errors{0}, removedOk{0};
            std::vector<std::thread> threads;
            for (int t = 0; t < 8; t++)
                threads.emplace_back([&, t] {
                    try {
                        for (int i = 0; i < 60; i++) {
                            char id[17];
                            std::snprintf(id, sizeof id, "p%02dx%012d", t, i);
                            m.insert(rec(id, 1000 + i));
                            if (!m.find(id)) errors++;
                            if (i % 3 == 0 && m.remove(id) && !m.remove(id)) removedOk++;  // changes() per connection
                            m.count();
                        }
                    } catch (const std::exception &e) {
                        std::fprintf(stderr, "thread %d: %s\n", t, e.what());
                        errors++;
                    }
                });
            for (auto &th : threads) th.join();
            test::check(errors == 0, "postgres pool: 8 threads, no errors");
            test::check(removedOk == 8 * 20, "postgres pool: remove() says true then false (changed rows per connection)");
            test::check(m.count() == 8 * 40, "postgres pool: every insert is there");
            test::check(m.poolHighest() > 1 && m.poolHighest() <= 4, "postgres pool: calls ran at the same time (" +
                                                                        std::to_string(m.poolHighest()) + " connections at once)");
            test::check(m.poolOpen() <= 4, "postgres pool: never more than PG_POOL_SIZE connections");
            bool dup = false;
            try {
                m.insert(rec("p00x000000000001", 1));  // already there: the transaction fails
            } catch (const MetadataError &) {
                dup = true;
            }
            test::check(dup && m.find("p00x000000000001").has_value() && m.count() == 8 * 40,
                        "postgres pool: a failed transaction leaves a working connection");
        }
        {
            SqliteMetadataStore one(pg, 1);  // PG_POOL_SIZE=1: everything one after the other, still right
            std::vector<std::thread> threads;
            std::atomic<int> errors{0};
            for (int t = 0; t < 4; t++)
                threads.emplace_back([&] {
                    try {
                        for (int i = 0; i < 20; i++) one.count();
                    } catch (...) {
                        errors++;
                    }
                });
            for (auto &th : threads) th.join();
            test::check(errors == 0 && one.poolHighest() == 1 && one.poolOpen() == 1, "postgres pool of 1: works, one connection");
        }
    } else {
        std::printf("(IMAGEPP_TEST_PG not set: PostgreSQL pool checks skipped)\n");
    }
    fs::remove_all(dir);
    return test::report();
}
