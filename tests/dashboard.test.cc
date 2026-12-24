// Stage 9: dashboard sessions (login, idle / max expiry, rotate ends them, CSRF, failed-login
// limit), the live event bus (answer at once, wait, gather a burst, timeout, filter, busy,
// restart), daily usage counters, and the new SQLite queries (stats, tag rename / delete, usage).
#include <express/express.hpp>

#include <algorithm>
#include <filesystem>
#include <functional>
#include <unistd.h>

#include "check.hpp"
#include "events/event_bus.hpp"
#include "metadata/sqlite_metadata_store.hpp"
#include "security/auth.hpp"
#include "security/sessions.hpp"
#include "stats/usage.hpp"

using namespace imagepp;
namespace fs = std::filesystem;

static const std::string KEY = "0123456789abcdef0123456789abcdef";
static const std::string MASTER = "fedcba9876543210fedcba9876543210-master";

static int status(const std::function<void()> &f) {
    try {
        f();
    } catch (const express::HttpError &e) {
        return e.status();
    }
    return 0;
}

static metadata::ImageRecord img(const std::string &id, const std::string &format, std::uint64_t bytes, std::int64_t created,
                                 std::vector<std::string> tags = {}) {
    metadata::ImageRecord r;
    r.id = id;
    r.format = format;
    r.mime = "image/" + format;
    r.width = r.height = 10;
    r.bytes = bytes;
    r.storageKey = "originals/" + id;
    r.createdAt = r.updatedAt = created;
    r.tags = tags;
    return r;
}

