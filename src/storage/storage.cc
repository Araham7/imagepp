#include <fstream>
#include <sstream>
#include <filesystem>
#include "storage/storage.hpp"

#include "config/config.hpp"
#include "storage/local_storage.hpp"
#include "storage/s3_storage.hpp"

namespace imagepp::storage {

void validateKey(const std::string &key) {
    if (key.empty()) throw InvalidKeyError("storage key is empty");
    if (key.size() > 512) throw InvalidKeyError("storage key is longer than 512 characters");
    if (key.front() == '/' || key.back() == '/') throw InvalidKeyError("storage key must not start or end with '/'");

    size_t start = 0;
    while (start <= key.size()) {
        size_t end = key.find('/', start);
        if (end == std::string::npos) end = key.size();
        std::string_view seg(key.data() + start, end - start);
        if (seg.empty()) throw InvalidKeyError("storage key must not contain '//'");
        if (seg.front() == '.') throw InvalidKeyError("storage key segments must not start with '.'");
        for (char ch : seg) {
            bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' ||
                      ch == '_' || ch == '-';
            if (!ok) throw InvalidKeyError("storage key has an invalid character");
        }
        start = end + 1;
    }
}

std::shared_ptr<Storage> make(const config::Config &c) {
    if (c.storageDriver == "local") return std::make_shared<LocalStorage>(c.storageRoot);
    if (c.storageDriver == "s3") {
        S3Options o;
        o.endpoint = c.s3Endpoint;
        o.region = c.s3Region;
        o.bucket = c.s3Bucket;
        o.accessKey = c.s3AccessKey;
        o.secretKey = c.s3SecretKey;
        o.prefix = c.s3Prefix;
        o.pathStyle = c.s3PathStyle;
        return std::make_shared<S3Storage>(o);
    }
    throw StorageError("unknown storage driver '" + c.storageDriver + "'");
}

}  // namespace imagepp::storage

namespace imagepp::storage {

void Storage::putFile(const std::string &key, const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw StorageError("cannot read '" + path + "'");
    std::ostringstream ss;
    ss << in.rdbuf();
    put(key, ss.str());
}

bool Storage::getToFile(const std::string &key, const std::string &path) const {
    if (auto p = localPath(key)) {
        std::error_code ec;
        std::filesystem::copy_file(*p, path, std::filesystem::copy_options::overwrite_existing, ec);
        if (!ec) return true;
    }
    auto bytes = get(key);
    if (!bytes) return false;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes->data(), static_cast<std::streamsize>(bytes->size()));
    if (!out) throw StorageError("cannot write '" + path + "'");
    return true;
}

std::optional<std::string> Storage::getRange(const std::string &key, std::uint64_t offset, std::uint64_t length) const {
    if (auto p = localPath(key)) {
        std::ifstream in(*p, std::ios::binary);
        if (!in) return std::nullopt;
        in.seekg(0, std::ios::end);
        auto size = static_cast<std::uint64_t>(in.tellg());
        if (offset >= size) return std::nullopt;
        length = std::min(length, size - offset);
        std::string out(length, '\0');
        in.seekg(static_cast<std::streamoff>(offset));
        in.read(out.data(), static_cast<std::streamsize>(length));
        out.resize(static_cast<std::size_t>(in.gcount()));
        return out;
    }
    auto bytes = get(key);
    if (!bytes || offset >= bytes->size()) return std::nullopt;
    return bytes->substr(static_cast<std::size_t>(offset), static_cast<std::size_t>(length));
}

}  // namespace imagepp::storage
