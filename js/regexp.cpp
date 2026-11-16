#include "js/regexp.h"

#include <algorithm>
#include <climits>
#include <map>

namespace js {

char32_t simple_fold(char32_t c);  // js/builtins/string.cpp

namespace {

struct Range {
    char32_t lo, hi;
};

// A character class: ranges, perhaps negated.
struct ClassSet {
    std::vector<Range> ranges;
    bool negated = false;
    // With the i flag: the ranges' folded characters, for comparing
    // folded input against.
    std::vector<Range> folded;
    bool contains(char32_t c) const {
        for (const Range& r : ranges)
            if (c >= r.lo && c <= r.hi) return true;
        return false;
    }
};

bool is_line_terminator(char32_t c) { return c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029; }
bool is_word(char32_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

void add_digits(std::vector<Range>& r) { r.push_back({'0', '9'}); }
void add_word(std::vector<Range>& r) {
    r.push_back({'0', '9'});
    r.push_back({'A', 'Z'});
    r.push_back({'_', '_'});
    r.push_back({'a', 'z'});
}
void add_space(std::vector<Range>& r) {
    for (char32_t c : {U'\t', U'\n', U'\v', U'\f', U'\r', U' ', U' ', U' ', U' ', U' ',
                       U' ', U' ', U'　', U'﻿'})
        r.push_back({c, c});
    r.push_back({0x2000, 0x200A});
}
// The complement of a set of ranges, within all code points.
std::vector<Range> complement(std::vector<Range> r) {
    std::sort(r.begin(), r.end(), [](const Range& a, const Range& b) { return a.lo < b.lo; });
    std::vector<Range> out;
    char32_t next = 0;
    for (const Range& x : r) {
        if (x.lo > next) out.push_back({next, x.lo - 1});
        if (x.hi + 1 > next) next = x.hi + 1;
    }
    if (next <= 0x10FFFF) out.push_back({next, 0x10FFFF});
    return out;
}

// ---- The pattern's tree ----

struct Term;
using Alternative = std::vector<Term>;
using Disjunction = std::vector<Alternative>;

struct Term {
    enum class Kind { Char, Class, Any, Begin, End, WordBoundary, NotWordBoundary, Group, Look, Backref } kind;
    char32_t c = 0;
    std::shared_ptr<ClassSet> cls;
    std::shared_ptr<Disjunction> body;
    int capture = -1;          // a capturing group's index
    int first_capture = 0;     // the captures inside, for resetting on repetition
    int capture_count = 0;
    bool ahead = true, negate = false;
    std::u16string backref_name;
    int backref = 0;
    // A quantifier on this term.
    int min = 1, max = 1;
    bool greedy = true;
};

struct Node {
    enum class Kind { Char, Class, Any, Begin, End, WordBoundary, NotWordBoundary, Capture, Alt, RepeatStart,
                      RepeatLoop, Look, Backref, Accept } kind;
    Node* next = nullptr;
    bool backward = false;
    char32_t c = 0;
    const ClassSet* cls = nullptr;
    int capture_slot = 0;  // 2n for a start, 2n + 1 for an end
    std::vector<Node*> alternatives;
    int repeat = 0, min = 0, max = 0;
    bool greedy = true;
    Node* body = nullptr;
    Node* repeat_node = nullptr;  // a loop's repeat
    int first_capture = 0, capture_count = 0;
    bool negate = false;
    int backref = 0;
};

}  // namespace

struct RegExpProgram {
    std::vector<std::unique_ptr<Node>> nodes;
    std::vector<std::shared_ptr<ClassSet>> classes;
    Node* start = nullptr;
    int captures = 1;  // including the whole match
    int repeats = 0;
    std::vector<std::u16string> names;
    bool ignore_case = false, multiline = false, dot_all = false, unicode = false;
};

namespace {

class PatternParser {
public:
    PatternParser(const std::u16string& p, bool unicode) : p_(p), unicode_(unicode) {
        // Count the capturing groups first, for backreferences, and see
        // whether any are named.
        bool in_class = false;
        for (size_t i = 0; i < p.size(); i++) {
            if (p[i] == '\\') {
                i++;
                continue;
            }
            if (in_class) {
                if (p[i] == ']') in_class = false;
                continue;
            }
            if (p[i] == '[') in_class = true;
            else if (p[i] == '(') {
                if (i + 1 < p.size() && p[i + 1] == '?') {
                    if (i + 2 < p.size() && p[i + 2] == '<' && i + 3 < p.size() && p[i + 3] != '=' && p[i + 3] != '!') {
                        total_groups_++;
                        named_ = true;
                    }
                } else {
                    total_groups_++;
                }
            }
        }
    }

