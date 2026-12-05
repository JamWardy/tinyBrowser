#include "browser/browser.h"

#include <fstream>
#include <iterator>
#include <sys/stat.h>

#include "util/utf8.h"
#include "util/uuid.h"

#include <mach-o/dyld.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <climits>
#include <cstdio>
#include <map>
#include <memory>
#include <variant>

#include "browser/blobs.h"
#include "browser/network.h"
#include "browser/site.h"
#include "build/ipc/page.h"
#include "platform/platform.h"
#include "storage/storage.h"
#include "util/utf8.h"

extern char** environ;

namespace browser {

namespace {

// A renderer process, locked to a site from its start, or to none for
// error pages.
struct RendererProcess {
    pid_t pid;
    std::optional<std::string> site;
    std::shared_ptr<ipc::Channel> channel;
    ipc::RendererRemote remote;
    // Its font and image ids, and the browser's for each.
    std::map<paint::FontId, paint::FontId> fonts;
    std::map<int, int> web_fonts;  // the renderer's ids to the browser's
    std::map<paint::ImageId, paint::ImageId> images;

    void remove_images() {
        for (const auto& [mine, browsers] : images) platform::remove_image(browsers);
        images.clear();
    }
    ~RendererProcess() { remove_images(); }
};

// Starts this binary again as a renderer, with the other end of a socket
// as its fd 3. Null if it can't.
std::unique_ptr<RendererProcess> launch(std::optional<std::string> site, bool print_bytecode) {
    char path[PATH_MAX];
    uint32_t size = sizeof path;
    if (_NSGetExecutablePath(path, &size) != 0) return nullptr;
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) return nullptr;
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    // Only what's named here reaches the renderer: the terminal, and its
    // socket.
    for (int fd : {0, 1, 2}) posix_spawn_file_actions_addinherit_np(&actions, fd);
    posix_spawn_file_actions_adddup2(&actions, fds[1], 3);
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT);
    std::vector<char*> argv{path, const_cast<char*>("--type=renderer")};
    if (print_bytecode) argv.push_back(const_cast<char*>("--print-bytecode"));
    argv.push_back(nullptr);
    pid_t pid;
    int failed = posix_spawn(&pid, path, &actions, &attributes, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attributes);
    close(fds[1]);
    if (failed) {
        close(fds[0]);
        return nullptr;
    }
    auto channel = ipc::Channel::open(fds[0]);
    return std::unique_ptr<RendererProcess>(new RendererProcess{pid, std::move(site), channel, ipc::RendererRemote(channel), {}, {}, {}});
}

bool is_ascii_digit(char c) { return c >= '0' && c <= '9'; }

// Text typed in the URL box as a URL, as Chrome's url_fixer.cc fixes it
// up: trimmed, and with http:// when what's before the first ":" can't
// be a scheme.
std::optional<net::Url> fix_up(const std::string& typed) {
    size_t start = typed.find_first_not_of(" \t\n\r\f");
    if (start == std::string::npos) return std::nullopt;
    std::string text = typed.substr(start, typed.find_last_not_of(" \t\n\r\f") - start + 1);
    bool has_scheme = false;
    if (size_t colon = text.find(':'); colon != std::string::npos && colon > 0) {
        // "www.example.com:/" has a dot; "localhost:8080/a" has a port.
        size_t end = text.find_first_of("/?#", colon + 1);
        std::string after = text.substr(colon + 1, end == std::string::npos ? std::string::npos : end - colon - 1);
        bool port = !after.empty() && after.size() <= 5 && std::all_of(after.begin(), after.end(), is_ascii_digit) &&
                    std::stoi(after) <= 65535;
        has_scheme = text.substr(0, colon).find('.') == std::string::npos && !port;
    }
    return net::parse_url(util::utf8_decode(has_scheme ? text : "http://" + text));
}

