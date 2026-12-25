// Stage 5: folder / tag / context rules, search + folders + tags in SQLite, presets, named
// transformations, eager keys (must match delivery's), SSRF address checks, database upgrade.
#include <express/express.hpp>

#include <filesystem>
#include <functional>
#include <unistd.h>

#include "cache/transform_cache.hpp"
#include "check.hpp"
#include "image/render.hpp"
#include "images/eager.hpp"
#include "images/image_service.hpp"
#include "images/named_transforms.hpp"
#include "images/organize.hpp"
#include "images/presets.hpp"
#include "metadata/sqlite_metadata_store.hpp"
#include "net/remote_fetch.hpp"
#include "storage/local_storage.hpp"

using namespace imagepp;
namespace fs = std::filesystem;

static bool invalid(const std::function<void()> &f) {
    try {
        f();
    } catch (const std::invalid_argument &) {
        return true;
    }
    return false;
}

static metadata::ImageRecord img(const std::string &id, const std::string &folder, std::vector<std::string> tags,
                                 std::int64_t created, std::uint64_t bytes = 100, const std::string &format = "png") {
    metadata::ImageRecord r;
    r.id = id;
    r.format = format;
    r.mime = "image/" + format;
    r.width = 10 * static_cast<int>(bytes / 100);
    r.height = 10;
    r.bytes = bytes;
    r.storageKey = "originals/" + id;
    r.originalName = id + "-photo." + format;
    r.createdAt = r.updatedAt = created;
    r.folder = folder;
    r.tags = images::normalizeTags(tags);
    return r;
}

