#include "config/config.hpp"

#include <express/body.hpp>
#include <express/env.hpp>

#include <stdexcept>

namespace imagepp::config {

namespace {
Config gConfig;
bool gLoaded = false;
}  // namespace

const Config &load(const std::string &envFile) {
    namespace env = express::env;
    env::load(envFile);  // a missing .env is fine: real environment variables still work

    Config c;
    c.nodeEnv = env::get("NODE_ENV", "development");
    c.port = static_cast<int>(env::getInt("PORT", 4000));
    c.host = env::get("HOST", "0.0.0.0");
    c.clientUrl = env::get("CLIENT_URL", "*");
    c.behindProxy = env::getBool("BEHIND_PROXY", false);
    c.storageDriver = env::get("STORAGE_DRIVER", "local");
    c.storageRoot = env::get("STORAGE_ROOT", "./data/storage");
    c.tmpDir = env::get("TMP_DIR", "./data/tmp");
    c.metadataDriver = env::get("METADATA_DRIVER", "sqlite");
    c.dbPath = env::get("DB_PATH", "./data/imagepp.db");
    c.maxUploadSize = env::get("MAX_UPLOAD_SIZE", "5mb");
    c.maxDimension = static_cast<int>(env::getInt("MAX_DIMENSION", 8000));
    c.publicUrl = env::get("PUBLIC_URL");
    while (!c.publicUrl.empty() && c.publicUrl.back() == '/') c.publicUrl.pop_back();

    if (c.port <= 0 || c.port > 65535) throw std::runtime_error("PORT must be 1..65535");
    if (c.storageDriver != "local")
        throw std::runtime_error("STORAGE_DRIVER '" + c.storageDriver + "' is not supported yet (only 'local')");
    if (c.metadataDriver != "sqlite")
        throw std::runtime_error("METADATA_DRIVER '" + c.metadataDriver + "' is not supported yet (only 'sqlite')");
    try {
        if (express::parseBytes(c.maxUploadSize) == 0) throw std::invalid_argument("zero");
    } catch (const std::exception &) {
        throw std::runtime_error("MAX_UPLOAD_SIZE must be a size like 5mb or 500kb");
    }
    if (c.maxDimension < 16 || c.maxDimension > 65535) throw std::runtime_error("MAX_DIMENSION must be 16..65535");

    gConfig = c;
    gLoaded = true;
    return gConfig;
}

const Config &get() {
    if (!gLoaded) throw std::logic_error("config::get() before config::load()");
    return gConfig;
}

}  // namespace imagepp::config
