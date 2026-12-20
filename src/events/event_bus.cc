#include "events/event_bus.hpp"

#include <algorithm>
#include <chrono>

namespace imagepp::events {

std::int64_t nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

EventBus::EventBus(std::size_t keep, int maxWaiters) : keep_(std::max<std::size_t>(keep, 1)), maxWaiters_(maxWaiters) {}

std::int64_t EventBus::lastId() const {
    std::lock_guard<std::mutex> lk(m_);
    return next_ - 1;
}

int EventBus::waiting() const {
    std::lock_guard<std::mutex> lk(m_);
    return static_cast<int>(waiters_.size());
}

void EventBus::publish(const std::string &type, const express::Json &data) {
    std::vector<std::shared_ptr<Waiter>> wake;
    {
        std::lock_guard<std::mutex> lk(m_);
        Event e;
        e.id = next_++;
        e.type = type;
        e.data = express::stringify(data.isObject() ? data : express::Json(::Json::objectValue));
        e.at = nowSeconds();
        events_.push_back(std::move(e));
        while (events_.size() > keep_) events_.pop_front();
        wake = waiters_;
    }
    published_++;
    for (auto &w : wake) {
        if (w->finished || (w->filter && !w->filter(type))) continue;
        if (w->flushing.exchange(true)) continue;  // already gathering a burst
        w->schedule(w->gather, [this, w] {
            if (w->finished) return;
            finish(w, since(w->after, w->filter));
        });
    }
}

std::vector<Event> EventBus::since(std::int64_t after, const Filter &filter, std::size_t limit, bool *lost) const {
    std::vector<Event> out;
    std::lock_guard<std::mutex> lk(m_);
    if (lost) *lost = !events_.empty() && after < events_.front().id - 1 && after > 0;
    for (const auto &e : events_) {
        if (e.id <= after) continue;
        if (filter && !filter(e.type)) continue;
        out.push_back(e);
        if (out.size() >= limit) break;
    }
    return out;
}

EventBus::WaitResult EventBus::wait(std::int64_t after, Filter filter, std::function<void(std::vector<Event>)> done,
                                    double timeoutSeconds, Schedule schedule, double gatherSeconds) {
    {
        std::lock_guard<std::mutex> lk(m_);
        // ids start again at 1 after a restart: a dashboard that saw #900 before must not wait for #901
        after = std::min(after, next_ - 1);
    }
    auto ready = since(after, filter);
    if (!ready.empty()) {
        done(std::move(ready));
        return WaitResult::Answered;
    }
    auto w = std::make_shared<Waiter>();
    w->after = after;
    w->filter = std::move(filter);
    w->done = std::move(done);
    w->schedule = std::move(schedule);
    w->gather = gatherSeconds;
    {
        std::lock_guard<std::mutex> lk(m_);
        if (static_cast<int>(waiters_.size()) >= maxWaiters_) return WaitResult::Busy;
        waiters_.push_back(w);
    }
    // an event may have arrived between since() and joining the list
    auto late = since(after, w->filter);
    if (!late.empty()) {
        finish(w, std::move(late));
        return WaitResult::Answered;
    }
    w->schedule(timeoutSeconds, [this, w] { finish(w, {}); });
    return WaitResult::Waiting;
}

void EventBus::forget(const std::shared_ptr<Waiter> &w) {
    std::lock_guard<std::mutex> lk(m_);
    waiters_.erase(std::remove(waiters_.begin(), waiters_.end(), w), waiters_.end());
}

void EventBus::finish(const std::shared_ptr<Waiter> &w, std::vector<Event> events) {
    if (w->finished.exchange(true)) return;
    forget(w);
    auto done = std::move(w->done);
    if (done) done(std::move(events));
}

}  // namespace imagepp::events