    Disjunction parse() {
        Disjunction d = disjunction();
        if (i_ < p_.size()) fail(p_[i_] == ')' ? "Unmatched ')'" : "Unexpected character");
        for (auto& [name, index] : pending_names_) (void)name, (void)index;
        // Named backreferences resolve once every name is known.
        resolve_names(d);
        return d;
    }

    int groups() const { return group_count_ + 1; }
    std::vector<std::u16string> names() const {
        std::vector<std::u16string> out(group_count_ + 1);
        for (auto& [name, index] : name_index_) out[index] = name;
        return out;
    }

    std::string error;

private:
    [[noreturn]] void fail(const std::string& message) { throw std::runtime_error(message); }

    bool at_end() const { return i_ >= p_.size(); }
    char16_t peek(size_t ahead = 0) const { return i_ + ahead < p_.size() ? p_[i_ + ahead] : 0; }
    bool eat(char16_t c) {
        if (peek() != c || at_end()) return false;
        i_++;
        return true;
    }

    // A source character, a surrogate pair as one in unicode mode.
    char32_t source_char() {
        char32_t c = p_[i_++];
        if (unicode_ && c >= 0xD800 && c <= 0xDBFF && i_ < p_.size() && p_[i_] >= 0xDC00 && p_[i_] <= 0xDFFF)
            c = 0x10000 + ((c - 0xD800) << 10) + (p_[i_++] - 0xDC00);
        return c;
    }

    Disjunction disjunction() {
        Disjunction d;
        d.push_back(alternative());
        while (eat('|')) d.push_back(alternative());
        return d;
    }

    Alternative alternative() {
        Alternative a;
        while (!at_end() && peek() != '|' && peek() != ')') {
            Term t = term();
            a.push_back(std::move(t));
        }
        return a;
    }

    std::optional<int> decimal() {
        size_t start = i_;
        long v = 0;
        while (!at_end() && peek() >= '0' && peek() <= '9') {
            v = std::min<long>(v * 10 + (peek() - '0'), INT_MAX);
            i_++;
        }
        if (i_ == start) return std::nullopt;
        return static_cast<int>(v);
    }

    // A quantifier after an atom, if there is one.
    bool quantifier(Term& t) {
        size_t save = i_;
        int min, max;
        if (eat('*')) {
            min = 0;
            max = INT_MAX;
        } else if (eat('+')) {
            min = 1;
            max = INT_MAX;
        } else if (eat('?')) {
            min = 0;
            max = 1;
        } else if (eat('{')) {
            auto lo = decimal();
            if (!lo) {
                if (unicode_) fail("Incomplete quantifier");
                i_ = save;
                return false;
            }
            min = *lo;
            max = min;
            if (eat(',')) {
                auto hi = decimal();
                max = hi ? *hi : INT_MAX;
            }
            if (!eat('}')) {
                if (unicode_) fail("Incomplete quantifier");
                i_ = save;
                return false;
            }
            if (max < min) fail("numbers out of order in {} quantifier");
        } else {
            return false;
        }
        t.min = min;
        t.max = max;
        t.greedy = !eat('?');
        return true;
    }

