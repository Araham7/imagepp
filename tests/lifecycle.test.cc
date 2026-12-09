// Stage 3.5: trash (soft delete, restore, permanent, expiry), versions (replace, history, restore,
// pruning), rename, resolve() for delivery, ids with versions, and upgrading a pre-3.5 database.
#include <express/express.hpp>
#include <sqlite3.h>

#include <filesystem>
#include <unistd.h>

#include "cache/transform_cache.hpp"
#include "check.hpp"
#include "image/image_info.hpp"
#include "images/image_service.hpp"
#include "metadata/sqlite_metadata_store.hpp"
#include "routes/ids.hpp"
#include "storage/local_storage.hpp"

using namespace imagepp;
namespace fs = std::filesystem;

static std::string fixture(const char *name) { return test::readFile(std::string(IMAGEPP_FIXTURES) + "/" + name); }

static int status(const std::function<void()> &f) {
    try {
        f();
    } catch (const express::HttpError &e) {
        return e.status();
    }
    return 0;
}

struct World {
    std::shared_ptr<storage::LocalStorage> store;
    std::shared_ptr<metadata::SqliteMetadataStore> meta;
    std::shared_ptr<cache::TransformCache> cache;
    std::shared_ptr<images::ImageService> svc;

    World(const fs::path &dir, images::Options o) {
        store = std::make_shared<storage::LocalStorage>((dir / "storage").string());
        meta = std::make_shared<metadata::SqliteMetadataStore>((dir / "test.db").string());
        cache = std::make_shared<cache::TransformCache>(store, meta, cache::CacheOptions{.enabled = true, .maxBytes = 1 << 30});
        svc = std::make_shared<images::ImageService>(store, meta, cache, o);
    }

    metadata::ImageRecord upload(const std::string &id, const std::string &bytes) {
        auto info = image::detect(bytes);
        metadata::ImageRecord r;
        r.id = id;
        r.format = info->name;
        r.mime = info->mime;
        r.width = info->width;
        r.height = info->height;
        r.bytes = bytes.size();
        r.storageKey = images::ImageService::newOriginalKey(info->ext);
        r.originalName = "first." + info->ext;
        r.createdAt = r.updatedAt = 1000;
        store->put(r.storageKey, bytes);
        meta->insert(r);
        return r;
    }

    images::NewVersion version(const std::string &bytes, const std::string &name) {
        return images::NewVersion{bytes, *image::detect(bytes), name};
    }
};

