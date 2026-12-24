// Stage 10c: webhook signatures, event filters, retry schedule, the SQLite queue (it survives a
// restart), SSRF refusal and a real delivery to a tiny local HTTP server.
#include <express/express.hpp>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <thread>

#include "check.hpp"
#include "metadata/sqlite_metadata_store.hpp"
#include "net/remote_fetch.hpp"
#include "webhooks/webhooks.hpp"

using namespace imagepp;
namespace fs = std::filesystem;
using test::check;

namespace {

std::int64_t now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// answers every request with `status`; keeps the last request it saw
struct TinyServer {
    int fd = -1, port = 0;
    std::atomic<int> status{200};
    std::atomic<int> hits{0};
    std::mutex m;
    std::string lastRequest;
    std::thread th;
    std::atomic<bool> stop{false};

    TinyServer() {
        fd = ::socket(AF_INET, SOCK_STREAM, 0);
        int one = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ::bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof a);
        socklen_t len = sizeof a;
        ::getsockname(fd, reinterpret_cast<sockaddr *>(&a), &len);
        port = ntohs(a.sin_port);
        ::listen(fd, 8);
        th = std::thread([this] {
            while (!stop) {
                int c = ::accept(fd, nullptr, nullptr);
                if (c < 0) continue;
                std::string req;
                char buf[4096];
                // headers, then Content-Length bytes
                std::size_t need = std::string::npos;
                while (true) {
                    auto n = ::recv(c, buf, sizeof buf, 0);
                    if (n <= 0) break;
                    req.append(buf, static_cast<std::size_t>(n));
                    auto end = req.find("\r\n\r\n");
                    if (end != std::string::npos && need == std::string::npos) {
                        auto cl = req.find("Content-Length: ");
                        std::size_t len = cl == std::string::npos ? 0 : std::stoul(req.substr(cl + 16));
                        need = end + 4 + len;
                    }
                    if (need != std::string::npos && req.size() >= need) break;
                }
                {
                    std::lock_guard<std::mutex> lk(m);
                    lastRequest = req;
                }
                hits++;
                std::string body = "ok";
                std::string resp = "HTTP/1.1 " + std::to_string(status.load()) + " X\r\nContent-Length: 2\r\nConnection: close\r\n\r\n" + body;
                ::send(c, resp.data(), resp.size(), 0);
                ::close(c);
            }
        });
    }
    ~TinyServer() {
        stop = true;
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
        // wake accept()
        int s = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = htons(static_cast<uint16_t>(port));
        ::connect(s, reinterpret_cast<sockaddr *>(&a), sizeof a);
        ::close(s);
        if (th.joinable()) th.join();
    }
    std::string header(const std::string &name) {
        std::lock_guard<std::mutex> lk(m);
        auto p = lastRequest.find(name + ": ");
        if (p == std::string::npos) return "";
        auto e = lastRequest.find("\r\n", p);
        return lastRequest.substr(p + name.size() + 2, e - p - name.size() - 2);
    }
    std::string body() {
        std::lock_guard<std::mutex> lk(m);
        auto p = lastRequest.find("\r\n\r\n");
        return p == std::string::npos ? "" : lastRequest.substr(p + 4);
    }
};

metadata::ImageRecord img(const std::string &id) {
    metadata::ImageRecord r;
    r.id = id;
    r.format = "png";
    r.mime = "image/png";
    r.width = r.height = 10;
    r.bytes = 100;
    r.storageKey = "originals/" + id + ".png";
    r.createdAt = now();
    return r;
}

express::Json json(const metadata::ImageRecord &r, const std::string &base) {
    return express::obj("id", r.id, "url", base + "/img/" + r.id);
}

webhooks::Options opts(bool allowPrivate) {
    webhooks::Options o;
    o.allowPrivate = allowPrivate;
    o.timeoutMs = 2000;
    o.retryDelays = {1, 2};
    o.maxAttempts = 3;
    return o;
}

}  // namespace