int main() {
    using namespace images;
    // ---- folders
    test::check(normalizeFolder("/avatars/users/") == "avatars/users" && normalizeFolder("") == "" && normalizeFolder("/") == "",
                "folder normalised");
    test::check(invalid([] { normalizeFolder("a//b"); }) && invalid([] { normalizeFolder("a/../b"); }) &&
                    invalid([] { normalizeFolder("a b"); }) && invalid([] { normalizeFolder("1/2/3/4/5/6/7/8/9/10/11"); }) &&
                    invalid([] { normalizeFolder(std::string(65, 'a')); }),
                "bad folders refused (//, .., spaces, depth, long parts)");
    // ---- tags
    test::check(tagsFromCsv(" b, a ,a,") == std::vector<std::string>{"a", "b"}, "tags trimmed, sorted, unique");
    test::check(invalid([] { tagsFromCsv("ok,no way"); }) && invalid([] { tagsFromCsv(std::string(65, 't')); }), "bad tags refused");
    std::vector<std::string> many;
    for (int i = 0; i < 31; i++) many.push_back("t" + std::to_string(i));
    test::check(invalid([&] { normalizeTags(many); }), "at most 30 tags");
    // ---- context
    test::check(contextToJson(contextFromText("alt=Hello world|userId=42"))["userId"].asString() == "42", "context k=v|k=v");
    test::check(contextToJson(contextFromText("{\"alt\":\"x\",\"n\":5}"))["n"].asString() == "5", "context JSON, numbers as text");
    test::check(contextFromText("") == "" && contextToJson("").isObject(), "empty context");
    test::check(invalid([] { contextFromText("noequals"); }) && invalid([] { contextFromText("{bad json"); }) &&
                    invalid([] { contextFromText("{\"a\":{\"nested\":1}}"); }) && invalid([] { contextFromText("bad key=1"); }),
                "bad context refused");

    // ---- SQLite: search, folders, tags, hash, presets, named
    fs::path dir = fs::temp_directory_path() / ("imagepp-org-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    auto meta = std::make_shared<metadata::SqliteMetadataStore>((dir / "t.db").string());
    auto a = img("a", "users/team", {"staff", "blue"}, 100, 300);
    a.context = contextFromText("userId=42|alt=Ann");
    a.contentHash = "h1";
    meta->insert(a);
    auto b = img("b", "users", {"staff"}, 200, 100, "jpeg");
    b.contentHash = "h1";
    meta->insert(b);
    meta->insert(img("c", "", {}, 300, 200));
    meta->insert(img("d_100%", "users_x", {"other"}, 400, 400));  // LIKE wildcards in names / folders
    meta->setDeleted("c", 999);

    auto find = [&](metadata::SearchQuery q) {
        std::vector<std::string> ids;
        for (auto &r : meta->search(q)) ids.push_back(r.id);
        return ids;
    };
    metadata::SearchQuery q;
    test::check(find(q) == std::vector<std::string>{"d_100%", "b", "a"} && meta->countSearch(q) == 3, "all live, newest first");
    q.folder = "users";
    test::check(find(q) == std::vector<std::string>{"b"}, "folder exact");
    q.recursive = true;
    test::check(find(q) == std::vector<std::string>{"b", "a"}, "folder recursive (users_x is not inside users)");
    {  // 0.27.0: SQLite reads a recursive folder as a range (users/ <= folder < users0): nothing next to it slips in
        meta->insert(img("e1", "users-old", {}, 50, 10));    // '-' sorts before '/'
        meta->insert(img("e2", "users.bak", {}, 51, 10));    // '.' too
        meta->insert(img("e3", "users0", {}, 52, 10));       // '0' is the end of the range
        meta->insert(img("e4", "users/team/deep", {}, 53, 10));
        meta->insert(img("e5", "Users/x", {}, 54, 10));      // folders are case-sensitive (as on PostgreSQL)
        auto got = find(q);
        test::check(got == std::vector<std::string>{"b", "a", "e4"} && meta->countSearch(q) == 3,
                    "recursive range: sub-folders in, users-old / users.bak / users0 / Users out");
        q.offset = 1;
        q.limit = 1;
        test::check(find(q) == std::vector<std::string>{"a"}, "recursive list pages (limit / offset)");
        q.offset = 0;
        q.limit = 20;
        for (const char *id : {"e1", "e2", "e3", "e4", "e5"}) meta->remove(id);
    }
    q = {};
    q.allTags = {"staff", "blue"};
    test::check(find(q) == std::vector<std::string>{"a"}, "all tags");
    q = {};
    q.anyTags = {"blue", "other"};
    test::check(find(q) == std::vector<std::string>{"d_100%", "a"}, "any tag");
    q = {};
    q.contextKey = "userId";
    q.contextValue = "42";
    test::check(find(q) == std::vector<std::string>{"a"}, "context value");
    q.contextValue = "";
    test::check(find(q) == std::vector<std::string>{"a"}, "context key exists");
    q = {};
    q.text = "100%";
    test::check(find(q) == std::vector<std::string>{"d_100%"}, "text search escapes LIKE wildcards");
    q.text = "_";
    test::check(find(q) == std::vector<std::string>{"d_100%"}, "'_' is literal");
    q = {};
    q.format = "jpeg";
    test::check(find(q) == std::vector<std::string>{"b"}, "format");
    q = {};
    q.minBytes = 200;
    q.sort = "bytes";
    q.ascending = true;
    test::check(find(q) == std::vector<std::string>{"a", "d_100%"}, "min bytes + sort by size");
    q = {};
    q.createdAfter = 150;
    q.createdBefore = 401;
    q.limit = 1;
    test::check(find(q) == std::vector<std::string>{"d_100%"} && meta->countSearch(q) == 2, "date range, limit, count");

    auto fs_ = meta->folders();
    test::check(fs_.size() == 3 && fs_[0].path == "users" && fs_[1].path == "users/team" && fs_[2].path == "users_x", "folders");
    test::check(meta->moveFolder("users", "people") == 2, "move folder with sub-folders");
    test::check(meta->find("a")->folder == "people/team" && meta->find("b")->folder == "people" && meta->find("d_100%")->folder == "users_x",
                "moved paths (users_x untouched)");
    meta->addTags("b", {"new", "staff"});
    meta->removeTags("a", {"blue"});
    test::check(meta->find("b")->tags == std::vector<std::string>{"new", "staff"} && meta->find("a")->tags == std::vector<std::string>{"staff"},
                "add / remove tags");
    auto counts = meta->tagCounts();
    test::check(counts.size() == 3 && counts[2].first == "staff" && counts[2].second == 2, "tag counts");
    test::check(meta->findByHash("h1").size() == 2 && meta->findByHash("").empty(), "find by hash");
    {  // 0.27.0: a page of the copies (uploads list 10 at most) and how many there are
        for (int i = 0; i < 25; i++) {
            auto d = img("dup" + std::to_string(100 + i), "", {}, 1000 + i, 10);
            d.contentHash = "h2";
            meta->insert(d);
        }
        auto first = meta->findByHash("h2", 10);
        test::check(first.size() == 10 && first.front().id == "dup100" && first.back().id == "dup109", "find by hash: oldest 10");
        auto page = meta->findByHash("h2", 10, 20);
        test::check(page.size() == 5 && page.front().id == "dup120", "find by hash: offset");
        test::check(meta->countByHash("h2") == 25 && meta->countByHash("h2", "dup100") == 24 && meta->countByHash("") == 0, "count by hash");
        auto others = meta->findByHash("h2", 3, 0, "dup100");
        test::check(others.size() == 3 && others.front().id == "dup101", "find by hash without one id");
        meta->setDeleted("dup101", 5);
        test::check(meta->countByHash("h2") == 24 && meta->findByHash("h2").size() == 24, "the trash is not a copy");
        for (int i = 0; i < 25; i++) meta->remove("dup" + std::to_string(100 + i));
    }
    meta->rename("a", "a2");
    test::check(meta->find("a2")->tags == std::vector<std::string>{"staff"}, "tags follow a rename");
    meta->remove("b");
    test::check(meta->tagCounts().size() == 2, "tags go with the image");

    // ---- presets
    std::vector<std::string> checked;
    auto chk = [&](const std::string &t) { checked.push_back(t); };
    auto p = Preset::fromJson("avatar",
                              express::parseJson(R"({"folder":"/avatars/","tags":"b,a","access":"private","eager":["t_x","w_10"],
                                 "transformation":"w_100,c_fit","onDuplicate":"reuse","allowedFormats":["jpg","png"],"maxBytes":1000,"unsigned":true})"),
                              chk);
    test::check(p.folder == "avatars" && p.tags == std::vector<std::string>{"a", "b"} && p.access == "private" && p.eager.size() == 2 &&
                    p.allowedFormats == std::vector<std::string>{"jpeg", "png"} && p.maxBytes == 1000 && p.allowUnsigned &&
                    checked.size() == 3,
                "preset parsed, transformations checked");
    auto again = Preset::fromJson("avatar", p.toJson(), chk);
    test::check(again.toJson() == p.toJson(), "preset round-trips");
    test::check(invalid([&] { Preset::fromJson("Bad Name", express::parseJson("{}"), chk); }) &&
                    invalid([&] { Preset::fromJson("p", express::parseJson("{\"colour\":1}"), chk); }) &&
                    invalid([&] { Preset::fromJson("p", express::parseJson("{\"onDuplicate\":\"maybe\"}"), chk); }) &&
                    invalid([&] { Preset::fromJson("p", express::parseJson("{\"allowedFormats\":[\"bmp\"]}"), chk); }),
                "bad presets refused");
    test::check(splitEager("a|b;c||") == std::vector<std::string>{"a", "b", "c"}, "eager list split");

    // ---- named transformations
    NamedTransforms named(meta, 2500);
    named.save("avatar", "w_128,h_128,c_thumb,g_face,r_max", true);
    named.save("private-big", "w_2000", false);
    test::check(named.lookup("avatar") == "w_128,h_128,c_thumb,g_face,r_max" && !named.lookup("nope"), "lookup");
    test::check(named.openWithoutSignature("t_avatar") && !named.openWithoutSignature("t_private-big") &&
                    !named.openWithoutSignature("t_avatar,w_9999") && !named.openWithoutSignature("w_10"),
                "only a lone, allowed t_ is open without a signature");
    bool refused = false;
    try {
        named.save("loop", "t_avatar", true);
    } catch (const image::TransformError &) {
        refused = true;
    }
    test::check(refused && invalid([&] { named.save("Bad", "w_1", true); }), "nested t_ and bad names refused");
    NamedTransforms reloaded(meta, 2500);
    test::check(reloaded.lookup("avatar").has_value(), "named transformations survive a restart");
    test::check(named.remove("avatar") && !named.lookup("avatar"), "remove");

    // ---- eager: keys equal what delivery computes
    auto store = std::make_shared<storage::LocalStorage>((dir / "storage").string());
    auto cache = std::make_shared<cache::TransformCache>(store, meta, cache::CacheOptions{.enabled = true, .maxBytes = 1 << 30});
    {
        EagerRenderer eager(store, cache, named.lookupFn(), 2500);
        named.save("thumb", "w_16,h_16,c_fill", true);
        auto photo = test::readFile(std::string(IMAGEPP_FIXTURES) + "/photo.png");
        auto r = img("e1", "", {}, 1);
        r.storageKey = ImageService::newOriginalKey("png");
        r.version = 3;
        store->put(r.storageKey, photo);
        meta->insert(r);
        auto keys = eager.keysFor(r, "t_thumb");
        auto t = image::parseTransform("t_thumb", 2500, named.lookupFn()).resolved({}, 2500);
        std::string expected = cache::TransformCache::keyFor(
            "e1", cache::TransformCache::versionedFingerprint(t.canonical(), 3, "png"), "png");
        test::check(keys.size() == 1 && keys[0].first == expected && keys[0].second == "png", "eager key = delivery key");
        test::check(eager.keysFor(r, "w_10,f_auto").size() >= 2, "f_auto: several formats");
        bool hints = false;
        try {
            eager.validate("w_auto");
        } catch (const image::TransformError &) {
            hints = true;
        }
        test::check(hints, "eager refuses client-hint transformations");
        eager.enqueue(r, {"t_thumb", "w_8,f_webp", "garbage!"});
        eager.drain();
        test::check(eager.made() == 2 && cache->lookup(expected, "png").has_value(), "eager renders into the cache (bad ones skipped)");
    }

    // ---- SSRF address rules
    for (const char *ip : {"127.0.0.1", "10.1.2.3", "172.16.0.1", "172.31.255.255", "192.168.1.1", "169.254.169.254", "100.64.0.1",
                           "0.0.0.0", "224.0.0.1", "255.255.255.255", "::1", "::", "fc00::1", "fd12::1", "fe80::1", "ff02::1",
                           "::ffff:127.0.0.1", "::ffff:10.0.0.1", "not-an-ip"})
        test::check(net::isPrivateAddress(ip), std::string("private: ") + ip);
    for (const char *ip : {"8.8.8.8", "1.1.1.1", "172.32.0.1", "93.184.216.34", "2606:4700:4700::1111", "::ffff:8.8.8.8"})
        test::check(!net::isPrivateAddress(ip), std::string("public: ") + ip);
    auto status = [](const std::string &url, bool allowPrivate) {
        try {
            net::fetchRemote(url, {.allowPrivate = allowPrivate, .timeoutSeconds = 3});
        } catch (const net::FetchError &e) {
            return e.status();
        }
        return 200;
    };
    test::check(status("http://127.0.0.1:9/x.png", false) == 403, "loopback refused before connecting");
    test::check(status("http://169.254.169.254/latest/meta-data", false) == 403, "cloud metadata refused");
    test::check(status("ftp://example.com/x", false) == 400 && status("file:///etc/passwd", false) == 400 &&
                    status("http://user:pw@example.com/", false) == 400 && status("not a url", false) == 400,
                "only http(s), no credentials");
    test::check(status("http://127.0.0.1:9/x.png", true) == 502, "allowPrivate: tries (nothing listens on :9)");

    fs::remove_all(dir);
    return test::report();
}
