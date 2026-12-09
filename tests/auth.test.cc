// Stage 4 auth: root key, app keys (Bearer / Basic / X-API-Key), permissions, revoke / rotate,
// signed URLs, signed uploads, the audit log, and the production safety rules in config::load().
#include <express/crypto.hpp>
#include <express/express.hpp>

#include <cstdlib>
#include <filesystem>
#include <functional>
#include <stdexcept>
#include <unistd.h>

#include "check.hpp"
#include "config/config.hpp"
#include "metadata/sqlite_metadata_store.hpp"
#include "security/audit_log.hpp"
#include "security/auth.hpp"
#include "security/signing.hpp"

using namespace imagepp;
using namespace imagepp::security;
namespace fs = std::filesystem;

static const std::string KEY = "0123456789abcdef0123456789abcdef";  // 32 chars
static const std::string MASTER = "fedcba9876543210fedcba9876543210-master";

static int status(const std::function<void()> &f) {
    try {
        f();
    } catch (const express::HttpError &e) {
        return e.status();
    }
    return 0;
}

static bool loadThrows(const std::function<void()> &setEnv) {
    for (const char *k : {"NODE_ENV", "API_KEY", "API_RATE_LIMIT", "UPLOAD_RATE_LIMIT", "MASTER_SECRET", "SIGNED_DELIVERY",
                          "UPLOAD_SIGNATURE_TTL"})
        unsetenv(k);
    setEnv();
    try {
        config::load("/nonexistent/.env");
    } catch (const std::runtime_error &) {
        return true;
    }
    return false;
}

static std::string basic(const std::string &user, const std::string &pass) {
    return "Basic " + express::crypto::Buffer::from(user + ":" + pass).toString("base64");
}

