#pragma once

// The realm with its intrinsics, and the abstract operations (section 7)
// the interpreter and the built-ins share.

#include <map>
#include <optional>
#include <string>

#include "js/object.h"
#include "js/value.h"

namespace js {

// A throw completion, as a C++ exception carrying the thrown value.
struct ThrowCompletion {
    Value value;
};

enum class ErrorType { Error, TypeError, RangeError, SyntaxError, ReferenceError, EvalError, URIError, AggregateError };

class Environment;

// A realm (section 9.3): the global object and the intrinsics.
class Realm : public Cell {
public:
    Object* global_object = nullptr;
    Environment* global_env = nullptr;

    Object* object_prototype = nullptr;
    Object* function_prototype = nullptr;
    Object* array_prototype = nullptr;
    Object* string_prototype = nullptr;
    Object* number_prototype = nullptr;
    Object* boolean_prototype = nullptr;
    Object* symbol_prototype = nullptr;
    Object* iterator_prototype = nullptr;
    Object* async_iterator_prototype = nullptr;
    Object* array_iterator_prototype = nullptr;
    Object* map_iterator_prototype = nullptr;
    Object* set_iterator_prototype = nullptr;
    Object* string_iterator_prototype = nullptr;
    Object* regexp_string_iterator_prototype = nullptr;
    Object* generator_function_prototype = nullptr;  // %GeneratorFunction.prototype%
    Object* generator_prototype = nullptr;           // %GeneratorFunction.prototype.prototype%
    Object* async_function_prototype = nullptr;
    Object* async_generator_function_prototype = nullptr;
    Object* async_generator_prototype = nullptr;
    Object* async_from_sync_iterator_prototype = nullptr;
    Object* promise_prototype = nullptr;
    Object* promise_constructor = nullptr;
    Object* regexp_prototype = nullptr;
    Object* regexp_constructor = nullptr;
    Object* date_prototype = nullptr;
    Object* date_time_format_prototype = nullptr;
    Object* map_prototype = nullptr;
    Object* set_prototype = nullptr;
    Object* weakmap_prototype = nullptr;
    Object* weakset_prototype = nullptr;
    Object* object_constructor = nullptr;
    Object* array_constructor = nullptr;
    Object* throw_type_error = nullptr;  // %ThrowTypeError%
    Object* array_prototype_values = nullptr;
    std::map<ErrorType, Object*> error_prototypes;
    std::map<ErrorType, Object*> error_constructors;
    // Template objects, one per tagged template site (13.2.8.4).
    std::map<const void*, Object*> template_registry;

