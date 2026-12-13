// Stage 10: automatic watermarks (rules, validation, storage), layer images (lookup, private rules,
// cache tags), the fl_no_watermark rule, and eager keys that include watermarks exactly like delivery.
#include <express/express.hpp>

#include <filesystem>
#include <functional>
#include <unistd.h>

#include "cache/transform_cache.hpp"
#include "check.hpp"
#include "image/render.hpp"
#include "images/eager.hpp"
#include "images/layers.hpp"
#include "images/named_transforms.hpp"
#include "images/organize.hpp"
#include "images/watermarks.hpp"
#include "metadata/sqlite_metadata_store.hpp"
#include "security/auth.hpp"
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
                                 const std::string &access = "public") {
    metadata::ImageRecord r;
    r.id = id;
    r.format = "png";
    r.mime = "image/png";
    r.width = 80;
    r.height = 40;
    r.bytes = 100;
    r.storageKey = "originals/" + id + ".png";
    r.createdAt = r.updatedAt = 100;
    r.folder = folder;
    r.tags = images::normalizeTags(tags);
    r.access = access;
    return r;
}

static express::Json J(const char *text) { return express::parseJson(text); }

int main() {
    fs::path dir = fs::temp_directory_path() / ("imagepp-wm-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    auto meta = std::make_shared<metadata::SqliteMetadataStore>((dir / "t.db").string());
    auto store = std::make_shared<storage::LocalStorage>((dir / "store").string());
    const std::string logoBytes = test::readFile(std::string(IMAGEPP_FIXTURES) + "/logo.png");
    meta->insert(img("logo", "brand", {}));
    store->put("originals/logo.png", logoBytes);
    meta->insert(img("secret-logo", "brand", {}, "private"));
    store->put("originals/secret-logo.png", logoBytes);
    meta->insert(img("shoe", "products/shoes", {"sale"}));
    meta->insert(img("p2", "products2", {}));
    meta->insert(img("avatar", "users", {}));

    // ---- validation
    {
        images::Watermarks wm(meta, 2500);
        test::check(!wm.any() && wm.list().empty(), "nothing is watermarked until a watermark is saved");
        test::check(invalid([&] { wm.save("Bad Name", J(R"({"layer":"l_logo","all":true})")); }), "bad name");
        test::check(invalid([&] { wm.save("w", J(R"({"folders":["products"]})")); }), "layer is required");
        test::check(invalid([&] { wm.save("w", J(R"({"layer":"l_logo"})")); }), "rules are required (folders / tags / all)");
        test::check(invalid([&] { wm.save("w", J(R"({"layer":"l_logo","folders":[""]})")); }), "\"\" is not a folder");
        test::check(invalid([&] { wm.save("w", J(R"({"layer":"l_logo","all":true,"colour":"red"})")); }), "unknown field refused");
        test::check(invalid([&] { wm.save("w", J(R"({"layer":"l_missing","all":true})")); }), "the logo must exist");
        test::check(invalid([&] { wm.save("w", J(R"({"layer":"w_100/l_logo","all":true})")); }), "exactly one layer component");
        bool badLayer = false;
        try {
            wm.save("w", J(R"({"layer":"l_logo,o_500","all":true})"));
        } catch (const image::TransformError &) {
            badLayer = true;
        }
        test::check(badLayer, "a bad layer is a TransformError (400)");
        test::check(invalid([&] { wm.save("w", J(R"({"layer":"l_logo","all":"yes"})")); }), "all must be a boolean");
        test::check(wm.list().empty(), "refused watermarks are not saved");
    }

    // ---- matching, persistence
    {
        images::Watermarks wm(meta, 2500);
        auto shop = wm.save("shop", J(R"({"layer":"l_logo,g_south_east,o_60,w_0.2","folders":["/products/"]})"));
        test::check(shop.folders == std::vector<std::string>{"products"} && shop.enabled, "folders normalised, enabled by default");
        test::check(wm.layersFor(*meta->find("shoe")).size() == 1, "a sub-folder matches");
        test::check(wm.layersFor(*meta->find("p2")).empty(), "\"products2\" is not inside \"products\"");
        test::check(wm.layersFor(*meta->find("avatar")).empty(), "other folders are left alone");
        wm.save("sale", J(R"({"layer":"l_text:arial_30:SALE,co_red","tags":"sale"})"));
        auto both = wm.layersFor(*meta->find("shoe"));
        test::check(both.size() == 2 && both[0].kind == image::LayerKind::Text && both[1].imageId == "logo",
                    "folder + tag watermarks, in name order");
        wm.save("off", J(R"({"layer":"l_logo","all":true,"enabled":false})"));
        test::check(wm.layersFor(*meta->find("avatar")).empty(), "a disabled watermark does nothing");
        wm.save("everyone", J(R"({"layer":"l_logo,o_10","all":true})"));
        test::check(wm.layersFor(*meta->find("avatar")).size() == 1, "all: every image");
        wm.save("zz-extra", J(R"({"layer":"l_logo,o_20","all":true})"));
        test::check(static_cast<int>(wm.layersFor(*meta->find("shoe")).size()) == images::MAX_AUTO_WATERMARKS,
                    "at most 3 watermarks on one image");

        images::Watermarks again(meta, 2500);
        test::check(again.list().size() == 5 && again.find("shop") && again.find("shop")->layer == "l_logo,g_south_east,o_60,w_0.2",
                    "watermarks survive a restart");
        test::check(again.remove("zz-extra") && !again.remove("zz-extra") && again.list().size() == 4, "remove");
        test::check(again.find("shop")->toJson()["folders"][0].asString() == "products", "JSON view");
        again.remove("everyone");
        again.remove("off");
        again.remove("sale");
    }

    // ---- layer images: lookup, private rules, cache tag
    auto lookup = [&](const std::string &id) { return meta->find(id); };
    {
        auto t = image::parseTransform("l_logo,g_north/l_logo,o_50/l_text:sans_10:x", 2500);
        auto recs = images::resolveLayers(t, lookup, false);
        test::check(recs.size() == 1 && recs[0].id == "logo", "each layer image looked up once");
        test::check(images::layerTag(recs) == "|layers:logo.v1", "layer tag: id + version");
        test::check(images::layerTag({}) == "", "no image layers, no tag");
        auto bytes = images::loadLayers(*store, recs);
        test::check(bytes.size() == 1 && bytes["logo"] == logoBytes, "layer bytes loaded");
        int missing = 0, priv = 0;
        try {
            images::resolveLayers(image::parseTransform("l_nope", 2500), lookup, true);
        } catch (const images::LayerError &e) {
            missing = e.status;
        }
        try {
            images::resolveLayers(image::parseTransform("l_secret-logo", 2500), lookup, false);
        } catch (const images::LayerError &e) {
            priv = e.status;
        }
        test::check(missing == 404, "unknown layer image -> 404");
        test::check(priv == 401, "a private layer image in an unsigned URL -> 401");
        test::check(images::resolveLayers(image::parseTransform("l_secret-logo", 2500), lookup, true).size() == 1,
                    "a private layer image in a signed URL is fine");
        test::check(images::resolveLayers(image::parseTransform("l_secret-logo", 2500), lookup, false, {"secret-logo"}).size() == 1,
                    "an automatic watermark's private logo is trusted");
        auto v2 = *meta->find("logo");
        v2.version = 2;
        test::check(images::layerTag({v2}) != images::layerTag({*meta->find("logo")}), "a new logo version changes the cache key");
    }

    // ---- fl_no_watermark: only signed by an admin app
    test::check(!images::mayBypassWatermark(false, security::Admin), "unsigned -> no");
    test::check(!images::mayBypassWatermark(true, security::Read | security::Write | security::Upload), "signed, not admin -> no");
    test::check(images::mayBypassWatermark(true, security::Admin), "signed by an admin app -> yes");

    // ---- eager keys include automatic watermarks exactly like delivery does
    {
        auto cache = std::make_shared<cache::TransformCache>(store, meta, cache::CacheOptions{.enabled = true, .maxBytes = 1 << 30});
        images::NamedTransforms named(meta, 2500);
        auto wm = std::make_shared<images::Watermarks>(meta, 2500);
        images::EagerRenderer eager(store, cache, named.lookupFn(), 2500);
        auto shoe = *meta->find("shoe");
        auto before = eager.keysFor(shoe, "w_10,f_png");
        eager.setLayerSources(lookup, wm);
        auto withShop = eager.keysFor(shoe, "w_10,f_png");
        // what delivery computes: parsed + automatic layers, canonical + layer tag
        auto t = image::parseTransform("w_10,f_png", 2500).resolved({}, 2500);
        for (auto &l : wm->layersFor(shoe)) t.layers.push_back(l);
        auto recs = images::resolveLayers(t, lookup, true);
        auto fp = cache::TransformCache::versionedFingerprint(t.canonical() + images::layerTag(recs), shoe.version, "png");
        test::check(withShop.size() == 1 && withShop[0].first == cache::TransformCache::keyFor("shoe", fp, "png"),
                    "eager key = delivery key with the watermark");
        test::check(before[0].first != withShop[0].first, "watermarked and clean results never share a cache key");
        auto avatar = *meta->find("avatar");
        test::check(eager.keysFor(avatar, "w_10,f_png")[0].first == images::EagerRenderer(store, cache, named.lookupFn(), 2500).keysFor(avatar, "w_10,f_png")[0].first,
                    "images without a watermark keep their old keys");
        bool refused = false;
        try {
            eager.validate("w_10,fl_no_watermark");
        } catch (const image::TransformError &) {
            refused = true;
        }
        test::check(refused, "eager can't make clean copies (fl_no_watermark)");
        wm->save("shop", J(R"({"layer":"l_logo,g_south_east,o_90","folders":["products"]})"));
        test::check(eager.keysFor(shoe, "w_10,f_png")[0].first != withShop[0].first, "changing the watermark changes the key");
    }

    fs::remove_all(dir);
    return test::report();
}
