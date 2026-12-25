#include "app.hpp"

#include <memory>
#include <optional>

#include "config/config.hpp"
#include "middlewares/error.middleware.hpp"
#include "routes/ids.hpp"
#include "routes/routes.hpp"

#include <cstdio>
#include <filesystem>

namespace imagepp {

void buildApp(express::App &app, const Services &services) {
    const auto &c = config::get();

    // settings
    app.disable("x-powered-by");
    app.set("trust proxy", c.behindProxy);
    // Drogon rejects bigger bodies before any route runs: max upload + room for the multipart framing
    app.set("body limit", std::to_string(express::parseBytes(c.maxUploadSize) + 64 * 1024));

    // global middleware (order matters, like in Express)
    // images are embedded by other sites (<img src="...">), so allow cross-origin loading
    app.use(express::helmet({.crossOriginResourcePolicy = "cross-origin"}));
    app.use(express::logger(c.isProduction() ? "combined" : "dev"));
    app.use(express::cors({.origins = {c.clientUrl}}));
    app.use(express::json());

    // routes
    app.use("/", routes::health(services));
    app.use("/api/v1", routes::api(services));   // upload / list / info / delete
    // the images themselves (transforms: Stage 2); every image sent counts for /api/v1/stats/usage
    if (auto usage = services.usage) {
        app.use("/img", [usage](express::Req, express::Res res, express::Next next) {
            // 0.24.1: the hook must not hold `res` for good. `res` owns its hooks, so a hook that
            // captured `res` was a cycle (Express++ before 0.5.2 kept the hooks after the answer) and
            // every /img answer, ~5 KB, stayed in memory. Now the hook lets go of it when it runs.
            auto held = std::make_shared<std::optional<express::Res>>(res);
            res.onFinish([usage, held](const express::FinishInfo &i) {
                std::string x = *held ? (*held)->get("X-Cache") : std::string();
                held->reset();
                if (i.status != 200) return;
                usage->delivery(static_cast<std::int64_t>(i.bytes), x == "MISS", x == "HIT");
            });
            next();
        });
    }
    // Stage 8b: the image's tag on every /img answer, so a CDN can purge it by tag
    if (services.cdn && services.cdn->tagsOn()) {
        auto cdn = services.cdn;
        app.use("/img", [cdn](express::Req req, express::Res res, express::Next next) {
            std::string path = req.path();
            auto q = path.find('?');
            if (q != std::string::npos) path.resize(q);
            std::string id;
            auto s = path.find("/_s/");  // stream parts: /_s/<id>/<token>/...
            if (s != std::string::npos) {
                auto start = s + 4, end = path.find('/', start);
                id = path.substr(start, end == std::string::npos ? std::string::npos : end - start);
            } else {
                auto slash = path.find_last_of('/');
                id = slash == std::string::npos ? path : path.substr(slash + 1);
            }
            if (!routes::isImageId(id)) id.clear();  // initials:..., bad ids: only the all-tag
            res.set("Cache-Tag", cdn->cacheTag(id));
            res.set("Surrogate-Key", cdn->surrogateKey(id));
            if (cdn->bunnyTags() && !id.empty()) res.set("CDN-Tag", cdn->bunnyTag(id));
            next();
        });
    }
    app.use("/img", routes::delivery(services));

    // Stage 9: the dashboard, a single-page app built into ADMIN_DIR (index.html + assets/)
    if (c.adminEnabled) {
        std::string dir = c.adminDir;
        // "/admin" -> "/admin/" so the page's relative links work (the route also matches "/admin/")
        app.get("/admin", [](express::Req req, express::Res res, express::Next next) {
            std::string url = req.originalUrl();
            if (url == "/admin") return res.redirect("/admin/", 301);
            next();
        });
        // the Media Library widget's loader: other sites include it with <script src>, so it may be
        // read cross-origin (it is a small public script; the library itself opens in a popup)
        app.get("/admin/media-library.js", [dir](express::Req, express::Res res) {
            res.set("Cross-Origin-Resource-Policy", "cross-origin");
            res.set("Access-Control-Allow-Origin", "*");
            res.set("Cache-Control", "public, max-age=3600");
            res.set("X-Content-Type-Options", "nosniff");
            res.sendFile(dir + "/media-library.js");
        });
        // with CDN_URL the dashboard shows pictures and videos from the CDN's host too
        std::string cdnSrc = c.cdnUrl.empty() ? "" : " " + c.cdnUrl;
        std::string frameAncestors = "'none'";
        if (!c.embedOrigins.empty()) {
            frameAncestors.clear();
            for (const auto &o : c.embedOrigins) frameAncestors += (frameAncestors.empty() ? "" : " ") + o;
        }
        app.use("/admin", [cdnSrc, frameAncestors](express::Req req, express::Res res, express::Next next) {
            // the Media Library widget: as a popup it answers its opener (another site) with postMessage,
            // so that page keeps window.opener (no COOP same-origin); inline, it is framed by the sites in
            // EMBED_ORIGINS only. Every other dashboard page: never framed.
            std::string url = req.originalUrl();
            bool embed = url == "/admin/embed" || url.rfind("/admin/embed?", 0) == 0 || url.rfind("/admin/embed#", 0) == 0;
            if (embed) res.set("Cross-Origin-Opener-Policy", "unsafe-none");
            res.set("Content-Security-Policy",
                    "default-src 'self'; img-src 'self' data: blob:" + cdnSrc + "; media-src 'self' blob:" + cdnSrc +
                        "; style-src 'self' 'unsafe-inline'; script-src 'self'; connect-src 'self'; worker-src 'self' blob:; frame-ancestors " +
                        (embed ? frameAncestors : std::string("'none'")) + "; base-uri 'none'; form-action 'self'; object-src 'none'");
            if (!embed) res.set("X-Frame-Options", "DENY");
            res.set("Referrer-Policy", "same-origin");
            res.set("Cross-Origin-Resource-Policy", "same-origin");
            next();
        });
        // hashed asset files never change; index.html is checked every time (a new release shows at once)
        app.use("/admin/assets", express::serveStatic(dir + "/assets", {.maxAge = 31536000, .immutable = true, .fallthrough = false}));
        app.use("/admin", express::serveStatic(dir, {.spaFallback = "index.html"}));
        app.use("/admin", [dir](express::Req, express::Res res) {
            res.status(503).type("text/plain").send("The dashboard is not installed: no index.html in ADMIN_DIR (" + dir + ")");
        });
        if (!std::filesystem::exists(std::filesystem::path(dir) / "index.html"))
            std::printf("⚠️  Dashboard: no %s/index.html (set ADMIN_DIR, or ADMIN_ENABLED=false)\n", dir.c_str());
    }

    // errors (must be last)
    middlewares::registerErrorMappings(app);
    app.use(middlewares::notFound);
    app.use(middlewares::errorHandler);
}

}  // namespace imagepp