    Term term() {
        Term t;
        char16_t c = peek();
        if (c == '^') {
            i_++;
            t.kind = Term::Kind::Begin;
            return t;
        }
        if (c == '$') {
            i_++;
            t.kind = Term::Kind::End;
            return t;
        }
        if (c == '\\' && (peek(1) == 'b' || peek(1) == 'B')) {
            t.kind = peek(1) == 'b' ? Term::Kind::WordBoundary : Term::Kind::NotWordBoundary;
            i_ += 2;
            return t;
        }
        if (c == '(' && peek(1) == '?' && (peek(2) == '=' || peek(2) == '!' ||
                                          (peek(2) == '<' && (peek(3) == '=' || peek(3) == '!')))) {
            bool behind = peek(2) == '<';
            i_ += behind ? 3 : 2;
            t.kind = Term::Kind::Look;
            t.ahead = !behind;
            t.negate = p_[i_++] == '!';
            int first = group_count_ + 1;
            t.body = std::make_shared<Disjunction>(disjunction());
            if (!eat(')')) fail("Unterminated group");
            t.first_capture = first;
            t.capture_count = group_count_ + 1 - first;
            // Annex B lets a lookahead take a quantifier outside unicode mode.
            if (!behind && !unicode_) quantifier(t);
            return t;
        }
        atom(t);
        quantifier(t);
        return t;
    }

    void atom(Term& t) {
        char16_t c = peek();
        if (c == '.') {
            i_++;
            t.kind = Term::Kind::Any;
            return;
        }
        if (c == '(') {
            i_++;
            int first = group_count_ + 1;
            t.kind = Term::Kind::Group;
            if (eat('?')) {
                if (eat(':')) {
                    t.capture = -1;
                } else if (eat('<')) {
                    std::u16string name = group_name();
                    t.capture = ++group_count_;
                    if (name_index_.count(name)) fail("Duplicate capture group name");
                    name_index_[name] = t.capture;
                } else {
                    fail("Invalid group");
                }
            } else {
                t.capture = ++group_count_;
            }
            t.body = std::make_shared<Disjunction>(disjunction());
            if (!eat(')')) fail("Unterminated group");
            t.first_capture = first;
            t.capture_count = group_count_ + 1 - first;
            return;
        }
        if (c == ')') fail("Unmatched ')'");
        if (c == '[') {
            i_++;
            t.kind = Term::Kind::Class;
            t.cls = character_class();
            return;
        }
        if (c == '*' || c == '+' || c == '?') fail("Nothing to repeat");
        if (c == '{') {
            if (unicode_) fail("Nothing to repeat");
            size_t save = i_;
            Term probe;
            if (quantifier(probe)) fail("Nothing to repeat");
            i_ = save + 1;
            t.kind = Term::Kind::Char;
            t.c = '{';
            return;
        }
        if ((c == ']' || c == '}') && unicode_) fail("Lone quantifier brackets");
        if (c == '\\') {
            i_++;
            atom_escape(t);
            return;
        }
        t.kind = Term::Kind::Char;
        t.c = source_char();
    }

    std::u16string group_name() {
        std::u16string name;
        while (!at_end() && peek() != '>') name += p_[i_++];
        if (!eat('>') || name.empty()) fail("Invalid capture group name");
        return name;
    }

    int hex_digit(char16_t c) {
        if (c >= '0' && c <= '9') return c - '0';
        if ((c | 0x20) >= 'a' && (c | 0x20) <= 'f') return (c | 0x20) - 'a' + 10;
        return -1;
    }

    // \u escapes: four hex digits, a surrogate pair of them in unicode
    // mode, or \u{...} in unicode mode.
    std::optional<char32_t> unicode_escape() {
        if (unicode_ && eat('{')) {
            char32_t v = 0;
            size_t start = i_;
            while (!at_end() && hex_digit(peek()) >= 0) {
                v = v * 16 + hex_digit(p_[i_++]);
                if (v > 0x10FFFF) fail("Invalid Unicode escape");
            }
            if (i_ == start || !eat('}')) fail("Invalid Unicode escape");
            return v;
        }
        char32_t v = 0;
        for (int k = 0; k < 4; k++) {
            int d = hex_digit(peek(k));
            if (d < 0) return std::nullopt;
            v = v * 16 + d;
        }
        i_ += 4;
        if (unicode_ && v >= 0xD800 && v <= 0xDBFF && peek() == '\\' && peek(1) == 'u') {
            char32_t lo = 0;
            bool ok = true;
            for (int k = 0; k < 4; k++) {
                int d = hex_digit(peek(2 + k));
                if (d < 0) ok = false;
                else lo = lo * 16 + d;
            }
            if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
                i_ += 6;
                v = 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
            }
        }
        return v;
    }