class Browser : public platform::WindowClient, public ipc::RendererHost {
public:
    explicit Browser(bool print_bytecode) : print_bytecode_(print_bytecode) {}

    void open(net::Request request) { navigate(std::move(request), NewEntry{false}); }

    // ---- platform::WindowClient: the window ----

    void layout(double width, double height) override {
        if (width == width_ && height == height_) return;
        width_ = width;
        height_ = height;
        if (renderer_) renderer_->remote.Resize(width, height);
    }
    void display_options_changed() override {
        if (renderer_) renderer_->remote.ReducedMotion(platform::prefers_reduced_motion());
    }

    double height() const override { return page_height_; }
    const paint::DisplayList& display_list() const override { return frame_; }

    void mouse_down(double x, double y, int clicks, bool shift) override {
        if (renderer_) renderer_->remote.MouseDown(x, y, clicks, shift);
    }
    void mouse_dragged(double x, double y) override {
        if (renderer_) renderer_->remote.MouseDragged(x, y);
    }
    void mouse_up(double x, double y) override {
        if (renderer_) renderer_->remote.MouseUp(x, y);
    }
    void mouse_moved(double x, double y) override {
        if (renderer_) renderer_->remote.MouseMoved(x, y);
    }
    void mouse_exited() override {
        if (renderer_) renderer_->remote.MouseExited();
    }
    void drag_over(double x, double y, bool from_page, bool has_files, unsigned allowed) override {
        if (!renderer_) return;
        renderer_->remote.DragOver(x, y, from_page, has_files, allowed,
                                   [](uint32_t operation) { platform::set_drag_operation(operation); });
    }
    void drag_exited() override {
        if (renderer_) renderer_->remote.DragExited();
    }
    void drop(double x, double y, std::vector<std::string> paths) override {
        if (renderer_) renderer_->remote.Drop(x, y, read_files(paths), [](bool) {});
    }
    void drag_ended(unsigned operation) override {
        if (renderer_) renderer_->remote.DragSourceEnded(operation);
    }
    void wheel(double x, double y, double dy, std::function<void()> scroll_window) override {
        if (!renderer_) return scroll_window();
        renderer_->remote.Wheel(x, y, dy, [scroll_window](bool handled) {
            if (!handled) scroll_window();
        });
    }
    void key_event(bool down, const Key& key, std::function<void()> type) override {
        if (!renderer_) return;
        renderer_->remote.KeyEvent(down, key, [type](bool go) {
            if (go && type) type();
        });
    }
    void insert_text(const std::u32string& text) override {
        if (renderer_) renderer_->remote.InsertText(text);
    }
    void command(const std::string& name) override {
        if (renderer_) renderer_->remote.Command(name);
    }
    void scrolled(double y) override {
        if (renderer_) renderer_->remote.Scrolled(y);
    }

    void back() override { traverse(static_cast<long>(index_) - 1); }

    // The current entry again, as a new document, in a new renderer if
    // the last one crashed.
    void reload() override {
        if (entries_.empty()) return;
        if (!confirm_resubmission(entries_[index_].request)) return;
        navigate(entries_[index_].request, ExistingEntry{index_});
    }

    bool open_typed(const std::string& text) override {
        auto url = fix_up(text);
        if (!url) return false;
        net::Request request;
        request.url = *url;
        navigate(std::move(request), NewEntry{false});
        return true;
    }

    // ---- ipc::RendererHost: what the renderer asks for ----

    void Frame(std::vector<paint::Command> list, std::vector<ipc::WebFont> web_fonts, std::vector<ipc::Font> fonts,
               std::vector<ipc::Image> images, double height, bool new_document) override {
        take_resources(web_fonts, fonts, images, new_document);
        map_ids(list);
        frame_ = std::move(list);
        page_height_ = height;
        if (new_document) platform::page_changed();
        else platform::page_updated();
    }

