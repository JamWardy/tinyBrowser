"""Writes the DOM's bindings from the Web IDL in bindings/*.idl, as Blink's
bindings generator does: for each interface, a prototype object with an
accessor per attribute and a method per operation, chained as the
interfaces inherit, and a constructor; and each argument converted as
Web IDL says. The C++ each one calls is declared in impl.h, for
bindings/*.cpp to define.

From tinybrowser/: python3 bindings/generate.py bindings/*.idl
writes build/bindings/generated.cpp and build/bindings/impl.h.
"""

import os
import re
import sys

# ---- Parsing the Web IDL subset ----

TOKEN = re.compile(r"""
    (?P<space>\s+|//[^\n]*|/\*.*?\*/)
  | (?P<number>-?(?:0x[0-9A-Fa-f]+|\d+(?:\.\d+)?))
  | (?P<string>"[^"]*")
  | (?P<ident>[A-Za-z_][A-Za-z0-9_:]*)
  | (?P<other>\.\.\.|[^\s])
""", re.X | re.S)


def tokenise(text):
    out = []
    for m in TOKEN.finditer(text):
        if m.lastgroup == "space":
            continue
        out.append(m.group(m.lastgroup))
    return out


class Type:
    def __init__(self, name, nullable=False, inner=None, union=None):
        self.name = name          # "DOMString", "sequence", "record", "union", an interface...
        self.nullable = nullable
        self.inner = inner or []  # sequence<T>, record<K, V>, Promise<T>
        self.union = union or []

    def __repr__(self):
        return self.name + ("?" if self.nullable else "")


class Argument:
    def __init__(self, type, name, optional=False, default=None, variadic=False, ext=None):
        self.type, self.name, self.optional, self.default, self.variadic = type, name, optional, default, variadic
        self.ext = ext or {}


class Member:
    def __init__(self, kind, name, type=None, args=None, ext=None):
        self.kind = kind        # const, attribute, operation, constructor, iterable, stringifier
        self.name = name
        self.type = type
        self.args = args or []
        self.ext = ext or {}
        self.readonly = False
        self.static = False
        self.special = None     # getter, setter, deleter
        self.value = None       # a constant's
        self.stringifier = False
        self.key_type = None    # iterable<K, V>


class Definition:
    def __init__(self, kind, name, parent=None, ext=None):
        self.kind = kind        # interface, mixin, dictionary, callback, callback interface, enum, namespace
        self.name = name
        self.parent = parent
        self.ext = ext or {}
        self.members = []
        self.values = []        # an enum's


