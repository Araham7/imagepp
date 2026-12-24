#include "storage/local_storage.hpp"

#include <express/crypto.hpp>

#include <chrono>
#include <fstream>
#include <sstream>

namespace imagepp::storage {

namespace fs = std::filesystem;

LocalStorage::LocalStorage(const std::string &root) {
    std::error_code ec;
    fs::create_directories(root, ec);
    if (ec) throw StorageError("cannot create storage folder '" + root + "': " + ec.message());
    root_ = fs::weakly_canonical(fs::absolute(root));
}

fs::path LocalStorage::pathFor(const std::string &key) const {
    validateKey(key);  // no "..", no leading '/', no dot segments: the path cannot leave root_
    return root_ / key;
}

void LocalStorage::put(const std::string &key, std::string_view bytes) {
    fs::path target = pathFor(key);
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    if (ec) throw StorageError("cannot create folder for '" + key + "': " + ec.message());

    // write to a hidden temp file next to the target, then rename: rename is atomic on the same filesystem
    fs::path tmp = target.parent_path() / ("." + target.filename().string() + ".tmp-" +
                                           express::crypto::randomBytes(6).toString("hex"));
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        out.flush();
        if (!out) {
            fs::remove(tmp, ec);
            throw StorageError("cannot write '" + key + "'");
        }
    }
    fs::rename(tmp, target, ec);
    if (ec) {
        std::error_code ignore;
        fs::remove(tmp, ignore);
        throw StorageError("cannot save '" + key + "': " + ec.message());
    }
}

void LocalStorage::putFile(const std::string &key, const std::string &path) {
    fs::path target = pathFor(key);
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    if (ec) throw StorageError("cannot create folder for '" + key + "': " + ec.message());
    fs::path tmp = target.parent_path() / ("." + target.filename().string() + ".tmp-" + express::crypto::randomBytes(6).toString("hex"));
    fs::copy_file(path, tmp, fs::copy_options::overwrite_existing, ec);
    if (!ec) fs::rename(tmp, target, ec);
    if (ec) {
        std::error_code ignore;
        fs::remove(tmp, ignore);
        throw StorageError("cannot save '" + key + "': " + ec.message());
    }
}

std::optional<std::string> LocalStorage::get(const std::string &key) const {
    fs::path p = pathFor(key);
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return std::nullopt;
    std::ifstream in(p, std::ios::binary);
    if (!in) throw StorageError("cannot read '" + key + "'");
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

std::optional<ObjectInfo> LocalStorage::stat(const std::string &key) const {
    fs::path p = pathFor(key);
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return std::nullopt;
    ObjectInfo info;
    info.key = key;
    info.size = fs::file_size(p, ec);
    auto ft = fs::last_write_time(p, ec);
    auto sys = std::chrono::time_point_cast<std::chrono::seconds>(ft - fs::file_time_type::clock::now() +
                                                                   std::chrono::system_clock::now());
    info.modifiedAt = sys.time_since_epoch().count();
    return info;
}

bool LocalStorage::remove(const std::string &key) {
    fs::path p = pathFor(key);
    std::error_code ec;
    bool removed = fs::remove(p, ec);
    if (ec) throw StorageError("cannot delete '" + key + "': " + ec.message());
    return removed;
}

std::size_t LocalStorage::removePrefix(const std::string &prefix) {
    fs::path dir = pathFor(prefix);  // same key rules: the folder can't be outside root_
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return 0;
    std::size_t files = 0;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        if (it->is_regular_file(ec)) files++;
    fs::remove_all(dir, ec);
    if (ec) throw StorageError("cannot delete '" + prefix + "/': " + ec.message());
    return files;
}

std::optional<std::string> LocalStorage::localPath(const std::string &key) const {
    fs::path p = pathFor(key);
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return std::nullopt;
    return p.string();
}

void LocalStorage::healthCheck() const {
    fs::path probe = root_ / ".healthcheck";
    {
        std::ofstream out(probe, std::ios::binary | std::ios::trunc);
        out << "ok";
        if (!out) throw StorageError("storage folder is not writable: " + root_.string());
    }
    std::error_code ec;
    fs::remove(probe, ec);
}

}  // namespace imagepp::storage