    // A character escape after \, in an atom or a class; nullopt for the
    // class escapes (\d and the rest), which fill `ranges`.
    std::optional<char32_t> character_escape(std::vector<Range>* ranges, bool in_class) {
        char16_t c = p_[i_++];
        switch (c) {
        case 'd': add_digits(*ranges); return std::nullopt;
        case 'D': { std::vector<Range> r; add_digits(r); auto x = complement(r); ranges->insert(ranges->end(), x.begin(), x.end()); return std::nullopt; }
        case 'w': add_word(*ranges); return std::nullopt;
        case 'W': { std::vector<Range> r; add_word(r); auto x = complement(r); ranges->insert(ranges->end(), x.begin(), x.end()); return std::nullopt; }
        case 's': add_space(*ranges); return std::nullopt;
        case 'S': { std::vector<Range> r; add_space(r); auto x = complement(r); ranges->insert(ranges->end(), x.begin(), x.end()); return std::nullopt; }
        case 'p':
        case 'P':
            if (unicode_) fail("Unicode property escapes aren't supported");
            return c;
        case 'f': return '\f';
        case 'n': return '\n';
        case 'r': return '\r';
        case 't': return '\t';
        case 'v': return '\v';
        case 'b':
            if (in_class) return '\b';
            fail("Invalid escape");
        case '-':
            if (in_class) return '-';
            if (unicode_) fail("Invalid escape");
            return '-';
        case 'c': {
            char16_t l = peek();
            if ((l >= 'a' && l <= 'z') || (l >= 'A' && l <= 'Z') || (in_class && !unicode_ && ((l >= '0' && l <= '9') || l == '_'))) {
                i_++;
                return l % 32;
            }
            if (unicode_) fail("Invalid unicode escape");
            i_--;  // \c is a backslash, then c
            return '\\';
        }
        case '0':
            if (!(peek() >= '0' && peek() <= '9')) return 0;
            if (unicode_) fail("Invalid decimal escape");
            [[fallthrough]];
        case '1': case '2': case '3': case '4': case '5': case '6': case '7':
            if (unicode_) fail("Invalid escape");
            {
                // An Annex B legacy octal escape.
                int v = c - '0';
                if (peek() >= '0' && peek() <= '7') v = v * 8 + (p_[i_++] - '0');
                if (c <= '3' && peek() >= '0' && peek() <= '7') v = v * 8 + (p_[i_++] - '0');
                return static_cast<char32_t>(v);
            }
        case 'x': {
            int a = hex_digit(peek()), b = hex_digit(peek(1));
            if (a >= 0 && b >= 0) {
                i_ += 2;
                return static_cast<char32_t>(a * 16 + b);
            }
            if (unicode_) fail("Invalid escape");
            return 'x';
        }
        case 'u': {
            auto v = unicode_escape();
            if (v) return *v;
            if (unicode_) fail("Invalid Unicode escape");
            return 'u';
        }
        default:
            if (unicode_) {
                static const std::u16string syntax = u"^$\\.*+?()[]{}|/";
                if (syntax.find(c) == std::u16string::npos) fail("Invalid escape");
            }
            if (c >= 0xD800 && c <= 0xDBFF && unicode_) {
                i_--;
                return source_char();
            }
            return c;
        }
    }