int main() {
    fs::path dir = fs::temp_directory_path() / ("imagepp-auth-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    auto meta = std::make_shared<metadata::SqliteMetadataStore>((dir / "t.db").string());
    Authenticator auth(meta, KEY, MASTER);

    // ---- permissions
    test::check(parsePermissions("upload, READ") == (Upload | Read), "parse permissions");
    test::check(permissionsString(Admin | Upload) == "upload,admin", "canonical order");
    bool threw = false;
    try {
        parsePermissions("upload,fly");
    } catch (const std::invalid_argument &) {
        threw = true;
    }
    test::check(threw, "unknown permission rejected");
    test::check(Principal{"x", "x", Admin}.can(Write) && !Principal{"x", "x", Read}.can(Write), "admin can everything");

    // ---- root key
    auto root = auth.fromHeaders("Bearer " + KEY, "");
    test::check(root && root->isRoot() && root->can(Admin), "root Bearer accepted");
    test::check(auth.fromHeaders("bearer   " + KEY, "").has_value(), "scheme case-insensitive, extra spaces ok");
    test::check(auth.fromHeaders("", KEY).has_value(), "root X-API-Key accepted");
    test::check(!auth.fromHeaders("", "").has_value(), "no credentials -> none");
    test::check(status([&] { auth.fromHeaders("Bearer wrong", ""); }) == 401, "wrong key -> 401");
    test::check(status([&] { auth.fromHeaders("Bearer " + KEY.substr(0, 31), ""); }) == 401, "key prefix -> 401");
    test::check(status([&] { auth.fromHeaders("Token " + KEY, ""); }) == 401, "unknown scheme -> 401");
    test::check(status([&] { auth.fromHeaders(basic(KEY, ""), ""); }) != 0, "root key is not a Basic user");
    test::check(Authenticator(meta, "", "").open() && !auth.open(), "no API_KEY = open (development)");

    // ---- apps
    auto web = auth.createApp("website", Upload | Read);
    test::check(web.app.id.rfind("ak_", 0) == 0 && web.app.id.size() == 15 && web.secret.size() == 43, "app id + 43-char secret");
    test::check(meta->findApp(web.app.id)->salt == web.app.salt, "app stored");
    bool secretStored = false;
    for (const auto &a : meta->listApps()) secretStored = secretStored || a.salt == web.secret || a.permissions == web.secret;
    test::check(!secretStored, "the secret itself is never stored");
    test::check(auth.secretOf(web.app) == web.secret && deriveSecret(MASTER, web.app.id, web.app.salt) == web.secret,
                "secret derived from MASTER_SECRET");
    test::check(deriveSecret("another-master-secret-0123456789abcdef", web.app.id, web.app.salt) != web.secret,
                "other MASTER_SECRET -> other secret");

    auto p1 = auth.fromHeaders("Bearer " + web.app.id + ":" + web.secret, "");
    test::check(p1 && p1->actor == web.app.id && p1->name == "website" && p1->can(Upload) && p1->can(Read) && !p1->can(Write),
                "app via Bearer appId:secret with its permissions");
    test::check(auth.fromHeaders(basic(web.app.id, web.secret), "").has_value(), "app via Basic");
    test::check(auth.fromHeaders("", web.app.id + ":" + web.secret).has_value(), "app via X-API-Key");
    test::check(status([&] { auth.fromHeaders("Bearer " + web.app.id + ":wrong", ""); }) == 401, "wrong secret -> 401");
    test::check(status([&] { auth.fromHeaders("Bearer ak_nope:" + web.secret, ""); }) == 401, "unknown app -> 401");
    test::check(status([&] { auth.fromHeaders(basic("x", "y") + "!!!", ""); }) == 401, "malformed basic -> 401");

    auto upd = auth.update(web.app.id, std::string("site"), Upload | Read | Write);
    test::check(upd.name == "site" && auth.fromHeaders("Bearer " + web.app.id + ":" + web.secret, "")->can(Write),
                "update: permissions apply at once");

    // rotate: old secret dies, new one works
    auto rotated = auth.rotate(web.app.id);
    test::check(rotated.secret != web.secret, "rotate gives a new secret");
    test::check(status([&] { auth.fromHeaders("Bearer " + web.app.id + ":" + web.secret, ""); }) == 401, "old secret dead after rotate");
    test::check(auth.fromHeaders("Bearer " + web.app.id + ":" + rotated.secret, "").has_value(), "new secret works");
    std::string secret = rotated.secret;

    // ---- signed URLs
    std::string rest = "w_200,h_200,c_fill/abc";
    std::string tok = urlToken(web.app.id, secret, rest, 0);
    auto parsed = parseUrlToken(tok);
    test::check(parsed && parsed->appId == web.app.id && parsed->expires == 0 && parsed->mac.size() == 24, "token round-trips");
    test::check(auth.verifyUrl(*parsed, rest, 1000) == UrlCheck::Ok, "valid signature");
    test::check(auth.verifyUrl(*parsed, "w_201,h_200,c_fill/abc", 1000) == UrlCheck::BadSignature, "other size -> bad signature");
    test::check(auth.verifyUrl(*parsed, "w_200,h_200,c_fill/abd", 1000) == UrlCheck::BadSignature, "other id -> bad signature");
    auto withExp = parseUrlToken(urlToken(web.app.id, secret, rest, 5000));
    test::check(withExp && withExp->expires == 5000, "expiry parsed");
    test::check(auth.verifyUrl(*withExp, rest, 4999) == UrlCheck::Ok, "before expiry ok");
    test::check(auth.verifyUrl(*withExp, rest, 5001) == UrlCheck::Expired, "after expiry -> expired");
    auto tampered = *withExp;
    tampered.expires = 9999;  // extend the link by hand
    test::check(auth.verifyUrl(tampered, rest, 5001) == UrlCheck::BadSignature, "changing the expiry breaks the signature");
    test::check(!parseUrlToken("s--abc--") && !parseUrlToken("w_200") && !parseUrlToken("s--a.x1.mac--") &&
                    !parseUrlToken("s--.mac--"),
                "junk tokens rejected");

    auto uploader = auth.createApp("uploader", Upload);
    auto upTok = parseUrlToken(urlToken(uploader.app.id, uploader.secret, rest, 0));
    test::check(auth.verifyUrl(*upTok, rest, 1000) == UrlCheck::NoPermission, "upload-only app cannot sign URLs");

    // ---- signed uploads
    std::map<std::string, std::string> f{{"timestamp", "100000"}, {"id", "user-42"}, {"access", "private"}};
    test::check(canonicalParams(f) == "access=private&id=user-42&timestamp=100000", "canonical params sorted");
    f["signature"] = uploadSignature(secret, f);
    f["key"] = web.app.id;
    test::check(auth.verifyUpload(f, 100010, 3600).actor == web.app.id, "signed upload accepted");
    auto bad = f;
    bad["id"] = "someone-else";
    test::check(status([&] { auth.verifyUpload(bad, 100010, 3600); }) == 401, "changed field -> 401");
    test::check(status([&] { auth.verifyUpload(f, 100000 + 3601, 3600); }) == 401, "old signature -> 401");
    test::check(status([&] { auth.verifyUpload(f, 100000 - 120, 3600); }) == 401, "timestamp in the future -> 401");
    auto noSig = f;
    noSig.erase("signature");
    test::check(status([&] { auth.verifyUpload(noSig, 100010, 3600); }) == 401, "missing signature -> 401");
    auto readOnly = auth.createApp("reader", Read);
    std::map<std::string, std::string> rf{{"timestamp", "100000"}};
    rf["signature"] = uploadSignature(readOnly.secret, rf);
    rf["key"] = readOnly.app.id;
    test::check(status([&] { auth.verifyUpload(rf, 100010, 3600); }) == 403, "app without upload -> 403");

    // ---- revoke
    auth.revoke(web.app.id);
    test::check(status([&] { auth.fromHeaders("Bearer " + web.app.id + ":" + secret, ""); }) == 401, "revoked app -> 401");
    test::check(auth.verifyUrl(*parsed, rest, 1000) == UrlCheck::UnknownApp, "revoked app's URLs stop working");
    test::check(status([&] { auth.verifyUpload(f, 100010, 3600); }) == 401, "revoked app's uploads stop working");
    test::check(status([&] { auth.rotate(web.app.id); }) == 409, "cannot rotate a revoked app");
    test::check(meta->findApp(web.app.id)->revokedAt > 0, "revoked app kept for the record");

    // ---- no MASTER_SECRET: no apps
    Authenticator plain(meta, KEY, "");
    test::check(status([&] { plain.createApp("x", Read); }) == 503, "apps need MASTER_SECRET");
    test::check(status([&] { plain.fromHeaders("Bearer " + uploader.app.id + ":" + uploader.secret, ""); }) == 401,
                "without MASTER_SECRET app keys don't work");

    // ---- audit log
    {
        AuditLog log(meta, true, 90);
        log.record("root", "image.upload", "abc", "127.0.0.1", "{\"x\":1}");
        log.record(uploader.app.id, "image.trash", "abc", "10.0.0.1");
        log.flush();
        auto all = meta->listAudit({});
        test::check(all.size() == 2 && all[0].action == "image.trash" && all[1].detail == "{\"x\":1}", "audit entries, newest first");
        metadata::AuditQuery q;
        q.actor = "root";
        test::check(meta->countAudit(q) == 1, "audit filter by actor");
        test::check(meta->pruneAudit(all[0].at + 1) == 2 && meta->countAudit({}) == 0, "audit prune");
        log.record("root", "x", "", "");
    }  // destructor writes the queue
    test::check(meta->countAudit({}) == 1, "audit queue written on shutdown");
    AuditLog off(meta, false, 90);
    off.record("root", "y", "", "");
    off.flush();
    test::check(meta->countAudit({}) == 1, "AUDIT_LOG=false records nothing");

    // ---- config rules
    test::check(!loadThrows([] {}), "development without API_KEY starts (open API, warning)");
    test::check(loadThrows([] { setenv("NODE_ENV", "production", 1); }), "production without API_KEY refuses to start");
    test::check(loadThrows([] {
                    setenv("NODE_ENV", "production", 1);
                    setenv("API_KEY", "change-me-change-me-change-me-12345", 1);
                }),
                "production with a 'change-me' key refuses to start");
    test::check(!loadThrows([] {
                    setenv("NODE_ENV", "production", 1);
                    setenv("API_KEY", KEY.c_str(), 1);
                }),
                "production with a 32-char key starts");
    test::check(loadThrows([] { setenv("API_KEY", "short", 1); }), "a too short key is refused in development too");
    test::check(loadThrows([] { setenv("UPLOAD_RATE_LIMIT", "0", 1); }), "UPLOAD_RATE_LIMIT=0 refused");
    test::check(loadThrows([] { setenv("MASTER_SECRET", "short", 1); }), "short MASTER_SECRET refused");
    test::check(loadThrows([] { setenv("SIGNED_DELIVERY", "all", 1); }), "signed delivery without MASTER_SECRET refused");
    test::check(loadThrows([] { setenv("SIGNED_DELIVERY", "maybe", 1); }), "unknown SIGNED_DELIVERY refused");
    test::check(loadThrows([] {
                    setenv("API_KEY", KEY.c_str(), 1);
                    setenv("MASTER_SECRET", KEY.c_str(), 1);
                }),
                "MASTER_SECRET = API_KEY refused");
    test::check(!loadThrows([] {
                    setenv("MASTER_SECRET", MASTER.c_str(), 1);
                    setenv("SIGNED_DELIVERY", "transforms", 1);
                }),
                "signed transforms with MASTER_SECRET start");

    fs::remove_all(dir);
    return test::report();
}
