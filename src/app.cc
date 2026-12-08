#include "app.hpp"

#include "config/config.hpp"
#include "middlewares/error.middleware.hpp"
#include "routes/routes.hpp"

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
    app.use("/img", routes::delivery(services));  // the images themselves (transforms: Stage 2)

    // errors (must be last)
    middlewares::registerErrorMappings(app);
    app.use(middlewares::notFound);
    app.use(middlewares::errorHandler);
}

}  // namespace imagepp
