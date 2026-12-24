#include "cluster/cluster.hpp"

#include <libpq-fe.h>
#include <hiredis/hiredis.h>
#include <poll.h>
#include <sys/select.h>

#include <chrono>
#include <cstdio>
#include <random>

#include "video/jobs.hpp"

namespace imagepp::cluster {

namespace {
std::atomic<int> gLeader{-1};  // -1: no cluster (always leader), 0 / 1
constexpr const char *kChannel = "imagepp";
constexpr long long kLeaderLock = 728375;

std::string randomId() {
    static const char *abc = "abcdefghijklmnopqrstuvwxyz0123456789";
    std::random_device rd;
    std::string s;
    for (int i = 0; i < 12; i++) s += abc[rd() % 36];
    return s;
}
}  // namespace

bool isLeader() { return gLeader.load() != 0; }
void expectCluster() { gLeader = 0; }

Cluster::Cluster(std::string databaseUrl, Handlers h) : url_(std::move(databaseUrl)), id_(randomId()), h_(std::move(h)) {
    gLeader = 0;  // a cluster: nobody leads until the lock is held
}

std::shared_ptr<Cluster> Cluster::redis(std::string redisUrl, Handlers h) {
    auto c = std::make_shared<Cluster>(std::move(redisUrl), std::move(h));
    c->bus_ = "redis";
    return c;
}

Cluster::~Cluster() {
    stop_ = true;
    if (worker_.joinable()) worker_.join();
    std::lock_guard<std::mutex> g(sendMutex_);
    if (sendConn_) PQfinish(sendConn_);
    if (redisSend_) redisFree(static_cast<redisContext *>(redisSend_));
    gLeader = -1;
}

void Cluster::start() {
    worker_ = std::thread([this] { bus_ == "redis" ? runRedis() : run(); });
}

void Cluster::handle(const std::string &payload) {
    try {
        auto msg = express::parseJson(payload);
        if (!msg.isObject() || msg["from"].asString() == id_) return;
        received_++;
        if (msg["kind"] == "event" && h_.onEvent) h_.onEvent(msg["type"].asString(), msg["data"]);
        else if (msg["kind"] == "reload" && h_.onReload) h_.onReload(msg["what"].asString());
    } catch (const std::exception &) {
    }
}

namespace {
redisContext *redisConnect(const std::string &url) {
    auto c = video::connectionFromUrl(url);
    timeval tv{3, 0};
    redisContext *r = redisConnectWithTimeout(c.host.c_str(), c.port, tv);
    if (!r || r->err) {
        if (r) redisFree(r);
        return nullptr;
    }
    auto ok = [&](redisReply *rep) {
        bool good = rep && rep->type != REDIS_REPLY_ERROR;
        if (rep) freeReplyObject(rep);
        return good;
    };
    if (!c.password.empty() && !ok(static_cast<redisReply *>(redisCommand(r, "AUTH %s", c.password.c_str())))) {
        redisFree(r);
        return nullptr;
    }
    if (c.db && !ok(static_cast<redisReply *>(redisCommand(r, "SELECT %d", c.db)))) {
        redisFree(r);
        return nullptr;
    }
    return r;
}
constexpr const char *kRedisChannel = "imagepp:cluster";
constexpr const char *kRedisLeader = "imagepp:cluster:leader";
}  // namespace

void Cluster::runRedis() {
    redisContext *sub = nullptr, *cmd = nullptr;
    auto setLeader = [this](bool v) {
        if (leader_.exchange(v) != v) {
            gLeader = v ? 1 : 0;
            std::printf(v ? "👑 Cluster: this server (%s) runs the background work\n" : "🤝 Cluster: %s is no longer the leader\n", id_.c_str());
            std::fflush(stdout);
            if (h_.onLeader) h_.onLeader(v);
        }
    };
    auto lastLock = std::chrono::steady_clock::now() - std::chrono::hours(1);
    auto lastReload = std::chrono::steady_clock::now();
    while (!stop_) {
        if (!sub || sub->err || !cmd || cmd->err) {
            setLeader(false);
            if (sub) redisFree(sub);
            if (cmd) redisFree(cmd);
            sub = redisConnect(url_);
            cmd = redisConnect(url_);
            if (!sub || !cmd) {
                std::this_thread::sleep_for(std::chrono::seconds(2));
                continue;
            }
            redisReply *r = static_cast<redisReply *>(redisCommand(sub, "SUBSCRIBE %s", kRedisChannel));
            if (r) freeReplyObject(r);
            lastLock = std::chrono::steady_clock::now() - std::chrono::hours(1);
        }
        auto now = std::chrono::steady_clock::now();
        if (now - lastLock > std::chrono::seconds(3)) {  // take or keep the leader lock (15 s, renewed every 3 s)
            lastLock = now;
            redisReply *r;
            if (leader_)
                r = static_cast<redisReply *>(redisCommand(
                    cmd, "EVAL %s 1 %s %s", "if redis.call('get', KEYS[1]) == ARGV[1] then return redis.call('pexpire', KEYS[1], 15000) else return 0 end",
                    kRedisLeader, id_.c_str()));
            else
                r = static_cast<redisReply *>(redisCommand(cmd, "SET %s %s NX PX 15000", kRedisLeader, id_.c_str()));
            bool held = r && ((r->type == REDIS_REPLY_STATUS && std::string(r->str) == "OK") || (r->type == REDIS_REPLY_INTEGER && r->integer == 1));
            if (r) freeReplyObject(r);
            setLeader(held);
        }
        if (now - lastReload > std::chrono::seconds(60)) {
            lastReload = now;
            if (h_.onReload) {
                h_.onReload("watermarks");
                h_.onReload("transforms");
            }
        }
        pollfd p{sub->fd, POLLIN, 0};
        if (poll(&p, 1, 1000) <= 0) continue;
        if (redisBufferRead(sub) != REDIS_OK) continue;  // broken: reconnect above
        void *reply = nullptr;
        while (redisGetReplyFromReader(sub, &reply) == REDIS_OK && reply) {
            auto *rep = static_cast<redisReply *>(reply);
            if (rep->type == REDIS_REPLY_ARRAY && rep->elements == 3 && std::string(rep->element[0]->str) == "message")
                handle(std::string(rep->element[2]->str, rep->element[2]->len));
            freeReplyObject(rep);
            reply = nullptr;
        }
    }
    if (leader_) {  // let another server take over at once
        redisReply *r = static_cast<redisReply *>(redisCommand(
            cmd, "EVAL %s 1 %s %s", "if redis.call('get', KEYS[1]) == ARGV[1] then return redis.call('del', KEYS[1]) else return 0 end",
            kRedisLeader, id_.c_str()));
        if (r) freeReplyObject(r);
    }
    if (sub) redisFree(sub);
    if (cmd) redisFree(cmd);
}

void Cluster::send(const express::Json &msg) {
    std::string payload = express::stringify(msg);
    if (bus_ == "redis") {
        std::lock_guard<std::mutex> g(sendMutex_);
        auto *&c = reinterpret_cast<redisContext *&>(redisSend_);
        for (int attempt = 0; attempt < 2; attempt++) {
            if (!c || c->err) {
                if (c) redisFree(c);
                c = redisConnect(url_);
                if (!c) continue;
            }
            redisReply *r = static_cast<redisReply *>(redisCommand(c, "PUBLISH %s %b", kRedisChannel, payload.data(), payload.size()));
            bool ok = r && r->type != REDIS_REPLY_ERROR;
            if (r) freeReplyObject(r);
            if (ok) return;
        }
        return;
    }
    if (payload.size() > 7900) {
        // NOTIFY's limit is 8000 bytes: an event that big goes with its type and image id only (0.21.1: it
        // was dropped without a word, so the other servers' dashboards never heard of it)
        express::Json small = express::obj("from", msg["from"], "kind", msg["kind"]);
        if (msg["kind"] == "event") {
            small["type"] = msg["type"];
            small["data"] = msg["data"].isObject() && msg["data"]["id"].isString() ? express::obj("id", msg["data"]["id"])
                                                                                     : express::Json(::Json::objectValue);
        } else if (msg.isMember("what"))
            small["what"] = msg["what"];
        payload = express::stringify(small);
        std::fprintf(stderr, "⚠️  cluster: a message over 7900 bytes was cut to its type and id (NOTIFY's limit)\n");
        if (payload.size() > 7900) return;
    }
    std::lock_guard<std::mutex> g(sendMutex_);
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!sendConn_ || PQstatus(sendConn_) != CONNECTION_OK) {
            if (sendConn_) PQfinish(sendConn_);
            sendConn_ = PQconnectdb(url_.c_str());
            if (PQstatus(sendConn_) != CONNECTION_OK) continue;
        }
        const char *values[] = {kChannel, payload.c_str()};
        PGresult *r = PQexecParams(sendConn_, "SELECT pg_notify($1, $2)", 2, nullptr, values, nullptr, nullptr, 0);
        bool ok = PQresultStatus(r) == PGRES_TUPLES_OK;
        PQclear(r);
        if (ok) return;
    }
}

