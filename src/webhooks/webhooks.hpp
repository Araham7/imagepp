#pragma once
/* Webhooks (Stage 10c): tell other servers when something happens to an image.

   Endpoints are saved with /api/v1/webhooks (admin). Each one has its own secret, derived like an
   app secret (MASTER_SECRET + id + salt, never stored), shown once on create / rotate.

   Every event becomes one delivery per matching, enabled endpoint, stored in SQLite first (so a
   restart loses nothing), then POSTed by one background thread:

     POST <url>
     Content-Type: application/json
     Imagepp-Event: image.uploaded
     Imagepp-Event-Id: evt_...            (the same for every endpoint; use it to drop duplicates)
     Imagepp-Delivery: 42
     Imagepp-Signature: t=1765432100,v1=<hex HMAC-SHA256(secret, "<t>.<body>")>

     {"id": "evt_...", "type": "image.uploaded", "created": 1765432100, "data": {"image": {...}}}

   Any 2xx answer = delivered. Anything else (3xx too: redirects are never followed), a timeout or
   a network error = try again after WEBHOOK_RETRY_DELAYS (default 1 min, 5 min, 15 min, 1 h, 3 h,
   6 h, 12 h), up to WEBHOOK_MAX_ATTEMPTS (8, ~22 h in all); then "failed" (redeliver by hand).
   The signature is made again on every attempt with the current time, so a receiver can refuse
   anything older than a few minutes (replay protection) and still accept a late retry.

   Same SSRF rules as upload-from-URL: private / local addresses are refused unless
   WEBHOOK_ALLOW_PRIVATE=true, curl connects only to the checked addresses, no proxy, no redirects,
   at most 64 KB of the answer is read. Production allows only https:// endpoints.               */

#include <express/express.hpp>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "metadata/metadata_store.hpp"

namespace imagepp::webhooks {

struct Options {
    bool enabled = true;
    bool allowPrivate = false;
    bool allowHttp = true;
    int timeoutMs = 10000;
    int maxAttempts = 8;
    std::vector<int> retryDelays = {60, 300, 900, 3600, 10800, 21600, 43200};
    int logDays = 30;
    int pollMs = 1000;  // how often the worker looks for retries that are due
};

// every event type an endpoint can ask for
const std::vector<std::string> &eventTypes();
bool knownEvent(const std::string &type);
// "*" (or empty / "all") -> "*"; otherwise a sorted, de-duplicated "a,b"; std::invalid_argument on unknown
std::string normalizeEvents(const std::vector<std::string> &events);
std::vector<std::string> splitEvents(const std::string &csv);
bool wants(const std::string &eventsCsv, const std::string &type);

// "t=<t>,v1=<hex>"
std::string signatureHeader(const std::string &secret, std::int64_t t, const std::string &body);
// the receiver's check (also used by the tests): right secret, body unchanged, |now - t| <= tolerance
bool verifySignature(const std::string &header, const std::string &body, const std::string &secret, std::int64_t now,
                     std::int64_t toleranceSeconds = 300);
// seconds to wait after `attemptsDone` failed attempts; -1 = give up
std::int64_t retryDelay(const Options &o, int attemptsDone);

// how an image looks in events (the same JSON as the API); base = "https://img.example.com"
using ImageJsonFn = std::function<express::Json(const metadata::ImageRecord &, const std::string &base)>;

class WebhookError : public std::runtime_error {
  public:
    WebhookError(int status, const std::string &msg) : std::runtime_error(msg), status_(status) {}
    int status() const { return status_; }

  private:
    int status_;
};

class Webhooks {
  public:
    Webhooks(std::shared_ptr<metadata::MetadataStore> meta, std::string masterSecret, Options options,
             ImageJsonFn imageJson, std::string defaultBase);
    ~Webhooks();  // stops the worker (pending deliveries stay in the database)
    Webhooks(const Webhooks &) = delete;
    Webhooks &operator=(const Webhooks &) = delete;

    const Options &options() const { return opt_; }
    bool available() const { return !master_.empty(); }  // secrets need MASTER_SECRET

    void start();  // the background worker
    void stop();

    // ---- admin (blocking: SQLite). Throw WebhookError(400 / 404 / 503).
    struct Created {
        metadata::WebhookRecord hook;
        std::string secret;  // shown once
    };
    Created create(const std::string &url, const std::vector<std::string> &events, bool enabled, const std::string &description);
    metadata::WebhookRecord update(const std::string &id, const std::optional<std::string> &url,
                                   const std::optional<std::vector<std::string>> &events, std::optional<bool> enabled,
                                   const std::optional<std::string> &description);
    Created rotate(const std::string &id);
    bool remove(const std::string &id);
    std::string secretOf(const metadata::WebhookRecord &w) const;
    void checkUrl(const std::string &url) const;  // scheme, syntax, https in production

    // ---- events (never block: queued, written + sent by the worker)
    // the image as it is now (rec); extra members are added to "data"
    void emit(const std::string &type, const metadata::ImageRecord &rec, const std::string &base,
              express::Json extra = express::Json());
    // the worker looks the image up (live or trashed) when it writes the event
    void emitById(const std::string &type, const std::string &imageId, const std::string &base,
                  express::Json extra = express::Json());
    // the image is gone for good: data = {"image": {"id": ...}}
    void emitPurged(const std::string &imageId);
    // a webhook.ping to one endpoint (whatever its filter, even when disabled); returns the event id
    std::string ping(const std::string &webhookId);
    // a delivered / failed / pending delivery is sent again now (attempts start from 0); false if unknown
    bool redeliver(std::int64_t deliveryId);

    // Stage 9: every event is also handed here (the dashboard's live events), whether or not an
    // endpoint wants it and even with WEBHOOKS=false. Set before start(); must not block.
    struct Observer {
        // rec: the image as it is now (nullptr for emitById / image.purged)
        std::function<void(const std::string &type, const std::string &imageId, const metadata::ImageRecord *rec)> onEvent;
        std::function<void(const metadata::WebhookDelivery &d)> onDelivery;  // after every attempt
    };
    void setObserver(Observer o) { observer_ = std::move(o); }

    // tests: write queued events and send what is due, right now, on this thread
    void runOnce();
    std::uint64_t sent() const { return sent_; }

  private:
    struct Event {
        std::string type;
        std::string imageId;
        std::optional<metadata::ImageRecord> rec;
        std::string base;
        express::Json extra;
        std::string onlyWebhook;  // ping
        bool purged = false;
    };
    void loop();
    void writeEvents(std::deque<Event> &events);
    void sendDue();
    void deliver(metadata::WebhookDelivery d);
    void enqueue(Event e);

    std::shared_ptr<metadata::MetadataStore> meta_;
    std::string master_;
    Options opt_;
    ImageJsonFn imageJson_;
    std::string defaultBase_;

    std::mutex m_;
    std::condition_variable cv_;
    std::deque<Event> queue_;
    bool stopping_ = false;
    bool wake_ = false;
    std::thread worker_;
    std::mutex runMutex_;  // one runOnce / worker pass at a time
    Observer observer_;
    std::atomic<std::uint64_t> sent_{0};
    std::int64_t lastPrune_ = 0;
};

}  // namespace imagepp::webhooks
