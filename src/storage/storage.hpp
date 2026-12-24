#pragma once
/* Storage: where imagepp keeps the bytes. Everything else talks only to this interface, so the
   local disk can be swapped for S3 / MinIO later (Stage 7) without touching routes.

     auto store = storage::make(config::get());
     store->put("originals/u42/avatar.jpg", bytes);
     auto data = store->get("originals/u42/avatar.jpg");   // std::nullopt if missing

   Keys look like relative paths: letters, digits, '.', '_', '-' and '/' between segments.
   No "..", no leading/trailing '/', no segment starting with '.', at most 512 characters.
   A bad key throws InvalidKeyError (mapped to HTTP 400).

   The methods block (disk / network). Inside a handler, run them with express::offload():
     auto data = co_await express::offload([store, key] { return store->get(key); });            */

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace imagepp::config {
struct Config;
}

namespace imagepp::storage {

class StorageError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

class InvalidKeyError : public StorageError {
  public:
    using StorageError::StorageError;
};

struct ObjectInfo {
    std::string key;
    std::uint64_t size = 0;
    std::int64_t modifiedAt = 0;  // unix seconds
};

class Storage {
  public:
    virtual ~Storage() = default;

    virtual std::string driver() const = 0;  // "local", "s3", ...

    // write (replaces an existing object atomically: readers see the old or the new file, never half)
    virtual void put(const std::string &key, std::string_view bytes) = 0;
    virtual std::optional<std::string> get(const std::string &key) const = 0;
    virtual std::optional<ObjectInfo> stat(const std::string &key) const = 0;
    virtual bool remove(const std::string &key) = 0;  // false if it did not exist
    // delete every object whose key starts with `prefix` + "/" (a "folder"); returns how many went
    virtual std::size_t removePrefix(const std::string &prefix) = 0;

    // Stage 11: big objects (videos) without holding them in memory. Defaults go through put / get;
    // drivers override them to stream. putFile leaves `path` in place.
    virtual void putFile(const std::string &key, const std::string &path);
    virtual bool getToFile(const std::string &key, const std::string &path) const;  // false if missing
    // `length` bytes from `offset` (range requests); nullopt if missing or out of range
    virtual std::optional<std::string> getRange(const std::string &key, std::uint64_t offset, std::uint64_t length) const;

    // a file path on this machine for the object, if the driver has one (lets routes use sendFile)
    virtual std::optional<std::string> localPath(const std::string &) const { return std::nullopt; }

    // throws StorageError if the storage cannot be written right now (used by /health and at startup)
    virtual void healthCheck() const = 0;
};

// throws InvalidKeyError when `key` breaks the rules above
void validateKey(const std::string &key);

// the driver chosen by STORAGE_DRIVER
std::shared_ptr<Storage> make(const config::Config &c);

}  // namespace imagepp::storage