    void atom_escape(Term& t) {
        char16_t c = peek();
        if (c >= '1' && c <= '9') {
            size_t save = i_;
            auto n = decimal();
            if (n && *n <= total_groups_) {
                t.kind = Term::Kind::Backref;
                t.backref = *n;
                return;
            }
            if (unicode_) fail("Invalid escape");
            i_ = save;
        }
        if (c == 'k' && (unicode_ || named_)) {
            i_++;
            if (!eat('<')) fail("Invalid named reference");
            t.kind = Term::Kind::Backref;
            t.backref_name = group_name();
            return;
        }
        std::vector<Range> ranges;
        auto ch = character_escape(&ranges, false);
        if (!ch) {
            t.kind = Term::Kind::Class;
            t.cls = std::make_shared<ClassSet>();
            t.cls->ranges = std::move(ranges);
            return;
        }
        t.kind = Term::Kind::Char;
        t.c = *ch;
    }

    std::shared_ptr<ClassSet> character_class() {
        auto set = std::make_shared<ClassSet>();
        set->negated = eat('^');
        // A class atom: a character, or a class escape's ranges.
        auto class_atom = [&](std::vector<Range>& escaped) -> std::optional<char32_t> {
            if (at_end()) fail("Unterminated character class");
            if (peek() == '\\') {
                i_++;
                if (at_end()) fail("\\ at end of pattern");
                return character_escape(&escaped, true);
            }
            return source_char();
        };
        while (!eat(']')) {
            if (at_end()) fail("Unterminated character class");
            std::vector<Range> escaped;
            auto a = class_atom(escaped);
            if (!a) {
                set->ranges.insert(set->ranges.end(), escaped.begin(), escaped.end());
                if (peek() == '-' && peek(1) != ']' && unicode_) fail("Invalid character class");
                continue;
            }
            if (peek() == '-' && peek(1) != ']' && peek(1) != 0) {
                i_++;
                std::vector<Range> escaped_b;
                auto b = class_atom(escaped_b);
                if (!b) {
                    if (unicode_) fail("Invalid character class");
                    set->ranges.push_back({*a, *a});
                    set->ranges.push_back({'-', '-'});
                    set->ranges.insert(set->ranges.end(), escaped_b.begin(), escaped_b.end());
                    continue;
                }
                if (*b < *a) fail("Range out of order in character class");
                set->ranges.push_back({*a, *b});
                continue;
            }
            set->ranges.push_back({*a, *a});
        }
        return set;
    }

    void resolve_names(Disjunction& d) {
        for (auto& alt : d)
            for (auto& t : alt) {
                if (t.kind == Term::Kind::Backref && !t.backref_name.empty()) {
                    auto it = name_index_.find(t.backref_name);
                    if (it == name_index_.end()) fail("Invalid named capture referenced");
                    t.backref = it->second;
                }
                if (t.body) resolve_names(*t.body);
            }
    }

    const std::u16string& p_;
    bool unicode_;
    size_t i_ = 0;
    int group_count_ = 0;
    int total_groups_ = 0;
    bool named_ = false;
    std::map<std::u16string, int> name_index_;
    std::vector<std::pair<std::u16string, int>> pending_names_;
};

// ---- Compiling the tree into the node graph ----

class Compiler {
public:
    explicit Compiler(RegExpProgram& p) : p_(p) {}

    Node* make(Node::Kind k, Node* next, bool backward) {
        auto n = std::make_unique<Node>();
        n->kind = k;
        n->next = next;
        n->backward = backward;
        Node* raw = n.get();
        p_.nodes.push_back(std::move(n));
        return raw;
    }

    Node* disjunction(const Disjunction& d, Node* next, bool backward) {
        if (d.size() == 1) return alternative(d[0], next, backward);
        Node* alt = make(Node::Kind::Alt, next, backward);
        for (const auto& a : d) alt->alternatives.push_back(alternative(a, next, backward));
        return alt;
    }

    // Forward, the terms in order; backward (in a lookbehind), last to
    // first.
    Node* alternative(const Alternative& a, Node* next, bool backward) {
        Node* n = next;
        if (backward) {
            for (const auto& t : a) n = term(t, n, backward);
        } else {
            for (auto it = a.rbegin(); it != a.rend(); ++it) n = term(*it, n, backward);
        }
        return n;
    }

