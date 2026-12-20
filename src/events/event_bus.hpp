#pragma once
/* Live events for the dashboard (Stage 9): GET /api/v1/events.

   Every image / moderation / webhook event that imagepp raises is also put here, in memory (the
   last 500). A dashboard waits for new ones with one long request:

     wait(after = last id it has seen, filter, callback, 25 s)
       -> callback(events newer than `after`) as soon as there is at least one (a short pause lets a
          burst arrive together), or callback({}) after 25 s

   The route sends them as Server-Sent Events and the browser's EventSource reconnects at once with
   Last-Event-ID, so nothing is missed while it reconnects. Works on Drogon 1.8 (no streaming API
   needed) and through every proxy.

   The bus has no clock or event loop of its own: the route hands it a `schedule(seconds, fn)` that
   runs fn later on the request's IO loop (tests run timers by hand).                              */

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <express/json.hpp>

namespace imagepp::events {

struct Event {
    std::int64_t id = 0;   // 1, 2, 3, ... (starts again at 1 after a restart)
    std::string type;      // "image.uploaded", "moderation.pending", "webhook.failed", ...
    std::string data;      // a JSON object, serialized
    std::int64_t at = 0;   // unix seconds
};

// which events one listener may see (by type)
using Filter = std::function<bool(const std::string &type)>;
using Schedule = std::function<void(double seconds, std::function<void()>)>;

class EventBus {
  public:
    explicit EventBus(std::size_t keep = 500, int maxWaiters = 20);

    void publish(const std::string &type, const express::Json &data);
    std::int64_t lastId() const;

    // events newer than `after` (oldest first, at most `limit`); `lost` = some were already dropped
    std::vector<Event> since(std::int64_t after, const Filter &filter, std::size_t limit = 500, bool *lost = nullptr) const;

    enum class WaitResult { Waiting, Answered, Busy };
    // Busy: maxWaiters are already waiting (the route answers 503). Answered: done() ran right away.
    WaitResult wait(std::int64_t after, Filter filter, std::function<void(std::vector<Event>)> done, double timeoutSeconds,
                    Schedule schedule, double gatherSeconds = 0.2);

    int waiting() const;
    std::uint64_t published() const { return published_; }

  private:
    struct Waiter {
        std::int64_t after = 0;
        Filter filter;
        std::function<void(std::vector<Event>)> done;
        Schedule schedule;
        double gather = 0.2;
        std::atomic<bool> finished{false};
        std::atomic<bool> flushing{false};
    };
    void finish(const std::shared_ptr<Waiter> &w, std::vector<Event> events);
    void forget(const std::shared_ptr<Waiter> &w);

    std::size_t keep_;
    int maxWaiters_;
    mutable std::mutex m_;
    std::deque<Event> events_;
    std::int64_t next_ = 1;
    std::vector<std::shared_ptr<Waiter>> waiters_;
    std::atomic<std::uint64_t> published_{0};
};

std::int64_t nowSeconds();

}  // namespace imagepp::events
