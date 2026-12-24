#pragma once
/* Several imagepp servers behind one load balancer (Stage 8b). Needs METADATA_DRIVER=postgres (the
   servers share the database) and a shared STORAGE_DRIVER=s3 (or one shared folder).

   - One leader: the server holding a PostgreSQL advisory lock runs the background work that must
     happen once (webhook sending, trash / rejected-image clean-up, cache size limit, pruning). If it
     goes away, its connection closes, the lock is free and another server takes over within ~5 s.
   - Messages between the servers with LISTEN / NOTIFY (no extra service): live events reach every
     dashboard whatever server it talks to, and a changed watermark / named transformation is read
     again everywhere at once (and every minute anyway).
   With SQLite there is one server: it is always the leader and nothing is sent.

   CLUSTER_BUS=redis (with REDIS_URL): the leader lock (SET NX PX, renewed) and the messages (PUBLISH /
   SUBSCRIBE) go through Redis instead — for a PostgreSQL behind a transaction pooler (PgBouncer), where
   advisory locks and LISTEN do not work.                                                             */

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <express/json.hpp>

typedef struct pg_conn PGconn;

namespace imagepp::cluster {

// true on the server that runs the once-only background work (always true without a cluster)
bool isLeader();
// call first thing when servers will share the database: nobody leads until the lock is held
void expectCluster();

class Cluster {
  public:
    struct Handlers {
        std::function<void(const std::string &type, const express::Json &data)> onEvent;  // an event from another server
        std::function<void(const std::string &what)> onReload;                            // "watermarks" | "transforms"
        std::function<void(bool leader)> onLeader;
    };
    Cluster(std::string databaseUrl, Handlers h);
    // the Redis transport: redisUrl like redis://:password@host:6379/0
    static std::shared_ptr<Cluster> redis(std::string redisUrl, Handlers h);
    const std::string &bus() const { return bus_; }
    ~Cluster();
    void start();
    const std::string &instanceId() const { return id_; }
    bool leader() const { return leader_.load(); }
    // tell the other servers
    void publishEvent(const std::string &type, const express::Json &data);
    void reload(const std::string &what);
    // what an audited action means for the others (routes call this from audit())
    void onAction(const std::string &action);
    std::int64_t received() const { return received_.load(); }

  private:
    void run();
    void runRedis();
    void send(const express::Json &msg);
    void handle(const std::string &payload);
    std::string bus_ = "postgres";
    void *redisSend_ = nullptr;  // redisContext*
    std::string url_, id_;
    Handlers h_;
    std::atomic<bool> leader_{false}, stop_{false};
    std::atomic<std::int64_t> received_{0};
    std::mutex sendMutex_;
    PGconn *sendConn_ = nullptr;
    std::thread worker_;
};

}  // namespace imagepp::cluster
