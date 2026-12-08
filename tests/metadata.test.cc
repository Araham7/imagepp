// SqliteMetadataStore: insert / find / list / count / remove, duplicate ids, reopening the file.
#include <filesystem>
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
    }
    fs::remove_all(dir);
    return test::report();
}
