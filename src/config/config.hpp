#pragma once
// All imagepp settings in one typed place. Read from .env / the environment once at startup.
#include <string>

namespace imagepp::config {

struct Config {
    std::string nodeEnv = "development";
    int port = 4000;
    std::string host = "0.0.0.0";
    std::string clientUrl = "*";   // CORS origin of the website that uses imagepp
    bool behindProxy = false;      // true behind Nginx/Cloudflare (real client IP for logs + rate limits)

    // storage: where the image bytes live
    std::string storageDriver = "local";        // "local" now; "s3" in Stage 7
    std::string storageRoot = "./data/storage";  // local driver: folder for all files
    std::string tmpDir = "./data/tmp";           // Drogon's temp files for big request bodies

    // metadata: what we know about each image
    std::string metadataDriver = "sqlite";       // "sqlite" now; more drivers later
    std::string dbPath = "./data/imagepp.db";    // sqlite driver: database file

    // uploads
    std::string maxUploadSize = "5mb";           // biggest file POST /api/v1/upload accepts
    int maxDimension = 8000;                     // reject images wider/taller than this (pixel bombs)

    // transforms (Stage 2): /img/w_200,h_200,c_fill/<id>
    int maxTransformDimension = 2500;  // largest w_ / h_ and largest result side
    int transformConcurrency = 0;      // transforms running at once; 0 = number of CPU cores
    int transformQueueTimeoutMs = 2000;  // how long a request waits for a free slot before 503

    // transform cache (Stage 3)
    bool cacheEnabled = true;
    std::string cacheMaxSize = "2gb";    // least recently used results are deleted above this
    int cacheSweepInterval = 300;        // seconds between size checks

    // security (Stage 1.5): one admin key for /api/v1, and per-IP rate limits (requests per 15 minutes)
    std::string apiKey;             // empty = API open (development only; production refuses to start)
    int apiRateLimit = 600;         // all /api/v1 requests
    int uploadRateLimit = 60;       // POST /api/v1/upload

    // public base URL for links in API responses ("https://img.example.com"); empty = from the request
    std::string publicUrl;

    bool isProduction() const { return nodeEnv == "production"; }
};

const Config &load(const std::string &envFile = ".env");  // call once at startup
const Config &get();                                       // after load()

}  // namespace imagepp::config
