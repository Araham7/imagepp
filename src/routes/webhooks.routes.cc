/* /api/v1/webhooks (admin) and /api/v1/moderation (moderate), Stage 10c.

   POST   /webhooks                     {"url", "events": ["image.uploaded", ...] or ["*"], "enabled", "description"}
                                         -> 201 with "secret" (shown once)
   GET    /webhooks                     every endpoint (no secrets)
   GET    /webhooks/events              the event names
   GET    /webhooks/:id
   PATCH  /webhooks/:id                 any of url, events, enabled, description
   DELETE /webhooks/:id                 (its delivery log goes with it)
   POST   /webhooks/:id/rotate          new secret (the old one stops working at once)
   POST   /webhooks/:id/test            a "webhook.ping" event to this endpoint only
   GET    /webhooks/:id/deliveries      newest first, ?limit=&offset=, each with its attempts
   POST   /webhooks/deliveries/:n/redeliver   send it again now (a fresh set of attempts)

   GET    /moderation?status=pending    images waiting (or approved / rejected), ?folder=&limit=&offset=
   POST   /images/:id/approve
   POST   /images/:id/reject            {"reason": "..."}
   POST   /moderation/bulk              {"ids": [...], "action": "approve" | "reject", "reason"}  (1-100) */
#include <express/express.hpp>

#include "images/moderation.hpp"
#include "images/organize.hpp"
#include "middlewares/auth.middleware.hpp"
#include "routes/ids.hpp"
#include "routes/routes.hpp"