int main() {
    const std::string png = fixture("photo.png"), jpg = fixture("photo.jpg"), webp = fixture("lossy.webp");
    fs::path root = fs::temp_directory_path() / ("imagepp-life-" + std::to_string(::getpid()));
    fs::remove_all(root);

    // ---- ids
    {
        using routes::isImageId;
        using routes::parseVersionToken;
        test::check(isImageId("q3ZtV0b-8kLx_2Pa") && isImageId("user-42-avatar") && isImageId("a"), "custom ids allowed");
        test::check(!isImageId("") && !isImageId(std::string(65, 'a')) && !isImageId("a/b") && !isImageId("a.b") &&
                        !isImageId("v3") && !isImageId("v12"),
                    "bad ids rejected (empty, too long, '/', '.', v + digits)");
        test::check(isImageId("v") && isImageId("v3x") && isImageId("version"), "ids that merely start with v are fine");
        test::check(parseVersionToken("v1") == 1 && parseVersionToken("v42") == 42, "version tokens parse");
        test::check(!parseVersionToken("v0") && !parseVersionToken("v") && !parseVersionToken("v01") &&
                        !parseVersionToken("w_200") && !parseVersionToken("v99999999999"),
                    "not version tokens");
    }

    // ---- trash
    {
        World w(root / "trash", {.trashRetentionDays = 30, .maxVersions = 10});
        auto a = w.upload("AAAAAAAAAAAAAAAA", png);
        w.cache->store("derived/AAAAAAAAAAAAAAAA/x.png", a.id, png);

        auto trashed = w.svc->remove(a.id, false);
        test::check(trashed.trashed() && trashed.deletedAt > 0, "remove returns the record with deletedAt");
        test::check(!w.meta->find(a.id) && w.meta->findAny(a.id) && w.meta->findAny(a.id)->trashed(), "soft delete: hidden, not gone");
        test::check(w.store->stat(a.storageKey).has_value(), "soft delete keeps the original file");
        test::check(!w.store->stat("derived/AAAAAAAAAAAAAAAA/x.png") && w.meta->derivedStats().entries == 0,
                    "soft delete drops the cached copies");
        test::check(w.meta->count() == 0 && w.meta->countTrash() == 1 && w.meta->list(10, 0).empty(), "list/count skip the trash");
        test::check(!w.svc->resolve(a.id, std::nullopt), "trashed image is not delivered");
        test::check(w.svc->remove(a.id, false).trashed(), "deleting again is a no-op");
        test::check(status([&] { w.svc->replace(a.id, w.version(jpg, "x.jpg")); }) == 404, "cannot replace a trashed image");

        auto back = w.svc->restore(a.id);
        test::check(!back.trashed() && w.meta->find(a.id) && w.svc->resolve(a.id, std::nullopt), "restore: live again, same id");
        test::check(w.meta->countTrash() == 0, "trash empty after restore");
        test::check(w.svc->restore(a.id).id == a.id, "restore of a live image is a no-op");
        test::check(status([&] { w.svc->restore("nope"); }) == 404, "restore unknown -> 404");
        test::check(status([&] { w.svc->remove("nope", false); }) == 404, "remove unknown -> 404");

        // permanent from the trash, and directly
        w.svc->remove(a.id, false);
        w.svc->remove(a.id, true);
        test::check(!w.meta->findAny(a.id) && !w.store->stat(a.storageKey), "permanent delete from the trash");
        auto b = w.upload("BBBBBBBBBBBBBBBB", png);
        w.svc->remove(b.id, true);
        test::check(!w.meta->findAny(b.id) && !w.store->stat(b.storageKey), "permanent delete of a live image");

        // expiry: deleted long ago -> purged; deleted now -> kept
        auto old = w.upload("OOOOOOOOOOOOOOOO", png);
        auto fresh = w.upload("FFFFFFFFFFFFFFFF", png);
        w.meta->setDeleted(old.id, 1000);  // 1970: way past 30 days
        w.svc->remove(fresh.id, false);
        test::check(w.svc->purgeExpiredTrash() == 1, "expired trash purged");
        test::check(!w.meta->findAny(old.id) && !w.store->stat(old.storageKey), "expired image and file gone");
        test::check(w.meta->findAny(fresh.id).has_value(), "recent trash kept");
        auto t = w.meta->listTrash(10, 0);
        test::check(t.size() == 1 && w.svc->purgeAt(t[0]) == t[0].deletedAt + 30 * 86400, "purgeAt = deletedAt + retention");
        test::check(w.svc->emptyTrash() == 1 && w.meta->countTrash() == 0 && !w.store->stat(fresh.storageKey), "empty trash");
    }

    // ---- no trash: delete is for good
    {
        World w(root / "notrash", {.trashRetentionDays = 0, .maxVersions = 10});
        auto a = w.upload("AAAAAAAAAAAAAAAA", png);
        w.svc->remove(a.id, false);
        test::check(!w.meta->findAny(a.id) && !w.store->stat(a.storageKey), "TRASH_RETENTION_DAYS=0 deletes at once");
        test::check(w.svc->purgeExpiredTrash() == 0, "no expiry without trash");
    }

    // ---- versions
    {
        World w(root / "versions", {.trashRetentionDays = 30, .maxVersions = 2});
        auto a = w.upload("AAAAAAAAAAAAAAAA", png);
        auto v2 = w.svc->replace(a.id, w.version(jpg, "second.jpg"));
        test::check(v2.version == 2 && v2.format == "jpeg" && v2.originalName == "second.jpg" && v2.createdAt == 1000 &&
                        v2.updatedAt > 1000,
                    "replace: version 2 with the new file's details, createdAt kept");
        test::check(v2.storageKey != a.storageKey && *w.store->get(v2.storageKey) == jpg, "new bytes under a new key");
        auto hist = w.meta->versions(a.id);
        test::check(hist.size() == 1 && hist[0].version == 1 && hist[0].format == "png" && hist[0].storageKey == a.storageKey &&
                        hist[0].createdAt == 1000,
                    "version 1 in the history");

        auto r1 = w.svc->resolve(a.id, 1), r2 = w.svc->resolve(a.id, 2), latest = w.svc->resolve(a.id, std::nullopt);
        test::check(r1 && r1->version == 1 && r1->format == "png" && *w.store->get(r1->storageKey) == png, "resolve v1 -> old file");
        test::check(r2 && latest && r2->storageKey == latest->storageKey && latest->version == 2, "resolve v2 = latest");
        test::check(!w.svc->resolve(a.id, 9), "resolve unknown version -> nullopt");

        // keep at most 2 older versions
        w.svc->replace(a.id, w.version(webp, "third.webp"));  // v3; history v2, v1
        auto v4 = w.svc->replace(a.id, w.version(png, "fourth.png"));  // v4; history v3, v2 (v1 pruned)
        hist = w.meta->versions(a.id);
        test::check(v4.version == 4 && hist.size() == 2 && hist[0].version == 3 && hist[1].version == 2, "history pruned to MAX_VERSIONS");
        test::check(!w.store->stat(a.storageKey), "pruned version's file deleted");

        // restore v2 (jpeg) -> becomes v5
        auto v5 = w.svc->restoreVersion(a.id, 2);
        test::check(v5.version == 5 && v5.format == "jpeg" && v5.originalName == "second.jpg" &&
                        *w.store->get(v5.storageKey) == jpg,
                    "restoreVersion copies v2 into a new v5");
        test::check(w.svc->restoreVersion(a.id, 5).version == 5, "restoring the current version is a no-op");
        test::check(status([&] { w.svc->restoreVersion(a.id, 1); }) == 404, "restoring a pruned version -> 404");

        // delete one old version
        hist = w.meta->versions(a.id);  // v4, v3
        auto v3key = hist[1].storageKey;
        w.svc->removeVersion(a.id, 3);
        test::check(!w.meta->findVersion(a.id, 3) && !w.store->stat(v3key), "removeVersion: row and file gone");
        test::check(status([&] { w.svc->removeVersion(a.id, 5); }) == 409, "cannot remove the current version");
        test::check(status([&] { w.svc->removeVersion(a.id, 3); }) == 404, "removing a missing version -> 404");

        // permanent delete takes every version's file
        auto keys = std::vector<std::string>{w.meta->find(a.id)->storageKey};
        for (const auto &v : w.meta->versions(a.id)) keys.push_back(v.storageKey);
        w.svc->remove(a.id, true);
        bool allGone = true;
        for (const auto &k : keys) allGone = allGone && !w.store->stat(k);
        test::check(allGone && w.meta->versions(a.id).empty(), "permanent delete removes all versions");
    }

    // ---- MAX_VERSIONS=0
    {
        World w(root / "nohistory", {.trashRetentionDays = 30, .maxVersions = 0});
        auto a = w.upload("AAAAAAAAAAAAAAAA", png);
        w.svc->replace(a.id, w.version(jpg, "b.jpg"));
        test::check(w.meta->versions(a.id).empty() && !w.store->stat(a.storageKey), "MAX_VERSIONS=0 keeps no history");
    }

    // ---- rename
    {
        World w(root / "rename", {.trashRetentionDays = 30, .maxVersions = 10});
        auto a = w.upload("AAAAAAAAAAAAAAAA", png);
        w.svc->replace(a.id, w.version(jpg, "b.jpg"));
        w.cache->store("derived/AAAAAAAAAAAAAAAA/x.png", a.id, png);
        auto b = w.upload("BBBBBBBBBBBBBBBB", png);

        auto r = w.svc->rename(a.id, "user-42");
        test::check(r.id == "user-42" && r.version == 2, "rename returns the new id");
        test::check(!w.meta->findAny(a.id) && w.meta->find("user-42"), "old id gone, new id live");
        test::check(w.meta->versions("user-42").size() == 1, "versions follow the rename");
        test::check(w.svc->resolve("user-42", 1).has_value(), "old version reachable under the new id");
        test::check(!w.store->stat("derived/AAAAAAAAAAAAAAAA/x.png") && w.meta->derivedStats().entries == 0,
                    "cached copies of the old id dropped");
        test::check(status([&] { w.svc->rename("user-42", b.id); }) == 409, "rename onto a taken id -> 409");
        w.svc->remove(b.id, false);
        test::check(status([&] { w.svc->rename("user-42", b.id); }) == 409, "an id in the trash is taken too");
        test::check(status([&] { w.svc->rename("user-42", "v7"); }) == 422, "rename to v + digits -> 422");
        test::check(status([&] { w.svc->rename("user-42", "a/b"); }) == 422, "rename to a bad id -> 422");
        test::check(status([&] { w.svc->rename("nope", "x"); }) == 404, "rename unknown -> 404");
        test::check(w.svc->rename("user-42", "user-42").id == "user-42", "rename to itself is a no-op");
    }

    // ---- a database from before Stage 3.5 is upgraded in place
    {
        fs::create_directories(root / "old");
        std::string db = (root / "old" / "old.db").string();
        sqlite3 *h = nullptr;
        sqlite3_open(db.c_str(), &h);
        sqlite3_exec(h,
                     "CREATE TABLE images (id TEXT PRIMARY KEY, format TEXT NOT NULL, mime TEXT NOT NULL, width INTEGER "
                     "NOT NULL, height INTEGER NOT NULL, bytes INTEGER NOT NULL, storage_key TEXT NOT NULL, original_name "
                     "TEXT NOT NULL DEFAULT '', created_at INTEGER NOT NULL);"
                     "INSERT INTO images VALUES ('AAAAAAAAAAAAAAAA','png','image/png',4,4,10,'originals/AAAAAAAAAAAAAAAA.png','a.png',777);",
                     nullptr, nullptr, nullptr);
        sqlite3_close(h);
        metadata::SqliteMetadataStore m(db);
        auto r = m.find("AAAAAAAAAAAAAAAA");
        test::check(r && r->version == 1 && r->updatedAt == 777 && r->deletedAt == 0 &&
                        r->storageKey == "originals/AAAAAAAAAAAAAAAA.png",
                    "old rows: version 1, updatedAt = createdAt, live, same key");
        test::check(m.versions("AAAAAAAAAAAAAAAA").empty(), "versions table created");
        metadata::SqliteMetadataStore again(db);  // opening twice must not fail
        test::check(again.count() == 1, "reopening an upgraded database works");
    }

    fs::remove_all(root);
    return test::report();
}