void Cluster::publishEvent(const std::string &type, const express::Json &data) {
    send(express::obj("from", id_, "kind", "event", "type", type, "data", data));
}

void Cluster::reload(const std::string &what) { send(express::obj("from", id_, "kind", "reload", "what", what)); }

void Cluster::onAction(const std::string &action) {
    if (action == "watermark.save" || action == "watermark.delete") reload("watermarks");
    else if (action == "transform.save" || action == "transform.delete") reload("transforms");
}

void Cluster::run() {
    PGconn *c = nullptr;
    auto lastTry = std::chrono::steady_clock::now() - std::chrono::hours(1);
    auto lastReload = std::chrono::steady_clock::now();
    auto setLeader = [this](bool v) {
        if (leader_.exchange(v) != v) {
            gLeader = v ? 1 : 0;
            std::printf(v ? "👑 Cluster: this server (%s) runs the background work\n" : "🤝 Cluster: %s is no longer the leader\n", id_.c_str());
            std::fflush(stdout);
            if (h_.onLeader) h_.onLeader(v);
        }
    };
    while (!stop_) {
        if (!c || PQstatus(c) != CONNECTION_OK) {
            setLeader(false);
            if (c) PQfinish(c);
            c = PQconnectdb(url_.c_str());
            if (PQstatus(c) != CONNECTION_OK) {
                std::this_thread::sleep_for(std::chrono::seconds(2));
                continue;
            }
            PQclear(PQexec(c, (std::string("LISTEN ") + kChannel).c_str()));
            lastTry = std::chrono::steady_clock::now() - std::chrono::hours(1);
        }
        auto now = std::chrono::steady_clock::now();
        if (!leader_ && now - lastTry > std::chrono::seconds(5)) {
            lastTry = now;
            PGresult *r = PQexec(c, ("SELECT pg_try_advisory_lock(" + std::to_string(kLeaderLock) + ")").c_str());
            bool got = PQresultStatus(r) == PGRES_TUPLES_OK && PQntuples(r) == 1 && PQgetvalue(r, 0, 0)[0] == 't';
            PQclear(r);
            if (got) setLeader(true);
        }
        if (now - lastReload > std::chrono::seconds(60)) {  // a safety net for a lost message
            lastReload = now;
            if (h_.onReload) {
                h_.onReload("watermarks");
                h_.onReload("transforms");
            }
        }
        // wait up to 1 s for messages
        int sock = PQsocket(c);
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(sock, &fds);
        timeval tv{1, 0};
        if (select(sock + 1, &fds, nullptr, nullptr, &tv) < 0) continue;
        if (!PQconsumeInput(c)) continue;  // the connection broke: reconnect above
        while (PGnotify *n = PQnotifies(c)) {
            handle(n->extra);
            PQfreemem(n);
        }
    }
    if (c) PQfinish(c);
}

}  // namespace imagepp::cluster
