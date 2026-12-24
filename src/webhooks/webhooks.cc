#include "cluster/cluster.hpp"
#include "webhooks/webhooks.hpp"

#include <express/crypto.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <set>

#include "net/remote_fetch.hpp"
#include "security/signing.hpp"

namespace imagepp::webhooks {

namespace crypto = express::crypto;

namespace {

std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string newId(const char *prefix, int bytes) { return prefix + crypto::randomBytes(bytes).toString("base64url"); }

std::string printable(const std::string &s, std::size_t max) {
    std::string out;
    for (unsigned char c : s)
        if (c >= 0x20 && c != 0x7F) out += static_cast<char>(c);
    if (out.size() > max) out.resize(max);
    return out;
}

}  // namespace

const std::vector<std::string> &eventTypes() {
    static const std::vector<std::string> types = {
        "image.uploaded",       "image.updated",       "image.deleted",        "image.restored",
        "image.purged",         "image.version_created", "moderation.pending", "moderation.approved",
        "moderation.rejected",  "image.analyzed",
    };
    return types;
}

bool knownEvent(const std::string &type) {
    const auto &t = eventTypes();
    return std::find(t.begin(), t.end(), type) != t.end();
}

std::string normalizeEvents(const std::vector<std::string> &events) {
    std::set<std::string> out;
    for (const auto &e : events) {
        if (e.empty()) continue;
        if (e == "*" || e == "all") return "*";
        if (!knownEvent(e)) {
            std::string list;
            for (const auto &t : eventTypes()) list += (list.empty() ? "" : ", ") + t;
            throw std::invalid_argument("unknown event '" + e + "' (use * or: " + list + ")");
        }
        out.insert(e);
    }
    if (out.empty()) return "*";
    std::string csv;
    for (const auto &e : out) csv += (csv.empty() ? "" : ",") + e;
    return csv;
}

std::vector<std::string> splitEvents(const std::string &csv) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start < csv.size()) {
        auto comma = csv.find(',', start);
        if (comma == std::string::npos) comma = csv.size();
        std::string e = csv.substr(start, comma - start);
        while (!e.empty() && e.front() == ' ') e.erase(e.begin());
        while (!e.empty() && e.back() == ' ') e.pop_back();
        if (!e.empty()) out.push_back(e);
        start = comma + 1;
    }
    return out;
}

bool wants(const std::string &eventsCsv, const std::string &type) {
    if (eventsCsv.empty() || eventsCsv == "*") return true;
    for (const auto &e : splitEvents(eventsCsv))
        if (e == type) return true;
    return false;
}

std::string signatureHeader(const std::string &secret, std::int64_t t, const std::string &body) {
    std::string ts = std::to_string(t);
    return "t=" + ts + ",v1=" + crypto::createHmac("sha256", secret).update(ts + "." + body).digest("hex");
}

