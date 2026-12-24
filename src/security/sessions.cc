#include "security/sessions.hpp"

#include <express/crypto.hpp>
#include <express/express.hpp>

#include <algorithm>

namespace imagepp::security {

namespace crypto = express::crypto;

namespace {
std::int64_t systemNow() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string trim(const std::string &s) {
    auto a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    auto b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::string printable(const std::string &s, std::size_t max) {
    std::string out;
    for (unsigned char c : s)
        if (c >= 0x20 && c != 0x7f && out.size() < max) out += static_cast<char>(c);
    return out;
}
}  // namespace

Sessions::Sessions(std::shared_ptr<metadata::MetadataStore> meta, std::shared_ptr<Authenticator> auth, SessionOptions o,
                   Clock clock)
    : meta_(std::move(meta)), auth_(std::move(auth)), opt_(o), clock_(std::move(clock)) {}

std::int64_t Sessions::now() const { return clock_ ? clock_() : systemNow(); }

std::string Sessions::hashToken(const std::string &token) {
    return crypto::createHash("sha256").update("imagepp:session:v1:" + token).digest("hex");
}

bool Sessions::csrfMatches(const ActiveSession &s, const std::string &header) {
    if (header.empty() || s.csrf.empty()) return false;
    return safeEqual(crypto::createHash("sha256").update(header).digest("hex"),
                     crypto::createHash("sha256").update(s.csrf).digest("hex"));
}

bool Sessions::blocked(const std::string &ip) {
    std::lock_guard<std::mutex> lk(m_);
    auto it = fails_.find(ip);
    if (it == fails_.end()) return false;
    auto cutoff = now() - opt_.loginWindowSeconds;
    while (!it->second.empty() && it->second.front() <= cutoff) it->second.pop_front();
    if (it->second.empty()) {
        fails_.erase(it);
        return false;
    }
    return static_cast<int>(it->second.size()) >= opt_.loginLimit;
}

void Sessions::failed(const std::string &ip) {
    std::lock_guard<std::mutex> lk(m_);
    if (fails_.size() > 50000) fails_.clear();  // a flood of IPs can't grow memory forever
    auto &q = fails_[ip];
    q.push_back(now());
    while (static_cast<int>(q.size()) > opt_.loginLimit) q.pop_front();
}

NewSession Sessions::login(const std::string &rawKey, const std::string &ip, const std::string &userAgent) {
    if (blocked(ip)) {
        throw express::HttpError(429, "Too many failed logins from this address; try again in " +
                                          std::to_string(opt_.loginWindowSeconds / 60) + " minutes")
            .header("Retry-After", std::to_string(opt_.loginWindowSeconds));
    }
    std::string key = trim(rawKey);
    std::optional<Principal> p;
    if (key.empty()) {
        if (!auth_->open()) throw express::HttpError(400, "Send JSON like {\"key\": \"<API_KEY or appId:secret>\"}");
        p = Principal{"root", "root", Admin};  // development without API_KEY: the API is open anyway
    } else {
        try {
            p = auth_->fromHeaders("Bearer " + key, "");
        } catch (const express::HttpError &e) {
            if (e.status() == 401) {
                failed(ip);
                throw express::HttpError(401, "Wrong key: use API_KEY or an app's appId:secret");
            }
            throw;
        }
        if (!p) {
            failed(ip);
            throw express::HttpError(401, "Wrong key: use API_KEY or an app's appId:secret");
        }
    }
    if (!(p->perms & (Admin | Moderate)))
        throw express::HttpError(403, "This key may not open the dashboard (it needs the 'admin' or 'moderate' permission)");

    auto out = issue(*p, ip, userAgent, opt_.maxSeconds);
    std::lock_guard<std::mutex> lk(m_);
    fails_.erase(ip);
    return out;
}

unsigned Sessions::embedPermissions(unsigned keyPerms) {
    if (keyPerms & Admin) return Read | Upload;
    return keyPerms & (Read | Upload);
}

NewSession Sessions::issue(const Principal &principal, const std::string &ip, const std::string &userAgent, int maxSeconds,
                           const std::string &kind) {
    const bool embed = kind == "embed";
    const Principal *p = &principal;
    std::string salt = auth_->sessionSalt(p->actor);
    if (salt.empty()) throw express::HttpError(401, "Wrong key: use API_KEY or an app's appId:secret");
    NewSession out;
    out.token = crypto::randomBytes(32).toString("base64url");
    out.csrf = crypto::randomBytes(24).toString("base64url");
    out.principal = *p;
    if (embed) out.principal.perms = embedPermissions(p->perms);
    auto t = now();
    out.expiresAt = t + std::min(maxSeconds, opt_.maxSeconds);

    metadata::SessionRecord rec;
    rec.tokenHash = hashToken(out.token);
    rec.actor = p->actor;
    rec.salt = salt;
    rec.csrf = out.csrf;
    rec.ip = printable(ip, 64);
    rec.userAgent = printable(userAgent, 300);
    rec.createdAt = rec.lastSeenAt = t;
    rec.expiresAt = out.expiresAt;
    rec.kind = embed ? "embed" : "login";
    meta_->insertSession(rec);
    meta_->trimSessions(p->actor, embed ? opt_.maxEmbedPerActor : opt_.maxPerActor, rec.kind);
    {
        std::lock_guard<std::mutex> lk(m_);
        if (cache_.size() > 10000) cache_.clear();
        cache_[rec.tokenHash] = Cached{rec, t};
    }
    return out;
}

std::optional<ActiveSession> Sessions::check(const std::string &token) {
    if (token.empty() || token.size() > 128) return std::nullopt;
    std::string h = hashToken(token);
    auto t = now();
    std::optional<Cached> c;
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = cache_.find(h);
        if (it != cache_.end()) c = it->second;
    }
    if (!c) {
        auto rec = meta_->findSession(h);
        if (!rec) return std::nullopt;
        c = Cached{*rec, rec->lastSeenAt};
    }
    auto drop = [&] {
        {
            std::lock_guard<std::mutex> lk(m_);
            cache_.erase(h);
        }
        meta_->removeSession(h);
        return std::nullopt;
    };
    const bool embed = c->rec.kind == "embed";
    if (t >= c->rec.expiresAt || (!embed && t - c->rec.lastSeenAt >= opt_.idleSeconds)) return drop();
    auto p = auth_->current(c->rec.actor, c->rec.salt);
    if (!p) return drop();
    if (embed) {
        p->perms = embedPermissions(p->perms);
        if (!(p->perms & Read)) return drop();  // the key lost "read" since the token was made
    } else if (!(p->perms & (Admin | Moderate)))
        return drop();  // its permissions were cut since the login