int main() {
    // ---- signatures
    {
        auto h = webhooks::signatureHeader("whsec_x", 1700000000, "{\"a\":1}");
        check(h.rfind("t=1700000000,v1=", 0) == 0 && h.size() == 16 + 64, "signature header t=..,v1=<64 hex>");
        auto expect = express::crypto::createHmac("sha256", "whsec_x").update("1700000000.{\"a\":1}").digest("hex");
        check(h.substr(16) == expect, "v1 = HMAC-SHA256(secret, t.body)");
        check(webhooks::verifySignature(h, "{\"a\":1}", "whsec_x", 1700000000), "verifies");
        check(webhooks::verifySignature(h, "{\"a\":1}", "whsec_x", 1700000299), "inside the 5 min tolerance");
        check(!webhooks::verifySignature(h, "{\"a\":1}", "whsec_x", 1700000301), "too old: refused (replay)");
        check(!webhooks::verifySignature(h, "{\"a\":1}", "whsec_x", 1699999000), "from the future: refused");
        check(webhooks::verifySignature(h, "{\"a\":1}", "whsec_x", 1700000600, 900), "custom tolerance");
        check(!webhooks::verifySignature(h, "{\"a\":2}", "whsec_x", 1700000000), "changed body: refused");
        check(!webhooks::verifySignature(h, "{\"a\":1}", "whsec_y", 1700000000), "wrong secret: refused");
        check(!webhooks::verifySignature("v1=abc", "{}", "s", 1), "no t: refused");
        check(!webhooks::verifySignature("t=abc,v1=00", "{}", "s", 1), "bad t: refused");
        check(webhooks::verifySignature("t=1700000000,v1=00," + h.substr(13), "{\"a\":1}", "whsec_x", 1700000000),
              "any of several v1 may match (secret rotation)");
    }

    // ---- events
    {
        check(webhooks::normalizeEvents({"image.deleted", "image.uploaded", "image.uploaded"}) == "image.deleted,image.uploaded",
              "events: sorted, unique");
        check(webhooks::normalizeEvents({"*"}) == "*" && webhooks::normalizeEvents({}) == "*", "events: * / empty = all");
        bool threw = false;
        try {
            webhooks::normalizeEvents({"image.exploded"});
        } catch (const std::invalid_argument &) {
            threw = true;
        }
        check(threw, "unknown event refused");
        check(webhooks::wants("*", "moderation.pending") && webhooks::wants("image.uploaded,image.purged", "image.purged") &&
                  !webhooks::wants("image.uploaded", "image.deleted"),
              "event filter");
        check(webhooks::eventTypes().size() == 10 && webhooks::knownEvent("image.analyzed"), "10 event types (image.analyzed: 10d)");
    }

    // ---- retry schedule
    {
        webhooks::Options o;  // defaults: 8 attempts, 1 m 5 m 15 m 1 h 3 h 6 h 12 h
        std::int64_t total = 0;
        for (int done = 1; done < 8; done++) total += webhooks::retryDelay(o, done);
        check(webhooks::retryDelay(o, 1) == 60 && webhooks::retryDelay(o, 2) == 300 && webhooks::retryDelay(o, 7) == 43200,
              "retry delays");
        check(webhooks::retryDelay(o, 8) == -1, "gives up after 8 attempts");
        check(total > 20 * 3600 && total < 24 * 3600, "about a day in all");
        o.maxAttempts = 12;
        check(webhooks::retryDelay(o, 10) == 43200, "past the list: the last delay again");
    }

    fs::path dir = fs::temp_directory_path() / ("imagepp-wh-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    auto db = (dir / "t.db").string();

    // ---- endpoint config, SSRF, delivery
    {
        auto meta = std::make_shared<metadata::SqliteMetadataStore>(db);
        meta->insert(img("cat"));

        webhooks::Webhooks none(meta, "", opts(true), json, "http://x");
        bool unavailable = false;
        try {
            none.create("http://127.0.0.1:1/", {"*"}, true, "");
        } catch (const webhooks::WebhookError &e) {
            unavailable = e.status() == 503;
        }
        check(unavailable, "no MASTER_SECRET: 503");

        auto prod = opts(false);
        prod.allowHttp = false;
        webhooks::Webhooks strict(meta, "master", prod, json, "http://x");
        auto status = [&](const std::string &url) {
            try {
                strict.create(url, {"*"}, true, "");
                return 201;
            } catch (const webhooks::WebhookError &e) {
                return e.status();
            }
        };
        check(status("http://example.com/hook") == 400, "production: http refused");
        check(status("ftp://example.com/") == 400, "ftp refused");
        check(status("https://user:pw@example.com/") == 400, "credentials in the url refused");
        check(status("https://example.com/hook") == 201, "https accepted");
        for (const auto &w : meta->listWebhooks()) meta->removeWebhook(w.id);

        // SSRF: a private address is refused at delivery time (and not retried forever)
        webhooks::Webhooks guarded(meta, "master", opts(false), json, "http://x");
        auto g = guarded.create("http://127.0.0.1:9/hook", {"*"}, true, "");
        guarded.emit("image.uploaded", img("cat"), "http://x");
        guarded.runOnce();
        auto ds = meta->listDeliveries(g.hook.id, 10, 0);
        check(ds.size() == 1 && ds[0].attempts == 1 && ds[0].lastError.find("private") != std::string::npos,
              "SSRF: private address refused (" + (ds.empty() ? std::string("none") : ds[0].lastError) + ")");
        meta->removeWebhook(g.hook.id);
        check(meta->listDeliveries(g.hook.id, 10, 0).empty(), "deleting an endpoint deletes its deliveries");

        // a real delivery
        TinyServer srv;
        webhooks::Webhooks hooks(meta, "master", opts(true), json, "http://imagepp.test");
        auto all = hooks.create("http://127.0.0.1:" + std::to_string(srv.port) + "/hook", {"*"}, true, "all");
        auto onlyDeleted = hooks.create("http://127.0.0.1:" + std::to_string(srv.port) + "/del", {"image.deleted"}, true, "");
        check(all.secret.rfind("whsec_", 0) == 0 && all.secret == hooks.secretOf(all.hook), "secret derived, whsec_ prefix");
        check(meta->findWebhook(all.hook.id)->url.find("/hook") != std::string::npos, "endpoint saved");

        hooks.emit("image.uploaded", img("cat"), "http://imagepp.test");
        hooks.runOnce();
        check(srv.hits == 1, "filtered: only the * endpoint got image.uploaded");
        auto body = srv.body();
        auto sig = srv.header("Imagepp-Signature");
        check(webhooks::verifySignature(sig, body, all.secret, now()), "receiver can verify the signature");
        check(srv.header("Imagepp-Event") == "image.uploaded" && srv.header("Imagepp-Event-Id").rfind("evt_", 0) == 0,
              "event headers");
        auto j = express::parseJson(body);
        check(j["type"].asString() == "image.uploaded" && j["data"]["image"]["id"].asString() == "cat" &&
                  j["data"]["image"]["url"].asString() == "http://imagepp.test/img/cat" && j["created"].asInt64() > 0,
              "payload {id,type,created,data.image}");
        auto d1 = meta->listDeliveries(all.hook.id, 10, 0);
        check(d1.size() == 1 && d1[0].status == "delivered" && d1[0].lastStatus == 200, "delivered, logged");

        // failures: retried with the schedule, then failed; redeliver resets
        srv.status = 500;
        hooks.emitById("image.updated", "cat", "", express::obj("previousId", "kitten"));
        hooks.runOnce();
        auto d2 = meta->listDeliveries(all.hook.id, 1, 0)[0];
        check(d2.status == "pending" && d2.attempts == 1 && d2.lastStatus == 500 && d2.nextAttemptAt >= now(),
              "500: pending, retry scheduled");
        check(express::parseJson(d2.payload)["data"]["previousId"].asString() == "kitten", "extra data in the payload");
        check(express::parseJson(d2.payload)["data"]["image"]["url"].asString() == "http://imagepp.test/img/cat",
              "default base url");
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        hooks.runOnce();
        std::this_thread::sleep_for(std::chrono::milliseconds(2100));
        hooks.runOnce();
        auto d3 = *meta->findDelivery(d2.id);
        check(d3.status == "failed" && d3.attempts == 3, "failed after maxAttempts (" + d3.status + ", " + std::to_string(d3.attempts) + ")");
        check(meta->listAttempts(d2.id).size() == 3, "every attempt logged");
        srv.status = 204;
        check(hooks.redeliver(d2.id), "redeliver");
        hooks.runOnce();
        auto d4 = *meta->findDelivery(d2.id);
        check(d4.status == "delivered" && d4.lastStatus == 204, "redelivered: 2xx counts");
        check(!hooks.redeliver(999999), "redeliver unknown: false");

        // ping goes to one endpoint even if its filter does not include it
        int before = srv.hits;
        auto evt = hooks.ping(onlyDeleted.hook.id);
        hooks.runOnce();
        check(srv.hits == before + 1 && evt.rfind("evt_", 0) == 0 && srv.header("Imagepp-Event") == "webhook.ping", "ping");

        // rotate: new secret
        auto rotated = hooks.rotate(all.hook.id);
        check(rotated.secret != all.secret && rotated.secret == hooks.secretOf(*meta->findWebhook(all.hook.id)), "rotate");

        // disabled endpoints get nothing
        hooks.update(all.hook.id, std::nullopt, std::nullopt, false, std::nullopt);
        before = srv.hits;
        hooks.emit("image.uploaded", img("cat"), "");
        hooks.runOnce();
        check(srv.hits == before, "disabled: nothing sent");

        // purged events carry only the id
        hooks.update(all.hook.id, std::nullopt, std::vector<std::string>{"image.purged"}, true, std::nullopt);
        hooks.emitPurged("gone-for-good");
        hooks.runOnce();
        auto pj = express::parseJson(srv.body());
        check(pj["type"].asString() == "image.purged" && pj["data"]["image"]["id"].asString() == "gone-for-good", "purged event");
        for (const auto &w : meta->listWebhooks()) meta->removeWebhook(w.id);
    }

    // ---- the queue survives a restart
    {
        std::string hookId;
        std::int64_t deliveryId = 0;
        {
            auto meta = std::make_shared<metadata::SqliteMetadataStore>(db);
            webhooks::Webhooks hooks(meta, "master", opts(true), json, "http://x");
            hookId = hooks.create("http://127.0.0.1:1/never", {"*"}, true, "").hook.id;
            hooks.emit("image.deleted", img("cat"), "http://x");
            // no worker, no runOnce: stop() still writes what is queued
        }
        {
            auto meta = std::make_shared<metadata::SqliteMetadataStore>(db);
            auto ds = meta->listDeliveries(hookId, 10, 0);
            check(ds.size() == 1 && ds[0].status == "pending" && ds[0].attempts == 0, "queued event persisted on shutdown");
            deliveryId = ds.empty() ? 0 : ds[0].id;
            check(!meta->dueDeliveries(now(), 10).empty(), "due after a restart");

            TinyServer srv;
            meta->upsertWebhook([&] {
                auto w = *meta->findWebhook(hookId);
                w.url = "http://127.0.0.1:" + std::to_string(srv.port) + "/back";
                return w;
            }());
            webhooks::Webhooks hooks(meta, "master", opts(true), json, "http://x");
            hooks.start();
            for (int i = 0; i < 50 && srv.hits == 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            hooks.stop();
            check(srv.hits == 1 && meta->findDelivery(deliveryId)->status == "delivered", "background worker delivers after restart");
        }
    }

    fs::remove_all(dir);
    return test::report();
}