class Parser:
    def __init__(self, tokens):
        self.t = tokens
        self.i = 0

    def peek(self, k=0):
        return self.t[self.i + k] if self.i + k < len(self.t) else None

    def take(self, expected=None):
        tok = self.t[self.i]
        if expected and tok != expected:
            raise SyntaxError("expected %s, got %s near %s" % (expected, tok, " ".join(self.t[self.i - 5:self.i + 5])))
        self.i += 1
        return tok

    def eat(self, tok):
        if self.peek() == tok:
            self.i += 1
            return True
        return False

    def ext_attrs(self):
        out = {}
        if not self.eat("["):
            return out
        while not self.eat("]"):
            name = self.take()
            value = True
            if self.eat("="):
                if self.peek() == "(":
                    self.take("(")
                    vals = []
                    while not self.eat(")"):
                        vals.append(self.take())
                        self.eat(",")
                    value = vals
                else:
                    value = self.take()
                    # Impl=dom::Node keeps its ::
            out[name] = value
            self.eat(",")
        return out

    def type(self):
        if self.eat("("):
            members = [self.type()]
            while self.eat("or"):
                members.append(self.type())
            self.take(")")
            t = Type("union", union=members)
        else:
            name = self.take()
            if name in ("unsigned", "unrestricted"):
                name += " " + self.take()
                if name == "unsigned long" and self.peek() == "long":
                    name += " " + self.take()
            elif name == "long" and self.peek() == "long":
                name += " " + self.take()
            inner = []
            if self.eat("<"):
                inner.append(self.type())
                while self.eat(","):
                    inner.append(self.type())
                self.take(">")
            t = Type(name, inner=inner)
        if self.eat("?"):
            t.nullable = True
        return t

    def arguments(self):
        args = []
        self.take("(")
        while not self.eat(")"):
            ext = self.ext_attrs()
            optional = self.eat("optional")
            t = self.type()
            variadic = self.eat("...")
            name = self.take()
            default = None
            if self.eat("="):
                default = self.take()
                if default == "{" or default == "[":
                    self.take()
                    default = "{}" if default == "{" else "[]"
            args.append(Argument(t, name, optional, default, variadic, ext))
            self.eat(",")
        return args

    def definitions(self):
        defs = []
        while self.peek() is not None:
            ext = self.ext_attrs()
            word = self.take()
            if word == "partial":
                word = self.take()
            if word == "interface" and self.peek() == "mixin":
                self.take()
                d = Definition("mixin", self.take(), ext=ext)
                self.body(d)
            elif word == "interface":
                name = self.take()
                parent = self.take() if self.eat(":") else None
                d = Definition("interface", name, parent, ext)
                self.body(d)
            elif word == "namespace":
                d = Definition("namespace", self.take(), ext=ext)
                self.body(d)
            elif word == "dictionary":
                name = self.take()
                parent = self.take() if self.eat(":") else None
                d = Definition("dictionary", name, parent, ext)
                self.take("{")
                while not self.eat("}"):
                    mext = self.ext_attrs()
                    required = self.eat("required")
                    t = self.type()
                    m = Member("field", self.take(), t, ext=mext)
                    m.required = required
                    if self.eat("="):
                        m.value = self.take()
                        if m.value in ("{", "["):
                            self.take()
                            m.value = "{}"
                    self.take(";")
                    d.members.append(m)
                self.take(";")
            elif word == "callback":
                if self.peek() == "interface":
                    self.take()
                    d = Definition("callback interface", self.take(), ext=ext)
                    self.body(d)
                else:
                    name = self.take()
                    self.take("=")
                    self.type()
                    self.arguments()
                    self.take(";")
                    d = Definition("callback", name, ext=ext)
            elif word == "enum":
                d = Definition("enum", self.take(), ext=ext)
                self.take("{")
                while not self.eat("}"):
                    d.values.append(self.take().strip('"'))
                    self.eat(",")
                self.take(";")
            elif word == "typedef":
                t = self.type()
                d = Definition("typedef", self.take(), ext=ext)
                d.type = t
                self.take(";")
            else:
                # X includes Y;
                self.take("includes")
                mixin = self.take()
                self.take(";")
                d = Definition("includes", word, ext=ext)
                d.mixin = mixin
            defs.append(d)
        return defs

    def body(self, d):
        self.take("{")
        while not self.eat("}"):
            ext = self.ext_attrs()
            if self.eat("const"):
                t = self.type()
                m = Member("const", self.take(), t, ext=ext)
                self.take("=")
                m.value = self.take()
                self.take(";")
            elif self.peek() == "constructor":
                self.take()
                m = Member("constructor", "constructor", args=self.arguments(), ext=ext)
                self.take(";")
            elif self.peek() == "iterable":
                self.take()
                self.take("<")
                first = self.type()
                m = Member("iterable", "iterable", ext=ext)
                if self.eat(","):
                    m.key_type = first
                    m.type = self.type()
                else:
                    m.type = first
                self.take(">")
                self.take(";")
            elif self.peek() == "stringifier" and self.peek(1) == ";":
                self.take()
                self.take()
                m = Member("stringifier", "toString", ext=ext)
            else:
                m = Member(None, None, ext=ext)
                while self.peek() in ("static", "readonly", "inherit", "stringifier", "getter", "setter", "deleter"):
                    word = self.take()
                    if word == "static":
                        m.static = True
                    elif word == "readonly":
                        m.readonly = True
                    elif word == "stringifier":
                        m.stringifier = True
                    elif word in ("getter", "setter", "deleter"):
                        m.special = word
                if self.eat("attribute"):
                    m.kind = "attribute"
                    m.type = self.type()
                    m.name = self.take()
                else:
                    m.kind = "operation"
                    m.type = self.type()
                    m.name = self.take() if self.peek() != "(" else None
                    m.args = self.arguments()
                self.take(";")
            d.members.append(m)
        self.take(";")


# ---- The C++ ----

STRINGS = {"DOMString", "USVString", "ByteString"}
NUMBERS = {"byte": "int32_t", "octet": "int32_t", "short": "int32_t", "unsigned short": "int32_t",
           "long": "int32_t", "unsigned long": "uint32_t", "long long": "double",
           "unsigned long long": "double", "float": "double", "unrestricted float": "double",
           "double": "double", "unrestricted double": "double", "DOMHighResTimeStamp": "double"}


