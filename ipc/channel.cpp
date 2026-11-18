#include "ipc/channel.h"

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <cerrno>

namespace ipc {

namespace {

// Each message's header: the length of what follows it, its kind, its
// method and its id.
constexpr size_t kHeader = 4 + 1 + 4 + 4;
constexpr uint32_t kMaxMessage = 256 * 1024 * 1024;

}  // namespace

std::shared_ptr<Channel> Channel::open(int fd) {
    std::shared_ptr<Channel> channel(new Channel(fd));
    std::weak_ptr<Channel> weak = channel;
    channel->read_source_ = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, fd, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(channel->read_source_, ^{
      std::shared_ptr<Channel> self = weak.lock();
      if (!self || !self->is_open()) return;
      bool open = self->fill();
      self->parse();
      self->handle_messages();
      if (!open) self->close();
    });
    dispatch_resume(channel->read_source_);
    channel->write_source_ = dispatch_source_create(DISPATCH_SOURCE_TYPE_WRITE, fd, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(channel->write_source_, ^{
      if (std::shared_ptr<Channel> self = weak.lock(); self && self->is_open()) self->flush();
    });
    return channel;
}

Channel::Channel(int fd) : fd_(fd) { fcntl(fd_, F_SETFL, fcntl(fd_, F_GETFL) | O_NONBLOCK); }

Channel::~Channel() {
    on_closed_ = nullptr;
    close();
}

void Channel::close(bool bad_message) {
    if (fd_ < 0) return;
    // The fd is closed once both sources have let go of it.
    int fd = fd_;
    auto left = std::make_shared<int>(2);
    dispatch_block_t release = ^{
      if (--*left == 0) ::close(fd);
    };
    dispatch_source_set_cancel_handler(read_source_, release);
    dispatch_source_set_cancel_handler(write_source_, release);
    // A suspended source can't be cancelled until it's resumed.
    if (!writing_watched_) dispatch_resume(write_source_);
    dispatch_source_cancel(read_source_);
    dispatch_source_cancel(write_source_);
    fd_ = -1;
    received_.clear();
    pending_.clear();
    if (auto handler = std::move(on_closed_)) handler(bad_message);
}

void Channel::call(uint32_t method, const Writer& args) { send(Kind::Call, method, 0, args.out); }

void Channel::call(uint32_t method, const Writer& args, std::function<void(Reader&)> on_reply) {
    uint32_t id = next_id_++;
    pending_[id] = std::move(on_reply);
    send(Kind::Call, method, id, args.out);
}

Reader Channel::call_sync(uint32_t method, const Writer& args) {
    uint32_t id = next_id_++;
    send(Kind::Call, method, id, args.out);
    sync_depth_++;
    for (bool open = true; fd_ >= 0;) {
        for (auto it = received_.begin(); it != received_.end(); ++it) {
            if (it->kind == Kind::Reply && it->id == id) {
                Reader reply(std::move(it->args));
                received_.erase(it);
                sync_depth_--;
                // What arrived meanwhile is handled once this call's
                // caller is done.
                if (!received_.empty()) {
                    std::weak_ptr<Channel> weak = weak_from_this();
                    dispatch_async(dispatch_get_main_queue(), ^{
                      if (auto self = weak.lock()) self->handle_messages();
                    });
                }
                return reply;
            }
        }
        if (!open) break;
        pollfd p{fd_, static_cast<short>(POLLIN | (out_.empty() ? 0 : POLLOUT)), 0};
        if (poll(&p, 1, -1) < 0 && errno != EINTR) break;
        if (p.revents & POLLOUT) flush();
        if (p.revents & (POLLIN | POLLHUP)) {
            open = fill();
            parse();
        }
    }
    sync_depth_--;
    close();
    // The browser went away mid-call: there's nothing to go back to.
    throw BadMessage("channel closed during a sync call");
}

void Channel::reply(uint32_t id, const Writer& results) {
    if (id) send(Kind::Reply, 0, id, results.out);
}

void Channel::send(Kind kind, uint32_t method, uint32_t id, const std::string& args) {
    if (fd_ < 0) return;
    uint32_t length = static_cast<uint32_t>(args.size() + kHeader - 4);
    out_.append(reinterpret_cast<const char*>(&length), 4);
    out_.push_back(static_cast<char>(kind));
    out_.append(reinterpret_cast<const char*>(&method), 4);
    out_.append(reinterpret_cast<const char*>(&id), 4);
    out_ += args;
    flush();
}

void Channel::flush() {
    while (fd_ >= 0 && !out_.empty()) {
        ssize_t n = ::write(fd_, out_.data(), out_.size());
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN) break;
            return;  // the read side sees the end
        }
        out_.erase(0, static_cast<size_t>(n));
    }
    watch_writable(fd_ >= 0 && !out_.empty());
}

void Channel::watch_writable(bool on) {
    if (on == writing_watched_) return;
    writing_watched_ = on;
    if (on) dispatch_resume(write_source_);
    else dispatch_suspend(write_source_);
}

bool Channel::fill() {
    char buffer[65536];
    for (;;) {
        ssize_t n = ::read(fd_, buffer, sizeof buffer);
        if (n > 0) {
            in_.append(buffer, static_cast<size_t>(n));
            continue;
        }
        if (n == 0) return false;
        if (errno == EINTR) continue;
        return errno == EAGAIN;
    }
}

void Channel::parse() {
    size_t at = 0;
    while (in_.size() - at >= kHeader) {
        uint32_t length;
        std::memcpy(&length, in_.data() + at, 4);
        if (length < kHeader - 4 || length > kMaxMessage) {
            close(true);
            return;
        }
        if (in_.size() - at - 4 < length) break;
        Message m;
        m.kind = static_cast<Kind>(in_[at + 4]);
        std::memcpy(&m.method, in_.data() + at + 5, 4);
        std::memcpy(&m.id, in_.data() + at + 9, 4);
        m.args = in_.substr(at + kHeader, length - (kHeader - 4));
        received_.push_back(std::move(m));
        at += 4 + length;
    }
    in_.erase(0, at);
}

// In order, one at a time: a call made while handling one doesn't start
// the next.
void Channel::handle_messages() {
    if (handling_ || sync_depth_) return;
    std::shared_ptr<Channel> self = shared_from_this();
    handling_ = true;
    while (fd_ >= 0 && !received_.empty() && !sync_depth_) {
        Message m = std::move(received_.front());
        received_.pop_front();
        try {
            handle(m);
        } catch (const BadMessage&) {
            close(true);
        }
    }
    handling_ = false;
}

void Channel::handle(Message& m) {
    Reader args(std::move(m.args));
    if (m.kind == Kind::Reply) {
        auto it = pending_.find(m.id);
        if (it == pending_.end()) throw BadMessage("a reply to nothing");
        auto on_reply = std::move(it->second);
        pending_.erase(it);
        on_reply(args);
    } else if (m.kind == Kind::Call && on_call_) {
        on_call_(m.method, m.id, args);
    } else {
        throw BadMessage("no such kind of message");
    }
}

}  // namespace ipc
