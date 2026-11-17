#pragma once

// Web Storage's storage areas: an origin's keys and values, with
// Chrome's quota, and localStorage's kept on disk.

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace storage {

class Area {
public:
    // A file to load from and save to, or none for one kept in memory.
    explicit Area(std::optional<std::filesystem::path> file = std::nullopt);

    size_t size() const { return items_.size(); }
    std::optional<std::u16string> key(size_t index) const;
    std::optional<std::u16string> get(const std::u16string& key) const;
    std::vector<std::u16string> keys() const;
    // False, and nothing changed, if it would go over the quota.
    bool set(const std::u16string& key, const std::u16string& value);
    void remove(const std::u16string& key);
    void clear();

private:
    void load();
    void save() const;

    // Kept in key order, which is the order key() gives.
    std::map<std::u16string, std::u16string> items_;
    size_t used_ = 0;  // bytes, as Chrome counts them
    std::optional<std::filesystem::path> file_;
};

// An origin's localStorage, shared by all its pages and loaded from
// disk the first time it's asked for.
Area& local_storage(const std::string& origin);

}  // namespace storage
