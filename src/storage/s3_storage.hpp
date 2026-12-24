#pragma once
/* S3Storage (Stage 8b): the bytes in an S3-compatible bucket — AWS S3, MinIO, Cloudflare R2,
   Backblaze B2, Wasabi, DigitalOcean Spaces ... Requests are signed with AWS Signature V4 (libcurl +
   OpenSSL, no SDK). Objects are private; imagepp delivers them itself (and a CDN in front of
   imagepp caches them).

     STORAGE_DRIVER=s3 S3_BUCKET=imagepp S3_ENDPOINT=http://127.0.0.1:9000 S3_ACCESS_KEY_ID=... S3_SECRET_ACCESS_KEY=...

   - put / putFile: one PUT (atomic: readers see the old or the new object), files streamed from disk;
     files over 64 MB go up as a multipart upload (16 MB parts, up to S3's 5 TB), aborted on failure
   - getRange: a ranged GET (video seeking); getToFile streams to disk
   - removePrefix: list + DeleteObjects in batches of 1000
   - network errors and 5xx answers are tried again (3 times, waiting longer each time)            */

#include <string>
#include <utility>
#include <vector>

#include "storage/storage.hpp"

namespace imagepp::storage {

struct S3Options {
    std::string endpoint;  // "" = https://s3.<region>.amazonaws.com
    std::string region = "us-east-1";
    std::string bucket;
    std::string accessKey, secretKey;
    std::string prefix;      // "" or "folder/sub" (no slashes at the ends)
    bool pathStyle = true;   // https://host/bucket/key, else https://bucket.host/key
    long timeoutSeconds = 120;
    std::uint64_t multipartThreshold = 64ull << 20;  // files bigger than this go up in parts
    std::uint64_t partSize = 16ull << 20;            // at least 5 MB (S3's minimum), 16 MB by default
};

class S3Storage : public Storage {
  public:
    explicit S3Storage(S3Options o);

    std::string driver() const override { return "s3"; }
    void put(const std::string &key, std::string_view bytes) override;
    std::optional<std::string> get(const std::string &key) const override;
    std::optional<ObjectInfo> stat(const std::string &key) const override;
    bool remove(const std::string &key) override;
    std::size_t removePrefix(const std::string &prefix) override;
    void putFile(const std::string &key, const std::string &path) override;
    bool getToFile(const std::string &key, const std::string &path) const override;
    std::optional<std::string> getRange(const std::string &key, std::uint64_t offset, std::uint64_t length) const override;
    void healthCheck() const override;

    // what the driver does with a key, for messages: "s3://bucket/prefix/key"
    std::string describe() const;

    struct Response {
        long status = 0;
        std::string body;
        std::string etag, lastModified;
        std::uint64_t contentLength = 0;
    };
    struct Request {
        std::string method = "GET";
        std::string key;            // object key (already with the prefix); "" = the bucket
        std::string query;          // canonical query, already sorted and encoded ("list-type=2&prefix=x")
        std::string_view body;      // in memory ...
        std::string bodyFile;       // ... or from this file
        std::string outFile;        // GET into this file
        std::string range;          // "bytes=0-99"
        std::string contentType;
        std::string contentMd5;     // base64 (DeleteObjects needs it)
    };
    Response send(const Request &r) const;  // signs, sends, retries (network / 5xx)

  private:
    std::string objectKey(const std::string &key) const;  // prefix + "/" + key
    void putMultipart(const std::string &key, const std::string &path, std::uint64_t size);
    S3Options o_;
    std::string scheme_, host_, basePath_;
};

// AWS Signature V4 pieces (exposed for tests)
std::string sha256Hex(std::string_view data);
std::string hmacSha256(const std::string &key, std::string_view data);
std::string uriEncode(std::string_view s, bool keepSlash);
// the Authorization header for a request; `headers` are the signed ones (lower-case names, sorted),
// `date` like 20130524T000000Z
std::string signV4(const std::string &method, const std::string &canonicalUri, const std::string &query,
                   const std::vector<std::pair<std::string, std::string>> &headers, const std::string &payloadHash,
                   const std::string &date, const std::string &region, const std::string &accessKey, const std::string &secretKey);

}  // namespace imagepp::storage
