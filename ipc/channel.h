#pragma once

// One end of a socket between the browser and a renderer, carrying the
// messages ipc/page.mojom declares. Everything runs on the main queue.

#include <dispatch/dispatch.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace ipc {

// A message that can't be decoded, or asks for what its sender mayn't
// have.
struct BadMessage : std::runtime_error {
    using std::runtime_error::runtime_error;
};

class Writer {
public:
    void bytes(const void* data, size_t size) {
        auto p = static_cast<const char*>(data);
        out.insert(out.end(), p, p + size);
    }
    std::string out;
};

class Reader {
public:
    explicit Reader(std::string data) : data_(std::move(data)) {}
    void bytes(void* to, size_t size) {
        if (size > data_.size() - at_) throw BadMessage("message too short");
        std::memcpy(to, data_.data() + at_, size);
        at_ += size;
    }
    size_t left() const { return data_.size() - at_; }

private:
    std::string data_;
    size_t at_ = 0;
};

// ---- Encoding ----

// How a type is written and read: specialised here for the basic types,
// and by ipc/generate.py for the ones page.mojom declares.
template <typename T, typename = void>
struct Codec;

template <typename T>
void write(Writer& w, const T& v) {
    Codec<T>::write(w, v);
}
template <typename T>
void read(Reader& r, T& v) {
    Codec<T>::read(r, v);
}

template <typename T>
struct Codec<T, std::enable_if_t<std::is_arithmetic_v<T>>> {
    static void write(Writer& w, T v) { w.bytes(&v, sizeof v); }
    static void read(Reader& r, T& v) { r.bytes(&v, sizeof v); }
};

template <typename Char>
struct Codec<std::basic_string<Char>> {
    static void write(Writer& w, const std::basic_string<Char>& s) {
        ipc::write(w, static_cast<uint32_t>(s.size()));
        w.bytes(s.data(), s.size() * sizeof(Char));
    }
    static void read(Reader& r, std::basic_string<Char>& s) {
        uint32_t n;
        ipc::read(r, n);
        if (n > r.left() / sizeof(Char)) throw BadMessage("string too long");
        s.resize(n);
        r.bytes(s.data(), n * sizeof(Char));
    }
};

template <typename T>
struct Codec<std::vector<T>> {
    static void write(Writer& w, const std::vector<T>& v) {
        ipc::write(w, static_cast<uint32_t>(v.size()));
        for (const T& item : v) ipc::write(w, item);
    }
    static void read(Reader& r, std::vector<T>& v) {
        uint32_t n;
        ipc::read(r, n);
        if (n > r.left()) throw BadMessage("array too long");
        v.resize(n);
        for (T& item : v) ipc::read(r, item);
    }
};

template <typename T, size_t N>
struct Codec<std::array<T, N>> {
    static void write(Writer& w, const std::array<T, N>& a) {
        for (const T& item : a) ipc::write(w, item);
    }
    static void read(Reader& r, std::array<T, N>& a) {
        for (T& item : a) ipc::read(r, item);
    }
};

template <typename T>
struct Codec<std::optional<T>> {
    static void write(Writer& w, const std::optional<T>& v) {
        ipc::write(w, v.has_value());
        if (v) ipc::write(w, *v);
    }
    static void read(Reader& r, std::optional<T>& v) {
        bool has;
        ipc::read(r, has);
        if (!has) {
            v.reset();
            return;
        }
        v.emplace();
        ipc::read(r, *v);
    }
};

// A variant: its alternative's index, then the alternative.
template <typename... Ts>
struct Codec<std::variant<Ts...>> {
    using V = std::variant<Ts...>;
    static void write(Writer& w, const V& v) {
        ipc::write(w, static_cast<uint32_t>(v.index()));
        std::visit([&](const auto& item) { ipc::write(w, item); }, v);
    }
    template <size_t I = 0>
    static void read_alternative(Reader& r, V& v, uint32_t index) {
        if constexpr (I < sizeof...(Ts)) {
            if (index == I) {
                ipc::read(r, v.template emplace<I>());
                return;
            }
            read_alternative<I + 1>(r, v, index);
        } else {
            throw BadMessage("no such alternative");
        }
    }
    static void read(Reader& r, V& v) {
        uint32_t index;
        ipc::read(r, index);
        read_alternative(r, v, index);
    }
};

// An enum: its value, which must be one of the count it has.
template <typename E, uint32_t Count>
struct EnumCodec {
    static void write(Writer& w, E v) { ipc::write(w, static_cast<uint32_t>(v)); }
    static void read(Reader& r, E& v) {
        uint32_t n;
        ipc::read(r, n);
        if (n >= Count) throw BadMessage("no such enum value");
        v = static_cast<E>(n);
    }
};

// ---- The channel ----

class Channel : public std::enable_shared_from_this<Channel> {
public:
    // A call to this end: its method, the id to reply with (0 for none),
    // and its arguments.
    using CallHandler = std::function<void(uint32_t method, uint32_t id, Reader& args)>;

    // Takes the socket; it's closed when the channel is.
    static std::shared_ptr<Channel> open(int fd);
    ~Channel();

    void set_call_handler(CallHandler handler) { on_call_ = std::move(handler); }
    // The other end closed, or a message it sent was bad.
    void set_closed_handler(std::function<void(bool bad_message)> handler) { on_closed_ = std::move(handler); }

    void call(uint32_t method, const Writer& args);
    void call(uint32_t method, const Writer& args, std::function<void(Reader&)> on_reply);
    // Waits for the reply; what else arrives meanwhile waits until the
    // call returns.
    Reader call_sync(uint32_t method, const Writer& args);
    void reply(uint32_t id, const Writer& results);

    // Ends the channel: no more messages either way.
    void close(bool bad_message = false);
    bool is_open() const { return fd_ >= 0; }

private:
    explicit Channel(int fd);
    enum class Kind : uint8_t { Call, Reply };
    struct Message {
        Kind kind;
        uint32_t method, id;
        std::string args;
    };

    void send(Kind kind, uint32_t method, uint32_t id, const std::string& args);
    // Writes what it can of the queue without blocking.
    void flush();
    // Reads what has arrived without blocking; false at the end.
    bool fill();
    // Takes whole messages from what was read.
    void parse();
    void handle_messages();
    void handle(Message& m);
    void watch_writable(bool on);

    int fd_;
    dispatch_source_t read_source_ = nullptr, write_source_ = nullptr;
    bool writing_watched_ = false;
    std::string in_, out_;
    std::deque<Message> received_;
    uint32_t next_id_ = 1;
    std::map<uint32_t, std::function<void(Reader&)>> pending_;
    int sync_depth_ = 0;
    bool handling_ = false;
    CallHandler on_call_;
    std::function<void(bool)> on_closed_;
};

}  // namespace ipc