    Node* term(const Term& t, Node* next, bool backward) {
        if (t.min == 1 && t.max == 1) return atom(t, next, backward);
        // A repeat: a start that sets up the count, the body looping back
        // through a loop node, which decides to go round or leave.
        Node* start = make(Node::Kind::RepeatStart, next, backward);
        start->repeat = p_.repeats++;
        start->min = t.min;
        start->max = t.max;
        start->greedy = t.greedy;
        start->first_capture = t.kind == Term::Kind::Group && t.capture > 0 ? t.capture : t.first_capture;
        start->capture_count = t.capture_count;
        Node* loop = make(Node::Kind::RepeatLoop, nullptr, backward);
        loop->repeat_node = start;
        start->body = atom(t, loop, backward);
        return start;
    }

    Node* atom(const Term& t, Node* next, bool backward) {
        switch (t.kind) {
        case Term::Kind::Char: {
            Node* n = make(Node::Kind::Char, next, backward);
            n->c = p_.ignore_case ? simple_fold(t.c) : t.c;
            return n;
        }
        case Term::Kind::Class: {
            if (p_.ignore_case) fold_class(*t.cls);
            p_.classes.push_back(t.cls);
            Node* n = make(Node::Kind::Class, next, backward);
            n->cls = t.cls.get();
            return n;
        }
        case Term::Kind::Any: return make(Node::Kind::Any, next, backward);
        case Term::Kind::Begin: return make(Node::Kind::Begin, next, backward);
        case Term::Kind::End: return make(Node::Kind::End, next, backward);
        case Term::Kind::WordBoundary: return make(Node::Kind::WordBoundary, next, backward);
        case Term::Kind::NotWordBoundary: return make(Node::Kind::NotWordBoundary, next, backward);
        case Term::Kind::Backref: {
            Node* n = make(Node::Kind::Backref, next, backward);
            n->backref = t.backref;
            return n;
        }
        case Term::Kind::Look: {
            Node* n = make(Node::Kind::Look, next, backward);
            n->negate = t.negate;
            n->first_capture = t.first_capture;
            n->capture_count = t.capture_count;
            Node* accept = make(Node::Kind::Accept, nullptr, !t.ahead);
            n->body = disjunction(*t.body, accept, !t.ahead);
            return n;
        }
        case Term::Kind::Group: {
            if (t.capture < 0) return disjunction(*t.body, next, backward);
            // Forward, the start is set first; backward, the end.
            Node* last = make(Node::Kind::Capture, next, backward);
            last->capture_slot = 2 * t.capture + (backward ? 0 : 1);
            Node* body = disjunction(*t.body, last, backward);
            Node* first = make(Node::Kind::Capture, body, backward);
            first->capture_slot = 2 * t.capture + (backward ? 1 : 0);
            return first;
        }
        }
        return next;
    }

    void fold_class(ClassSet& c) {
        for (const Range& r : c.ranges) {
            if (r.hi - r.lo > 0x3000) {
                c.folded.push_back(r);
                continue;
            }
            for (char32_t x = r.lo; x <= r.hi; x++) {
                char32_t f = simple_fold(x);
                c.folded.push_back({f, f});
            }
        }
    }

private:
    RegExpProgram& p_;
};

// ---- Matching ----

class Matcher {
public:
    Matcher(const RegExpProgram& p, const std::u16string& input) : p_(p), in_(input) {
        caps_.assign(2 * p.captures, -1);
        reps_.assign(p.repeats, {0, -1});
    }

    std::vector<long> caps_;
    long end_ = -1;