bool verifySignature(const std::string &header, const std::string &body, const std::string &secret, std::int64_t now,
                     std::int64_t tolerance) {
    std::string t;
    std::vector<std::string> sigs;
    std::size_t start = 0;
    while (start <= header.size()) {
        auto comma = header.find(',', start);
        std::string part = header.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        auto eq = part.find('=');
        if (eq != std::string::npos) {
            std::string k = part.substr(0, eq), v = part.substr(eq + 1);
            while (!k.empty() && k.front() == ' ') k.erase(k.begin());
            if (k == "t") t = v;
            else if (k == "v1") sigs.push_back(v);
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    if (t.empty() || sigs.empty() || t.size() > 12) return false;
    for (char c : t)
        if (c < '0' || c > '9') return false;
    std::int64_t ts = std::stoll(t);
    if (ts > now + tolerance || now - ts > tolerance) return false;
    std::string expected = crypto::createHmac("sha256", secret).update(t + "." + body).digest("hex");
    for (const auto &s : sigs)
        if (security::safeEqual(s, expected)) return true;
    return false;
}

std::int64_t retryDelay(const Options &o, int attemptsDone) {
    if (attemptsDone >= o.maxAttempts) return -1;
    if (o.retryDelays.empty()) return 60;
    std::size_t i = static_cast<std::size_t>(std::max(1, attemptsDone) - 1);
    return o.retryDelays[std::min(i, o.retryDelays.size() - 1)];
}

// ---------------------------------------------------------------- Webhooks

Webhooks::Webhooks(std::shared_ptr<metadata::MetadataStore> meta, std::string masterSecret, Options options,
                   ImageJsonFn imageJson, std::string defaultBase)
    : meta_(std::move(meta)), master_(std::move(masterSecret)), opt_(std::move(options)), imageJson_(std::move(imageJson)),
      defaultBase_(std::move(defaultBase)) {}

Webhooks::~Webhooks() { stop(); }

void Webhooks::start() {
    if (!opt_.enabled || worker_.joinable()) return;
    stopping_ = false;
    worker_ = std::thread([this] { loop(); });
}

void Webhooks::stop() {
    {
        std::lock_guard<std::mutex> lk(m_);
        stopping_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
    // events still queued in memory are written now, so a clean shutdown loses none
    std::deque<Event> left;
    {
        std::lock_guard<std::mutex> lk(m_);
        left.swap(queue_);
    }
    if (!left.empty()) {
        try {
            writeEvents(left);
        } catch (...) {
        }
    }
}

std::string Webhooks::secretOf(const metadata::WebhookRecord &w) const {
    return "whsec_" + crypto::createHmac("sha256", master_).update("imagepp:webhook:v1:" + w.id + ":" + w.salt).digest("base64url");
}

void Webhooks::checkUrl(const std::string &url) const {
    try {
        net::checkUrlSyntax(url);
    } catch (const net::FetchError &e) {
        throw WebhookError(400, e.what());
    }
    if (url.rfind("https://", 0) != 0 && !opt_.allowHttp)
        throw WebhookError(400, "url: only https:// endpoints on this server (WEBHOOK_ALLOW_HTTP=false)");
    if (url.find('#') != std::string::npos) throw WebhookError(400, "url: no #fragment please");
}

Webhooks::Created Webhooks::create(const std::string &url, const std::vector<std::string> &events, bool enabled,
                                   const std::string &description) {
    if (!available()) throw WebhookError(503, "Webhooks need MASTER_SECRET (it derives each endpoint's secret)");
    checkUrl(url);
    metadata::WebhookRecord w;
    try {
        w.events = normalizeEvents(events);
    } catch (const std::invalid_argument &e) {
        throw WebhookError(400, e.what());
    }
    if (meta_->listWebhooks().size() >= 50) throw WebhookError(409, "At most 50 webhook endpoints");
    w.id = newId("wh_", 9);
    w.url = url;
    w.enabled = enabled;
    w.description = printable(description, 200);
    w.salt = crypto::randomBytes(12).toString("base64url");
    w.createdAt = w.updatedAt = nowSeconds();
    meta_->upsertWebhook(w);
    return {w, secretOf(w)};
}

metadata::WebhookRecord Webhooks::update(const std::string &id, const std::optional<std::string> &url,
                                         const std::optional<std::vector<std::string>> &events, std::optional<bool> enabled,
                                         const std::optional<std::string> &description) {
    auto w = meta_->findWebhook(id);
    if (!w) throw WebhookError(404, "Webhook not found");
    if (url) {
        checkUrl(*url);
        w->url = *url;
    }
    if (events) {
        try {
            w->events = normalizeEvents(*events);
        } catch (const std::invalid_argument &e) {
            throw WebhookError(400, e.what());
        }
    }
    if (enabled) w->enabled = *enabled;
    if (description) w->description = printable(*description, 200);
    w->updatedAt = nowSeconds();
    meta_->upsertWebhook(*w);
    return *w;
}

Webhooks::Created Webhooks::rotate(const std::string &id) {
    if (!available()) throw WebhookError(503, "Webhooks need MASTER_SECRET");
    auto w = meta_->findWebhook(id);
    if (!w) throw WebhookError(404, "Webhook not found");
    w->salt = crypto::randomBytes(12).toString("base64url");
    w->updatedAt = nowSeconds();
    meta_->upsertWebhook(*w);
    return {*w, secretOf(*w)};
}

bool Webhooks::remove(const std::string &id) { return meta_->removeWebhook(id); }

// ---------------------------------------------------------------- events

void Webhooks::enqueue(Event e) {
    if (observer_.onEvent && e.onlyWebhook.empty()) {
        try {
            observer_.onEvent(e.type, e.imageId, e.rec ? &*e.rec : nullptr);
        } catch (const std::exception &) {
            // live events are a convenience; never fail the caller over them
        }
    }
    if (!opt_.enabled) return;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (queue_.size() >= 10000) return;  // the worker is far behind: drop rather than eat the memory
        queue_.push_back(std::move(e));
        wake_ = true;
    }
    cv_.notify_all();
}

void Webhooks::emit(const std::string &type, const metadata::ImageRecord &rec, const std::string &base, express::Json extra) {
    Event e;
    e.type = type;
    e.imageId = rec.id;
    e.rec = rec;
    e.base = base;
    e.extra = std::move(extra);
    enqueue(std::move(e));
}

void Webhooks::emitById(const std::string &type, const std::string &imageId, const std::string &base, express::Json extra) {
    Event e;
    e.type = type;
    e.imageId = imageId;
    e.base = base;
    e.extra = std::move(extra);
    enqueue(std::move(e));
}

void Webhooks::emitPurged(const std::string &imageId) {
    Event e;
    e.type = "image.purged";
    e.imageId = imageId;
    e.purged = true;
    enqueue(std::move(e));
}

std::string Webhooks::ping(const std::string &webhookId) {
    if (!available()) throw WebhookError(503, "Webhooks need MASTER_SECRET");
    if (!opt_.enabled) throw WebhookError(503, "Webhooks are off on this server (WEBHOOKS=false)");
    auto w = meta_->findWebhook(webhookId);
    if (!w) throw WebhookError(404, "Webhook not found");
    std::string eventId = newId("evt_", 12);
    auto now = nowSeconds();
    metadata::WebhookDelivery d;
    d.webhookId = w->id;
    d.eventId = eventId;
    d.type = "webhook.ping";
    d.payload = express::stringify(express::obj(
        "id", eventId, "type", "webhook.ping", "created", static_cast<int64_t>(now), "data",
        express::obj("webhook", w->id, "message", "Hello from imagepp: this endpoint receives events.")));
    d.nextAttemptAt = now;
    d.createdAt = now;
    std::vector<metadata::WebhookDelivery> one{d};
    meta_->insertDeliveries(one);
    {
        std::lock_guard<std::mutex> lk(m_);
        wake_ = true;
    }
    cv_.notify_all();
    return eventId;
}

bool Webhooks::redeliver(std::int64_t deliveryId) {
    if (!meta_->resetDelivery(deliveryId, nowSeconds())) return false;
    {
        std::lock_guard<std::mutex> lk(m_);
        wake_ = true;
    }
    cv_.notify_all();
    return true;
}

void Webhooks::writeEvents(std::deque<Event> &events) {
    if (events.empty()) return;
    auto hooks = meta_->listWebhooks();
    std::vector<metadata::WebhookDelivery> rows;
    auto now = nowSeconds();
    for (auto &e : events) {
        std::vector<const metadata::WebhookRecord *> targets;
        for (const auto &h : hooks)
            if (h.enabled && wants(h.events, e.type)) targets.push_back(&h);
        if (targets.empty()) continue;
        express::Json image;
        if (e.purged) {
            image = express::obj("id", e.imageId);
        } else {
            std::optional<metadata::ImageRecord> rec = e.rec;
            if (!rec) rec = meta_->findAny(e.imageId);
            if (!rec) continue;  // gone before we got here (a purged event follows)
            image = imageJson_(*rec, e.base.empty() ? defaultBase_ : e.base);
        }
        express::Json data = express::obj("image", image);
        if (e.extra.isObject())
            for (const auto &k : e.extra.getMemberNames()) data[k] = e.extra[k];
        std::string eventId = newId("evt_", 12);
        std::string payload = express::stringify(
            express::obj("id", eventId, "type", e.type, "created", static_cast<int64_t>(now), "data", data));
        for (const auto *h : targets) {
            metadata::WebhookDelivery d;
            d.webhookId = h->id;
            d.eventId = eventId;
            d.type = e.type;
            d.payload = payload;
            d.nextAttemptAt = now;
            d.createdAt = now;
            rows.push_back(std::move(d));
        }
    }
    meta_->insertDeliveries(rows);
}

void Webhooks::deliver(metadata::WebhookDelivery d) {
    auto now = nowSeconds();
    metadata::WebhookAttempt a;
    a.deliveryId = d.id;
    a.at = now;
    auto hook = meta_->findWebhook(d.webhookId);
    bool giveUp = false;
    if (!hook) {
        a.error = "endpoint deleted";
        giveUp = true;
    } else if (!hook->enabled && d.type != "webhook.ping") {
        a.error = "endpoint disabled";
        giveUp = true;
    } else if (hook->url.rfind("https://", 0) != 0 && !opt_.allowHttp) {
        a.error = "only https:// endpoints are allowed";
        giveUp = true;
    } else {
        std::vector<std::string> headers = {
            "Imagepp-Event: " + d.type,
            "Imagepp-Event-Id: " + d.eventId,
            "Imagepp-Delivery: " + std::to_string(d.id),
            "Imagepp-Signature: " + signatureHeader(secretOf(*hook), now, d.payload),
        };
        auto r = net::postJson(hook->url, d.payload, headers,
                               net::PostOptions{.allowPrivate = opt_.allowPrivate, .timeoutMs = opt_.timeoutMs});
        a.status = r.status;
        a.durationMs = r.durationMs;
        if (!r.error.empty()) a.error = r.error;
        else if (r.status < 200 || r.status > 299) a.error = "answered " + std::to_string(r.status);
    }
    d.attempts++;
    d.lastStatus = a.status;
    d.lastError = a.error;
    d.lastDurationMs = a.durationMs;
    if (a.error.empty()) {
        d.status = "delivered";
        d.deliveredAt = now;
        sent_++;
    } else {
        auto wait = giveUp ? -1 : retryDelay(opt_, d.attempts);
        if (wait < 0) d.status = "failed";
        else d.nextAttemptAt = now + wait;
    }
    meta_->recordAttempt(d, a);
    if (observer_.onDelivery) {
        try {
            observer_.onDelivery(d);
        } catch (const std::exception &) {
        }
    }
}

void Webhooks::sendDue() {
    if (!cluster::isLeader()) return;  // several servers: only the leader sends (no double deliveries)
    for (int round = 0; round < 50; round++) {
        auto due = meta_->dueDeliveries(nowSeconds(), 20);
        if (due.empty()) return;
        for (auto &d : due) {
            {
                std::lock_guard<std::mutex> lk(m_);
                if (stopping_) return;
            }
            try {
                deliver(d);
            } catch (const std::exception &e) {
                std::fprintf(stderr, "webhooks: delivery %lld: %s\n", static_cast<long long>(d.id), e.what());
                return;  // the database is unhappy: try again on the next pass
            }
        }
    }
}

void Webhooks::runOnce() {
    std::lock_guard<std::mutex> run(runMutex_);
    std::deque<Event> events;
    {
        std::lock_guard<std::mutex> lk(m_);
        events.swap(queue_);
        wake_ = false;
    }
    writeEvents(events);
    sendDue();
    auto now = nowSeconds();
    if (opt_.logDays > 0 && now - lastPrune_ > 3600) {
        lastPrune_ = now;
        if (cluster::isLeader()) meta_->pruneDeliveries(now - static_cast<std::int64_t>(opt_.logDays) * 86400);
    }
}

void Webhooks::loop() {
    while (true) {
        {
            std::unique_lock<std::mutex> lk(m_);
            cv_.wait_for(lk, std::chrono::milliseconds(opt_.pollMs), [this] { return stopping_ || wake_; });
            if (stopping_) return;
        }
        try {
            runOnce();
        } catch (const std::exception &e) {
            std::fprintf(stderr, "webhooks: %s\n", e.what());
        }
    }
}

}  // namespace imagepp::webhooks
