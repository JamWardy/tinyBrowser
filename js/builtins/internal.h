#pragma once

// What the built-ins' files share.

#include "js/builtins.h"
#include "js/interpreter.h"
#include "js/runtime.h"

namespace js {

void install_number_and_math(Realm* r);
void install_string(Realm* r);
void install_array(Realm* r);
void install_collections(Realm* r);
void install_promise(Realm* r);
void install_json(Realm* r);
void install_regexp(Realm* r);
void install_date(Realm* r);
void install_intl(Realm* r);

Value parse_int(Value string, Value radix);
Value parse_float(Value string);

// A constructor and its prototype, linked both ways, as the built-in
// classes have them; the constructor is defined on the global object.
NativeFunction* make_class(Realm* r, const char16_t* name, int length, Object* prototype,
                           NativeFunction::Behaviour behaviour);

// An array iterator (23.1.5): kind 0 keys, 1 values, 2 entries.
Object* make_array_iterator(Value array, int kind);

// A string's code point at an index (CodePointAt, 11.1.4).
struct CodePoint {
    char32_t code_point;
    int units;
    bool unpaired;
};
CodePoint code_point_at(const std::u16string& s, size_t i);

// The case mappings, from Unicode's case folding table.
char32_t simple_fold(char32_t c);
std::u16string to_lower(const std::u16string& s);
std::u16string to_upper(const std::u16string& s);

// RegExpExec (22.2.7.1) and AdvanceStringIndex, for String's methods.
Value regexp_exec(Object* r, Value s);
size_t advance_string_index(const std::u16string& s, size_t index, bool unicode);
// GetSubstitution (22.1.3.19.1).
std::u16string get_substitution(const std::u16string& matched, const std::u16string& str, size_t position,
                                const std::vector<Value>& captures, Value named_captures,
                                const std::u16string& replacement);

}  // namespace js