class Generator:
    def __init__(self, defs):
        self.defs = {d.name: d for d in defs if d.kind not in ("includes",)}
        self.interfaces = [d for d in defs if d.kind == "interface"]
        self.namespaces = [d for d in defs if d.kind == "namespace"]
        self.dictionaries = [d for d in defs if d.kind == "dictionary"]
        self.typedefs = {d.name: d.type for d in defs if d.kind == "typedef"}
        # Mixins' members join their includers'.
        for inc in [d for d in defs if d.kind == "includes"]:
            mixin = self.defs[inc.mixin]
            for m in mixin.members:
                m.mixin = mixin.name
                m.mixin_impl = mixin.ext.get("Impl")
                self.defs[inc.name].members.append(m)

    def resolve(self, t):
        if t.name in self.typedefs:
            r = self.typedefs[t.name]
            return Type(r.name, t.nullable or r.nullable, r.inner, r.union)
        return t

    def kind_of(self, t):
        t = self.resolve(t)
        if t.name in STRINGS:
            return "string"
        if t.name in NUMBERS:
            return "number"
        if t.name == "boolean":
            return "boolean"
        if t.name == "any":
            return "any"
        if t.name == "object":
            return "object"
        if t.name == "undefined":
            return "undefined"
        if t.name == "union":
            return "any"
        if t.name in ("sequence", "FrozenArray"):
            return "sequence"
        if t.name == "record":
            return "record"
        if t.name == "Promise":
            return "any"
        d = self.defs.get(t.name)
        if d is None:
            raise KeyError("unknown type " + t.name)
        if d.kind in ("callback", "callback interface"):
            return "any"
        if d.kind == "enum":
            return "string"
        if d.kind == "dictionary":
            return "dictionary"
        return "interface"

    def impl_type(self, name):
        d = self.defs[name]
        return d.ext.get("Impl", "bindings::" + name)

    def cpp(self, t, argument=False):
        t = self.resolve(t)
        k = self.kind_of(t)
        if k == "string":
            base = "std::u16string"
            return "std::optional<std::u16string>" if t.nullable else base
        if k == "number":
            base = NUMBERS[t.name]
            return "std::optional<%s>" % base if t.nullable else base
        if k == "boolean":
            return "std::optional<bool>" if t.nullable else "bool"
        if k in ("any",):
            return "js::Value"
        if k == "object":
            return "js::Object*"
        if k == "undefined":
            return "void"
        if k == "interface":
            return self.impl_type(t.name) + "*"
        if k == "dictionary":
            return ("const dict::%s&" if argument else "dict::%s") % t.name
        if k == "sequence":
            return "std::vector<%s>" % self.cpp(t.inner[0])
        if k == "record":
            return "std::vector<std::pair<std::u16string, %s>>" % self.cpp(t.inner[1])
        raise KeyError(t.name)

    # Converting a script value to C++ (Web IDL 3.2).
    def convert(self, t, expr, where, position):
        t = self.resolve(t)
        k = self.kind_of(t)
        nullable_guard = ""
        if t.nullable and k not in ("any", "interface"):
            inner = Type(t.name, False, t.inner, t.union)
            return "(%s.is_nullish() ? %s{} : %s(%s))" % (expr, self.cpp(t), self.cpp(inner), self.convert(inner, expr, where, position))
        if k == "string":
            d = self.defs.get(t.name)
            if d is not None and d.kind == "enum":
                values = ", ".join('u"%s"' % v for v in d.values)
                return "to_enum(%s, {%s}, %s, %d)" % (expr, values, where, position)
            return "to_idl_string(%s)" % expr
        if k == "number":
            if NUMBERS[t.name] == "int32_t":
                return "js::to_int32(%s)" % expr
            if NUMBERS[t.name] == "uint32_t":
                return "js::to_uint32(%s)" % expr
            if t.name.startswith("unrestricted"):
                return "js::to_number(%s)" % expr
            return "to_restricted_double(%s, %s, %d)" % (expr, where, position)
        if k == "boolean":
            return "js::to_boolean(%s)" % expr
        if k == "any":
            d = self.defs.get(t.name)
            if d is not None and d.kind == "callback":
                return "to_callback(%s, %s, %s, %d)" % (expr, "true" if t.nullable else "false", where, position)
            if d is not None and d.kind == "callback interface":
                return "to_callback_interface(%s, %s, %s, %d)" % (expr, "true" if t.nullable else "false", where, position)
            return expr
        if k == "object":
            return "to_object_argument(%s, %s, %d)" % (expr, where, position)
        if k == "interface":
            return "unwrap_argument<%s>(%s, &kInfo_%s, %s, %s, %d)" % (
                self.impl_type(t.name), expr, t.name, "true" if t.nullable else "false", where, position)
        if k == "dictionary":
            return "convert_%s(%s, %s)" % (t.name, expr, where)
        if k == "sequence":
            return "to_sequence<%s>(%s, [&](js::Value item) { return %s; }, %s, %d)" % (
                self.cpp(t.inner[0]), expr, self.convert(t.inner[0], "item", where, position), where, position)
        if k == "record":
            return "to_record<%s>(%s, [&](js::Value item) { return %s; }, %s, %d)" % (
                self.cpp(t.inner[1]), expr, self.convert(t.inner[1], "item", where, position), where, position)
        raise KeyError(t.name)

    # Converting C++ back to a script value.
    def to_value(self, t, expr):
        t = self.resolve(t)
        k = self.kind_of(t)
        if k == "interface":
            impl = self.impl_type(t.name)
            return "wrap_value(%s, &kInfo_%s)" % (expr, t.name)
        if k == "sequence":
            return "to_array(%s, [&](const auto& item) { return %s; })" % (expr, self.to_value(t.inner[0], "item"))
        if k == "dictionary":
            return "from_%s(%s)" % (t.name, expr)
        return "to_value(%s)" % expr

    def emit(self):
        h = ["// Generated by bindings/generate.py from bindings/*.idl: what bindings/*.cpp define.",
             "#pragma once", "", '#include "bindings/support.h"', "", "namespace bindings {", ""]
        c = ["// Generated by bindings/generate.py from bindings/*.idl.", "",
             '#include "build/bindings/impl.h"', '#include "bindings/script_host.h"', "", "namespace bindings {", "",
             "using namespace js;", ""]
        # Dictionaries, as structs, base first.
        h.append("namespace dict {")
        done = set()
        def emit_dict(d):
            if d.name in done:
                return
            if d.parent:
                emit_dict(self.defs[d.parent])
            done.add(d.name)
            h.append("struct %s%s {" % (d.name, " : " + d.parent if d.parent else ""))
            for m in d.members:
                cpp = self.cpp(m.type)
                k = self.kind_of(m.type)
                if m.value is not None:
                    if m.value == "null":
                        default = "js::Value::null()" if k == "any" else "{}"
                    elif m.value == "{}":
                        default = "{}"
                    elif m.value.startswith('"'):
                        default = "u" + m.value
                    else:
                        default = m.value
                    h.append("    %s %s = %s;" % (cpp, m.name, default))
                elif k in ("any", "dictionary", "interface", "object") or cpp.startswith("std::optional"):
                    h.append("    %s %s{};" % (cpp, m.name))
                else:
                    h.append("    std::optional<%s> %s;" % (cpp, m.name))
            h.append("};")
        for d in self.dictionaries:
            emit_dict(d)
        h.append("}  // namespace dict")
        h.append("")
        for d in self.dictionaries:
            h.append("dict::%s convert_%s(js::Value v, const char* where);" % (d.name, d.name))
        h.append("")
        # Interface infos.
        for d in self.interfaces + self.namespaces:
            h.append("extern InterfaceInfo kInfo_%s;" % d.name)
        h.append("")
        h.append("void install_interfaces(js::Realm* realm, js::Object* global);")
        h.append("")

        # Dictionary conversions.
        for d in self.dictionaries:
            c.append("dict::%s convert_%s(Value v, const char* where) {" % (d.name, d.name))
            c.append("    dict::%s out;" % d.name)
            if d.parent:
                c.append("    static_cast<dict::%s&>(out) = convert_%s(v, where);" % (d.parent, d.parent))
            c.append("    if (v.is_nullish()) return out;")
            c.append('    if (!v.is_object()) js::throw_type_error(std::string("Failed to execute ") + where + ": parameter is not an object.");')
            c.append("    Object* o = v.as_object();")
            for m in d.members:
                c.append('    if (Value f = o->get(PropertyKey(u"%s")); !f.is_undefined()) out.%s = %s;' % (
                    m.name, m.name, self.convert(m.type, "f", "where", 0)))
                if getattr(m, "required", False):
                    c.append('    else js::throw_type_error(std::string("Failed to execute ") + where + ": required member %s is undefined.");' % m.name)
            c.append("    return out;")
            c.append("}")
            c.append("")

        installs = []
        for d in self.interfaces + self.namespaces:
            self.emit_interface(d, h, c)
            installs.append(d)

        # Install in inheritance order.
        ordered, seen = [], set()
        def visit(d):
            if d.name in seen:
                return
            if d.kind == "interface" and d.parent:
                visit(self.defs[d.parent])
            seen.add(d.name)
            ordered.append(d)
        for d in installs:
            visit(d)
        c.append("void install_interfaces(Realm* realm, Object* global) {")
        for d in ordered:
            c.append("    install_%s(realm, global);" % d.name)
        c.append("}")
        c.append("")
        c.append("}  // namespace bindings")
        h.append("}  // namespace bindings")
        return "\n".join(h) + "\n", "\n".join(tidy_lambdas(c)) + "\n"

    def args_code(self, interface, m, where, c, offset_name="args"):
        """Converts each argument; gives the C++ argument expressions."""
        exprs = []
        required = sum(1 for a in m.args if not a.optional and not a.variadic)
        if required:
            c.append('        if (%s.size() < %d) throw_not_enough_arguments(%s, %d, %s.size());' % (offset_name, required, where, required, offset_name))
        for i, a in enumerate(m.args):
            pos = i + 1
            if a.variadic:
                c.append("        std::vector<%s> a%d;" % (self.cpp(a.type), i))
                c.append("        for (size_t k = %d; k < %s.size(); k++) a%d.push_back(%s);" % (
                    i, offset_name, i, self.convert(a.type, "%s[k]" % offset_name, where, pos)))
                exprs.append("std::move(a%d)" % i)
                continue
            if a.optional and a.default is None and self.kind_of(a.type) not in ("dictionary", "any", "interface"):
                cpp = self.cpp(a.type)
                c.append("        std::optional<%s> a%d;" % (cpp, i))
                c.append("        if (%d < %s.size() && !%s[%d].is_undefined()) a%d = %s;" % (
                    i, offset_name, offset_name, i, i, self.convert(a.type, "%s[%d]" % (offset_name, i), where, pos)))
                exprs.append("a%d" % i)
                continue
            if a.optional and a.default is not None and self.kind_of(a.type) not in ("dictionary", "any"):
                cpp = self.cpp(a.type)
                default = a.default
                if default.startswith('"'):
                    default = "%s(u%s)" % (cpp, default)
                elif default == "null":
                    default = "static_cast<%s>(nullptr)" % cpp if cpp.endswith("*") else "%s{}" % cpp
                else:
                    default = "%s(%s)" % (cpp, default)
                c.append("        %s a%d = %d < %s.size() && !%s[%d].is_undefined() ? %s : %s;" % (
                    cpp, i, i, offset_name, offset_name, i,
                    self.convert(a.type, "%s[%d]" % (offset_name, i), where, pos), default))
                exprs.append("a%d" % i)
                continue
            atype = a.type
            if a.optional and self.kind_of(a.type) == "interface":
                atype = Type(a.type.name, True, a.type.inner, a.type.union)
            c.append("        auto a%d = %s;" % (i, self.convert(atype, "js::arg(%s, %d)" % (offset_name, i), where, pos)))
            exprs.append("a%d" % i)
        return exprs

    def emit_interface(self, d, h, c):
        is_global = "Global" in d.ext
        namespace = d.kind == "namespace"
        impl = self.impl_type(d.name) if not namespace else None
        name = d.name
        parent = d.parent
        c.append("// ---- %s ----" % name)
        c.append("")
        flags = []
        getters = [m for m in d.members if m.kind == "operation" and m.special == "getter"]
        setters = [m for m in d.members if m.kind == "operation" and m.special == "setter"]
        deleters = [m for m in d.members if m.kind == "operation" and m.special == "deleter"]
        info_init = '(u"%s", %s, %s, %s)' % (
            name, "&kInfo_%s" % parent if parent else "nullptr",
            "true" if "LegacyOverrideBuiltIns" in d.ext else "false",
            "true" if "LegacyUnenumerableNamedProperties" in d.ext else "false")
        c.append("InterfaceInfo kInfo_%s%s;" % (name, info_init))
        c.append("")
        c.append("namespace {")
        c.append("")
        c.append("void install_%s(Realm* realm, Object* global) {" % name)
        c.append("    (void)realm;")
        if namespace:
            c.append("    Object* proto = js::make_object();")
            c.append('    proto->define(js::symbols().to_string_tag, Value(js::make_string(u"%s")), js::kConfigurable);' % name)
            c.append('    global->define(PropertyKey(u"%s"), Value(proto));' % name)
            target = "proto"
        else:
            parent_proto = "prototype_of(&kInfo_%s)" % parent if parent else "realm->object_prototype"
            if is_global:
                c.append("    Object* proto = js::make_object(%s);" % parent_proto)
            else:
                c.append("    Object* proto = js::make_object(%s);" % parent_proto)
            ctor_member = next((m for m in d.members if m.kind == "constructor"), None)
            where = '"\'%s\'"' % name
            ctor_len = sum(1 for a in ctor_member.args if not a.optional and not a.variadic) if ctor_member else 0
            c.append("    NativeFunction* ctor = js::make_function(u\"%s\", %d, [](NativeFunction&, Value, Args args, Object* new_target) -> Value {" % (name, ctor_len))
            if ctor_member:
                c.append('        if (!new_target) js::throw_type_error("Failed to construct \'%s\': Please use the \'new\' operator, this DOM object constructor cannot be called as a function.");' % name)
                c.append("        const char* where = \"construct '%s'\";" % name)
                exprs = self.args_code(d, ctor_member, "where", c)
                c.append("        %s* impl = %s_construct(%s);" % (impl, name, ", ".join(exprs)))
                c.append("        return wrap_new(impl, &kInfo_%s, new_target);" % name)
            else:
                c.append('        js::throw_type_error("Illegal constructor");')
            parent_ctor = "constructor_of(&kInfo_%s)" % parent if parent else "nullptr"
            c.append("    }, true, %s);" % parent_ctor)
            c.append('    ctor->define(PropertyKey(u"prototype"), Value(proto), 0);')
            c.append('    proto->define(PropertyKey(u"constructor"), Value(ctor));')
            c.append('    proto->define(js::symbols().to_string_tag, Value(js::make_string(u"%s")), js::kConfigurable);' % name)
            c.append("    register_interface(&kInfo_%s, proto, ctor);" % name)
            if "LegacyNoInterfaceObject" not in d.ext:
                c.append('    global->define(PropertyKey(u"%s"), Value(ctor));' % name)
            # A [Global] interface's members are on the global object.
            target = "global" if is_global else "proto"
            if is_global:
                c.append("    global->set_prototype_of(proto);")

        for m in d.members:
            if m.kind == "const":
                value = m.value
                c.append('    for (Object* o : {static_cast<Object*>(proto), static_cast<Object*>(%s)}) o->define(PropertyKey(u"%s"), Value(%s), js::kEnumerable);' % (
                    "proto" if namespace else "ctor", m.name, value))
            elif m.kind == "attribute":
                self.emit_attribute(d, m, impl, target if not m.static else "ctor", c, namespace)
            elif m.kind == "operation" and m.name and not m.special:
                self.emit_operation(d, m, impl, target if not m.static else "ctor", c, namespace)
            elif m.kind == "operation" and m.special and m.name:
                self.emit_operation(d, m, impl, target, c, namespace)
            elif m.kind == "stringifier" or (m.kind == "attribute" and m.stringifier):
                pass
            elif m.kind == "iterable":
                if m.key_type is None:
                    # Value iterators reuse Array.prototype's methods.
                    c.append("    install_value_iterable(proto);")
                else:
                    c.append("    install_pair_iterable(proto, &kInfo_%s, [](dom::ScriptWrappable* self, size_t i) { return %s_pair_at(*static_cast<%s*>(self), i); });" % (name, name, impl))
                    h.append("std::optional<std::pair<js::Value, js::Value>> %s_pair_at(%s& self, size_t index);" % (name, impl))
        # stringifier
        for m in d.members:
            if m.kind == "stringifier":
                c.append('    js::define_method(proto, PropertyKey(u"toString"), 0, [](NativeFunction&, Value self, Args, Object*) -> Value {')
                c.append('        auto* impl = this_impl<%s>(self, &kInfo_%s, "toString");' % (impl, name))
                c.append("        return to_value(%s_stringify(*impl));" % name)
                c.append("    });")
                h.append("std::u16string %s_stringify(%s& self);" % (name, impl))
            elif m.kind == "attribute" and m.stringifier:
                c.append('    js::define_method(proto, PropertyKey(u"toString"), 0, [](NativeFunction&, Value self, Args, Object*) -> Value {')
                c.append('        auto* impl = this_impl<%s>(self, &kInfo_%s, "toString");' % (impl, name))
                c.append("        return to_value(%s_get_%s(*impl));" % (name, m.name))
                c.append("    });")
        # Indexed and named properties.
        for g in getters:
            if self.kind_of(g.args[0].type) == "number":
                c.append("    kInfo_%s.indexed_getter = [](dom::ScriptWrappable* self, uint32_t i) -> std::optional<Value> {" % name)
                c.append("        auto r = %s_%s(*static_cast<%s*>(self), i);" % (name, g.name or "indexed_get", impl))
                c.append("        if (!r) return std::nullopt;")
                c.append("        return %s;" % self.to_value(g.type, "r"))
                c.append("    };")
                c.append("    kInfo_%s.length = [](dom::ScriptWrappable* self) -> uint32_t { return %s_get_length(*static_cast<%s*>(self)); };" % (name, name, impl))
                # Web IDL 3.7.9: an indexed getter makes it iterable as an array is.
                if not any(m.kind == "iterable" for m in d.members):
                    c.append("    proto->define(js::symbols().iterator, js::current_realm()->array_prototype->get(PropertyKey(u\"values\")), js::kWritable | js::kConfigurable);")
                if not g.name:
                    h.append("%s %s_indexed_get(%s& self, uint32_t index);" % (self.cpp(g.type), name, impl))
            else:
                fn = g.name or "named_get"
                c.append("    kInfo_%s.named_getter = [](dom::ScriptWrappable* self, const std::u16string& n) -> std::optional<Value> {" % name)
                c.append("        auto r = %s_%s(*static_cast<%s*>(self), n);" % (name, fn, impl))
                if self.kind_of(g.type) == "string":
                    c.append("        if (!r) return std::nullopt;")
                    c.append("        return to_value(*r);")
                elif self.kind_of(g.type) == "any":
                    c.append("        if (r.is_undefined()) return std::nullopt;")
                    c.append("        return r;")
                else:
                    c.append("        if (!r) return std::nullopt;")
                    c.append("        return %s;" % self.to_value(g.type, "r"))
                c.append("    };")
                c.append("    kInfo_%s.supported_names = [](dom::ScriptWrappable* self) { return %s_supported_names(*static_cast<%s*>(self)); };" % (name, name, impl))
                h.append("std::vector<std::u16string> %s_supported_names(%s& self);" % (name, impl))
                if not g.name:
                    ret = "std::optional<std::u16string>" if self.kind_of(g.type) == "string" else self.cpp(g.type)
                    h.append("%s %s_named_get(%s& self, const std::u16string& name);" % (ret, name, impl))
        for s in setters:
            c.append("    kInfo_%s.named_setter = [](dom::ScriptWrappable* self, const std::u16string& n, Value v) {" % name)
            c.append("        %s_named_set(*static_cast<%s*>(self), n, %s);" % (name, impl, self.convert(s.args[1].type, "v", '"set"', 2)))
            c.append("    };")
            h.append("void %s_named_set(%s& self, const std::u16string& name, %s value);" % (name, impl, self.cpp(s.args[1].type, True)))
        for dl in deleters:
            c.append("    kInfo_%s.named_deleter = [](dom::ScriptWrappable* self, const std::u16string& n) { %s_named_delete(*static_cast<%s*>(self), n); };" % (name, name, impl))
            h.append("void %s_named_delete(%s& self, const std::u16string& name);" % (name, impl))
        c.append("}")
        c.append("")
        c.append("}  // namespace")
        c.append("")

    def self_type(self, d, m):
        return getattr(m, "mixin_impl", None) or self.impl_type(d.name)

    def fn_name(self, d, m):
        return getattr(m, "mixin", None) or d.name

    def emit_attribute(self, d, m, impl, target, c, namespace):
        name = d.name
        self_impl = self.self_type(d, m)
        fname = self.fn_name(d, m)
        reflect = m.ext.get("Reflect")
        event_handler = m.type.name in ("EventHandler", "OnErrorEventHandler", "OnBeforeUnloadEventHandler")
        where = '"%s"' % m.name
        if m.static:
            getter_self = ""
        c.append('    {')
        c.append('        NativeFunction* get = js::make_function(u"get %s", 0, [](NativeFunction&, Value self, Args, Object*) -> Value {' % m.name)
        if m.static:
            c.append("            (void)self;")
            c.append("            return %s;" % self.to_value(m.type, "%s_static_get_%s()" % (fname, m.name)))
            self.header_decl(("%s %s_static_get_%s();" % (self.cpp(m.type), fname, m.name)))
        elif namespace:
            c.append("            (void)self;")
            c.append("            return %s;" % self.to_value(m.type, "%s_get_%s()" % (fname, m.name)))
            self.header_decl("%s %s_get_%s();" % (self.cpp(m.type), fname, m.name))
        else:
            c.append('            auto* impl = this_impl<%s>(self, &kInfo_%s, "%s");' % (self_impl, name, m.name))
            if event_handler:
                c.append('            return get_event_handler(*impl, u"%s");' % m.name)
            elif reflect:
                content = m.m_reflect if hasattr(m, "m_reflect") else (reflect if isinstance(reflect, str) and reflect is not True else m.name.lower())
                c.append("            return %s;" % self.reflect_get(m, content))
            elif "ReflectURL" in m.ext:
                content = m.ext["ReflectURL"] if m.ext["ReflectURL"] is not True else m.name.lower()
                c.append('            return reflect_url(*impl, U"%s");' % content)
            else:
                c.append("            return %s;" % self.to_value(m.type, "%s_get_%s(*impl)" % (fname, m.name)))
                self.header_decl("%s %s_get_%s(%s& self);" % (self.cpp(m.type), fname, m.name, self_impl))
        c.append("        });")
        setter = "Value()"
        if not m.readonly or "PutForwards" in m.ext or "Replaceable" in m.ext:
            c.append('        NativeFunction* set = js::make_function(u"set %s", 1, [](NativeFunction&, Value self, Args args, Object*) -> Value {' % m.name)
            if m.static or namespace:
                c.append("            (void)self;")
            if "PutForwards" in m.ext:
                c.append('            auto* impl = this_impl<%s>(self, &kInfo_%s, "%s");' % (self_impl, name, m.name))
                c.append("            Value target = %s;" % self.to_value(m.type, "%s_get_%s(*impl)" % (fname, m.name)))
                c.append('            js::set_or_throw(target.as_object(), PropertyKey(u"%s"), js::arg(args, 0));' % m.ext["PutForwards"])
            elif "Replaceable" in m.ext:
                c.append('            if (self.is_object()) js::create_data_property(self.as_object(), PropertyKey(u"%s"), js::arg(args, 0));' % m.name)
            elif m.static:
                c.append("            %s_static_set_%s(%s);" % (fname, m.name, self.convert(m.type, "js::arg(args, 0)", where, 1)))
                self.header_decl("void %s_static_set_%s(%s value);" % (fname, m.name, self.cpp(m.type, True)))
            else:
                c.append('            auto* impl = this_impl<%s>(self, &kInfo_%s, "%s");' % (self_impl, name, m.name))
                if event_handler:
                    c.append('            set_event_handler(*impl, u"%s", js::arg(args, 0));' % m.name)
                elif reflect:
                    content = reflect if isinstance(reflect, str) and reflect is not True else m.name.lower()
                    c.append("            %s;" % self.reflect_set(m, content))
                elif "ReflectURL" in m.ext:
                    content = m.ext["ReflectURL"] if m.ext["ReflectURL"] is not True else m.name.lower()
                    c.append('            impl->set_attribute(U"%s", to_dom(to_idl_string(js::arg(args, 0))));' % content)
                else:
                    c.append("            %s_set_%s(*impl, %s);" % (fname, m.name, self.convert(m.type, "js::arg(args, 0)", where, 1)))
                    self.header_decl("void %s_set_%s(%s& self, %s value);" % (fname, m.name, self_impl, self.cpp(m.type, True)))
            c.append("            return Value();")
            c.append("        });")
            setter = "Value(set)"
        c.append('        %s->define_accessor(PropertyKey(u"%s"), Value(get), %s, js::kEnumerable | js::kConfigurable);' % (target, m.name, setter))
        c.append("    }")

    def reflect_get(self, m, content):
        k = self.kind_of(m.type)
        if k == "boolean":
            return 'Value(impl->has_attribute(U"%s"))' % content
        if k == "number":
            return 'reflect_long(*impl, U"%s", %s)' % (content, m.ext.get("ReflectDefault", "0"))
        if m.type.nullable:
            return 'reflect_nullable_string(*impl, U"%s")' % content
        return 'Value(js::make_string(from_dom(impl->attribute(U"%s").value_or(U""))))' % content

    def reflect_set(self, m, content):
        k = self.kind_of(m.type)
        if k == "boolean":
            return ('if (js::to_boolean(js::arg(args, 0))) impl->set_attribute(U"%s", U""); else impl->remove_attribute(U"%s")' % (content, content))
        if k == "number":
            return 'impl->set_attribute(U"%s", to_dom(js::number_to_string(js::to_int32(js::arg(args, 0)))))' % content
        if m.type.nullable:
            return ('if (js::arg(args, 0).is_null()) impl->remove_attribute(U"%s"); else impl->set_attribute(U"%s", to_dom(to_idl_string(js::arg(args, 0))))' % (content, content))
        return 'impl->set_attribute(U"%s", to_dom(to_idl_string(js::arg(args, 0))))' % content

    pending_decls = []

    def header_decl(self, line):
        Generator.pending_decls.append(line)

    def emit_operation(self, d, m, impl, target, c, namespace):
        name = d.name
        self_impl = self.self_type(d, m)
        fname = self.fn_name(d, m)
        length = sum(1 for a in m.args if not a.optional and not a.variadic)
        where = '"\'%s\' on \'%s\'"' % (m.name, name)
        c.append('    js::define_method(%s, PropertyKey(u"%s"), %d, [](NativeFunction&, Value self, Args args, Object*) -> Value {' % (target, m.name, length))
        c.append("        (void)self;")
        c.append("        const char* where = %s;" % where)
        exprs = []
        if not (m.static or namespace):
            c.append('        auto* impl = this_impl<%s>(self, &kInfo_%s, "%s");' % (self_impl, name, m.name))
        exprs = self.args_code(d, m, "where", c)
        call_args = ", ".join((["*impl"] if not (m.static or namespace) else []) + exprs)
        prefix = "static_" if m.static else ""
        fn = "%s_%s%s" % (fname, prefix, m.name)
        if self.kind_of(m.type) == "undefined":
            c.append("        %s(%s);" % (fn, call_args))
            c.append("        return Value();")
        else:
            c.append("        return %s;" % self.to_value(m.type, "%s(%s)" % (fn, call_args)))
        c.append("    });")
        params = ([self_impl + "& self"] if not (m.static or namespace) else [])
        for i, a in enumerate(m.args):
            if a.variadic:
                params.append("std::vector<%s> a%d" % (self.cpp(a.type), i))
            elif a.optional and a.default is None and self.kind_of(a.type) not in ("dictionary", "any", "interface"):
                params.append("std::optional<%s> a%d" % (self.cpp(a.type), i))
            else:
                params.append("%s a%d" % (self.cpp(a.type, True), i))
        ret = self.cpp(m.type) if self.kind_of(m.type) != "dictionary" else "dict::" + m.type.name
        self.header_decl("%s %s(%s);" % (ret, fn, ", ".join(params)))


