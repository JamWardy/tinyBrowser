#include "storage/storage.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>

namespace storage {

namespace {

// Chrome's kPerStorageAreaQuota.
constexpr size_t kQuota = 10 * 1024 * 1024;

// Chrome counts each UTF-16 code unit as 2 bytes.
size_t cost(const std::u16string& s) { return s.size() * 2; }

constexpr char kMagic[] = "tinybrowser local storage 1\n";

void write_string(std::ofstream& out, const std::u16string& s) {
    uint32_t n = static_cast<uint32_t>(s.size());
    out.write(reinterpret_cast<const char*>(&n), sizeof n);
    out.write(reinterpret_cast<const char*>(s.data()), static_cast<std::streamsize>(n * sizeof(char16_t)));
}

bool read_string(std::ifstream& in, std::u16string& s) {
    uint32_t n;
    if (!in.read(reinterpret_cast<char*>(&n), sizeof n) || n > kQuota) return false;
    s.resize(n);
    return static_cast<bool>(in.read(reinterpret_cast<char*>(s.data()), static_cast<std::streamsize>(n * sizeof(char16_t))));
}

std::filesystem::path directory() {
    const char* home = std::getenv("HOME");
    return std::filesystem::path(home ? home : ".") / "Library/Application Support/tinybrowser/Local Storage";
}

// "http://localhost:8080" is kept in http_localhost_8080.localstorage.
std::string file_name(const std::string& origin) {
    std::string name;
    for (size_t i = 0; i < origin.size(); i++) {
        if (origin.compare(i, 3, "://") == 0) {
            name += '_';
            i += 2;
        } else {
            name += origin[i] == ':' ? '_' : origin[i];
        }
    }
    return name + ".localstorage";
}

}  // namespace

Area::Area(std::optional<std::filesystem::path> file) : file_(std::move(file)) {
    if (file_) load();
}

std::optional<std::u16string> Area::key(size_t index) const {
    if (index >= items_.size()) return std::nullopt;
    return std::next(items_.begin(), static_cast<long>(index))->first;
}

std::optional<std::u16string> Area::get(const std::u16string& key) const {
    auto it = items_.find(key);
    if (it == items_.end()) return std::nullopt;
    return it->second;
}

std::vector<std::u16string> Area::keys() const {
    std::vector<std::u16string> out;
    for (const auto& [k, v] : items_) out.push_back(k);
    return out;
}

// As Chrome: the quota is checked only when the item grows.
bool Area::set(const std::u16string& key, const std::u16string& value) {
    auto it = items_.find(key);
    size_t old_size = it == items_.end() ? 0 : cost(key) + cost(it->second);
    size_t new_size = cost(key) + cost(value);
    size_t new_used = used_ - old_size + new_size;
    if (new_size > old_size && new_used > kQuota) return false;
    items_[key] = value;
    used_ = new_used;
    save();
    return true;
}

void Area::remove(const std::u16string& key) {
    auto it = items_.find(key);
    if (it == items_.end()) return;
    used_ -= cost(key) + cost(it->second);
    items_.erase(it);
    save();
}

void Area::clear() {
    items_.clear();
    used_ = 0;
    save();
}

void Area::load() {
    std::ifstream in(*file_, std::ios::binary);
    if (!in) return;
    std::string magic(sizeof kMagic - 1, '\0');
    if (!in.read(magic.data(), static_cast<std::streamsize>(magic.size())) || magic != kMagic) return;
    std::u16string key, value;
    while (read_string(in, key) && read_string(in, value)) {
        used_ += cost(key) + cost(value);
        items_[key] = value;
    }
}

// Written whole, to a temporary file renamed over the old one, so a
// crash never leaves half a file.
void Area::save() const {
    if (!file_) return;
    std::error_code error;
    std::filesystem::create_directories(file_->parent_path(), error);
    std::filesystem::path temporary = *file_;
    temporary += ".new";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out) {
            std::fprintf(stderr, "tinybrowser: can't save local storage to %s\n", file_->c_str());
            return;
        }
        out.write(kMagic, sizeof kMagic - 1);
        for (const auto& [k, v] : items_) {
            write_string(out, k);
            write_string(out, v);
        }
    }
    std::filesystem::rename(temporary, *file_, error);
}

Area& local_storage(const std::string& origin) {
    static auto* areas = new std::map<std::string, std::unique_ptr<Area>>;
    auto& area = (*areas)[origin];
    if (!area) area = std::make_unique<Area>(directory() / file_name(origin));
    return *area;
}

}  // namespace storage
