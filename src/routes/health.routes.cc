#include <vipspp/vipspp.hpp>

#include <chrono>

#include "routes/routes.hpp"

namespace imagepp::routes {

static const auto gStarted = std::chrono::steady_clock::now();

express::Router health(const Services &services) {
    auto store = services.storage;
    auto meta = services.metadata;
    express::Router r;

    r.get("/", [](express::Req, express::Res res) {
        res.json(express::obj("name", "imagepp", "version", IMAGEPP_VERSION, "docs", "/health"));
    });

    // 200 when imagepp can store and serve images, 503 when storage or database is broken (Docker / uptime checks)
    r.get("/health", [store, meta](express::Req, express::Res res) -> express::Task<> {
        auto [storageError, dbError] = co_await express::offload([store, meta] {  // disk IO off the event loop
            std::string s, d;
            try {
                store->healthCheck();
            } catch (const std::exception &e) {
                s = e.what();
            }
            try {
                meta->healthCheck();
            } catch (const std::exception &e) {
                d = e.what();
            }
            return std::make_pair(s, d);
        });
        auto part = [](const std::string &driver, const std::string &err) {
            express::Json j = express::obj("driver", driver, "ok", err.empty());
            if (!err.empty()) j["error"] = err;
            return j;
        };
        auto up = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - gStarted).count();
        bool ok = storageError.empty() && dbError.empty();
        res.status(ok ? 200 : 503)
            .json(express::obj("status", ok ? "ok" : "degraded", "version", IMAGEPP_VERSION, "uptime",
                               static_cast<int64_t>(up), "storage", part(store->driver(), storageError), "metadata",
                               part(meta->driver(), dbError), "transform",
                               express::obj("engine", "libvips " + vipspp::libvipsVersion(), "avif",
                                            vipspp::supports(vipspp::Format::Avif))));
    });

    return r;
}

}  // namespace imagepp::routes
