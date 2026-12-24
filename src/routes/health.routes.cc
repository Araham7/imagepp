#include <vipspp/vipspp.hpp>

#include <chrono>
#include <tuple>

#include "config/config.hpp"
#include "video/ffmpeg.hpp"
#include "video/hwenc.hpp"
#include "routes/routes.hpp"

namespace imagepp::routes {

static const auto gStarted = std::chrono::steady_clock::now();

express::Router health(const Services &services) {
    auto store = services.storage;
    auto meta = services.metadata;
    auto cache = services.cache;
    express::Router r;

    r.get("/", [](express::Req, express::Res res) {
        res.json(express::obj("name", "imagepp", "version", IMAGEPP_VERSION, "docs", "/health"));
    });

    // 200 when imagepp can store and serve images, 503 when storage or database is broken (Docker / uptime checks)
    r.get("/health", [store, meta, cache](express::Req, express::Res res) -> express::Task<> {
        auto [storageError, dbError, cacheStats] = co_await express::offload([store, meta, cache] {  // disk IO off the loop
            std::string s, d;
            cache::CacheStats cs;
            try {
                store->healthCheck();
            } catch (const std::exception &e) {
                s = e.what();
            }
            try {
                meta->healthCheck();
                cs = cache->stats();
            } catch (const std::exception &e) {
                d = e.what();
            }
            return std::make_tuple(s, d, cs);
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
                                            vipspp::supports(vipspp::Format::Avif)),
                               "cache", cacheJson(cacheStats), "media",
                               express::obj("video", video::available() && config::get().allowVideo, "audio",
                                            video::available() && config::get().allowAudio, "encoder",
                                            video::available() ? std::string(video::encoderName(video::activeEncoder())) : std::string("off")),
                               "security",
                               express::obj("signedDelivery", config::get().signedDelivery, "apps",
                                            !config::get().masterSecret.empty(), "stripMetadata",
                                            config::get().stripMetadata, "auditLog", config::get().auditLog)));
    });

    return r;
}

}  // namespace imagepp::routes
