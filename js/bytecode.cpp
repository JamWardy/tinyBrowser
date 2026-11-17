#include "js/bytecode.h"

#include <cstdio>
#include <set>

#include "js/runtime.h"

namespace js {

std::u16string shared_function_name(const SharedFunctionInfo* f);  // compiler.cpp

namespace {

const char* kNames[] = {
#define V(name, ...) #name,
    BYTECODE_LIST(V)
#undef V
};

const char* kRuntimeNames[] = {
#define V(name) #name,
    RUNTIME_LIST(V)
#undef V
};

using OT = OperandType;
const std::vector<OperandType> kOperands[] = {
#define V(name, ...) std::vector<OperandType>{__VA_ARGS__},
#define Reg OT::Reg
#define RegCount OT::RegCount
#define UImm OT::UImm
#define Imm OT::Imm
#define Idx OT::Idx
#define Flag OT::Flag
    BYTECODE_LIST(V)
#undef Reg
#undef RegCount
#undef UImm
#undef Imm
#undef Idx
#undef Flag
#undef V
};

std::set<const BytecodeArray*>& registry() {
    static auto* r = new std::set<const BytecodeArray*>;
    return *r;
}

bool is_jump(Bytecode b) {
    switch (b) {
    case Bytecode::Jump: case Bytecode::JumpConstant: case Bytecode::JumpLoop:
    case Bytecode::JumpIfTrue: case Bytecode::JumpIfTrueConstant:
    case Bytecode::JumpIfFalse: case Bytecode::JumpIfFalseConstant:
    case Bytecode::JumpIfToBooleanTrue: case Bytecode::JumpIfToBooleanTrueConstant:
    case Bytecode::JumpIfToBooleanFalse: case Bytecode::JumpIfToBooleanFalseConstant:
    case Bytecode::JumpIfNull: case Bytecode::JumpIfNullConstant:
    case Bytecode::JumpIfUndefined: case Bytecode::JumpIfUndefinedConstant:
    case Bytecode::JumpIfNotUndefined: case Bytecode::JumpIfNotUndefinedConstant:
    case Bytecode::JumpIfUndefinedOrNull: case Bytecode::JumpIfUndefinedOrNullConstant:
    case Bytecode::JumpIfNotUndefinedOrNull: case Bytecode::JumpIfNotUndefinedOrNullConstant: return true;
    default: return false;
    }
}

bool is_constant_jump(Bytecode b) {
    return is_jump(b) && b != Bytecode::JumpLoop && std::string(bytecode_name(b)).ends_with("Constant");
}

// An instruction that only loads the accumulator, with no other effect.
bool is_pure_load(Bytecode b) {
    switch (b) {
    case Bytecode::LdaZero: case Bytecode::LdaSmi: case Bytecode::LdaUndefined: case Bytecode::LdaNull:
    case Bytecode::LdaTheHole: case Bytecode::LdaTrue: case Bytecode::LdaFalse: case Bytecode::LdaConstant:
    case Bytecode::Ldar: return true;
    default: return false;
    }
}

bool is_star(Bytecode b) { return b == Bytecode::Star || (b >= Bytecode::Star0 && b <= Bytecode::Star15); }

int64_t read_operand(const std::vector<uint8_t>& code, size_t at, int scale, bool is_signed) {
    uint32_t v = 0;
    for (int i = 0; i < scale; i++) v |= static_cast<uint32_t>(code[at + i]) << (8 * i);
    if (!is_signed) return v;
    if (scale == 1) return static_cast<int8_t>(v);
    if (scale == 2) return static_cast<int16_t>(v);
    return static_cast<int32_t>(v);
}

int scale_for(int64_t v, bool is_signed) {
    if (is_signed) return v >= -128 && v <= 127 ? 1 : v >= -32768 && v <= 32767 ? 2 : 4;
    return v < 256 ? 1 : v < 65536 ? 2 : 4;
}

std::string register_name(const BytecodeArray& code, int64_t r) {
    switch (r) {
    case kThisRegister: return "<this>";
    case kClosureRegister: return "<closure>";
    case kNewTargetRegister: return "<new.target>";
    case kContextRegister: return "<context>";
    }
    if (r < kFirstParameterRegister + code.parameter_count) return "a" + std::to_string(r - kFirstParameterRegister);
    return "r" + std::to_string(r - kFirstParameterRegister - code.parameter_count);
}

std::string escape(const std::u16string& s) {
    std::string out;
    for (char16_t c : s) {
        if (c == '\n') out += "\\n";
        else if (c >= 0x20 && c < 0x7f) out += static_cast<char>(c);
        else {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04X", c);
            out += buf;
        }
    }
    return out;
}

std::string describe_constant(const BytecodeArray::Constant& c) {
    using K = BytecodeArray::Constant::Kind;
    switch (c.kind) {
    case K::Value:
        if (c.value.is_string()) {
            const auto& t = c.value.as_string()->text;
            return "<String[" + std::to_string(t.size()) + "]: #" + escape(t) + ">";
        }
        if (c.value.is_number()) return "<HeapNumber " + to_utf8(number_to_string(c.value.as_number())) + ">";
        return "<value>";
    case K::Function: return "<SharedFunctionInfo " + escape(shared_function_name(c.function)) + ">";
    case K::Node: return "<site>";
    case K::JumpTable: return "<jump table entry: @ " + std::to_string(c.offset) + ">";
    case K::Offset: return "<jump offset " + std::to_string(c.offset) + ">";
    }
    return "";
}

}  // namespace

const char* bytecode_name(Bytecode b) { return kNames[static_cast<int>(b)]; }
const std::vector<OperandType>& operand_types(Bytecode b) { return kOperands[static_cast<int>(b)]; }
const char* runtime_name(Runtime r) { return kRuntimeNames[static_cast<int>(r)]; }

// ---- BytecodeArray ----

BytecodeArray::BytecodeArray() { registry().insert(this); }
BytecodeArray::~BytecodeArray() { registry().erase(this); }

const BytecodeArray::Handler* BytecodeArray::handler_for(uint32_t offset) const {
    // Inner tries end first, so are listed first.
    for (const Handler& h : handlers)
        if (offset >= h.start && offset < h.end) return &h;
    return nullptr;
}

BytecodeArray::Position BytecodeArray::position_at(uint32_t offset) const {
    Position found{0, 0, 0};
    for (const Position& p : positions) {
        if (p.offset > offset) break;
        found = p;
    }
    return found;
}

std::u16string BytecodeArray::callee_name_at(uint32_t offset) const {
    for (const auto& [at, name] : callee_names)
        if (at == offset) return name;
    return u"(intermediate value)";
}

void BytecodeArray::trace(Tracer& t) const {
    for (const Constant& c : constants) t.mark(c.value);
}

void trace_bytecode_arrays(Tracer& t) {
    for (const BytecodeArray* a : registry()) a->trace(t);
}

// ---- Disassembly ----

std::string disassemble(const BytecodeArray& code, const std::u16string& name) {
    std::string out = "[generated bytecode for function: " + escape(name) + "]\n";
    out += "Bytecode length: " + std::to_string(code.code.size()) + "\n";
    out += "Parameter count " + std::to_string(code.parameter_count + 1) + "\n";
    out += "Register count " + std::to_string(code.register_count - kFirstParameterRegister - code.parameter_count) + "\n";
    out += "Frame size " + std::to_string(code.register_count * sizeof(Value)) + "\n";
    size_t pos_index = 0;
    for (size_t at = 0; at < code.code.size();) {
        size_t start = at;
        int scale = 1;
        auto op = static_cast<Bytecode>(code.code[at]);
        if (op == Bytecode::Wide || op == Bytecode::ExtraWide) {
            scale = op == Bytecode::Wide ? 2 : 4;
            op = static_cast<Bytecode>(code.code[++at]);
        }
        size_t opcode_at = at++;
        std::string position = "         ";
        while (pos_index < code.positions.size() && code.positions[pos_index].offset < start) pos_index++;
        if (pos_index < code.positions.size() && code.positions[pos_index].offset == start) {
            char buf[32];
            std::snprintf(buf, sizeof buf, "%3d:%-3d S>", code.positions[pos_index].line, code.positions[pos_index].column);
            position = buf;
        }
        std::string operands;
        const auto& types = operand_types(op);
        int64_t previous_register = 0;
        for (size_t i = 0; i < types.size(); i++) {
            int64_t v = read_operand(code.code, at, scale, types[i] == OperandType::Imm);
            at += scale;
            if (!operands.empty()) operands += ", ";
            switch (types[i]) {
            case OperandType::Reg:
                operands += register_name(code, v);
                previous_register = v;
                break;
            case OperandType::RegCount:
                // The register list the previous operand starts.
                operands.erase(operands.size() - 2);
                operands.erase(operands.rfind(register_name(code, previous_register)));
                if (v == 0) operands += "()";
                else if (v == 1) operands += register_name(code, previous_register);
                else operands += register_name(code, previous_register) + "-" + register_name(code, previous_register + v - 1);
                break;
            case OperandType::Flag: operands += "#" + std::to_string(v); break;
            default: operands += "[" + std::to_string(v) + "]"; break;
            }
        }
        if (is_jump(op)) {
            int64_t target;
            if (is_constant_jump(op)) {
                int64_t k = read_operand(code.code, opcode_at + 1, scale, false);
                target = opcode_at + code.constants[k].offset;
            } else {
                int64_t d = read_operand(code.code, opcode_at + 1, scale, false);
                target = op == Bytecode::JumpLoop ? static_cast<int64_t>(opcode_at) - d : static_cast<int64_t>(opcode_at) + d;
            }
            operands += " (@ " + std::to_string(target) + ")";
        }
        if (op == Bytecode::CallRuntime) {
            int64_t id = read_operand(code.code, opcode_at + 1, scale, false);
            operands.replace(0, operands.find(','), std::string("[") + runtime_name(static_cast<Runtime>(id)) + "]");
        }
        std::string bytes;
        for (size_t i = start; i < at; i++) {
            char buf[4];
            std::snprintf(buf, sizeof buf, "%02x ", code.code[i]);
            bytes += buf;
        }
        std::string mnemonic = bytecode_name(op);
        if (scale == 2) mnemonic += ".Wide";
        if (scale == 4) mnemonic += ".ExtraWide";
        char line[256];
        std::snprintf(line, sizeof line, "%s @ %4zu : %-20s %s %s\n", position.c_str(), start, bytes.c_str(),
                      mnemonic.c_str(), operands.c_str());
        out += line;
    }
    out += "Constant pool (size = " + std::to_string(code.constants.size()) + ")\n";
    for (size_t i = 0; i < code.constants.size(); i++)
        out += "           " + std::to_string(i) + ": " + describe_constant(code.constants[i]) + "\n";
    out += "Handler Table (size = " + std::to_string(code.handlers.size()) + ")\n";
    if (!code.handlers.empty()) out += "   from   to       hdlr (context register)\n";
    for (const auto& h : code.handlers) {
        char line[128];
        std::snprintf(line, sizeof line, "  (%4u,%4u)  ->  %4u (%s)\n", h.start, h.end, h.handler,
                      register_name(code, h.context_register).c_str());
        out += line;
    }
    out += "Source Position Table (size = " + std::to_string(code.positions.size()) + ")\n";
    return out;
}

// ---- BytecodeBuilder ----

BytecodeBuilder::BytecodeBuilder(uint32_t parameter_count) : code_(std::make_unique<BytecodeArray>()) {
    code_->parameter_count = parameter_count;
}
BytecodeBuilder::~BytecodeBuilder() = default;

void BytecodeBuilder::emit(Bytecode b, std::initializer_list<int64_t> operands) {
    if (dead_) return;
    const auto& types = operand_types(b);
    // A load the next load overwrites is left out.
    if (is_pure_load(b) && last_.valid && is_pure_load(last_.op)) {
        code_->code.resize(last_.start);
        last_.valid = false;
    }
    int scale = 1;
    size_t i = 0;
    for (int64_t v : operands) scale = std::max(scale, scale_for(v, types[i++] == OperandType::Imm));
    size_t start = code_->code.size();
    if (position_pending_) {
        if (!code_->positions.empty() && code_->positions.back().offset == start)
            code_->positions.back() = {static_cast<uint32_t>(start), pending_line_, pending_column_};
        else
            code_->positions.push_back({static_cast<uint32_t>(start), pending_line_, pending_column_});
        position_pending_ = false;
    }
    if (scale == 2) code_->code.push_back(static_cast<uint8_t>(Bytecode::Wide));
    if (scale == 4) code_->code.push_back(static_cast<uint8_t>(Bytecode::ExtraWide));
    code_->code.push_back(static_cast<uint8_t>(b));
    for (int64_t v : operands) {
        uint32_t u = static_cast<uint32_t>(v);
        for (int k = 0; k < scale; k++) code_->code.push_back(static_cast<uint8_t>(u >> (8 * k)));
    }
    last_ = {true, b, operands.size() ? *operands.begin() : 0, start};
    if (b == Bytecode::Return || b == Bytecode::Throw || b == Bytecode::ReThrow || b == Bytecode::JumpLoop) dead_ = true;
}

void BytecodeBuilder::load_register(uint32_t r) {
    // Star r; Ldar r: the value is still in the accumulator.
    if (last_.valid && is_star(last_.op)) {
        int64_t stored = last_.op == Bytecode::Star ? last_.operand
                                                    : static_cast<int64_t>(last_.op) - static_cast<int64_t>(Bytecode::Star0) +
                                                          kFirstParameterRegister + code_->parameter_count;
        if (stored == r) return;
    }
    emit(Bytecode::Ldar, {r});
}

void BytecodeBuilder::store_register(uint32_t r) {
    // Ldar r; Star r: it's there already.
    if (last_.valid && last_.op == Bytecode::Ldar && last_.operand == r) return;
    uint32_t first_local = kFirstParameterRegister + code_->parameter_count;
    if (r >= first_local && r < first_local + 16) {
        emit(static_cast<Bytecode>(static_cast<int>(Bytecode::Star0) + (r - first_local)));
        return;
    }
    emit(Bytecode::Star, {r});
}

void BytecodeBuilder::jump(Bytecode b, Label& target) {
    if (dead_) return;
    size_t here = code_->code.size();
    if (target.bound >= 0) {
        // Backward: only an unconditional JumpLoop.
        int64_t d = static_cast<int64_t>(here) - target.bound;
        int scale = scale_for(d, false);
        if (scale > 1) scale = scale_for(d + 1, false);  // the prefix moves the opcode on
        emit(Bytecode::JumpLoop, {d + (scale > 1 ? 1 : 0)});
        return;
    }
    // Forward: a constant is reserved for the offset, in case it doesn't
    // fit the operand once it's known, and the operand is made wide
    // enough to hold the constant's index.
    uint32_t k = add_constant({BytecodeArray::Constant::Kind::Offset, Value(), nullptr, nullptr, 0});
    emit(b, {static_cast<int64_t>(k)});
    // The operand's bytes now hold k; patch_jump overwrites them.
    int scale = scale_for(k, false);
    size_t opcode_at = code_->code.size() - 1 - scale;
    (void)here;
    target.jumps.push_back({opcode_at, scale});
    last_.valid = false;
    if (b == Bytecode::Jump) dead_ = true;
}

void BytecodeBuilder::patch_jump(size_t at, int scale, size_t target) {
    // The reserved constant's index, still in the operand.
    uint32_t k = static_cast<uint32_t>(read_operand(code_->code, at + 1, scale, false));
    uint32_t d = static_cast<uint32_t>(target - at);
    uint32_t value = d;
    if (scale_for(d, false) > scale) {
        code_->code[at] = static_cast<uint8_t>(static_cast<int>(code_->code[at]) + 1);  // its Constant form
        code_->constants[k].offset = d;
        value = k;
    }
    for (int i = 0; i < scale; i++) code_->code[at + 1 + i] = static_cast<uint8_t>(value >> (8 * i));
}

void BytecodeBuilder::bind(Label& label) {
    label.bound = static_cast<int>(code_->code.size());
    // Only jumps make a label reachable from dead code.
    if (!label.jumps.empty()) dead_ = false;
    for (auto [at, scale] : label.jumps) patch_jump(at, scale, label.bound);
    label.jumps.clear();
    last_.valid = false;
}

size_t BytecodeBuilder::boundary() {
    last_.valid = false;
    return code_->code.size();
}

uint32_t BytecodeBuilder::add_constant(BytecodeArray::Constant c) {
    code_->constants.push_back(c);
    return static_cast<uint32_t>(code_->constants.size() - 1);
}

uint32_t BytecodeBuilder::add_value(Value v) {
    // Numbers and strings are shared within a function.
    for (size_t i = 0; i < code_->constants.size(); i++) {
        const auto& c = code_->constants[i];
        if (c.kind != BytecodeArray::Constant::Kind::Value) continue;
        if (v.is_number() && c.value.is_number() && same_value(v, c.value)) return static_cast<uint32_t>(i);
        if (v.is_string() && c.value.is_string() && v.as_string()->text == c.value.as_string()->text)
            return static_cast<uint32_t>(i);
    }
    return add_constant({BytecodeArray::Constant::Kind::Value, v, nullptr, nullptr, 0});
}

uint32_t BytecodeBuilder::add_string(const std::u16string& s) {
    for (size_t i = 0; i < code_->constants.size(); i++) {
        const auto& c = code_->constants[i];
        if (c.kind == BytecodeArray::Constant::Kind::Value && c.value.is_string() && c.value.as_string()->text == s)
            return static_cast<uint32_t>(i);
    }
    return add_constant({BytecodeArray::Constant::Kind::Value, Value(make_string(s)), nullptr, nullptr, 0});
}

uint32_t BytecodeBuilder::add_jump_table(size_t n) {
    uint32_t first = static_cast<uint32_t>(code_->constants.size());
    for (size_t i = 0; i < n; i++) add_constant({BytecodeArray::Constant::Kind::JumpTable, Value(), nullptr, nullptr, 0});
    return first;
}

void BytecodeBuilder::bind_table_entry(uint32_t table, size_t i) {
    dead_ = false;
    code_->constants[table + i].offset = static_cast<uint32_t>(boundary());
}

void BytecodeBuilder::set_position(int line, int column) {
    position_pending_ = true;
    pending_line_ = line;
    pending_column_ = column;
}

void BytecodeBuilder::set_callee_name(const std::u16string& name) {
    code_->callee_names.push_back({static_cast<uint32_t>(code_->code.size()), name});
}

void BytecodeBuilder::add_handler(size_t start, size_t end, size_t handler, uint32_t context_register) {
    // The handler table reaches what follows.
    dead_ = false;
    code_->handlers.push_back({static_cast<uint32_t>(start), static_cast<uint32_t>(end), static_cast<uint32_t>(handler),
                               context_register});
}

std::unique_ptr<BytecodeArray> BytecodeBuilder::finish(uint32_t register_count) {
    code_->register_count = register_count;
    return std::move(code_);
}

}  // namespace js
