#pragma once
/* SingleFlight: identical requests that arrive together share one piece of work.

     auto [flight, leader] = flights.join(key);
     if (!leader) {
         auto bytes = co_await flight->wait();   // suspends the coroutine, never blocks a thread
     } else {
         try { auto bytes = make(); flight->finish(bytes, nullptr); }
         catch (...) { flight->finish(nullptr, std::current_exception()); }
         flights.leave(key);
     }

   Waiting coroutines are resumed on their own event loop. Nothing here blocks a worker thread,
   so 100 waiters can never starve the one request that does the work.                             */

#include <trantor/net/EventLoop.h>

#include <coroutine>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace imagepp::cache {

class Flight {
  public:
    using Result = std::shared_ptr<const std::string>;

    void finish(Result result, std::exception_ptr error) {
        std::vector<Waiter> waiters;
        {
            std::lock_guard<std::mutex> lk(m_);
            result_ = std::move(result);
            error_ = error;
            done_ = true;
            waiters.swap(waiters_);
        }
        for (auto &w : waiters) {
            if (w.loop)
                w.loop->queueInLoop([h = w.handle] { h.resume(); });
            else
                w.handle.resume();
        }
    }

    struct Awaiter {
        std::shared_ptr<Flight> f;
        bool await_ready() {
            std::lock_guard<std::mutex> lk(f->m_);
            return f->done_;
        }
        bool await_suspend(std::coroutine_handle<> h) {
            std::lock_guard<std::mutex> lk(f->m_);
            if (f->done_) return false;  // finished in between: carry on right away
            f->waiters_.push_back({h, trantor::EventLoop::getEventLoopOfCurrentThread()});
            return true;
        }
        Result await_resume() {
            std::lock_guard<std::mutex> lk(f->m_);
            if (f->error_) std::rethrow_exception(f->error_);
            return f->result_;
        }
    };

  private:
    struct Waiter {
        std::coroutine_handle<> handle;
        trantor::EventLoop *loop;
    };
    friend struct Awaiter;
    std::mutex m_;
    bool done_ = false;
    Result result_;
    std::exception_ptr error_;
    std::vector<Waiter> waiters_;
};

// co_await wait(flight)
inline Flight::Awaiter wait(std::shared_ptr<Flight> f) { return Flight::Awaiter{std::move(f)}; }

class SingleFlight {
  public:
    // the flight for `key`; leader = true when this caller must do the work
    std::pair<std::shared_ptr<Flight>, bool> join(const std::string &key) {
        std::lock_guard<std::mutex> lk(m_);
        auto it = flights_.find(key);
        if (it != flights_.end()) return {it->second, false};
        auto f = std::make_shared<Flight>();
        flights_.emplace(key, f);
        return {f, true};
    }
    void leave(const std::string &key) {
        std::lock_guard<std::mutex> lk(m_);
        flights_.erase(key);
    }

  private:
    std::mutex m_;
    std::unordered_map<std::string, std::shared_ptr<Flight>> flights_;
};

}  // namespace imagepp::cache