    bool run(const Node* n, long pos) {
        for (;;) {
            if (++steps_ > 50'000'000) throw RegExpTooComplex();
            switch (n->kind) {
            case Node::Kind::Accept:
                end_ = pos;
                return true;
            case Node::Kind::Char:
            case Node::Kind::Class:
            case Node::Kind::Any: {
                long len;
                char32_t c;
                if (!read(pos, n->backward, c, len)) return false;
                if (!char_matches(n, c)) return false;
                pos += n->backward ? -len : len;
                n = n->next;
                continue;
            }
            case Node::Kind::Begin:
                if (!(pos == 0 || (p_.multiline && is_line_terminator(in_[pos - 1])))) return false;
                n = n->next;
                continue;
            case Node::Kind::End:
                if (!(pos == static_cast<long>(in_.size()) || (p_.multiline && is_line_terminator(in_[pos])))) return false;
                n = n->next;
                continue;
            case Node::Kind::WordBoundary:
            case Node::Kind::NotWordBoundary: {
                bool a = pos > 0 && is_word(in_[pos - 1]);
                bool b = pos < static_cast<long>(in_.size()) && is_word(in_[pos]);
                if ((a != b) != (n->kind == Node::Kind::WordBoundary)) return false;
                n = n->next;
                continue;
            }
            case Node::Kind::Capture: {
                long old = caps_[n->capture_slot];
                caps_[n->capture_slot] = pos;
                if (run(n->next, pos)) return true;
                caps_[n->capture_slot] = old;
                return false;
            }
            case Node::Kind::Alt:
                for (const Node* a : n->alternatives)
                    if (run(a, pos)) return true;
                return false;
            case Node::Kind::RepeatStart: {
                Rep saved = reps_[n->repeat];
                reps_[n->repeat] = {0, -1};
                if (loop(n, pos, false)) return true;
                reps_[n->repeat] = saved;
                return false;
            }
            case Node::Kind::RepeatLoop: return loop(n->repeat_node, pos, true);
            case Node::Kind::Look: {
                std::vector<long> saved = caps_;
                long saved_end = end_;
                bool matched = run(n->body, pos);
                end_ = saved_end;
                if (matched == n->negate) {
                    caps_ = saved;
                    return false;
                }
                if (n->negate) caps_ = saved;
                if (run(n->next, pos)) return true;
                caps_ = saved;
                return false;
            }
            case Node::Kind::Backref: {
                long s = caps_[2 * n->backref], e = caps_[2 * n->backref + 1];
                if (s < 0 || e < 0) {
                    n = n->next;
                    continue;
                }
                long len = e - s;
                long from = n->backward ? pos - len : pos;
                if (from < 0 || from + len > static_cast<long>(in_.size())) return false;
                for (long k = 0; k < len; k++) {
                    char32_t a = in_[s + k], b = in_[from + k];
                    if (p_.ignore_case ? simple_fold(a) != simple_fold(b) : a != b) return false;
                }
                pos = n->backward ? from : pos + len;
                n = n->next;
                continue;
            }
            }
        }
    }

private:
    struct Rep {
        int count;
        long start;  // where the iteration under way began
    };

    // RepeatMatcher (22.2.2.3.1).
    bool loop(const Node* r, long pos, bool after_iteration) {
        Rep& s = reps_[r->repeat];
        // An optional iteration that matched nothing fails.
        if (after_iteration && s.count > r->min && pos == s.start) return false;
        auto iterate = [&]() {
            Rep saved = s;
            std::vector<long> saved_caps(caps_.begin() + 2 * r->first_capture,
                                         caps_.begin() + 2 * (r->first_capture + r->capture_count));
            for (int k = 0; k < 2 * r->capture_count; k++) caps_[2 * r->first_capture + k] = -1;
            reps_[r->repeat] = {saved.count + 1, pos};
            if (run(r->body, pos)) return true;
            std::copy(saved_caps.begin(), saved_caps.end(), caps_.begin() + 2 * r->first_capture);
            reps_[r->repeat] = saved;
            return false;
        };
        auto leave = [&]() {
            Rep saved = reps_[r->repeat];
            if (run(r->next, pos)) return true;
            reps_[r->repeat] = saved;
            return false;
        };
        if (s.count < r->min) return iterate();
        bool can_iterate = s.count < r->max;
        if (r->greedy) return (can_iterate && iterate()) || leave();
        return leave() || (can_iterate && iterate());
    }

