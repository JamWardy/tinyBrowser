#pragma once

// The bytecode, as V8's Ignition has it: a register machine with an
// accumulator. Each instruction is an opcode byte and its operands;
// operands are one byte unless a Wide or ExtraWide prefix makes them
// two or four.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "js/value.h"

namespace js {

struct SharedFunctionInfo;

// Operand types: a register, a register count, an unsigned or signed
// immediate, a constant pool index, or a flag.
enum class OperandType : uint8_t { Reg, RegCount, UImm, Imm, Idx, Flag };

// Each bytecode: its name and operand types. The accumulator is an
// implicit input and output wherever the comment says acc.
#define BYTECODE_LIST(V)                                                                  \
    V(Wide)                                                                               \
    V(ExtraWide)                                                                          \
    /* Loading the accumulator */                                                         \
    V(LdaZero)                                                                            \
    V(LdaSmi, Imm)                                                                        \
    V(LdaUndefined)                                                                       \
    V(LdaNull)                                                                            \
    V(LdaTheHole)                                                                         \
    V(LdaTrue)                                                                            \
    V(LdaFalse)                                                                           \
    V(LdaConstant, Idx)                                                                   \
    /* Registers */                                                                       \
    V(Ldar, Reg)                                                                          \
    V(Star, Reg)                                                                          \
    V(Star0) V(Star1) V(Star2) V(Star3) V(Star4) V(Star5) V(Star6) V(Star7)               \
    V(Star8) V(Star9) V(Star10) V(Star11) V(Star12) V(Star13) V(Star14) V(Star15)         \
    V(Mov, Reg, Reg)                                                                      \
    /* Variables found by name: globals and module bindings */                           \
    V(LdaGlobal, Idx)                                                                     \
    V(LdaGlobalInsideTypeof, Idx)                                                         \
    V(StaGlobal, Idx, Flag)                                                               \
    V(LdaModuleVariable, Idx)                                                             \
    V(StaModuleVariable, Idx, Flag)                                                       \
    /* Contexts: slot, then depth out from the current one */                            \
    V(LdaContextSlot, UImm, UImm)                                                         \
    V(LdaCurrentContextSlot, UImm)                                                        \
    V(StaContextSlot, UImm, UImm)                                                         \
    V(StaCurrentContextSlot, UImm)                                                        \
    V(PushContext, Reg)                                                                   \
    V(PopContext, Reg)                                                                    \
    V(CreateFunctionContext, UImm)                                                        \
    V(CreateBlockContext, UImm)                                                           \
    /* Properties: object register, name; value in acc */                                \
    V(GetNamedProperty, Reg, Idx)                                                         \
    V(GetKeyedProperty, Reg)                                                              \
    V(SetNamedProperty, Reg, Idx)                                                         \
    V(SetKeyedProperty, Reg, Reg)                                                         \
    V(DefineNamedOwnProperty, Reg, Idx)                                                   \
    V(DefineKeyedOwnProperty, Reg, Reg)                                                   \
    V(GetSuperProperty, Reg, Reg)                                                         \
    V(SetSuperProperty, Reg, Reg, Reg)                                                    \
    V(GetPrivateField, Reg)                                                               \
    V(SetPrivateField, Reg, Reg)                                                          \
    V(TestPrivateIn, Reg)                                                                 \
    V(DeletePropertyStrict, Reg)                                                          \
    /* Operators: register op acc, or acc op immediate */                                 \
    V(Add, Reg) V(Sub, Reg) V(Mul, Reg) V(Div, Reg) V(Mod, Reg) V(Exp, Reg)               \
    V(BitwiseOr, Reg) V(BitwiseXor, Reg) V(BitwiseAnd, Reg)                               \
    V(ShiftLeft, Reg) V(ShiftRight, Reg) V(ShiftRightLogical, Reg)                        \
    V(AddSmi, Imm) V(SubSmi, Imm) V(MulSmi, Imm) V(DivSmi, Imm) V(ModSmi, Imm)            \
    V(BitwiseOrSmi, Imm) V(BitwiseXorSmi, Imm) V(BitwiseAndSmi, Imm)                      \
    V(ShiftLeftSmi, Imm) V(ShiftRightSmi, Imm) V(ShiftRightLogicalSmi, Imm)               \
    V(Inc) V(Dec) V(Negate) V(BitwiseNot)                                                 \
    V(ToNumber) V(ToNumeric) V(ToString) V(ToName)                                                  \
    V(LogicalNot) V(ToBooleanLogicalNot) V(TypeOf)                                        \
    /* Comparisons: register op acc, a boolean in acc */                                  \
    V(TestEqual, Reg) V(TestEqualStrict, Reg)                                             \
    V(TestLessThan, Reg) V(TestGreaterThan, Reg)                                          \
    V(TestLessThanOrEqual, Reg) V(TestGreaterThanOrEqual, Reg)                            \
    V(TestInstanceOf, Reg) V(TestIn, Reg)                                                 \
    V(TestUndetectable) V(TestNull) V(TestUndefined)                                      \
    /* Jumps, relative to the jump; the Constant forms read it from the pool */           \
    V(Jump, UImm) V(JumpConstant, Idx) V(JumpLoop, UImm)                                  \
    V(JumpIfTrue, UImm) V(JumpIfTrueConstant, Idx)                                        \
    V(JumpIfFalse, UImm) V(JumpIfFalseConstant, Idx)                                      \
    V(JumpIfToBooleanTrue, UImm) V(JumpIfToBooleanTrueConstant, Idx)                      \
    V(JumpIfToBooleanFalse, UImm) V(JumpIfToBooleanFalseConstant, Idx)                    \
    V(JumpIfNull, UImm) V(JumpIfNullConstant, Idx)                                        \
    V(JumpIfUndefined, UImm) V(JumpIfUndefinedConstant, Idx)                              \
    V(JumpIfNotUndefined, UImm) V(JumpIfNotUndefinedConstant, Idx)                        \
    V(JumpIfUndefinedOrNull, UImm) V(JumpIfUndefinedOrNullConstant, Idx)                  \
    V(JumpIfNotUndefinedOrNull, UImm) V(JumpIfNotUndefinedOrNullConstant, Idx)            \
    V(SwitchOnSmiNoFeedback, Idx, UImm, Imm)                                              \
    /* Calls: callee, then the receiver and arguments as a register list */              \
    V(CallProperty, Reg, Reg, RegCount)                                                   \
    V(CallUndefinedReceiver, Reg, Reg, RegCount)                                          \
    V(CallWithSpread, Reg, Reg, Reg)                                                      \
    V(Construct, Reg, Reg, RegCount)                                                      \
    V(ConstructWithSpread, Reg, Reg)                                                      \
    V(CallRuntime, UImm, Reg, RegCount)                                                   \
    V(GetSuperConstructor)                                                                \
    /* Checks */                                                                          \
    V(ThrowReferenceErrorIfHole, Idx)                                                     \
    V(ThrowSuperNotCalledIfHole)                                                          \
    V(ThrowSuperAlreadyCalledIfNotHole)                                                   \
    V(ThrowConstAssignError, Idx)                                                         \
    V(ThrowIfNotObject, Flag)                                                             \
    /* Making things */                                                                   \
    V(CreateClosure, Idx)                                                                 \
    V(CreateObjectLiteral)                                                                \
    V(CreateArrayLiteral)                                                                 \
    V(CreateRegExpLiteral, Idx, Idx)                                                      \
    V(GetTemplateObject, Idx)                                                             \
    V(CreateUnmappedArguments)                                                            \
    V(CreateRestParameter)                                                                \
    V(StaInArrayLiteral, Reg)                                                             \
    V(SpreadIntoArray, Reg)                                                               \
    /* Iteration: an iterator and its next method in two registers */                    \
    V(GetIterator, Reg, Flag)                                                             \
    V(IteratorStepValue, Reg, Reg)                                                        \
    V(ForInEnumerate, Reg)                                                                \
    V(ForInNext, Reg)                                                                     \
    /* Generators and async functions */                                                  \
    V(SuspendGenerator, Flag)                                                             \
    V(ResumeGenerator, Reg)                                                               \
    /* Leaving */                                                                         \
    V(Throw)                                                                              \
    V(ReThrow)                                                                            \
    V(Return)

enum class Bytecode : uint8_t {
#define V(name, ...) name,
    BYTECODE_LIST(V)
#undef V
};

const char* bytecode_name(Bytecode b);
const std::vector<OperandType>& operand_types(Bytecode b);

// How a frame suspends (SuspendGenerator's flag).
enum class SuspendKind : uint8_t {
    Initial,      // a generator's start, before its body
    Yield,        // yield in a generator: acc is the value
    YieldRaw,     // yield* in a generator: acc is already an iterator result
    Await,        // await: acc is the value awaited
    AsyncYield,   // yield in an async generator, its value already awaited
};

// How a frame was resumed (ResumeGenerator's register).
enum class ResumeMode : int { Next = 0, Throw = 1, Return = 2 };

// The library operations CallRuntime reaches.
#define RUNTIME_LIST(V)                                                                   \
    V(DefineClass)            /* class node, superclass, name -> constructor */          \
    V(DefineClassElement)     /* constructor, flags, key, value */                       \
    V(AddClassField)          /* constructor, flags, key, initialiser */                 \
    V(FinishClass)            /* constructor */                                           \
    V(CreatePrivateName)      /* description */                                           \
    V(DefineMethod)           /* object, flags, key, function */                         \
    V(SetFunctionName)        /* function, key, prefix */                                \
    V(SetFieldInitialiserName) /* function, the initialiser */                           \
    V(InitializeInstanceElements) /* object, constructor */                              \
    V(DerivedConstructorResult) /* result, this */                                       \
    V(CopyDataProperties)     /* target, source, excluded keys... */                     \
    V(SetPrototypeFromLiteral) /* object, value */                                       \
    V(ThrowPatternNullish)    /* value */                                                \
    V(YieldStarStep)          /* iterator, next, mode, received, async */                \
    V(ThrowIteratorNoThrow)                                                               \
    V(IteratorClose)          /* iterator, quiet */                                       \
    V(GetMethod)              /* value, name */                                           \
    V(DynamicImport)          /* specifier */                                             \
    V(GetImportMeta)                                                                      \
    V(GetGlobalThis)                                                                      \
    V(DeleteNonProperty)      /* super reference */

enum class Runtime : uint8_t {
#define V(name) name,
    RUNTIME_LIST(V)
#undef V
};

const char* runtime_name(Runtime r);

// The fixed registers at the start of each frame; parameters follow.
constexpr uint32_t kThisRegister = 0;
constexpr uint32_t kClosureRegister = 1;
constexpr uint32_t kNewTargetRegister = 2;
constexpr uint32_t kContextRegister = 3;
constexpr uint32_t kFirstParameterRegister = 4;

// One function's compiled code.
struct BytecodeArray {
    BytecodeArray();
    ~BytecodeArray();
    BytecodeArray(const BytecodeArray&) = delete;
    BytecodeArray& operator=(const BytecodeArray&) = delete;