    // A display list's new web fonts, fonts and images, made the
    // browser's own.
    void take_resources(std::vector<ipc::WebFont>& web_fonts, const std::vector<ipc::Font>& fonts,
                        std::vector<ipc::Image>& images, bool new_document) {
        for (ipc::WebFont& w : web_fonts) {
            if (renderer_->web_fonts.count(w.id)) throw ipc::BadMessage("a web font id sent twice");
            auto id = platform::add_web_font(std::move(w.data));
            if (!id) throw ipc::BadMessage("a web font CoreText can't read");
            renderer_->web_fonts[w.id] = *id;
        }
        for (const ipc::Font& f : fonts) {
            if (f.request.web_font) {
                auto it = renderer_->web_fonts.find(*f.request.web_font);
                if (it == renderer_->web_fonts.end()) throw ipc::BadMessage("a font from a web font it never sent");
                renderer_->fonts[f.id] =
                    platform::web_font_for(it->second, f.request.size, f.request.weight, f.request.features);
            } else {
                renderer_->fonts[f.id] = platform::font_for(f.request.families, f.request.size, f.request.weight,
                                                            f.request.italic, false, f.request.features);
            }
        }
        if (new_document) renderer_->remove_images();
        for (ipc::Image& image : images) {
            if (image.width <= 0 || image.height <= 0 ||
                image.pixels.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height) * 4)
                throw ipc::BadMessage("an image whose pixels don't fit its size");
            if (renderer_->images.count(image.id)) throw ipc::BadMessage("an image id sent twice");
            renderer_->images[image.id] = platform::add_image({image.width, image.height, std::move(image.pixels)});
        }
    }

    // The renderer's font and image ids in a display list, as the
    // browser's.
    void map_ids(std::vector<paint::Command>& list) {
        for (paint::Command& command : list) {
            if (auto* text = std::get_if<paint::DrawText>(&command)) {
                auto it = renderer_->fonts.find(text->font);
                if (it == renderer_->fonts.end()) throw ipc::BadMessage("a font it never sent");
                text->font = it->second;
            } else if (auto* image = std::get_if<paint::DrawImage>(&command)) {
                auto it = renderer_->images.find(image->image);
                if (it == renderer_->images.end()) throw ipc::BadMessage("an image it never sent");
                image->image = it->second;
            }
        }
    }

    // ---- Files and drags (HTML 4.10.5.1.18 and 6.11) ----

    // Files read here and registered as the renderer's blobs, as Chrome's
    // browser reads the files a page is given; a renderer never opens
    // files itself.
    std::vector<ipc::ChosenFile> read_files(const std::vector<std::string>& paths) {
        auto to_u16 = [](const std::string& utf8) {
            std::u16string out;
            for (char32_t c : util::utf8_decode(utf8)) {
                if (c < 0x10000) {
                    out += static_cast<char16_t>(c);
                } else {
                    out += static_cast<char16_t>(0xD800 + ((c - 0x10000) >> 10));
                    out += static_cast<char16_t>(0xDC00 + ((c - 0x10000) & 0x3FF));
                }
            }
            return out;
        };
        std::vector<ipc::ChosenFile> out;
        for (const std::string& path : paths) {
            std::ifstream in(path, std::ios::binary);
            if (!in) continue;
            std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            struct stat info {};
            double modified = stat(path.c_str(), &info) == 0
                                  ? info.st_mtimespec.tv_sec * 1000.0 + info.st_mtimespec.tv_nsec / 1e6
                                  : 0;
            std::string name = path.substr(path.rfind('/') + 1);
            std::string type = platform::mime_type_for(path);
            std::string uuid = util::random_uuid();
            uint64_t size = data.size();
            blobs_.register_blob(renderer_->pid, uuid, type, {ipc::BlobBytes{std::move(data)}});
            out.push_back({uuid, to_u16(name), to_u16(type), size, modified});
        }
        return out;
    }

    void ChooseFiles(bool multiple, std::vector<std::u16string> accept,
                     std::function<void(std::vector<ipc::ChosenFile>)> reply) override {
        pid_t pid = renderer_->pid;
        platform::choose_files(multiple, accept, [this, pid, reply](std::vector<std::string> paths) {
            if (!renderer_ || renderer_->pid != pid) return;
            reply(read_files(paths));
        });
    }

    void StartDrag(std::vector<paint::Command> image, std::vector<ipc::WebFont> web_fonts, std::vector<ipc::Font> fonts,
                   std::vector<ipc::Image> images, paint::Rect bounds, double x, double y, uint32_t allowed) override {
        take_resources(web_fonts, fonts, images, false);
        map_ids(image);
        platform::start_drag(image, bounds, x, y, allowed);
    }

    void SetTitle(std::string title) override { platform::set_title(title); }
    void SetCursor(css::MouseCursor cursor) override {
        if (cursor == css::MouseCursor::Auto) throw ipc::BadMessage("an auto cursor");
        platform::set_cursor(cursor);
    }
    void SetTooltip(std::u16string text) override { platform::set_tooltip(text); }
    void ScrollTo(double y) override { platform::scroll_to(y); }
    void ScrollIntoView(double top, double bottom) override { platform::scroll_into_view(top, bottom); }

    void Navigate(net::Request request, bool replace) override {
        check_origin(request.origin, true);
        navigate(std::move(request), NewEntry{replace});
    }

    void AddHistoryEntry(net::Url url, bool replace, std::function<void(int)> reply) override {
        if (!renderer_->site || site_for(url) != *renderer_->site) throw ipc::BadMessage("another site's URL");
        net::Request request;
        request.url = url;
        if (replace) {
            entries_[index_].request = request;
        } else {
            entries_.resize(index_ + 1);
            entries_.push_back({request, document_id_, next_state_++});
            index_ = entries_.size() - 1;
        }
        platform::set_url(url.serialise());
        reply(entries_[index_].state_id);
    }

    void HistoryGo(int delta) override { traverse(static_cast<long>(index_) + delta); }
    void HistoryLength(std::function<void(int)> reply) override { reply(static_cast<int>(entries_.size())); }

    void Fetch(net::Request request, std::function<void(ipc::FetchResult)> reply) override {
        check_origin(request.origin, false);
        if (request.body && !blobs_.owns_body(renderer_->pid, *request.body))
            throw ipc::BadMessage("a body naming a blob it doesn't hold");
        browser::fetch(std::move(request), blobs_, reply);
    }

    void RegisterBlob(std::string uuid, std::string type, std::vector<ipc::BlobItem> items) override {
        blobs_.register_blob(renderer_->pid, uuid, type, items);
    }
    void ReleaseBlob(std::string uuid) override { blobs_.release_blob(renderer_->pid, uuid); }
    void ReadBlob(std::string uuid, std::function<void(std::string)> reply) override {
        reply(blobs_.read_blob(renderer_->pid, uuid));
    }
    void RegisterBlobURL(net::Url url, std::string uuid) override {
        blobs_.register_url(renderer_->pid, url, uuid, origin_);
    }
    void RevokeBlobURL(net::Url url) override { blobs_.revoke_url(renderer_->pid, url, origin_); }

    void RunModalAlertDialog(std::string message, std::function<void()> reply) override {
        platform::alert(dialog_title(), message);
        reply();
    }
    void RunModalConfirmDialog(std::string message, std::function<void(bool)> reply) override {
        reply(platform::confirm(dialog_title(), message, "OK"));
    }

    void ClipboardText(std::function<void(std::u32string)> reply) override { reply(platform::clipboard_text()); }
    void SetClipboardText(std::u32string text) override { platform::set_clipboard_text(text); }

    void StorageGetAll(bool local, std::string origin, std::function<void(std::vector<ipc::StorageItem>)> reply) override {
        storage::Area& a = area(local, origin);
        std::vector<ipc::StorageItem> items;
        for (const std::u16string& key : a.keys()) items.push_back({key, *a.get(key)});
        reply(std::move(items));
    }
    // A renderer that went over the quota would have refused it already;
    // the area refuses it again here.
    void StoragePut(bool local, std::string origin, std::u16string key, std::u16string value) override {
        area(local, origin).set(key, value);
    }
    void StorageDelete(bool local, std::string origin, std::u16string key) override { area(local, origin).remove(key); }
    void StorageClear(bool local, std::string origin) override { area(local, origin).clear(); }