    void trace(Tracer& t) override;
};

Realm* current_realm();
void set_current_realm(Realm* realm);

// The well-known symbols (6.1.5.1), shared by every realm.
struct WellKnownSymbols {
    Symbol *iterator, *async_iterator, *has_instance, *to_primitive, *to_string_tag, *species,
        *is_concat_spreadable, *unscopables, *match, *match_all, *replace, *search, *split;
};
const WellKnownSymbols& symbols();

// ---- Errors ----

Object* make_error(ErrorType type, const std::u16string& message);
[[noreturn]] void throw_error(ErrorType type, const std::u16string& message);
[[noreturn]] void throw_type_error(const std::string& message);
[[noreturn]] void throw_range_error(const std::string& message);
[[noreturn]] void throw_reference_error(const std::string& message);
[[noreturn]] void throw_syntax_error(const std::string& message);

// The script position errors made now should give in their stack, as
// the interpreter keeps it.
struct SourcePosition {
    std::u16string url;
    int line = 0, column = 0;
    std::u16string function;
};
std::vector<SourcePosition> current_stack();

// ---- Strings ----

std::u16string to_u16(std::string_view ascii_or_utf8);
std::string to_utf8(std::u16string_view s);
std::u16string number_to_string(double v, int radix = 10);
double string_to_number(std::u16string_view s);

// ---- Type conversion (7.1) ----

enum class Hint { Default, Number, String };
Value to_primitive(Value v, Hint hint = Hint::Default);
bool to_boolean(Value v);
double to_number(Value v);
Value to_numeric(Value v);
String* to_string(Value v);
std::u16string to_u16string(Value v);
Object* to_object(Value v);
PropertyKey to_property_key(Value v);
double to_integer_or_infinity(Value v);
int32_t to_int32(Value v);
uint32_t to_uint32(Value v);
uint16_t to_uint16(Value v);
double to_length(Value v);
double to_index(Value v);
std::optional<double> canonical_numeric_index(const std::u16string& s);

// ---- Testing and comparing (7.2) ----

bool is_callable(Value v);
bool is_constructor(Value v);
bool is_array(Value v);
bool same_value(Value a, Value b);
bool same_value_zero(Value a, Value b);
bool is_strictly_equal(Value a, Value b);
bool is_loosely_equal(Value a, Value b);
std::u16string type_of(Value v);

// ---- Objects (7.3) ----

Value get_v(Value v, const PropertyKey& key);
Value get_method(Value v, const PropertyKey& key);
void set_or_throw(Object* o, const PropertyKey& key, Value value);
bool create_data_property(Object* o, const PropertyKey& key, Value value);
void create_data_property_or_throw(Object* o, const PropertyKey& key, Value value);
void define_property_or_throw(Object* o, const PropertyKey& key, const Descriptor& desc);
void delete_property_or_throw(Object* o, const PropertyKey& key);
bool has_own_property(Object* o, const PropertyKey& key);
Value call(Value f, Value this_value, Args args = {});
Value construct(Value f, Args args = {}, Object* new_target = nullptr);
Value invoke(Value v, const PropertyKey& key, Args args = {});
double length_of_array_like(Object* o);
ValueList create_list_from_array_like(Value v);
bool ordinary_has_instance(Value c, Value o);
bool instance_of(Value v, Value target);
Object* species_constructor(Object* o, Object* default_constructor);
Object* get_prototype_from_constructor(Object* constructor, Object* Realm::*fallback);
std::optional<Descriptor> to_property_descriptor(Value v);
Value from_property_descriptor(const std::optional<Descriptor>& desc);
bool set_integrity_level(Object* o, bool frozen);
bool test_integrity_level(Object* o, bool frozen);

// ---- Making things ----

Object* make_object(Object* prototype = nullptr);  // null: %Object.prototype%
ArrayObject* make_array(Args values = {});
NativeFunction* make_function(const std::u16string& name, int length, NativeFunction::Behaviour behaviour,
                              bool constructor = false, Object* prototype = nullptr);
// Defines a method on an object, as the built-ins' are.
NativeFunction* define_method(Object* o, const PropertyKey& key, int length, NativeFunction::Behaviour behaviour);
void define_getter(Object* o, const PropertyKey& key, NativeFunction::Behaviour behaviour);
// SetFunctionName (10.2.9) and SetFunctionLength.
void set_function_name(Object* f, const PropertyKey& name, const std::u16string& prefix = u"");
void set_function_length(Object* f, double length);
Symbol* make_symbol(std::optional<std::u16string> description);

// ---- Iteration (7.4) ----

struct IteratorRecord {
    Object* iterator = nullptr;
    Value next_method;
    bool done = false;
};
IteratorRecord get_iterator(Value v, bool async = false);
IteratorRecord get_iterator_from_method(Value v, Value method);
// The next value, or nullopt when done.
std::optional<Value> iterator_step_value(IteratorRecord& record);
// IteratorClose, for a normal completion; for a throw, use
// iterator_close_on_throw, which keeps the original error.
void iterator_close(IteratorRecord& record);
void iterator_close_on_throw(IteratorRecord& record);
Object* create_iter_result(Value value, bool done);
ValueList iterate_to_list(Value iterable);

}  // namespace js
