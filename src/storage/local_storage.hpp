#pragma once
// LocalStorage: objects are plain files under one root folder (key "a/b.jpg" -> <root>/a/b.jpg).
#include <filesystem>

#include "storage/storage.hpp"

namespace imagepp::storage {

class LocalStorage : public Storage {
  public:
    explicit LocalStorage(const std::string &root);  // creates the folder if needed

    std::string driver() const override { return "local"; }
    void put(const std::string &key, std::string_view bytes) override;
    std::optional<std::string> get(const std::string &key) const override;
    std::optional<ObjectInfo> stat(const std::string &key) const override;
    bool remove(const std::string &key) override;
    std::size_t removePrefix(const std::string &prefix) override;
    std::optional<std::string> localPath(const std::string &key) const override;
    void putFile(const std::string &key, const std::string &path) override;
    void healthCheck() const override;

    const std::filesystem::path &root() const { return root_; }

  private:
    std::filesystem::path pathFor(const std::string &key) const;  // validates the key
    std::filesystem::path root_;
};

}  // namespace imagepp::storage
