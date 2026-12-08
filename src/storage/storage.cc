#include "storage/storage.hpp"

#include "config/config.hpp"
#include "storage/local_storage.hpp"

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
    throw StorageError("unknown storage driver '" + c.storageDriver + "'");
}

}  // namespace imagepp::storage
