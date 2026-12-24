#include "cluster/cluster.hpp"

#include <libpq-fe.h>
#include <sys/select.h>

#include <chrono>
#include <cstdio>
#include <random>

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

Cluster::~Cluster() {
    stop_ = true;
    if (worker_.joinable()) worker_.join();
    std::lock_guard<std::mutex> g(sendMutex_);
    if (sendConn_) PQfinish(sendConn_);
    gLeader = -1;
}

void Cluster::start() {
    worker_ = std::thread([this] { run(); });
}

void Cluster::send(const express::Json &msg) {
    std::string payload = express::stringify(msg);
    if (payload.size() > 7900) return;  // NOTIFY's limit is 8000 bytes; events are far smaller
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
            try {
                auto msg = express::parseJson(n->extra);
                if (msg.isObject() && msg["from"].asString() != id_) {
                    received_++;
                    if (msg["kind"] == "event" && h_.onEvent) h_.onEvent(msg["type"].asString(), msg["data"]);
                    else if (msg["kind"] == "reload" && h_.onReload) h_.onReload(msg["what"].asString());
                }
            } catch (const std::exception &) {
            }
            PQfreemem(n);
        }
    }
    if (c) PQfinish(c);
}

}  // namespace imagepp::cluster
