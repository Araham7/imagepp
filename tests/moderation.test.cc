// Stage 10c: which uploads need moderation, who may see unapproved images, the approve / reject
// state machine (reject purges derived files), the rejected-image sweeper, presets, the search
// filter and the "moderate" permission.
#include <express/express.hpp>

#include <unistd.h>

#include <chrono>
#include <filesystem>

#include "cache/transform_cache.hpp"
#include "check.hpp"
#include "images/image_service.hpp"
#include "images/moderation.hpp"
#include "images/presets.hpp"
#include "metadata/sqlite_metadata_store.hpp"
#include "security/auth.hpp"
#include "storage/local_storage.hpp"

using namespace imagepp;
namespace fs = std::filesystem;
using test::check;

namespace {
std::int64_t now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}
metadata::ImageRecord img(const std::string &id, const std::string &folder, const std::string &moderation = "approved") {
    metadata::ImageRecord r;
    r.id = id;
    r.folder = folder;
    r.format = "png";
    r.mime = "image/png";
    r.width = r.height = 10;
    r.bytes = 3;
    r.storageKey = "originals/" + id + ".png";
    r.createdAt = now();
    r.moderation = moderation;
    return r;
}
int statusOf(const std::function<void()> &f) {
    try {
        f();
        return 200;
    } catch (const express::HttpError &e) {
        return e.status();
    }
}
}  // namespace