private:
    struct Entry {
        net::Request request;
        int document_id;  // entries made by pushState share their document's
        int state_id;     // the key to its state in the page's saved_states
    };
    // What a navigation does to history once it commits: a new entry, or
    // one already there, gone back or forward to or reloaded.
    struct NewEntry {
        bool replace;
    };
    struct ExistingEntry {
        size_t index;
    };
    using HistoryChange = std::variant<NewEntry, ExistingEntry>;

    // ---- Navigation ----

    // Fetches the page on the network thread; the latest navigation wins.
    void navigate(net::Request request, HistoryChange change) {
        int id = ++navigation_;
        browser::fetch(request, blobs_, [this, id, request, change](ipc::FetchResult result) {
            if (id == navigation_) commit(request, change, std::move(result));
        });
    }

    // The reply's entry, its renderer, and the document sent to it.
    void commit(const net::Request& request, const HistoryChange& change, ipc::FetchResult result) {
        if (auto* existing = std::get_if<ExistingEntry>(&change)) {
            index_ = existing->index;
        } else {
            Entry entry{request, next_document_++, next_state_++};
            if (std::get<NewEntry>(change).replace && !entries_.empty()) {
                entries_[index_] = entry;
            } else {
                if (!entries_.empty()) entries_.resize(index_ + 1);
                entries_.push_back(entry);
                index_ = entries_.size() - 1;
            }
        }
        document_id_ = entries_[index_].document_id;
        auto* response = std::get_if<net::Response>(&result);
        std::optional<std::string> site;
        if (response) site = site_for(response->url);
        if (!renderer_ || renderer_->site != site) switch_renderer(site);
        else blobs_.document_gone(renderer_->pid);
        if (!renderer_) return;
        if (response) {
            origin_ = net::serialise_origin(response->url);
            platform::set_url(response->url.serialise());
            renderer_->remote.CommitNavigation(response->url, response->header("Content-Type"),
                                               response->body);
        } else {
            origin_ = net::serialise_origin(request.url);
            platform::set_url(request.url.serialise());
            auto* cors = std::get_if<ipc::CorsError>(&result);
            renderer_->remote.CommitFailedNavigation(request.url,
                                                     cors ? cors->message : std::get<ipc::NetworkError>(result).message);
        }
    }

    // Going back or forward: within the document, the renderer moves to
    // the entry; otherwise it's a navigation.
    void traverse(long target) {
        if (target < 0 || target >= static_cast<long>(entries_.size())) return;
        const Entry& entry = entries_[target];
        if (entry.document_id == document_id_ && renderer_ && !crashed_) {
            index_ = target;
            platform::set_url(entry.request.url.serialise());
            renderer_->remote.TraverseSameDocument(entry.request.url, entry.state_id);
            return;
        }
        if (!confirm_resubmission(entry.request)) return;
        navigate(entry.request, ExistingEntry{static_cast<size_t>(target)});
    }

    static bool confirm_resubmission(const net::Request& request) {
        return request.method != "POST" ||
               platform::confirm("Confirm Form Resubmission",
                                 "The page you're going back to used information you entered. Going back to it will "
                                 "send that information again.",
                                 "Continue");
    }

    // ---- Renderers ----

    // A new renderer locked to the site; the old one exits when its
    // channel closes.
    void switch_renderer(std::optional<std::string> site) {
        if (renderer_) {
            blobs_.renderer_gone(renderer_->pid);
            renderer_->channel->set_closed_handler(nullptr);
            renderer_->channel->close();
        }
        renderer_ = launch(site, print_bytecode_);
        crashed_ = false;
        if (!renderer_) {
            show_crash_page();
            return;
        }
        renderer_->channel->set_closed_handler([this, pid = renderer_->pid](bool bad_message) {
            if (bad_message) {
                std::fprintf(stderr, "tinybrowser: a renderer sent a bad message, so it was ended\n");
                kill(pid, SIGKILL);
            }
            show_crash_page();
        });
        ipc::bind(*renderer_->channel, *this);
        renderer_->remote.Resize(width_, height_);
        renderer_->remote.ReducedMotion(platform::prefers_reduced_motion());
        auto [locale, zone] = platform::system_locale_and_time_zone();
        renderer_->remote.SetLocale(locale, zone);
    }

    // A renderer's request must be from its own site. A navigation may
    // also come from a page with no origin of its own ("null").
    void check_origin(const std::optional<std::string>& origin, bool navigation) {
        if (!origin) throw ipc::BadMessage("a request with no origin");
        if (navigation && *origin == "null") return;
        auto url = net::parse_url(util::utf8_decode(*origin));
        if (!url || !renderer_->site || site_for(*url) != *renderer_->site) throw ipc::BadMessage("another site's request");
    }

    storage::Area& area(bool local, const std::string& origin) {
        auto url = net::parse_url(util::utf8_decode(origin));
        if (!url || net::serialise_origin(*url) != origin || !renderer_->site || site_for(*url) != *renderer_->site)
            throw ipc::BadMessage("another site's storage");
        if (local) return storage::local_storage(origin);
        return session_storage_.try_emplace(origin).first->second;
    }

    // As Chrome titles a page's dialogs: "localhost:8080 says".
    std::string dialog_title() const {
        size_t scheme = origin_.find("://");
        if (origin_ == "null" || scheme == std::string::npos) return "This page says";
        return origin_.substr(scheme + 3) + " says";
    }

    // Drawn by the browser itself, as there's no renderer to draw it.
    void show_crash_page() {
        crashed_ = true;
        if (renderer_) blobs_.renderer_gone(renderer_->pid);
        // The channel's own handler is running; the process goes after it.
        auto* dead = renderer_.release();
        dispatch_async(dispatch_get_main_queue(), ^{
          delete dead;
        });
        paint::FontId title = platform::font_for({{U"system-ui", true}}, 24, 700, false);
        paint::FontId text = platform::font_for({{U"system-ui", true}}, 14, 400, false);
        css::Rgba grey{0x5F, 0x63, 0x68, 1};
        frame_ = {paint::DrawText{48, 96, U"This page crashed", title, css::Rgba{0x20, 0x21, 0x24, 1}},
                  paint::DrawText{48, 128, U"Reload with ⌘R.", text, grey}};
        page_height_ = 0;
        platform::page_changed();
    }

    bool print_bytecode_;
    BlobRegistry blobs_;
    std::unique_ptr<RendererProcess> renderer_;
    bool crashed_ = false;
    std::vector<Entry> entries_;
    size_t index_ = 0;
    int document_id_ = 0, next_document_ = 1, next_state_ = 1;
    int navigation_ = 0;  // the latest navigation asked for
    std::string origin_;  // the current document's
    paint::DisplayList frame_;
    double page_height_ = 0;
    double width_ = 0, height_ = 0;
    // The window's sessionStorage areas, by origin, kept while it's open.
    std::map<std::string, storage::Area> session_storage_;
};

}  // namespace

void run(net::Request request, bool print_bytecode) {
    // Renderers that exit are reaped at once.
    signal(SIGCHLD, SIG_IGN);
    static Browser browser(print_bytecode);
    browser.open(std::move(request));
    platform::run(browser);
}

}  // namespace browser
