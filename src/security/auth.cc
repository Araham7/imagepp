#include "security/auth.hpp"

#include <express/crypto.hpp>
#include <express/express.hpp>

#include <cctype>
#include <stdexcept>

namespace imagepp::security {

namespace {

namespace crypto = express::crypto;
using clock_ = std::chrono::steady_clock;

const char *const NAMES[] = {"upload", "read", "write", "admin", "moderate"};
constexpr int NPERMS = 5;

std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string lower(std::string s) {
    for (auto &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string &s) {
    auto a = s.find_first_not_of(" \t");
    if (a == std::string::npos) return "";
    auto b = s.find_last_not_of(" \t");
    return s.substr(a, b - a + 1);
}

// same digest length always: neither content nor length of the real key leaks through timing
bool sameSecret(const std::string &given, const std::string &real) {
    auto a = crypto::createHash("sha256").update(given).digest();
    auto b = crypto::createHash("sha256").update(real).digest();
    return crypto::timingSafeEqual(a, b);
}

express::HttpError unauthorized(const std::string &msg) {
    return express::HttpError(401, msg).header("WWW-Authenticate", "Bearer realm=\"imagepp\"");
}

}  // namespace

unsigned parsePermissions(const std::string &csv) {
    unsigned p = 0;
    std::size_t start = 0;
    while (start <= csv.size()) {
        std::size_t comma = csv.find(',', start);
        std::string name = lower(trim(csv.substr(start, comma == std::string::npos ? std::string::npos : comma - start)));
        if (!name.empty()) {
            bool known = false;
            for (int i = 0; i < NPERMS; i++)
                if (name == NAMES[i]) {
                    p |= 1u << i;
                    known = true;
                }
            if (!known) throw std::invalid_argument("unknown permission '" + name + "' (use upload, read, write, admin, moderate)");
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return p;
}

std::vector<std::string> permissionsList(unsigned perms) {
    std::vector<std::string> out;
    for (int i = 0; i < NPERMS; i++)
        if (perms & (1u << i)) out.emplace_back(NAMES[i]);
    return out;
}

std::string permissionsString(unsigned perms) {
    std::string s;
    for (const auto &n : permissionsList(perms)) s += (s.empty() ? "" : ",") + n;
    return s;
}

Authenticator::Authenticator(std::shared_ptr<metadata::MetadataStore> meta, std::string rootKey, std::string masterSecret)
    : meta_(std::move(meta)), root_(std::move(rootKey)), master_(std::move(masterSecret)) {}

Principal Authenticator::principalOf(const metadata::AppRecord &a) const {
    unsigned perms = 0;
    try {
        perms = parsePermissions(a.permissions);
    } catch (const std::invalid_argument &) {
    }
    return Principal{a.id, a.name, perms};
}

void Authenticator::needSigning() const {
    if (master_.empty()) throw express::HttpError(503, "Apps and signing need MASTER_SECRET in the server's .env");
}

void Authenticator::forget(const std::string &appId) {
    std::lock_guard<std::mutex> lk(m_);
    cache_.erase(appId);
    missing_.erase(appId);
}

std::optional<std::pair<metadata::AppRecord, std::string>> Authenticator::app(const std::string &appId) {
    if (master_.empty() || appId.size() > 64) return std::nullopt;
    auto now = clock_::now();
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = cache_.find(appId);
        if (it != cache_.end() && now - it->second.loaded < std::chrono::seconds(30))
            return std::make_pair(it->second.app, it->second.secret);
        auto miss = missing_.find(appId);
        if (miss != missing_.end() && now - miss->second < std::chrono::seconds(5)) return std::nullopt;
    }
    auto rec = meta_->findApp(appId);
    std::lock_guard<std::mutex> lk(m_);
    if (!rec || rec->revokedAt != 0) {
        cache_.erase(appId);
        if (missing_.size() > 10000) missing_.clear();  // junk ids can't grow memory forever
        missing_[appId] = now;
        return std::nullopt;
    }
    std::string secret = deriveSecret(master_, rec->id, rec->salt);
    auto &c = cache_[appId];
    c.app = *rec;
    c.secret = secret;
    c.loaded = now;
    return std::make_pair(*rec, secret);
}

void Authenticator::touch(const std::string &appId) {
    auto now = clock_::now();
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = cache_.find(appId);
        if (it == cache_.end() || now - it->second.touched < std::chrono::seconds(60)) return;
        it->second.touched = now;
    }
    try {
        meta_->touchApp(appId, nowSeconds());
    } catch (const std::exception &) {
        // "last used" is informational; never fail a request over it
    }
}

std::optional<Principal> Authenticator::fromHeaders(const std::string &authorization, const std::string &xApiKey) {
    std::string token;
    bool basic = false;
    std::string scheme = lower(authorization.substr(0, std::min<std::size_t>(authorization.size(), 6)));
    if (scheme.rfind("bearer", 0) == 0 && authorization.size() > 7) {
        token = trim(authorization.substr(7));
    } else if (scheme.rfind("basic", 0) == 0 && authorization.size() > 6) {
        try {
            token = express::crypto::Buffer::from(trim(authorization.substr(6)), "base64").toString("utf8");
        } catch (const std::exception &) {
            throw unauthorized("Malformed Basic credentials");
        }
        basic = true;
    } else if (!authorization.empty()) {
        throw unauthorized("Unsupported Authorization scheme: use Bearer or Basic");
    }
    if (token.empty()) token = trim(xApiKey);
    if (token.empty()) return std::nullopt;

    auto colon = token.find(':');
    if (colon == std::string::npos) {
        if (!basic && !root_.empty() && sameSecret(token, root_)) return Principal{"root", "root", Admin};
        throw unauthorized("Invalid API key");
    }
    std::string appId = token.substr(0, colon), secret = token.substr(colon + 1);
    auto found = app(appId);
    // compare even when the app is unknown, so timing doesn't tell which ids exist
    bool ok = sameSecret(secret, found ? found->second : std::string(43, 'x')) && found.has_value();
    if (!ok) throw unauthorized("Invalid app key or secret (or the app was revoked)");
    touch(appId);
    return principalOf(found->first);
}

Principal Authenticator::verifyUpload(const std::map<std::string, std::string> &fields, std::int64_t now, int ttlSeconds) {
    auto get = [&](const char *k) {
        auto it = fields.find(k);
        return it == fields.end() ? std::string() : it->second;
    };
    std::string key = get("key"), ts = get("timestamp"), sig = get("signature");
    if (key.empty() || ts.empty() || sig.empty())
        throw unauthorized("API key required: send 'Authorization: Bearer ...' or a signed upload (key, timestamp, signature)");
    std::int64_t t = 0;
    try {
        std::size_t used = 0;
        t = std::stoll(ts, &used);
        if (used != ts.size()) throw std::invalid_argument("timestamp");
    } catch (const std::exception &) {
        throw unauthorized("Signed upload: 'timestamp' must be unix seconds");
    }
    if (t > now + 60) throw unauthorized("Signed upload: timestamp is in the future (check the server clocks)");
    if (now - t > ttlSeconds) throw unauthorized("Signed upload: signature expired, ask your server for a new one");
    auto found = app(key);
    std::string expected = found ? uploadSignature(found->second, fields) : std::string(64, '0');
    if (!found || !safeEqual(lower(sig), expected)) throw unauthorized("Signed upload: invalid signature");
    auto p = principalOf(found->first);
    if (!p.can(Upload)) throw express::HttpError(403, "This app may not upload");
    touch(key);
    return p;
}

std::string Authenticator::sessionSalt(const std::string &actor) {
    if (actor == "root") {
        if (root_.empty()) return "open";
        return crypto::createHash("sha256").update("imagepp:root-session:v1:" + root_).digest("hex").substr(0, 32);
    }
    auto found = app(actor);
    return found ? found->first.salt : std::string();
}

std::optional<Principal> Authenticator::current(const std::string &actor, const std::string &salt) {
    if (salt.empty()) return std::nullopt;
    if (actor == "root") {
        if (!safeEqual(sessionSalt("root"), salt)) return std::nullopt;
        return Principal{"root", "root", Admin};
    }
    auto found = app(actor);
    if (!found || !safeEqual(found->first.salt, salt)) return std::nullopt;
    touch(actor);
    return principalOf(found->first);
}

std::optional<std::string> Authenticator::systemSecret() const {
    if (master_.empty()) return std::nullopt;
    return deriveSecret(master_, kSystemSigner, root_.empty() ? std::string("open") : root_);
}

UrlCheck Authenticator::verifyUrl(const UrlToken &token, const std::string &rest, std::int64_t now, unsigned *perms) {
    if (token.appId == kSystemSigner) {
        auto secret = systemSecret();
        if (!secret) return UrlCheck::UnknownApp;
        if (!safeEqual(token.mac, urlMac(*secret, rest, token.expires))) return UrlCheck::BadSignature;
        if (token.expires && now > token.expires) return UrlCheck::Expired;
        if (perms) *perms = Read | Moderate;
        return UrlCheck::Ok;
    }
    auto found = app(token.appId);
    if (!found) return UrlCheck::UnknownApp;
    if (!safeEqual(token.mac, urlMac(found->second, rest, token.expires))) return UrlCheck::BadSignature;
    if (!principalOf(found->first).can(Read)) return UrlCheck::NoPermission;
    if (token.expires && now > token.expires) return UrlCheck::Expired;
    if (perms) *perms = principalOf(found->first).perms;
    return UrlCheck::Ok;
}

NewApp Authenticator::createApp(const std::string &name, unsigned perms) {
    needSigning();
    metadata::AppRecord a;
    a.id = "ak_" + crypto::randomBytes(9).toString("base64url");  // 12 chars, no '.' or ':'
    a.name = name;
    a.permissions = permissionsString(perms);
    a.salt = crypto::randomBytes(16).toString("base64url");
    a.createdAt = nowSeconds();
    meta_->insertApp(a);
    forget(a.id);
    return NewApp{a, secretOf(a)};
}

NewApp Authenticator::rotate(const std::string &appId) {
    needSigning();
    auto a = meta_->findApp(appId);
    if (!a) throw express::HttpError(404, "App not found");
    if (a->revokedAt) throw express::HttpError(409, "App is revoked");
    a->salt = crypto::randomBytes(16).toString("base64url");
    meta_->updateApp(*a);
    forget(appId);
    return NewApp{*a, secretOf(*a)};
}

metadata::AppRecord Authenticator::revoke(const std::string &appId) {
    auto a = meta_->findApp(appId);
    if (!a) throw express::HttpError(404, "App not found");
    if (!a->revokedAt) {
        a->revokedAt = nowSeconds();
        meta_->updateApp(*a);
    }
    forget(appId);
    return *a;
}

metadata::AppRecord Authenticator::update(const std::string &appId, std::optional<std::string> name,
                                          std::optional<unsigned> perms) {
    auto a = meta_->findApp(appId);
    if (!a) throw express::HttpError(404, "App not found");
    if (a->revokedAt) throw express::HttpError(409, "App is revoked");
    if (name) a->name = *name;
    if (perms) a->permissions = permissionsString(*perms);
    meta_->updateApp(*a);
    forget(appId);
    return *a;
}

}  // namespace imagepp::security
