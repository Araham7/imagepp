// TransformCache: hit / miss, broken files, LRU eviction, purge, stats; Storage::removePrefix.
#include <filesystem>
#include <thread>
#include <unistd.h>

#include "cache/transform_cache.hpp"
#include "check.hpp"
#include "metadata/sqlite_metadata_store.hpp"
#include "storage/local_storage.hpp"

using namespace imagepp;
namespace fs = std::filesystem;

static const std::string PNG("\x89PNG\r\n\x1a\n" "0123456789012345678901234567890123456789", 48);  // 48 bytes

static metadata::ImageRecord image(const std::string &id) {
    metadata::ImageRecord r;
    r.id = id;
    r.format = "png";
    r.mime = "image/png";
    r.width = r.height = 10;
    r.bytes = 10;
    r.storageKey = "originals/" + id + ".png";
    r.createdAt = 1;
    return r;
}

int main() {
    fs::path dir = fs::temp_directory_path() / ("imagepp-cache-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    auto store = std::make_shared<storage::LocalStorage>((dir / "storage").string());
    auto meta = std::make_shared<metadata::SqliteMetadataStore>((dir / "test.db").string());
    meta->insert(image("AAAAAAAAAAAAAAAA"));
    meta->insert(image("BBBBBBBBBBBBBBBB"));

    // ---- keys
    auto fp = cache::TransformCache::fingerprint("c_fill,h_100,w_100", "png");
    test::check(fp.size() == 32, "fingerprint is 32 hex chars");
    test::check(fp == cache::TransformCache::fingerprint("c_fill,h_100,w_100", "png"), "fingerprint is stable");
    test::check(fp != cache::TransformCache::fingerprint("c_fill,h_100,w_100", "webp"), "format changes the fingerprint");
    auto key = cache::TransformCache::keyFor("AAAAAAAAAAAAAAAA", fp, "png");
    test::check(key == "derived/AAAAAAAAAAAAAAAA/" + fp + ".png", "key layout");
    bool validKey = true;
    try {
        storage::validateKey(key);
    } catch (...) {
        validKey = false;
    }
    test::check(validKey, "cache key is a valid storage key");

    // ---- magic bytes
    test::check(cache::looksLike("png", PNG), "looksLike png");
    test::check(cache::looksLike("jpeg", "\xFF\xD8\xFF\xE0"), "looksLike jpeg");
    test::check(cache::looksLike("webp", std::string("RIFF\x10\0\0\0WEBPVP8 ", 16)), "looksLike webp");
    test::check(cache::looksLike("avif", std::string("\0\0\0\x1c" "ftypavif", 12)), "looksLike avif");
    test::check(!cache::looksLike("webp", PNG), "png is not webp");
    test::check(!cache::looksLike("png", ""), "empty is nothing");

    {
        cache::TransformCache c(store, meta, {.enabled = true, .maxBytes = 1024 * 1024, .sweepIntervalSeconds = 300});

        // ---- miss, store, hit
        test::check(!c.lookup(key, "png"), "empty cache: miss");
        c.store(key, "AAAAAAAAAAAAAAAA", PNG);
        auto hit = c.lookup(key, "png");
        test::check(hit && hit->path && fs::file_size(*hit->path) == PNG.size(), "stored -> hit with a local path");
        auto st = c.stats();
        test::check(st.entries == 1 && st.bytes == static_cast<std::int64_t>(PNG.size()) && st.hits == 1, "stats count it");

        // ---- broken file is removed and reported as a miss
        store->put(key, "not a png at all");
        test::check(!c.lookup(key, "png"), "broken cached file -> miss");
        test::check(!store->localPath(key), "broken file deleted");
        test::check(c.stats().entries == 0, "its row is gone too");

        // ---- row without file -> miss (file deleted by hand)
        c.store(key, "AAAAAAAAAAAAAAAA", PNG);
        store->remove(key);
        test::check(!c.lookup(key, "png"), "row without a file -> miss");

        // ---- purgeImage removes only that image's results
        std::string kA1 = cache::TransformCache::keyFor("AAAAAAAAAAAAAAAA", std::string(32, '1'), "png");
        std::string kA2 = cache::TransformCache::keyFor("AAAAAAAAAAAAAAAA", std::string(32, '2'), "png");
        std::string kB1 = cache::TransformCache::keyFor("BBBBBBBBBBBBBBBB", std::string(32, '1'), "png");
        c.store(kA1, "AAAAAAAAAAAAAAAA", PNG);
        c.store(kA2, "AAAAAAAAAAAAAAAA", PNG);
        c.store(kB1, "BBBBBBBBBBBBBBBB", PNG);
        auto removed = c.purgeImage("AAAAAAAAAAAAAAAA");
        test::check(removed >= 2, "purgeImage removed A's files (" + std::to_string(removed) + ")");
        test::check(!store->localPath(kA1) && !store->localPath(kA2) && store->localPath(kB1), "B's result survives");
        test::check(c.stats().entries == 1, "only B's row left");

        // ---- purgeAll
        test::check(c.purgeAll() == 1 && c.stats().entries == 0 && !store->localPath(kB1), "purgeAll empties everything");
        test::check(c.purgeAll() == 0, "purgeAll on an empty cache");

        // ---- deleting an image removes its rows (foreign key cascade)
        c.store(kB1, "BBBBBBBBBBBBBBBB", PNG);
        meta->remove("BBBBBBBBBBBBBBBB");
        test::check(c.stats().entries == 0, "image row deleted -> derived rows deleted");
        store->removePrefix("derived/BBBBBBBBBBBBBBBB");
    }

    // ---- LRU eviction: limit 1 MB, results of 300 KB
    {
        meta->insert(image("CCCCCCCCCCCCCCCC"));
        cache::TransformCache c(store, meta, {.enabled = true, .maxBytes = 1024 * 1024, .sweepIntervalSeconds = 300});
        std::string big = PNG + std::string(300 * 1024, 'x');
        std::vector<std::string> keys;
        for (int i = 0; i < 5; i++) {
            keys.push_back(cache::TransformCache::keyFor("CCCCCCCCCCCCCCCC", std::string(31, 'a') + char('0' + i), "png"));
            c.store(keys.back(), "CCCCCCCCCCCCCCCC", big);
        }
        test::check(c.stats().bytes > 1024 * 1024, "over the limit before sweeping");
        // make results 0 and 1 the most recently used (last access in the next second)
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        c.lookup(keys[0], "png");
        c.lookup(keys[1], "png");
        c.sweep();
        auto st = c.stats();
        test::check(st.bytes <= 1024 * 1024 / 10 * 9, "under 90 % of the limit after the sweep (" + std::to_string(st.bytes) + ")");
        test::check(store->localPath(keys[0]) && store->localPath(keys[1]), "recently used results kept");
        test::check(!store->localPath(keys[2]), "least recently used result evicted");
        c.sweep();
        test::check(c.stats().entries == st.entries, "second sweep under the limit changes nothing");
    }

    // ---- HLS / DASH packages are evicted as a whole (bug fix 0.21.1): a playlist must never outlive its parts
    test::check(cache::streamFolderOf("derived/DDDDDDDDDDDDDDDD/0123abcd/master.m3u8") == "derived/DDDDDDDDDDDDDDDD/0123abcd",
                "streamFolderOf: the package folder of a playlist");
    test::check(cache::streamFolderOf("derived/DDDDDDDDDDDDDDDD/0123abcd/v1/seg0003.ts") == "derived/DDDDDDDDDDDDDDDD/0123abcd",
                "streamFolderOf: the package folder of a segment");
    test::check(cache::streamFolderOf("derived/DDDDDDDDDDDDDDDD/" + std::string(32, 'a') + ".png").empty(), "streamFolderOf: a plain result");
    test::check(cache::streamFolderOf("originals/x/y/z.mp4").empty(), "streamFolderOf: not the cache");
    {
        meta->insert(image("DDDDDDDDDDDDDDDD"));
        cache::TransformCache c(store, meta, {.enabled = true, .maxBytes = 1024 * 1024, .sweepIntervalSeconds = 300});
        c.purgeAll();  // start from an empty cache
        std::string seg = PNG + std::string(300 * 1024, 's');
        std::string pkg = "derived/DDDDDDDDDDDDDDDD/0123abcd";
        std::vector<std::string> parts = {pkg + "/v0/index.m3u8", pkg + "/v0/seg0000.ts", pkg + "/v0/seg0001.ts", pkg + "/v1/seg0000.ts",
                                          pkg + "/v1/seg0001.ts"};
        for (const auto &k : parts) c.store(k, "DDDDDDDDDDDDDDDD", k.size() > 0 && k.back() == '8' ? PNG : seg);
        std::string plain = cache::TransformCache::keyFor("DDDDDDDDDDDDDDDD", std::string(32, 'p'), "png");
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        // the playlist and one plain result are used now; the segments are older
        c.store(pkg + "/master.m3u8", "DDDDDDDDDDDDDDDD", PNG);
        c.store(plain, "DDDDDDDDDDDDDDDD", PNG + std::string(100 * 1024, 'p'));
        test::check(c.stats().bytes > 1024 * 1024, "stream package: over the limit before sweeping");
        c.sweep();
        test::check(!store->localPath(pkg + "/master.m3u8"), "stream package: the playlist goes with its old segments");
        bool anyPart = false;
        for (const auto &k : parts) anyPart = anyPart || store->localPath(k).has_value();
        test::check(!anyPart, "stream package: no segment is left behind");
        test::check(!c.lookupAny(pkg + "/master.m3u8"), "stream package: a later request makes the package again (no hit)");
        test::check(store->localPath(plain).has_value(), "stream package: the recent plain result is kept");
        test::check(c.stats().entries == 1, "stream package: its rows are gone from the index (" + std::to_string(c.stats().entries) + ")");
        test::check(meta->removeDerivedPrefix(pkg + "/") == 0, "removeDerivedPrefix: nothing left to remove");
    }

    // ---- disabled cache does nothing
    {
        cache::TransformCache off(store, meta, {.enabled = false});
        std::string k = cache::TransformCache::keyFor("CCCCCCCCCCCCCCCC", std::string(32, 'f'), "png");
        off.store(k, "CCCCCCCCCCCCCCCC", PNG);
        test::check(!store->localPath(k) && !off.lookup(k, "png"), "disabled: nothing stored, nothing found");
        test::check(!off.stats().enabled, "disabled shows in stats");
    }

    // ---- removePrefix
    store->put("derived/X/a.png", "1");
    store->put("derived/X/sub/b.png", "2");
    test::check(store->removePrefix("derived/X") == 2, "removePrefix counts files in subfolders");
    test::check(store->removePrefix("derived/X") == 0, "removePrefix on a missing folder -> 0");
    bool rejected = false;
    try {
        store->removePrefix("../outside");
    } catch (const storage::InvalidKeyError &) {
        rejected = true;
    }
    test::check(rejected, "removePrefix can't leave the storage folder");

    fs::remove_all(dir);
    return test::report();
}
