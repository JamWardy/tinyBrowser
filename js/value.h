#pragma once

// ECMAScript's language values (section 6.1), and the heap they live in.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace js {

class Cell;
class String;
class Symbol;
class Object;
class Value;

// Marks what the collector reaches.
class Tracer {
public:
    void mark(Cell* cell);
    void mark(const Value& value);
    std::vector<Cell*> pending;
};

// Anything in the heap.
class Cell {
public:
    Cell() = default;
    Cell(const Cell&) = delete;
    Cell& operator=(const Cell&) = delete;
    virtual ~Cell() = default;
    virtual void trace(Tracer&) {}
    // Run when the collector frees it, before its destructor.
    virtual void finalise() {}
    bool marked = false;
};

class String : public Cell {
public:
    explicit String(std::u16string t) : text(std::move(t)) {}
    std::u16string text;
};

class Symbol : public Cell {
public:
    explicit Symbol(std::optional<std::u16string> d) : description(std::move(d)) {}
    std::optional<std::u16string> description;
};

class Value {
public:
    // Empty is the spec's "empty", for array holes and uninitialised
    // bindings; scripts never see it.
    enum class Type : uint8_t { Undefined, Null, Boolean, Number, String, Symbol, Object, Empty };

    Value() : type_(Type::Undefined), number_(0) {}
    Value(bool b) : type_(Type::Boolean), boolean_(b) {}
    Value(double n) : type_(Type::Number), number_(n) {}
    Value(int n) : type_(Type::Number), number_(n) {}
    Value(unsigned n) : type_(Type::Number), number_(n) {}
    Value(long n) : type_(Type::Number), number_(static_cast<double>(n)) {}
    Value(size_t n) : type_(Type::Number), number_(static_cast<double>(n)) {}
    Value(String* s) : type_(Type::String), cell_(s) {}
    Value(Symbol* s) : type_(Type::Symbol), cell_(s) {}
    Value(Object* o);  // in object.h, where Object is known to be a Cell
    Value(const char*) = delete;

    static Value null() {
        Value v;
        v.type_ = Type::Null;
        return v;
    }
    static Value empty() {
        Value v;
        v.type_ = Type::Empty;
        return v;
    }

    Type type() const { return type_; }
    bool is_undefined() const { return type_ == Type::Undefined; }
    bool is_null() const { return type_ == Type::Null; }
    bool is_nullish() const { return type_ == Type::Undefined || type_ == Type::Null; }
    bool is_boolean() const { return type_ == Type::Boolean; }
    bool is_number() const { return type_ == Type::Number; }
    bool is_string() const { return type_ == Type::String; }
    bool is_symbol() const { return type_ == Type::Symbol; }
    bool is_object() const { return type_ == Type::Object; }
    bool is_empty() const { return type_ == Type::Empty; }

    bool as_boolean() const { return boolean_; }
    double as_number() const { return number_; }
    String* as_string() const { return static_cast<String*>(cell_); }
    Symbol* as_symbol() const { return static_cast<Symbol*>(cell_); }
    Object* as_object() const;  // in object.h
    // The heap cell it refers to, if any.
    Cell* cell() const {
        return type_ == Type::String || type_ == Type::Symbol || type_ == Type::Object ? cell_ : nullptr;
    }

private:
    Type type_;
    union {
        bool boolean_;
        double number_;
        Cell* cell_;
    };
};

// The heap: every cell, freed by mark and sweep.
class Heap {
public:
    template <typename T, typename... Args>
    T* make(Args&&... args) {
        T* cell = new T(std::forward<Args>(args)...);
        cells_.push_back(cell);
        allocated_++;
        return cell;
    }

    // Marks from the roots every registered root tracer gives, sweeps
    // the rest.
    void collect();
    // Whether enough has been allocated since the last collection.
    bool wants_collection() const { return allocated_ > threshold_; }
    // Code that holds values outside the heap says where they are.
    using RootTracer = std::function<void(Tracer&)>;
    int add_roots(RootTracer tracer);
    void remove_roots(int id);
    // For scanning stacks: whether an address is a cell's.
    bool is_cell(const void* p) const { return live_.count(reinterpret_cast<uintptr_t>(p)) != 0; }

    size_t size() const { return cells_.size(); }

private:
    std::vector<Cell*> cells_;
    std::unordered_set<uintptr_t> live_;
    std::vector<std::pair<int, RootTracer>> roots_;
    int next_root_ = 0;
    size_t allocated_ = 0;
    size_t threshold_ = 100000;
};

Heap& heap();

String* make_string(std::u16string text);
String* make_string(std::u16string_view text);
String* make_string(const char* ascii);
String* make_string(const char16_t* text);

// A list of values the interpreter is building outside the heap,
// registered so the collector sees it while it exists.
class ValueList : public std::vector<Value> {
public:
    ValueList();
    ValueList(std::initializer_list<Value> values);
    template <typename It>
    ValueList(It first, It last) : std::vector<Value>(first, last) {
        register_self();
    }
    ValueList(const ValueList& other);
    ValueList& operator=(const ValueList& other) = default;
    ~ValueList();

private:
    void register_self();
};
void trace_value_lists(Tracer& tracer);
// The interpreter's running frames, and every function's constants.
void trace_frames(Tracer& tracer);
void trace_bytecode_arrays(Tracer& tracer);

// Property keys (section 6.1.7): a string or a symbol.
struct PropertyKey {
    PropertyKey() = default;
    PropertyKey(std::u16string s) : string(std::move(s)) {}
    PropertyKey(std::u16string_view s) : string(s) {}
    PropertyKey(const char16_t* s) : string(s) {}
    PropertyKey(Symbol* s) : symbol(s) {}
    explicit PropertyKey(uint32_t index);

    std::u16string string;
    Symbol* symbol = nullptr;

    bool is_symbol() const { return symbol != nullptr; }
    // An array index: a canonical numeric string below 2^32 - 1.
    std::optional<uint32_t> array_index() const;
    bool operator==(const PropertyKey& o) const { return symbol == o.symbol && string == o.string; }
};

struct PropertyKeyHash {
    size_t operator()(const PropertyKey& k) const {
        return k.symbol ? std::hash<const void*>()(k.symbol) : std::hash<std::u16string>()(k.string);
    }
};

}  // namespace js