    bool read(long pos, bool backward, char32_t& c, long& len) {
        long size = static_cast<long>(in_.size());
        if (backward) {
            if (pos <= 0) return false;
            c = in_[pos - 1];
            len = 1;
            if (p_.unicode && c >= 0xDC00 && c <= 0xDFFF && pos >= 2 && in_[pos - 2] >= 0xD800 && in_[pos - 2] <= 0xDBFF) {
                c = 0x10000 + ((in_[pos - 2] - 0xD800) << 10) + (c - 0xDC00);
                len = 2;
            }
            return true;
        }
        if (pos >= size) return false;
        c = in_[pos];
        len = 1;
        if (p_.unicode && c >= 0xD800 && c <= 0xDBFF && pos + 1 < size && in_[pos + 1] >= 0xDC00 && in_[pos + 1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (in_[pos + 1] - 0xDC00);
            len = 2;
        }
        return true;
    }

    bool char_matches(const Node* n, char32_t c) {
        switch (n->kind) {
        case Node::Kind::Any: return p_.dot_all || !is_line_terminator(c);
        case Node::Kind::Char: return (p_.ignore_case ? simple_fold(c) : c) == n->c;
        case Node::Kind::Class: {
            bool in = n->cls->contains(c);
            if (!in && p_.ignore_case) {
                char32_t f = simple_fold(c);
                for (const Range& r : n->cls->folded)
                    if (f >= r.lo && f <= r.hi) in = true;
            }
            return in != n->cls->negated;
        }
        default: return false;
        }
    }

    const RegExpProgram& p_;
    const std::u16string& in_;
    std::vector<Rep> reps_;
    long steps_ = 0;
};

}  // namespace

CompiledRegExp compile_regexp(const std::u16string& pattern, const std::u16string& flags) {
    auto program = std::make_shared<RegExpProgram>();
    std::u16string seen;
    for (char16_t f : flags) {
        if (std::u16string(u"dgimsuy").find(f) == std::u16string::npos || seen.find(f) != std::u16string::npos)
            return {nullptr, "Invalid flags supplied to RegExp constructor '" + std::string(flags.begin(), flags.end()) + "'"};
        seen += f;
    }
    program->ignore_case = seen.find(u'i') != std::u16string::npos;
    program->multiline = seen.find(u'm') != std::u16string::npos;
    program->dot_all = seen.find(u's') != std::u16string::npos;
    program->unicode = seen.find(u'u') != std::u16string::npos;
    try {
        PatternParser parser(pattern, program->unicode);
        Disjunction d = parser.parse();
        program->captures = parser.groups();
        program->names = parser.names();
        Compiler compiler(*program);
        Node* accept = compiler.make(Node::Kind::Accept, nullptr, false);
        Node* whole_end = compiler.make(Node::Kind::Capture, accept, false);
        whole_end->capture_slot = 1;
        Node* body = compiler.disjunction(d, whole_end, false);
        Node* whole_start = compiler.make(Node::Kind::Capture, body, false);
        whole_start->capture_slot = 0;
        program->start = whole_start;
    } catch (const std::runtime_error& e) {
        std::string source(pattern.begin(), pattern.end());
        for (char& ch : source)
            if (static_cast<unsigned char>(ch) >= 0x80) ch = '?';
        return {nullptr, "Invalid regular expression: /" + source + "/: " + e.what()};
    }
    return {program, ""};
}

std::optional<RegExpMatch> regexp_match_at(const RegExpProgram& program, const std::u16string& input, size_t start) {
    Matcher m(program, input);
    if (!m.run(program.start, static_cast<long>(start))) return std::nullopt;
    RegExpMatch out;
    for (int i = 0; i < program.captures; i++) out.captures.push_back({m.caps_[2 * i], m.caps_[2 * i + 1]});
    return out;
}

int regexp_capture_count(const RegExpProgram& program) { return program.captures; }
const std::vector<std::u16string>& regexp_group_names(const RegExpProgram& program) { return program.names; }

}  // namespace js