int main() {
    // ---- scope
    {
        images::ModerationOptions off;
        images::ModerationOptions all{.mode = "manual"};
        images::ModerationOptions some{.mode = "manual", .folders = {"ugc", "users/avatars"}};
        check(!images::needsModeration(off, "ugc", ""), "off: nothing waits");
        check(images::needsModeration(off, "", "manual"), "off + preset manual: waits");
        check(images::needsModeration(all, "", "") && images::needsModeration(all, "x/y", ""), "manual: everything waits");
        check(!images::needsModeration(all, "ugc", "none"), "preset none wins");
        check(images::needsModeration(some, "ugc", "") && images::needsModeration(some, "ugc/2026", ""), "folder and below");
        check(!images::needsModeration(some, "ugcx", "") && !images::needsModeration(some, "", ""), "not other folders");
        check(images::needsModeration(some, "users/avatars", "") && !images::needsModeration(some, "users", ""), "nested folder");
        // Stage 10d: auto
        images::ModerationOptions autoSome{.mode = "auto", .folders = {"ugc"}};
        check(images::moderationMode(autoSome, "ugc/x", "") == "auto" && images::moderationMode(autoSome, "other", "").empty(),
              "auto in its folders only");
        check(images::moderationMode(off, "", "auto") == "auto" && images::moderationMode(autoSome, "ugc", "manual") == "manual" &&
                  images::moderationMode(autoSome, "ugc", "none").empty(),
              "preset auto / manual / none win");
        check(images::moderationMode(all, "", "") == "manual" && images::needsModeration(autoSome, "ugc", ""), "manual mode, needs()");
    }

    // ---- who sees unapproved images
    {
        check(!images::mayViewUnapproved(false, security::Admin), "unsigned: never");
        check(images::mayViewUnapproved(true, security::Admin), "signed by admin");
        check(images::mayViewUnapproved(true, security::Moderate | security::Read), "signed by moderate");
        check(!images::mayViewUnapproved(true, security::Read | security::Write | security::Upload), "signed by read/write: no");
        check(security::parsePermissions("read,moderate") == (security::Read | security::Moderate), "'moderate' permission parses");
        check(security::permissionsString(security::Moderate | security::Upload) == "upload,moderate", "permission names");
        security::Principal mod{"app_m", "m", security::Moderate};
        security::Principal admin{"root", "root", security::Admin};
        security::Principal writer{"app_w", "w", security::Write};
        check(mod.can(security::Moderate) && admin.can(security::Moderate) && !writer.can(security::Moderate), "need(moderate)");
        check(!mod.can(security::Write), "moderate does not imply write");
    }

    // ---- presets
    {
        auto nocheck = [](const std::string &) {};
        auto p = images::Preset::fromJson("ugc", express::parseJson(R"({"moderation":"manual"})"), nocheck);
        check(p.moderation == "manual" && p.toJson()["moderation"].asString() == "manual", "preset moderation manual");
        bool bad = false;
        try {
            images::Preset::fromJson("x", express::parseJson(R"({"moderation":"maybe"})"), nocheck);
        } catch (const std::invalid_argument &) {
            bad = true;
        }
        check(bad, "preset moderation validated");
        // Stage 10d: "auto" = the AI score decides
        auto a = images::Preset::fromJson("x", express::parseJson(R"({"moderation":"auto"})"), nocheck);
        check(a.moderation == "auto" && a.toJson()["moderation"].asString() == "auto", "preset moderation auto");
    }

    fs::path dir = fs::temp_directory_path() / ("imagepp-mod-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        auto store = std::make_shared<storage::LocalStorage>((dir / "data").string());
        auto meta = std::make_shared<metadata::SqliteMetadataStore>((dir / "t.db").string());
        auto cache = std::make_shared<cache::TransformCache>(store, meta, cache::CacheOptions{});
        auto svc = std::make_shared<images::ImageService>(store, meta, cache, images::Options{.trashRetentionDays = 30});
        images::Moderation mod(meta, cache, svc, images::ModerationOptions{.mode = "manual", .rejectedTrashDays = 7});

        for (auto *id : {"old", "new1", "new2", "new3"}) store->put(std::string("originals/") + id + ".png", "png");
        meta->insert(img("old", ""));               // an image from before moderation
        meta->insert(img("new1", "ugc", "pending"));
        meta->insert(img("new2", "ugc", "pending"));
        meta->insert(img("new3", "ugc", "pending"));
        check(meta->find("old")->moderation == "approved" && meta->find("old")->deliverable(), "default: approved");
        check(!meta->find("new1")->deliverable(), "pending: not deliverable");

        metadata::SearchQuery q;
        q.moderation = "pending";
        check(meta->countSearch(q) == 3, "search: moderation=pending");
        q.moderation = "approved";
        check(meta->countSearch(q) == 1, "search: moderation=approved");

        auto a = mod.decide("new1", "approved", "app_m", "ignored");
        check(a.changed && a.image.moderation == "approved" && a.image.moderatedBy == "app_m" && a.image.moderationReason.empty(),
              "approve");
        check(meta->find("new1")->deliverable() && meta->find("new1")->moderatedAt > 0, "approved: stored, deliverable");
        check(!mod.decide("new1", "approved", "x", "").changed, "approve twice: no change (no second webhook)");

        // a cached derivative of new2 disappears on reject
        auto key = cache::TransformCache::keyFor("new2", "fp", "webp");
        cache->store(key, "new2", "RIFFxxxxWEBP");
        check(cache->lookup(key, "webp").has_value(), "derived file cached");
        auto r = mod.decide("new2", "rejected", "root", "not suitable");
        check(r.changed && r.image.moderation == "rejected" && r.image.moderationReason == "not suitable", "reject with reason");
        check(!cache->lookup(key, "webp").has_value(), "reject purges the derived cache");
        check(!meta->find("new2")->deliverable(), "rejected: hidden");
        check(mod.decide("new2", "approved", "root", "").image.deliverable(), "rejected -> approved works");
        mod.decide("new2", "rejected", "root", "again");

        check(statusOf([&] { mod.decide("nope", "approved", "x", ""); }) == 404, "unknown image: 404");
        check(statusOf([&] { mod.decide("new3", "pending", "x", ""); }) == 400, "bad status: 400");
        svc->remove("new3", false);
        check(statusOf([&] { mod.decide("new3", "approved", "x", ""); }) == 404, "trashed image: 404");
        svc->restore("new3");

        mod.markPending("new1");
        check(meta->find("new1")->moderation == "pending", "markPending (replaced image)");

        // sweeper: rejected for longer than 7 days -> trash
        check(mod.sweepRejected().empty(), "fresh rejection stays");
        meta->setModeration("new2", "rejected", "root", now() - 8 * 86400, "old");
        auto swept = mod.sweepRejected();
        check(swept.size() == 1 && swept[0].id == "new2" && swept[0].trashed(), "old rejection moved to the trash");
        check(!meta->find("new2") && meta->findAny("new2"), "in the trash, restorable");

        images::Moderation keep(meta, cache, svc, images::ModerationOptions{.mode = "manual"});
        meta->setModeration("new3", "rejected", "root", now() - 100 * 86400, "");
        check(keep.sweepRejected().empty() && meta->find("new3"), "rejectedTrashDays=0: stays hidden, not trashed");
    }
    fs::remove_all(dir);
    return test::report();
}