def tidy_lambdas(lines):
    """Leaves out the names of a binding lambda's parameters and the
    `where` it doesn't use, so the C++ compiles without warnings."""
    out = list(lines)
    for i, line in enumerate(out):
        if line is None or "[](NativeFunction&" not in line:
            continue
        depth = line.count("{") - line.count("}")
        j = i
        while depth > 0 and j + 1 < len(out):
            j += 1
            depth += out[j].count("{") - out[j].count("}")
        body = "\n".join(out[i + 1:j + 1])
        for decl, name in (("Args args", "args"), ("Object* new_target", "new_target")):
            if decl in out[i] and not re.search(r"\b%s\b" % name, body):
                out[i] = out[i].replace(decl, decl.split()[0])
        for k in range(i + 1, j + 1):
            if out[k].strip().startswith("const char* where =") and \
                    len(re.findall(r"\bwhere\b", body)) == 1:
                out[k] = None
    return [l for l in out if l is not None]


def main():
    defs = []
    for path in sys.argv[1:]:
        with open(path) as f:
            defs.extend(Parser(tokenise(f.read())).definitions())
    g = Generator(defs)
    header, source = g.emit()
    # Constructors' declarations.
    for d in g.interfaces:
        ctor = next((m for m in d.members if m.kind == "constructor"), None)
        if ctor:
            params = []
            for i, a in enumerate(ctor.args):
                if a.variadic:
                    params.append("std::vector<%s> a%d" % (g.cpp(a.type), i))
                elif a.optional and a.default is None and g.kind_of(a.type) not in ("dictionary", "any", "interface"):
                    params.append("std::optional<%s> a%d" % (g.cpp(a.type), i))
                else:
                    params.append("%s a%d" % (g.cpp(a.type, True), i))
            Generator.pending_decls.append("%s* %s_construct(%s);" % (g.impl_type(d.name), d.name, ", ".join(params)))
    decls = []
    for line in Generator.pending_decls:
        if line not in decls:
            decls.append(line)
    header = header.replace("void install_interfaces(js::Realm* realm, js::Object* global);",
                            "\n".join(decls) + "\n\nvoid install_interfaces(js::Realm* realm, js::Object* global);")
    os.makedirs("build/bindings", exist_ok=True)
    def write(path, text):
        if os.path.exists(path) and open(path).read() == text:
            return
        with open(path, "w") as f:
            f.write(text)
    write("build/bindings/impl.h", header)
    write("build/bindings/generated.cpp", source)


main()
