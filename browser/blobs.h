#pragma once

// The blobs renderers make, and the blob URL store, kept in the browser
// process as Chrome's BlobRegistry and BlobUrlRegistry keep them: a
// renderer holds only each blob's id. Main fetch reads them on the
// network thread; everything else changes them on the main queue.

#include <map>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <vector>

#include "build/ipc/page.h"
#include "net/fetch.h"

namespace browser {

class BlobRegistry : public net::BlobStore {
public:
    // Each call names the renderer it's for; a blob or URL it doesn't
    // own, or an id it has used already, is a bad message.
    void register_blob(pid_t owner, const std::string& uuid, const std::string& type,
                       const std::vector<ipc::BlobItem>& items);
    void release_blob(pid_t owner, const std::string& uuid);
    std::string read_blob(pid_t owner, const std::string& uuid) const;
    void register_url(pid_t owner, const net::Url& url, const std::string& uuid, const std::string& origin);
    void revoke_url(pid_t owner, const net::Url& url, const std::string& origin);
    // Whether a request's body names only the renderer's blobs.
    bool owns_body(pid_t owner, const net::Body& body) const;
    // The document's blob URLs go when it does (File API 8.4's unloading
    // cleanup steps); a renderer's blobs go when it exits.
    void document_gone(pid_t owner);
    void renderer_gone(pid_t owner);

    std::optional<net::Blob> blob(const std::string& uuid) const override;
    std::optional<net::Blob> resolve_url(const net::Url& url, const std::optional<std::string>& origin) const override;

private:
    struct Entry {
        net::Blob blob;
        pid_t owner;
    };
    // A URL entry keeps its blob's bytes after the renderer releases the
    // blob, until it's revoked.
    struct UrlEntry {
        net::Blob blob;
        std::string origin;
        pid_t owner;
    };
    mutable std::mutex mutex_;
    std::map<std::string, Entry> blobs_;
    // Keyed by the URL without its fragment.
    std::map<std::string, UrlEntry> urls_;
};

}  // namespace browser