    c->rec.lastSeenAt = t;
    bool write = t - c->lastWrite >= 60;
    if (write) c->lastWrite = t;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (cache_.size() > 10000) cache_.clear();
        cache_[h] = *c;
    }
    if (write) {
        try {
            meta_->touchSession(h, t);
        } catch (const std::exception &) {
            // the in-memory copy is enough until the next write
        }
    }
    ActiveSession s;
    s.principal = *p;
    s.tokenHash = h;
    s.csrf = c->rec.csrf;
    s.createdAt = c->rec.createdAt;
    s.expiresAt = c->rec.expiresAt;
    s.idleExpiresAt = embed ? c->rec.expiresAt : std::min(c->rec.expiresAt, t + opt_.idleSeconds);
    s.embed = embed;
    return s;
}

void Sessions::logout(const std::string &token) {
    if (token.empty() || token.size() > 128) return;
    std::string h = hashToken(token);
    {
        std::lock_guard<std::mutex> lk(m_);
        cache_.erase(h);
    }
    meta_->removeSession(h);
}

std::int64_t Sessions::endAllOf(const std::string &actor) {
    {
        std::lock_guard<std::mutex> lk(m_);
        for (auto it = cache_.begin(); it != cache_.end();)
            it = it->second.rec.actor == actor ? cache_.erase(it) : std::next(it);
    }
    return meta_->removeSessionsOf(actor);
}

std::int64_t Sessions::prune() {
    auto t = now();
    {
        std::lock_guard<std::mutex> lk(m_);
        for (auto it = cache_.begin(); it != cache_.end();) {
            const auto &r = it->second.rec;
            it = (t >= r.expiresAt || (r.kind != "embed" && t - r.lastSeenAt >= opt_.idleSeconds)) ? cache_.erase(it) : std::next(it);
        }
        auto cutoff = t - opt_.loginWindowSeconds;
        for (auto it = fails_.begin(); it != fails_.end();)
            it = (it->second.empty() || it->second.back() <= cutoff) ? fails_.erase(it) : std::next(it);
    }
    // the database row's last_seen_at can lag the memory copy by a minute: be generous there
    return meta_->pruneSessions(t, t - opt_.idleSeconds - 120);
}

}  // namespace imagepp::security
