#include "js/value.h"

#include <algorithm>
#include <unordered_set>

namespace js {

void Tracer::mark(Cell* cell) {
    if (!cell || cell->marked) return;
    cell->marked = true;
    pending.push_back(cell);
}

void Tracer::mark(const Value& value) { mark(value.cell()); }

Heap& heap() {
    static Heap* h = new Heap;
    return *h;
}

int Heap::add_roots(RootTracer tracer) {
    int id = next_root_++;
    roots_.push_back({id, std::move(tracer)});
    return id;
}

void Heap::remove_roots(int id) {
    std::erase_if(roots_, [id](const auto& r) { return r.first == id; });
}

void Heap::collect() {
    live_.clear();
    for (Cell* c : cells_) live_.insert(reinterpret_cast<uintptr_t>(c));
    Tracer tracer;
    for (auto& [id, root] : roots_) root(tracer);
    trace_value_lists(tracer);
    trace_frames(tracer);
    trace_bytecode_arrays(tracer);
    while (!tracer.pending.empty()) {
        Cell* c = tracer.pending.back();
        tracer.pending.pop_back();
        c->trace(tracer);
    }
    // Every finaliser runs before anything is freed, so a finaliser
    // never finds a cell already gone.
    for (Cell* c : cells_)
        if (!c->marked) c->finalise();
    std::vector<Cell*> kept;
    kept.reserve(cells_.size());
    for (Cell* c : cells_) {
        if (c->marked) {
            c->marked = false;
            kept.push_back(c);
        } else {
            delete c;
        }
    }
    cells_ = std::move(kept);
    live_.clear();
    allocated_ = 0;
    threshold_ = std::max<size_t>(100000, cells_.size());
}

String* make_string(std::u16string text) { return heap().make<String>(std::move(text)); }
String* make_string(std::u16string_view text) { return heap().make<String>(std::u16string(text)); }
String* make_string(const char16_t* text) { return heap().make<String>(std::u16string(text)); }
String* make_string(const char* ascii) {
    std::u16string s;
    for (const char* p = ascii; *p; p++) s += static_cast<char16_t>(static_cast<unsigned char>(*p));
    return heap().make<String>(std::move(s));
}

// Every live ValueList. Only one thread runs at a time, so no lock.
namespace {
std::unordered_set<ValueList*>& value_lists() {
    static auto* lists = new std::unordered_set<ValueList*>;
    return *lists;
}
}  // namespace

ValueList::ValueList() { value_lists().insert(this); }
ValueList::ValueList(std::initializer_list<Value> values) : std::vector<Value>(values) { value_lists().insert(this); }
ValueList::ValueList(const ValueList& other) : std::vector<Value>(other) { value_lists().insert(this); }
ValueList::~ValueList() { value_lists().erase(this); }
void ValueList::register_self() { value_lists().insert(this); }

void trace_value_lists(Tracer& tracer) {
    for (ValueList* list : value_lists())
        for (const Value& v : *list) tracer.mark(v);
}

PropertyKey::PropertyKey(uint32_t index) {
    std::string s = std::to_string(index);
    string.assign(s.begin(), s.end());
}

std::optional<uint32_t> PropertyKey::array_index() const {
    if (symbol || string.empty() || string.size() > 10) return std::nullopt;
    if (string.size() > 1 && string[0] == '0') return std::nullopt;
    uint64_t v = 0;
    for (char16_t c : string) {
        if (c < '0' || c > '9') return std::nullopt;
        v = v * 10 + (c - '0');
    }
    if (v >= 0xFFFFFFFFull) return std::nullopt;
    return static_cast<uint32_t>(v);
}

}  // namespace js
