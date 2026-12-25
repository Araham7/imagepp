#include "middlewares/error.middleware.hpp"

#include <cstdio>

#include "config/config.hpp"
#include "storage/storage.hpp"

namespace imagepp::middlewares {

void registerErrorMappings(express::App &app) {
    app.onError<storage::InvalidKeyError>([](const storage::InvalidKeyError &e, express::Req, express::Res res) {
        res.set("Cache-Control", "no-store");
        res.status(400).json(express::obj("error", e.what()));
    });
}

void notFound(express::Req req, express::Res res) {
    res.set("Cache-Control", "no-store");
    res.status(404).json(express::obj("error", "Route not found: " + req.method() + " " + req.originalUrl()));
}

void errorHandler(express::Error err, express::Req req, express::Res res, express::Next next) {
    // 0.30.0: an error is never kept by a browser or a CDN. Without a Cache-Control header a CDN may
    // keep an error for minutes (Cloudflare keeps a 404 for 3 minutes by default), so an image uploaded
    // right after a miss, or a 503 "busy", would go on failing there.
    res.set("Cache-Control", "no-store");
    // deliberate HTTP errors (incl. 503 "busy" with Retry-After) and mapped errors: let Express++ / onError
    // answer them with their status, message and headers. Only unexpected exceptions are logged here.
    if (err.is<express::HttpError>() || err.is<storage::InvalidKeyError>()) {
        next(err.ptr());
        return;
    }
    std::fprintf(stderr, "💥 %s %s: %s\n", req.method().c_str(), req.originalUrl().c_str(), err.message().c_str());
    bool prod = config::get().isProduction();
    res.status(err.status()).json(express::obj("error", prod ? std::string("Internal Server Error") : err.message()));
}

}  // namespace imagepp::middlewares