// a hand-run timer queue, standing in for the IO loop
struct Timers {
    std::vector<std::pair<double, std::function<void()>>> q;
    events::Schedule schedule() {
        return [this](double s, std::function<void()> fn) { q.emplace_back(s, std::move(fn)); };
    }
    void runAll() {  // soonest first, like the real loop
        auto now = std::move(q);
        q.clear();
        std::stable_sort(now.begin(), now.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
        for (auto &[s, fn] : now) fn();
    }
};

int main() {
    fs::path dir = fs::temp_directory_path() / ("imagepp-dash-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    auto meta = std::make_shared<metadata::SqliteMetadataStore>((dir / "t.db").string());
    auto auth = std::make_shared<security::Authenticator>(meta, KEY, MASTER);

    // ================================================================ sessions
    std::int64_t clock = 1'800'000'000;
    security::Sessions sessions(meta, auth, {.idleSeconds = 1800, .maxSeconds = 12 * 3600, .loginLimit = 3, .maxPerActor = 2},
                                [&] { return clock; });

    auto s = sessions.login(KEY, "1.2.3.4", "test");
    test::check(s.principal.isRoot() && s.token.size() >= 40 && s.csrf.size() >= 30, "root logs in: token + CSRF");
    test::check(!meta->findSession(s.token).has_value() && meta->findSession(security::Sessions::hashToken(s.token)),
                "only the token's hash is stored");
    auto a = sessions.check(s.token);
    test::check(a && a->principal.isRoot() && a->csrf == s.csrf, "check: the session");
    test::check(security::Sessions::csrfMatches(*a, s.csrf) && !security::Sessions::csrfMatches(*a, "x") &&
                    !security::Sessions::csrfMatches(*a, ""),
                "CSRF token compared");
    test::check(!sessions.check("not-a-token") && !sessions.check(""), "unknown token: none");

    clock += 1700;
    test::check(sessions.check(s.token).has_value(), "used within the idle time: still valid");
    clock += 1700;
    test::check(sessions.check(s.token).has_value(), "activity keeps it alive");
    clock += 1801;
    test::check(!sessions.check(s.token), "idle too long: ended");
    test::check(!meta->findSession(security::Sessions::hashToken(s.token)), "ended session removed from the database");

    // max lifetime, whatever the activity
    auto m = sessions.login(KEY, "1.2.3.4", "");
    for (int i = 0; i < 25; i++) {
        clock += 1700;
        if (i < 24) sessions.check(m.token);
    }
    clock += 1700;
    test::check(!sessions.check(m.token), "12 hours: ended even when used");

    // app keys: permissions decide, rotate / revoke end sessions
    auto viewer = auth->createApp("viewer", security::Read | security::Upload);
    auto admin = auth->createApp("admin", security::Admin);
    auto mod = auth->createApp("mod", security::Moderate);
    test::check(status([&] { sessions.login(viewer.app.id + ":" + viewer.secret, "5.5.5.5", ""); }) == 403,
                "read/upload key may not log in: 403");
    auto ms = sessions.login(mod.app.id + ":" + mod.secret, "5.5.5.5", "");
    test::check(ms.principal.can(security::Moderate) && !ms.principal.can(security::Read), "moderate key logs in");
    auto as = sessions.login(admin.app.id + ":" + admin.secret, "5.5.5.5", "");
    test::check(sessions.check(as.token).has_value(), "admin app session");
    auth->update(admin.app.id, std::nullopt, security::Read);
    test::check(!sessions.check(as.token), "permissions cut to read: session ends");
    auth->update(admin.app.id, std::nullopt, security::Admin);
    auto as2 = sessions.login(admin.app.id + ":" + admin.secret, "5.5.5.5", "");
    auth->rotate(admin.app.id);
    test::check(!sessions.check(as2.token), "rotated app: session ends");
    test::check(status([&] { sessions.login(admin.app.id + ":" + admin.secret, "5.5.5.5", ""); }) == 401, "old secret: 401");
    auto ms2 = sessions.check(ms.token);
    test::check(ms2.has_value(), "other apps' sessions unaffected");
    auth->revoke(mod.app.id);
    test::check(!sessions.check(ms.token), "revoked app: session ends");

    // a changed API_KEY ends root sessions
    {
        auto r1 = sessions.login(KEY, "9.9.9.9", "");
        auto other = std::make_shared<security::Authenticator>(meta, std::string(32, 'z'), MASTER);
        security::Sessions afterRestart(meta, other, {}, [&] { return clock; });
        test::check(!afterRestart.check(r1.token), "new API_KEY: old root sessions end");
        security::Sessions same(meta, auth, {}, [&] { return clock; });
        auto r2 = sessions.login(KEY, "9.9.9.9", "");
        test::check(same.check(r2.token).has_value(), "after a restart with the same key: still logged in (from the database)");
    }

    // at most maxPerActor sessions per key
    {
        auto k1 = sessions.login(KEY, "7.7.7.7", "");
        clock += 1;
        auto k2 = sessions.login(KEY, "7.7.7.7", "");
        clock += 1;
        auto k3 = sessions.login(KEY, "7.7.7.7", "");
        security::Sessions fresh(meta, auth, {.maxPerActor = 2}, [&] { return clock; });
        test::check(!fresh.check(k1.token) && fresh.check(k2.token) && fresh.check(k3.token), "oldest session dropped above the limit");
        sessions.logout(k3.token);
        security::Sessions fresh2(meta, auth, {}, [&] { return clock; });
        test::check(!fresh2.check(k3.token) && !sessions.check(k3.token), "logout");
        test::check(sessions.endAllOf("root") >= 1 && !sessions.check(k2.token), "endAllOf");
    }

    // Media Library widget tokens (0.21.1): their own limit, no idle timeout, read + upload only
    {
        security::Sessions es(meta, auth, {.idleSeconds = 1800, .maxSeconds = 12 * 3600, .maxPerActor = 2, .maxEmbedPerActor = 3},
                              [&] { return clock; });
        auto login = es.login(KEY, "8.8.8.8", "");
        std::vector<security::NewSession> toks;
        for (int i = 0; i < 25; i++) {
            clock += 1;
            toks.push_back(es.issue(security::Principal{"root", "root", security::Admin}, "8.8.8.8", "shop", 4 * 3600, "embed"));
        }
        security::Sessions fresh(meta, auth, {.maxPerActor = 2, .maxEmbedPerActor = 3}, [&] { return clock; });
        test::check(fresh.check(login.token).has_value(), "25 embed tokens of a key do not end its dashboard login");
        test::check(!fresh.check(toks[0].token) && fresh.check(toks[24].token).has_value(), "embed tokens have their own limit (oldest dropped)");
        auto e = fresh.check(toks[24].token);
        test::check(e && e->embed && e->principal.can(security::Read) && e->principal.can(security::Upload) &&
                        !e->principal.can(security::Write) && !e->principal.can(security::Admin) && !e->principal.can(security::Moderate),
                    "an admin key's embed token may only read + upload");
        clock += 3600;  // an hour without a request: a login would have ended, the token lasts its ttl
        test::check(es.check(toks[24].token).has_value(), "embed token: no idle timeout within its ttl");
        es.prune();
        test::check(meta->findSession(security::Sessions::hashToken(toks[24].token)).has_value(), "prune keeps an idle embed token");
        clock += 3 * 3600 + 1;
        test::check(!es.check(toks[24].token), "embed token: ends at its ttl");
        // a read-only key (it can't open the dashboard) gets a working token
        auto reader = auth->createApp("reader", security::Read);
        auto rp = auth->fromHeaders("Bearer " + reader.app.id + ":" + reader.secret, "");
        auto rt = es.issue(*rp, "8.8.8.8", "shop", 1800, "embed");
        auto rs = es.check(rt.token);
        test::check(rs && rs->principal.can(security::Read) && !rs->principal.can(security::Upload), "read-only key: its embed token reads");
        auth->update(reader.app.id, std::nullopt, security::Upload);
        test::check(!es.check(rt.token), "key lost 'read': its embed token ends");
        test::check(security::Sessions::embedPermissions(security::Read | security::Write | security::Upload) ==
                        (security::Read | security::Upload),
                    "embedPermissions drops write");
    }

    // failed logins per IP
    {
        for (int i = 0; i < 3; i++) test::check(status([&] { sessions.login("wrong", "6.6.6.6", ""); }) == 401, "wrong key: 401");
        test::check(status([&] { sessions.login(KEY, "6.6.6.6", ""); }) == 429, "3 failures: 429, even with the right key");
        test::check(status([&] { sessions.login(KEY, "6.6.6.7", ""); }) == 0, "another IP is not blocked");
        clock += 15 * 60 + 1;
        test::check(status([&] { sessions.login(KEY, "6.6.6.6", ""); }) == 0, "after the window: allowed again");
        test::check(status([&] { sessions.login("", "6.6.6.8", ""); }) == 400, "empty key: 400 (API_KEY is set)");
    }
    {
        // development without API_KEY: an empty key opens a root session
        auto openAuth = std::make_shared<security::Authenticator>(meta, "", MASTER);
        security::Sessions open(meta, openAuth, {}, [&] { return clock; });
        auto o = open.login("", "1.1.1.1", "");
        test::check(o.principal.isRoot() && open.check(o.token).has_value(), "open server: empty key logs in as root");
    }
    {
        clock += 13 * 3600;
        auto n = sessions.prune();
        test::check(n >= 1, "prune removes expired sessions");
    }

    // ================================================================ system signer
    {
        auto secret = auth->systemSecret();
        test::check(secret.has_value(), "system signer available with MASTER_SECRET");
        auto tok = security::parseUrlToken(security::urlToken("_sys", *secret, "v1/w_64/abc", 2'000'000'000));
        unsigned perms = 0;
        test::check(tok && auth->verifyUrl(*tok, "v1/w_64/abc", 1'900'000'000, &perms) == security::UrlCheck::Ok &&
                        (perms & security::Moderate) && (perms & security::Read) && !(perms & security::Admin),
                    "system signature: read + moderate, not admin");
        test::check(auth->verifyUrl(*tok, "v1/w_65/abc", 1'900'000'000) == security::UrlCheck::BadSignature, "changed path: bad");
        test::check(auth->verifyUrl(*tok, "v1/w_64/abc", 2'100'000'000) == security::UrlCheck::Expired, "expired");
        security::Authenticator noMaster(meta, KEY, "");
        test::check(!noMaster.systemSecret() && noMaster.verifyUrl(*tok, "v1/w_64/abc", 1) == security::UrlCheck::UnknownApp,
                    "no MASTER_SECRET: no system signer");
        security::Authenticator otherKey(meta, std::string(32, 'q'), MASTER);
        test::check(otherKey.verifyUrl(*tok, "v1/w_64/abc", 1'900'000'000) == security::UrlCheck::BadSignature,
                    "new API_KEY: old system signatures stop working");
    }

    // ================================================================ event bus
    {
        events::EventBus bus(3, 2);
        Timers t;
        test::check(bus.lastId() == 0, "empty bus");
        bus.publish("image.uploaded", express::obj("id", "a"));
        std::vector<events::Event> got;
        auto r = bus.wait(0, nullptr, [&](std::vector<events::Event> e) { got = std::move(e); }, 25, t.schedule());
        test::check(r == events::EventBus::WaitResult::Answered && got.size() == 1 && got[0].id == 1 &&
                        got[0].data == "{\"id\":\"a\"}",
                    "an event newer than `after`: answered at once");

        got.clear();
        bool called = false;
        r = bus.wait(1, nullptr, [&](std::vector<events::Event> e) { called = true; got = std::move(e); }, 25, t.schedule());
        test::check(r == events::EventBus::WaitResult::Waiting && !called && bus.waiting() == 1, "nothing new: waits");
        bus.publish("image.deleted", express::obj("id", "b"));
        bus.publish("image.updated", express::obj("id", "c"));
        test::check(!called, "a burst is gathered first");
        // timers: the 25 s timeout and one 0.2 s gather (not one per event)
        test::check(t.q.size() == 2, "one gather timer for the burst");
        t.runAll();
        test::check(called && got.size() == 2 && got[0].type == "image.deleted" && got[1].id == 3, "both events in one answer");
        test::check(bus.waiting() == 0, "answered listener is gone");

        // timeout
        called = false;
        bus.wait(3, nullptr, [&](std::vector<events::Event> e) { called = e.empty(); }, 25, t.schedule());
        t.runAll();
        test::check(called, "timeout: empty answer");

        // filter
        std::vector<events::Event> mod;
        auto onlyMod = [](const std::string &type) { return type.rfind("moderation.", 0) == 0; };
        bus.wait(3, onlyMod, [&](std::vector<events::Event> e) { mod = std::move(e); }, 25, t.schedule());
        bus.publish("image.uploaded", express::obj("id", "d"));
        test::check(t.q.size() == 1, "an event the listener may not see wakes nothing");
        bus.publish("moderation.pending", express::obj("id", "d"));
        t.runAll();
        test::check(mod.size() == 1 && mod[0].type == "moderation.pending", "filtered listener gets only its events");

        // keep: only the last 3; lost
        bool lost = false;
        auto old = bus.since(1, nullptr, 500, &lost);
        test::check(old.size() == 3 && old.front().id == 3 && lost, "only the newest 3 kept; older ones reported lost");
        bus.since(4, nullptr, 500, &lost);
        test::check(!lost, "nothing lost when the listener is up to date");

        // busy
        int answered = 0;
        bus.wait(bus.lastId(), nullptr, [&](std::vector<events::Event>) { answered++; }, 25, t.schedule());
        bus.wait(bus.lastId(), nullptr, [&](std::vector<events::Event>) { answered++; }, 25, t.schedule());
        test::check(bus.wait(bus.lastId(), nullptr, [&](std::vector<events::Event>) {}, 25, t.schedule()) ==
                        events::EventBus::WaitResult::Busy,
                    "third listener above the limit: busy");
        t.runAll();
        test::check(answered == 2, "both waiting listeners answered (timeout)");

        // an id from before a restart: not a reason to wait forever
        got.clear();
        auto rr = bus.wait(9999, nullptr, [&](std::vector<events::Event> e) { got = std::move(e); }, 25, t.schedule());
        test::check(rr == events::EventBus::WaitResult::Waiting, "id from before a restart: waits for new events");
        bus.publish("image.uploaded", express::obj("id", "z"));
        t.runAll();
        test::check(got.size() == 1 && got[0].id == bus.lastId(), "... and gets the next one");
    }

    // ================================================================ SQLite: stats, tags, usage
    {
        auto st0 = meta->libraryStats(0);
        test::check(st0.images == 0 && st0.uploadsPerDay.empty(), "empty library");
        std::int64_t day = 1'800'000'000 / 86400 * 86400;
        meta->insert(img("p1", "png", 100, day + 10, {"old", "x"}));
        meta->insert(img("p2", "png", 300, day + 20, {"old", "new"}));
        auto j = img("j1", "jpeg", 50, day - 86400 + 5, {"x"});
        j.access = "private";
        meta->insert(j);
        auto q = img("q1", "gif", 7, day + 30);
        q.moderation = "pending";
        q.folder = "queue";
        meta->insert(q);
        meta->insert(img("t1", "webp", 1000, day - 5 * 86400));
        meta->setDeleted("t1", day);
        auto st = meta->libraryStats(day - 86400);
        test::check(st.images == 4 && st.bytes == 457 && st.privateImages == 1 && st.pending == 1, "stats: live images");
        test::check(st.trash == 1 && st.trashBytes == 1000, "stats: trash");
        test::check(st.byFormat.size() == 3 && st.byFormat[0].format == "png" && st.byFormat[0].images == 2 &&
                        st.byFormat[0].bytes == 400,
                    "stats: by format, most first");
        test::check(st.folders == 1 && st.tags == 3, "stats: folders, tags");
        test::check(st.uploadsPerDay.size() == 2 && st.uploadsPerDay[0].second == 1 && st.uploadsPerDay[1].second == 3 &&
                        st.uploadsPerDay[1].first == stats::dayOf(day),
                    "stats: uploads per UTC day (trashed image too old to count)");

        auto changed = meta->renameTag("old", "new");
        test::check(changed == std::vector<std::string>{"p1", "p2"}, "renameTag: images changed");
        test::check(meta->find("p1")->tags == std::vector<std::string>{"new", "x"} && meta->find("p2")->tags == std::vector<std::string>{"new"},
                    "renameTag merges with an existing tag");
        test::check(meta->renameTag("nothing", "y").empty(), "renameTag of an unused tag: nothing");
        test::check(meta->removeTag("x") == std::vector<std::string>{"j1", "p1"} && meta->find("p1")->tags == std::vector<std::string>{"new"},
                    "removeTag");

        meta->addUsage({{"2026-12-01", "root", 3, 1, 100, 0, 0, 0, 0}, {"2026-12-01", "public", 0, 0, 0, 5, 2, 3, 900}});
        meta->addUsage({{"2026-12-01", "root", 2, 0, 0, 0, 0, 0, 0}, {"2026-12-02", "root", 1, 0, 0, 0, 0, 0, 0}});
        auto u = meta->usageSince("2026-12-01");
        test::check(u.size() == 3 && u[0].actor == "public" && u[0].bytesServed == 900 && u[1].actor == "root" &&
                        u[1].apiCalls == 5 && u[1].uploads == 1,
                    "usage rows added up per day + actor");
        test::check(meta->pruneUsage("2026-12-02") == 2 && meta->usageSince("2000-01-01").size() == 1, "pruneUsage");
    }
    {
        stats::Usage usage(meta, 0);
        usage.apiCall("root");
        usage.apiCall("root");
        usage.apiCall("");
        usage.upload("ak_x", 1234);
        usage.delivery(500, true, false);
        usage.delivery(700, false, true);
        auto rows = usage.since(stats::dayOf(events::nowSeconds()));
        std::int64_t api = 0, deliveries = 0, served = 0, renders = 0, hits = 0, uploads = 0;
        bool anon = false;
        for (const auto &r : rows) {
            api += r.apiCalls;
            deliveries += r.deliveries;
            served += r.bytesServed;
            renders += r.renders;
            hits += r.cacheHits;
            uploads += r.uploads;
            if (r.actor == "anonymous") anon = true;
        }
        test::check(api == 3 && uploads == 1 && deliveries == 2 && served == 1200 && renders == 1 && hits == 1 && anon,
                    "Usage: counters written and read back");
        usage.apiCall("root");
        usage.flush();
        rows = usage.since(stats::dayOf(events::nowSeconds()));
        std::int64_t api2 = 0;
        for (const auto &r : rows) api2 += r.apiCalls;
        test::check(api2 == 4, "a second flush adds to the stored row");
        test::check(stats::dayOf(0) == "1970-01-01" && stats::dayOf(1766188800) == "2025-12-20", "dayOf (UTC)");
    }

    fs::remove_all(dir);
    return test::report();
}