    std::vector<uint8_t> code;
    // The constant pool: values, inner functions, and things the tree
    // gives (a template's site, a class).
    struct Constant {
        enum class Kind { Value, Function, Node, JumpTable, Offset } kind;
        Value value;
        SharedFunctionInfo* function = nullptr;
        const void* node = nullptr;
        uint32_t offset = 0;
    };
    std::vector<Constant> constants;
    uint32_t parameter_count = 0;  // as written, not counting this
    uint32_t register_count = 0;   // the whole file

    // The handler table: a try's range, its handler, and the register
    // holding the context the try started in.
    struct Handler {
        uint32_t start, end, handler, context_register;
    };
    std::vector<Handler> handlers;
    // Source positions: from this offset on, this line and column.
    struct Position {
        uint32_t offset;
        int line, column;
    };
    std::vector<Position> positions;
    // Each call's callee, as error messages describe it.
    std::vector<std::pair<uint32_t, std::u16string>> callee_names;

    const Handler* handler_for(uint32_t offset) const;
    Position position_at(uint32_t offset) const;
    std::u16string callee_name_at(uint32_t offset) const;
    void trace(Tracer& t) const;
};

// Marks every live bytecode array's constants.
void trace_bytecode_arrays(Tracer& t);

// V8's --print-bytecode output for one function.
std::string disassemble(const BytecodeArray& code, const std::u16string& name);

// ---- Emitting it ----

class BytecodeBuilder {
public:
    struct Label {
        int bound = -1;                // its offset once bound
        // Jumps to it before then: each one's opcode offset and operand width.
        std::vector<std::pair<size_t, int>> jumps;
    };

