#pragma once

// The parsed program: one node per production the interpreter
// evaluates, named as the spec's grammar names them.

#include <memory>
#include <string>
#include <vector>

namespace js {

struct Node {
    enum class Kind {
        // Expressions
        Number, String, Template, TaggedTemplate, RegExp, Boolean, Null, Identifier, This, Super,
        Array, Object, Function, Class, Unary, Update, Binary, Logical, Assign, Conditional, Call,
        New, Member, OptionalChain, Sequence, Spread, Yield, Await, NewTarget, ImportMeta, ImportCall,
        PrivateIn,
        // Patterns
        ObjectPattern, ArrayPattern, AssignmentPattern, RestElement,
        // Statements
        VariableDeclaration, FunctionDeclaration, ClassDeclaration, ExpressionStatement, Block, Empty,
        If, For, ForIn, ForOf, While, DoWhile, Return, Break, Continue, Throw, Try, Switch, Labelled,
        Debugger, Import, Export,
    };
    explicit Node(Kind k) : kind(k) {}
    virtual ~Node() = default;
    Kind kind;
    int line = 0, column = 0;
};

using NodePtr = std::unique_ptr<Node>;
using NodeList = std::vector<NodePtr>;

struct NumberLiteral : Node {
    NumberLiteral() : Node(Kind::Number) {}
    double value = 0;
};
struct StringLiteral : Node {
    StringLiteral() : Node(Kind::String) {}
    std::u16string value;
};
struct TemplateLiteral : Node {
    TemplateLiteral() : Node(Kind::Template) {}
    std::vector<std::u16string> cooked, raw;
    std::vector<bool> cooked_invalid;
    NodeList expressions;  // one fewer than the pieces
};
struct TaggedTemplate : Node {
    TaggedTemplate() : Node(Kind::TaggedTemplate) {}
    NodePtr tag;
    std::unique_ptr<TemplateLiteral> quasi;
};
struct RegExpLiteral : Node {
    RegExpLiteral() : Node(Kind::RegExp) {}
    std::u16string pattern, flags;
};
struct BooleanLiteral : Node {
    BooleanLiteral() : Node(Kind::Boolean) {}
    bool value = false;
};
struct Identifier : Node {
    Identifier() : Node(Kind::Identifier) {}
    std::u16string name;
};

struct FunctionNode;
struct ClassNode;

// What a statement list declares lexically, found once at parse time:
// let, const, class and (in blocks) function declarations.
struct Scope {
    struct Lexical {
        std::u16string name;
        bool is_const;
    };
    std::vector<Lexical> lexical;
    std::vector<FunctionNode*> functions;  // block-level function declarations
};

// [a, , ...b]: null for a hole.
struct ArrayLiteral : Node {
    ArrayLiteral() : Node(Kind::Array) {}
    NodeList elements;
};

// A property name: a static one, a computed expression, or a private
// name (#x, in classes).
struct PropertyName {
    std::u16string name;
    NodePtr computed;
    bool is_private = false;
};

struct ObjectProperty {
    enum class Type { Value, Getter, Setter, Method, Spread, Shorthand };
    Type type = Type::Value;
    PropertyName key;
    NodePtr value;  // an expression, or for methods a Function node
};
struct ObjectLiteral : Node {
    ObjectLiteral() : Node(Kind::Object) {}
    std::vector<ObjectProperty> properties;
};

struct FunctionNode : Node {
    FunctionNode() : Node(Kind::Function) {}
    std::u16string name;
    bool is_expression = false;  // a function expression, whose name is bound inside it
    NodeList params;             // patterns, with defaults and a last rest
    NodeList body;               // statements
    NodePtr expression_body;     // an arrow function's concise body
    bool is_arrow = false;
    bool is_async = false;
    bool is_generator = false;
    bool is_method = false;  // has a home object, for super
    enum class Constructor { None, Base, Derived } constructor = Constructor::None;
    bool is_class_constructor = false;
    bool simple_params = true;    // no defaults, rest or patterns
    bool uses_arguments = false;  // 'arguments' appears in it (not in nested non-arrow functions)
    // Hoisting: var-declared names, and function declarations to
    // instantiate at the top of the body, as FunctionDeclarationInstantiation does.
    std::vector<std::u16string> var_names;
    std::vector<FunctionNode*> hoisted_functions;
    std::vector<std::u16string> param_names;
    Scope body_scope;  // its body's lexical declarations
    std::u16string source_text;  // for Function.prototype.toString
    ClassNode* class_fields = nullptr;  // a class constructor's class, to run its fields
};

struct ClassElement {
    enum class Type { Method, Getter, Setter, Field, StaticBlock };
    Type type = Type::Method;
    bool is_static = false;
    PropertyName key;
    NodePtr value;  // a Function node for methods and blocks; a field's initialiser (may be null)
};
struct ClassNode : Node {
    ClassNode() : Node(Kind::Class) {}
    std::u16string name;
    NodePtr superclass;
    std::unique_ptr<FunctionNode> constructor;  // null: the default one
    std::vector<ClassElement> elements;
    std::u16string source_text;
};

struct Unary : Node {
    Unary() : Node(Kind::Unary) {}
    std::u16string op;  // - + ! ~ typeof void delete
    NodePtr argument;
};
struct Update : Node {
    Update() : Node(Kind::Update) {}
    bool increment = true, prefix = true;
    NodePtr argument;
};
struct Binary : Node {
    Binary() : Node(Kind::Binary) {}
    std::u16string op;
    NodePtr left, right;
};
struct Logical : Node {
    Logical() : Node(Kind::Logical) {}
    std::u16string op;  // && || ??
    NodePtr left, right;
};
struct Assign : Node {
    Assign() : Node(Kind::Assign) {}
    std::u16string op;  // = += ... &&= ||= ??=
    NodePtr target;     // an identifier, member, or for = a pattern
    NodePtr value;
};
struct Conditional : Node {
    Conditional() : Node(Kind::Conditional) {}
    NodePtr test, consequent, alternate;
};
struct Call : Node {
    Call() : Node(Kind::Call) {}
    NodePtr callee;
    NodeList arguments;  // Spread nodes among them
    bool optional = false;  // f?.()
};
struct New : Node {
    New() : Node(Kind::New) {}
    NodePtr callee;
    NodeList arguments;
};
struct Member : Node {
    Member() : Node(Kind::Member) {}
    NodePtr object;  // a Super node for super.x
    PropertyName property;
    bool optional = false;  // a?.b
};
// The whole of a?.b.c, where a short circuit lands.
struct OptionalChain : Node {
    OptionalChain() : Node(Kind::OptionalChain) {}
    NodePtr expression;
};
struct Sequence : Node {
    Sequence() : Node(Kind::Sequence) {}
    NodeList expressions;
};
struct Spread : Node {
    Spread() : Node(Kind::Spread) {}
    NodePtr argument;
};
struct Yield : Node {
    Yield() : Node(Kind::Yield) {}
    NodePtr argument;
    bool delegate = false;
};
struct Await : Node {
    Await() : Node(Kind::Await) {}
    NodePtr argument;
};
struct ImportCall : Node {
    ImportCall() : Node(Kind::ImportCall) {}
    NodePtr specifier;
};
// #x in obj
struct PrivateIn : Node {
    PrivateIn() : Node(Kind::PrivateIn) {}
    std::u16string name;
    NodePtr object;
};

// Patterns, for binding and destructuring assignment.
struct PatternProperty {
    PropertyName key;
    NodePtr value;  // a pattern, perhaps an AssignmentPattern with a default
};
struct ObjectPattern : Node {
    ObjectPattern() : Node(Kind::ObjectPattern) {}
    std::vector<PatternProperty> properties;
    NodePtr rest;
};
struct ArrayPattern : Node {
    ArrayPattern() : Node(Kind::ArrayPattern) {}
    NodeList elements;  // null for a hole
    NodePtr rest;
};
struct AssignmentPattern : Node {
    AssignmentPattern() : Node(Kind::AssignmentPattern) {}
    NodePtr target;
    NodePtr default_value;
};
struct RestElement : Node {
    RestElement() : Node(Kind::RestElement) {}
    NodePtr target;
};

// ---- Statements ----

struct Declarator {
    NodePtr target;  // an identifier or a pattern
    NodePtr init;
};
struct VariableDeclaration : Node {
    VariableDeclaration() : Node(Kind::VariableDeclaration) {}
    enum class Type { Var, Let, Const } type = Type::Var;
    std::vector<Declarator> declarators;
};
struct FunctionDeclaration : Node {
    FunctionDeclaration() : Node(Kind::FunctionDeclaration) {}
    std::unique_ptr<FunctionNode> function;
};
struct ClassDeclaration : Node {
    ClassDeclaration() : Node(Kind::ClassDeclaration) {}
    std::unique_ptr<ClassNode> klass;
};
struct ExpressionStatement : Node {
    ExpressionStatement() : Node(Kind::ExpressionStatement) {}
    NodePtr expression;
};
struct Block : Node {
    Block() : Node(Kind::Block) {}
    NodeList body;
    Scope scope;
};
struct If : Node {
    If() : Node(Kind::If) {}
    NodePtr test, consequent, alternate;
};
struct For : Node {
    For() : Node(Kind::For) {}
    NodePtr init, test, update, body;
};
// for (left in/of right): left a declaration or an assignment target.
struct ForInOf : Node {
    explicit ForInOf(Kind k) : Node(k) {}
    NodePtr left, right, body;
    bool is_await = false;
};
struct While : Node {
    While() : Node(Kind::While) {}
    NodePtr test, body;
};
struct DoWhile : Node {
    DoWhile() : Node(Kind::DoWhile) {}
    NodePtr body, test;
};
struct Return : Node {
    Return() : Node(Kind::Return) {}
    NodePtr argument;
};
struct Jump : Node {
    explicit Jump(Kind k) : Node(k) {}
    std::u16string label;
};
struct Throw : Node {
    Throw() : Node(Kind::Throw) {}
    NodePtr argument;
};
struct Try : Node {
    Try() : Node(Kind::Try) {}
    std::unique_ptr<Block> block, handler, finalizer;
    NodePtr param;  // null for catch without a binding
};
struct SwitchCase {
    NodePtr test;  // null for default
    NodeList body;
};
struct Switch : Node {
    Switch() : Node(Kind::Switch) {}
    NodePtr discriminant;
    std::vector<SwitchCase> cases;
    Scope scope;
};
struct Labelled : Node {
    Labelled() : Node(Kind::Labelled) {}
    std::u16string label;
    NodePtr body;
};

// import x, { a as b } from "m"; import * as ns from "m"
struct ImportDeclaration : Node {
    ImportDeclaration() : Node(Kind::Import) {}
    std::u16string specifier;
    struct Entry {
        std::u16string import_name;  // "*" for a namespace, "default" for the default
        std::u16string local_name;
    };
    std::vector<Entry> entries;
};
struct ExportDeclaration : Node {
    ExportDeclaration() : Node(Kind::Export) {}
    struct Entry {
        std::u16string export_name;  // empty for export * from
        std::u16string local_name;   // or the imported name, with a from
    };
    std::vector<Entry> entries;
    std::u16string from;           // export ... from "m"
    bool star = false;             // export * from, or export * as x from
    NodePtr declaration;           // export var/let/const/function/class
    NodePtr default_expression;    // export default expression; or a default function or class declaration
};

struct Program {
    NodeList body;
    Scope scope;
    bool is_module = false;
    std::vector<std::u16string> var_names;
    std::vector<FunctionNode*> hoisted_functions;
    bool has_top_level_await = false;
    std::u16string source;
    std::u16string url;
};

}  // namespace js
