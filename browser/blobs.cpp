#include "browser/blobs.h"

#include <algorithm>

namespace browser {

namespace {

std::string without_fragment(const net::Url& url) {
    net::Url u = url;
    u.fragment.reset();
    return u.serialise();
}

}  // namespace

void BlobRegistry::register_blob(pid_t owner, const std::string& uuid, const std::string& type,
                                 const std::vector<ipc::BlobItem>& items) {
    std::lock_guard lock(mutex_);
    if (blobs_.count(uuid)) throw ipc::BadMessage("a blob id used twice");
    std::string bytes;
    for (const ipc::BlobItem& item : items) {
        if (auto* b = std::get_if<ipc::BlobBytes>(&item)) {
            bytes += b->data;
            continue;
        }
        // A slice of a blob it holds, as Chrome's blob data elements can
        // be.
        const auto& range = std::get<ipc::BlobRange>(item);
        auto it = blobs_.find(range.uuid);
        if (it == blobs_.end() || it->second.owner != owner) throw ipc::BadMessage("a blob it doesn't hold");
        const std::string& from = *it->second.blob.bytes;
        if (range.offset > from.size() || range.length > from.size() - range.offset)
            throw ipc::BadMessage("a range past a blob's end");
        bytes.append(from, range.offset, range.length);
    }
    blobs_[uuid] = {{std::make_shared<const std::string>(std::move(bytes)), type}, owner};
}

void BlobRegistry::release_blob(pid_t owner, const std::string& uuid) {
    std::lock_guard lock(mutex_);
    auto it = blobs_.find(uuid);
    if (it == blobs_.end() || it->second.owner != owner) throw ipc::BadMessage("a blob it doesn't hold");
    blobs_.erase(it);
}

std::string BlobRegistry::read_blob(pid_t owner, const std::string& uuid) const {
    std::lock_guard lock(mutex_);
    auto it = blobs_.find(uuid);
    if (it == blobs_.end() || it->second.owner != owner) throw ipc::BadMessage("a blob it doesn't hold");
    return *it->second.blob.bytes;
}

void BlobRegistry::register_url(pid_t owner, const net::Url& url, const std::string& uuid, const std::string& origin) {
    std::lock_guard lock(mutex_);
    auto it = blobs_.find(uuid);
    if (it == blobs_.end() || it->second.owner != owner) throw ipc::BadMessage("a blob it doesn't hold");
    if (url.scheme != "blob" || net::serialise_origin(url) != origin) throw ipc::BadMessage("a blob URL of another origin");
    std::string key = without_fragment(url);
    if (urls_.count(key)) throw ipc::BadMessage("a blob URL made twice");
    urls_[key] = {it->second.blob, origin, owner};
}

// Revoking another partition's URL, or one that isn't there, does
// nothing (File API's revokeObjectURL).
void BlobRegistry::revoke_url(pid_t owner, const net::Url& url, const std::string& origin) {
    std::lock_guard lock(mutex_);
    auto it = urls_.find(without_fragment(url));
    if (it == urls_.end() || it->second.origin != origin || it->second.owner != owner) return;
    urls_.erase(it);
}

bool BlobRegistry::owns_body(pid_t owner, const net::Body& body) const {
    std::lock_guard lock(mutex_);
    return std::all_of(body.begin(), body.end(), [&](const net::BodyElement& e) {
        auto* b = std::get_if<net::BodyBlob>(&e);
        if (!b) return true;
        auto it = blobs_.find(b->uuid);
        return it != blobs_.end() && it->second.owner == owner;
    });
}

void BlobRegistry::document_gone(pid_t owner) {
    std::lock_guard lock(mutex_);
    std::erase_if(urls_, [&](const auto& e) { return e.second.owner == owner; });
}

void BlobRegistry::renderer_gone(pid_t owner) {
    document_gone(owner);
    std::lock_guard lock(mutex_);
    std::erase_if(blobs_, [&](const auto& e) { return e.second.owner == owner; });
}

std::optional<net::Blob> BlobRegistry::blob(const std::string& uuid) const {
    std::lock_guard lock(mutex_);
    auto it = blobs_.find(uuid);
    if (it == blobs_.end()) return std::nullopt;
    return it->second.blob;
}

std::optional<net::Blob> BlobRegistry::resolve_url(const net::Url& url, const std::optional<std::string>& origin) const {
    std::lock_guard lock(mutex_);
    auto entry = urls_.find(without_fragment(url));
    if (entry == urls_.end() || (origin && entry->second.origin != *origin)) return std::nullopt;
    return entry->second.blob;
}

}  // namespace browser