    // An instruction with its operands, at the narrowest width that fits.
    void emit(Bytecode b, std::initializer_list<int64_t> operands = {});
    void load_register(uint32_t r);   // Ldar, with the peephole rules
    void store_register(uint32_t r);  // Star or StarN, likewise
    void jump(Bytecode b, Label& target);
    void bind(Label& label);
    uint32_t add_constant(BytecodeArray::Constant c);
    uint32_t add_value(Value v);
    uint32_t add_string(const std::u16string& s);
    // A jump table of n entries for SwitchOnSmiNoFeedback, each bound
    // later with bind_table_entry.
    uint32_t add_jump_table(size_t n);
    void bind_table_entry(uint32_t table, size_t i);

    void set_position(int line, int column);
    void set_callee_name(const std::u16string& name);
    // Where the next instruction will go. Nothing before it is removed
    // by the peephole rules after this, so it stays a true boundary.
    size_t boundary();
    // Called where the handler begins.
    void add_handler(size_t start, size_t end, size_t handler, uint32_t context_register);

    BytecodeArray& array() { return *code_; }
    std::unique_ptr<BytecodeArray> finish(uint32_t register_count);
    // The parameter count places the locals, which Star0 to Star15 reach.
    explicit BytecodeBuilder(uint32_t parameter_count);
    ~BytecodeBuilder();

private:
    void patch_jump(size_t at, int scale, size_t target);
    std::unique_ptr<BytecodeArray> code_;
    // The last instruction, for the peephole rules, while nothing jumps
    // to the point after it.
    struct Last {
        bool valid = false;
        Bytecode op;
        int64_t operand = 0;
        size_t start = 0;
    } last_;
    // After a return, throw or jump, until a label: nothing can reach
    // what follows, so it isn't emitted.
    bool dead_ = false;
    bool position_pending_ = false;
    int pending_line_ = 0, pending_column_ = 0;
};

}  // namespace js