namespace imagepp::routes {

namespace {

express::Json hookJson(const metadata::WebhookRecord &w) {
    express::Json events(::Json::arrayValue);
    if (w.events.empty() || w.events == "*") events.append("*");
    else
        for (const auto &e : webhooks::splitEvents(w.events)) events.append(e);
    return express::obj("id", w.id, "url", w.url, "events", events, "enabled", w.enabled, "description", w.description,
                        "createdAt", static_cast<int64_t>(w.createdAt), "updatedAt", static_cast<int64_t>(w.updatedAt));
}

express::Json deliveryJson(const metadata::WebhookDelivery &d, const std::vector<metadata::WebhookAttempt> &attempts) {
    express::Json j = express::obj("id", static_cast<int64_t>(d.id), "webhook", d.webhookId, "eventId", d.eventId, "type",
                                   d.type, "status", d.status, "attempts", d.attempts, "createdAt",
                                   static_cast<int64_t>(d.createdAt));
    if (d.status == "pending") j["nextAttemptAt"] = static_cast<int64_t>(d.nextAttemptAt);
    if (d.deliveredAt) j["deliveredAt"] = static_cast<int64_t>(d.deliveredAt);
    if (d.attempts > 0) {
        j["lastStatus"] = d.lastStatus;
        if (!d.lastError.empty()) j["lastError"] = d.lastError;
        j["lastDurationMs"] = static_cast<int64_t>(d.lastDurationMs);
    }
    express::Json list(::Json::arrayValue);
    for (const auto &a : attempts) {
        express::Json x = express::obj("at", static_cast<int64_t>(a.at), "status", a.status, "durationMs",
                                       static_cast<int64_t>(a.durationMs));
        if (!a.error.empty()) x["error"] = a.error;
        list.append(x);
    }
    j["log"] = list;
    return j;
}

std::vector<std::string> eventsFrom(const express::Json &v) {
    std::vector<std::string> out;
    if (v.isString()) return webhooks::splitEvents(v.asString());
    if (!v.isArray()) throw express::HttpError(400, "events: a list like [\"image.uploaded\"] or [\"*\"]");
    for (const auto &e : v) {
        if (!e.isString()) throw express::HttpError(400, "events: text");
        out.push_back(e.asString());
    }
    return out;
}

std::string textField(const express::Json &b, const char *k, std::size_t max) {
    if (!b[k].isString()) throw express::HttpError(400, std::string(k) + ": text");
    std::string s = b[k].asString();
    if (s.size() > max) throw express::HttpError(400, std::string(k) + ": at most " + std::to_string(max) + " characters");
    return s;
}

// WebhookError -> HttpError, on the request thread
template <class F>
auto guarded(F f) -> decltype(f()) {
    try {
        return f();
    } catch (const webhooks::WebhookError &e) {
        throw express::HttpError(e.status(), e.what());
    }
}

std::string checkedImageIdParam(const express::Req &req) {
    std::string id = req.param("id");
    if (!isImageId(id)) throw express::HttpError(400, "Invalid image id");
    return id;
}

}  // namespace

void webhookRoutes(express::Router &r, const Services &services) {
    using middlewares::need;
    using security::Admin;
    const Services S = services;
    auto hooks = services.webhooks;
    auto meta = services.metadata;
    auto off = [hooks] {
        if (!hooks) throw express::HttpError(503, "Webhooks are not set up on this server");
    };

    r.get("/webhooks/events", need(Admin), [](express::Req, express::Res res) {
        express::Json list(::Json::arrayValue);
        for (const auto &e : webhooks::eventTypes()) list.append(e);
        res.json(express::obj("events", list));
    });

    r.post("/webhooks", need(Admin), [hooks, off, S](express::Req req, express::Res res) -> express::Task<> {
        off();
        const auto &b = req.json();
        if (!b.isObject() || !b["url"].isString())
            throw express::HttpError(400, "Send JSON like {\"url\": \"https://example.com/hooks/imagepp\", \"events\": [\"*\"]}");
        std::string url = textField(b, "url", 2000);
        std::vector<std::string> events = b.isMember("events") ? eventsFrom(b["events"]) : std::vector<std::string>{"*"};
        bool enabled = !b.isMember("enabled") || b["enabled"].asBool();
        std::string description = b.isMember("description") ? textField(b, "description", 200) : "";
        auto made = co_await express::offload(
            [hooks, url, events, enabled, description] { return guarded([&] { return hooks->create(url, events, enabled, description); }); });
        audit(S, req, "webhook.create", made.hook.id, express::stringify(express::obj("url", made.hook.url, "events", made.hook.events)));
        auto j = hookJson(made.hook);
        j["secret"] = made.secret;
        j["note"] = "The secret is shown only now. Use it to check the Imagepp-Signature header.";
        res.status(201).json(j);
    });

    r.get("/webhooks", need(Admin), [meta](express::Req, express::Res res) -> express::Task<> {
        auto all = co_await express::offload([meta] { return meta->listWebhooks(); });
        express::Json list(::Json::arrayValue);
        for (const auto &w : all) list.append(hookJson(w));
        res.json(express::obj("count", static_cast<int64_t>(all.size()), "webhooks", list));
    });

    r.get("/webhooks/:whid", need(Admin), [meta](express::Req req, express::Res res) -> express::Task<> {
        std::string id = req.param("whid");
        auto w = co_await express::offload([meta, id] { return meta->findWebhook(id); });
        if (!w) throw express::HttpError(404, "Webhook not found");
        res.json(hookJson(*w));
    });

    r.patch("/webhooks/:whid", need(Admin), [hooks, off, S](express::Req req, express::Res res) -> express::Task<> {
        off();
        std::string id = req.param("whid");
        const auto &b = req.json();
        if (!b.isObject()) throw express::HttpError(400, "Send JSON with url, events, enabled and/or description");
        std::optional<std::string> url, description;
        std::optional<std::vector<std::string>> events;
        std::optional<bool> enabled;
        if (b.isMember("url")) url = textField(b, "url", 2000);
        if (b.isMember("events")) events = eventsFrom(b["events"]);
        if (b.isMember("enabled")) {
            if (!b["enabled"].isBool()) throw express::HttpError(400, "enabled: true or false");
            enabled = b["enabled"].asBool();
        }
        if (b.isMember("description")) description = textField(b, "description", 200);
        auto w = co_await express::offload([hooks, id, url, events, enabled, description] {
            return guarded([&] { return hooks->update(id, url, events, enabled, description); });
        });
        audit(S, req, "webhook.update", id, express::stringify(b));
        res.json(hookJson(w));
    });

    r.del("/webhooks/:whid", need(Admin), [hooks, off, S](express::Req req, express::Res res) -> express::Task<> {
        off();
        std::string id = req.param("whid");
        bool gone = co_await express::offload([hooks, id] { return hooks->remove(id); });
        if (!gone) throw express::HttpError(404, "Webhook not found");
        audit(S, req, "webhook.delete", id);
        res.json(express::obj("id", id, "deleted", true));
    });

    r.post("/webhooks/:whid/rotate", need(Admin), [hooks, off, S](express::Req req, express::Res res) -> express::Task<> {
        off();
        std::string id = req.param("whid");
        auto made = co_await express::offload([hooks, id] { return guarded([&] { return hooks->rotate(id); }); });
        audit(S, req, "webhook.rotate", id);
        auto j = hookJson(made.hook);
        j["secret"] = made.secret;
        res.json(j);
    });

    r.post("/webhooks/:whid/test", need(Admin), [hooks, off, S](express::Req req, express::Res res) -> express::Task<> {
        off();
        std::string id = req.param("whid");
        auto eventId = co_await express::offload([hooks, id] { return guarded([&] { return hooks->ping(id); }); });
        audit(S, req, "webhook.test", id);
        res.status(202).json(express::obj("webhook", id, "eventId", eventId, "type", "webhook.ping", "status", "queued"));
    });

    r.get("/webhooks/:whid/deliveries", need(Admin), [meta](express::Req req, express::Res res) -> express::Task<> {
        std::string id = req.param("whid");
        int limit = std::clamp(std::atoi(req.query("limit", "20").c_str()), 1, 100);
        int offset = std::max(0, std::atoi(req.query("offset", "0").c_str()));
        struct Out {
            bool found = false;
            std::int64_t total = 0;
            std::vector<std::pair<metadata::WebhookDelivery, std::vector<metadata::WebhookAttempt>>> rows;
        };
        auto out = co_await express::offload([meta, id, limit, offset] {
            Out o;
            if (!meta->findWebhook(id)) return o;
            o.found = true;
            o.total = meta->countDeliveries(id);
            for (auto &d : meta->listDeliveries(id, limit, offset)) {
                auto log = meta->listAttempts(d.id);
                o.rows.emplace_back(std::move(d), std::move(log));
            }
            return o;
        });
        if (!out.found) throw express::HttpError(404, "Webhook not found");
        express::Json list(::Json::arrayValue);
        for (const auto &[d, log] : out.rows) list.append(deliveryJson(d, log));
        res.json(express::obj("total", static_cast<int64_t>(out.total), "count", static_cast<int64_t>(out.rows.size()),
                              "limit", limit, "offset", offset, "deliveries", list));
    });

    r.post("/webhooks/deliveries/:n/redeliver", need(Admin), [hooks, meta, off, S](express::Req req, express::Res res) -> express::Task<> {
        off();
        std::string n = req.param("n");
        if (n.empty() || n.size() > 18 || n.find_first_not_of("0123456789") != std::string::npos)
            throw express::HttpError(400, "Delivery ids are numbers");
        std::int64_t id = std::stoll(n);
        auto d = co_await express::offload([hooks, meta, id]() -> std::optional<metadata::WebhookDelivery> {
            if (!hooks->redeliver(id)) return std::nullopt;
            return meta->findDelivery(id);
        });
        if (!d) throw express::HttpError(404, "Delivery not found");
        audit(S, req, "webhook.redeliver", d->webhookId, "{\"delivery\":" + n + "}");
        res.status(202).json(deliveryJson(*d, {}));
    });
}

void moderationRoutes(express::Router &r, const Services &services) {
    using middlewares::need;
    using security::Moderate;
    const Services S = services;
    auto mod = services.moderation;
    auto meta = services.metadata;

    r.get("/moderation", need(Moderate), [meta, S](express::Req req, express::Res res) -> express::Task<> {
        metadata::SearchQuery q;
        q.moderation = req.query("status", "pending");
        if (!images::validStatus(q.moderation)) throw express::HttpError(400, "status: pending, approved or rejected");
        if (!req.query("folder").empty()) {
            try {
                q.folder = images::normalizeFolder(req.query("folder"));
            } catch (const std::invalid_argument &e) {
                throw express::HttpError(400, e.what());
            }
            q.recursive = true;
        }
        q.limit = std::clamp(std::atoi(req.query("limit", "20").c_str()), 1, 100);
        q.offset = std::max(0, std::atoi(req.query("offset", "0").c_str()));
        q.ascending = true;  // oldest waiting first
        auto [rows, total] = co_await express::offload([meta, q] { return std::make_pair(meta->search(q), meta->countSearch(q)); });
        express::Json list(::Json::arrayValue);
        for (const auto &row : rows) list.append(imageJson(row, req));
        if (!req.query("thumb").empty()) addThumbnails(list, rows, req, S);  // Stage 9: dashboard queue
        res.json(express::obj("status", q.moderation, "total", static_cast<int64_t>(total), "count",
                              static_cast<int64_t>(rows.size()), "limit", q.limit, "offset", q.offset, "images", list));
    });

    // one decision: database, webhook, audit
    auto decideOne = [mod, S](const express::Req &req, const std::string &id, const std::string &status,
                              const std::string &reason, const images::Moderation::Decision &d) {
        (void)id;
        if (!d.changed) return;
        if (S.webhooks)
            S.webhooks->emit(status == "approved" ? "moderation.approved" : "moderation.rejected", d.image, baseUrl(req),
                             reason.empty() ? express::Json() : express::obj("reason", reason));
        if (S.audit)
            S.audit->record(actorOf(req), status == "approved" ? "image.approve" : "image.reject", d.image.id, req.ip(),
                            reason.empty() ? "" : express::stringify(express::obj("reason", reason)));
    };

    auto single = [mod, decideOne](const std::string status) {
        return [mod, decideOne, status](express::Req req, express::Res res) -> express::Task<> {
            if (!mod) throw express::HttpError(503, "Moderation is not set up on this server");
            std::string id = checkedImageIdParam(req);
            std::string reason;
            const auto &b = req.json();
            if (status == "rejected" && b.isObject() && b.isMember("reason")) reason = textField(b, "reason", 500);
            std::string by = actorOf(req);
            auto d = co_await express::offload([mod, id, status, by, reason] { return mod->decide(id, status, by, reason); });
            decideOne(req, id, status, reason, d);
            res.json(imageJson(d.image, req));
        };
    };
    r.post("/images/:id/approve", need(Moderate), single("approved"));
    r.post("/images/:id/reject", need(Moderate), single("rejected"));

    r.post("/moderation/bulk", need(Moderate), [mod, decideOne](express::Req req, express::Res res) -> express::Task<> {
        if (!mod) throw express::HttpError(503, "Moderation is not set up on this server");
        const auto &b = req.json();
        if (!b.isObject() || !b["ids"].isArray() || b["ids"].empty() || b["ids"].size() > 100 || !b["action"].isString())
            throw express::HttpError(400, "Send JSON like {\"ids\": [\"a\", \"b\"], \"action\": \"approve\"} (1-100 ids; action approve or reject)");
        std::string action = b["action"].asString();
        if (action != "approve" && action != "reject") throw express::HttpError(400, "action: approve or reject");
        std::string status = action == "approve" ? "approved" : "rejected";
        std::string reason = status == "rejected" && b.isMember("reason") ? textField(b, "reason", 500) : "";
        std::vector<std::string> ids;
        for (const auto &v : b["ids"]) {
            if (!v.isString() || !isImageId(v.asString())) throw express::HttpError(400, "ids: image ids");
            ids.push_back(v.asString());
        }
        std::string by = actorOf(req);
        using Results = std::vector<std::pair<std::string, std::optional<images::Moderation::Decision>>>;
        auto results = co_await express::offload([mod, ids, status, by, reason] {
            Results out;
            for (const auto &id : ids) {
                try {
                    out.emplace_back(id, mod->decide(id, status, by, reason));
                } catch (const express::HttpError &) {
                    out.emplace_back(id, std::nullopt);
                }
            }
            return out;
        });
        express::Json done(::Json::arrayValue), missing(::Json::arrayValue);
        for (const auto &[id, d] : results) {
            if (!d) {
                missing.append(id);
                continue;
            }
            decideOne(req, id, status, reason, *d);
            done.append(id);
        }
        res.json(express::obj("status", status, "updated", static_cast<int64_t>(done.size()), "ids", done, "missing", missing));
    });
}

}  // namespace imagepp::routes
