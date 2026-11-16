#include "js/parser.h"

#include <algorithm>
#include <set>

namespace js {

namespace {

std::string narrow(std::u16string_view s) {
    std::string out;
    for (char16_t c : s) out += c < 0x80 ? static_cast<char>(c) : '?';
    return out;
}

bool is_reserved(std::u16string_view w) {
    static const char16_t* const words[] = {
        u"break",  u"case",     u"catch",      u"class",     u"const",   u"continue", u"debugger", u"default",
        u"delete", u"do",       u"else",       u"enum",      u"export",  u"extends",  u"false",    u"finally",
        u"for",    u"function", u"if",         u"import",    u"in",      u"instanceof", u"new",    u"null",
        u"return", u"super",    u"switch",     u"this",      u"throw",   u"true",     u"try",      u"typeof",
        u"var",    u"void",     u"while",      u"with",      u"yield",   u"let",      u"static",   u"implements",
        u"interface", u"package", u"private",  u"protected", u"public",
    };
    for (const char16_t* r : words)
        if (w == r) return true;
    return false;
}

template <typename T>
std::unique_ptr<T> make_node(const Token& at) {
    auto n = std::make_unique<T>();
    n->line = at.line;
    n->column = at.column;
    return n;
}

NodePtr make_plain(Node::Kind kind, const Token& at) {
    auto n = std::make_unique<Node>(kind);
    n->line = at.line;
    n->column = at.column;
    return n;
}

// The names a binding pattern binds.
void bound_names(const Node* n, std::vector<std::u16string>& out) {
    if (!n) return;
    switch (n->kind) {
    case Node::Kind::Identifier: out.push_back(static_cast<const Identifier*>(n)->name); break;
    case Node::Kind::AssignmentPattern: bound_names(static_cast<const AssignmentPattern*>(n)->target.get(), out); break;
    case Node::Kind::RestElement: bound_names(static_cast<const RestElement*>(n)->target.get(), out); break;
    case Node::Kind::ArrayPattern: {
        auto* p = static_cast<const ArrayPattern*>(n);
        for (const auto& e : p->elements) bound_names(e.get(), out);
        bound_names(p->rest.get(), out);
        break;
    }
    case Node::Kind::ObjectPattern: {
        auto* p = static_cast<const ObjectPattern*>(n);
        for (const auto& prop : p->properties) bound_names(prop.value.get(), out);
        bound_names(p->rest.get(), out);
        break;
    }
    default: break;
    }
}

class Parser {
public:
    Parser(Program& program, bool module) : program_(program), lexer_(program.source), module_(module) {
        program.is_module = module;
        advance();
    }

    void parse_program() {
        Context top;
        top.await_allowed = module_;
        top.top_level = true;
        context_ = &top;
        while (t_.type != Token::Type::End) program_.body.push_back(module_ ? module_item() : statement(true));
        scope_of(program_.body, program_.scope, true);
        program_.var_names = top.var_names;
        program_.hoisted_functions = top.hoisted;
        program_.has_top_level_await = top.saw_await;
    }

private:
    // What the function being parsed allows and collects.
    struct Context {
        FunctionNode* function = nullptr;  // null at the top level
        bool await_allowed = false;
        bool yield_allowed = false;
        bool top_level = false;
        bool in_class_field = false;
        bool saw_await = false;
        std::vector<std::u16string> var_names;
        std::vector<FunctionNode*> hoisted;
        std::vector<std::u16string> labels;
        int loop_depth = 0, switch_depth = 0;
    };

    // ---- Tokens ----

    void advance() {
        prev_end_ = t_.end;
        prev_line_ = t_.line;
        t_ = lexer_.next();
    }
    Token peek() {
        auto state = lexer_.save();
        Token next = lexer_.next();
        lexer_.restore(state);
        return next;
    }
    [[noreturn]] void error(const std::string& message) {
        throw SyntaxError(message, t_.line, t_.column);
    }
    [[noreturn]] void unexpected() {
        if (t_.type == Token::Type::End) error("Unexpected end of input");
        if (t_.type == Token::Type::String) error("Unexpected string");
        if (t_.type == Token::Type::Number) error("Unexpected number");
        if (t_.type == Token::Type::Template) error("Unexpected template string");
        if (t_.type == Token::Type::Identifier && (is_reserved(t_.value) || t_.value == u"await"))
            error("Unexpected token '" + narrow(t_.value) + "'");
        if (t_.type == Token::Type::Identifier) error("Unexpected identifier '" + narrow(t_.value) + "'");
        error("Unexpected token '" + narrow(t_.value) + "'");
    }
    void expect(std::u16string_view p) {
        if (!t_.is(p)) unexpected();
        advance();
    }
    bool eat(std::u16string_view p) {
        if (!t_.is(p)) return false;
        advance();
        return true;
    }
    bool is_name(std::u16string_view n) const { return t_.is_name(n); }
    // Automatic semicolon insertion (12.10).
    void semicolon() {
        if (eat(u";")) return;
        if (t_.is(u"}") || t_.type == Token::Type::End || t_.newline_before) return;
        unexpected();
    }

    // An identifier usable as a binding or reference here.
    std::u16string identifier() {
        if (t_.type != Token::Type::Identifier) unexpected();
        std::u16string name = t_.value;
        if (is_reserved(name)) unexpected();
        if (name == u"await" && (context_->await_allowed || module_)) {
            if (context_->await_allowed) unexpected();
        }
        if (name == u"arguments" && context_->in_class_field) error("'arguments' is not allowed in class field initializer or static initialization block");
        advance();
        return name;
    }
    bool at_identifier() const {
        return t_.type == Token::Type::Identifier && !is_reserved(t_.value) &&
               !(t_.value == u"await" && context_->await_allowed);
    }

    // ---- Scopes ----

    // Fills a statement list's scope: its let, const and class names,
    // and in blocks its function declarations, checking for repeats.
    void scope_of(const NodeList& body, Scope& scope, bool function_top) {
        std::set<std::u16string> seen;
        auto add = [&](const std::u16string& name, bool is_const, const Node* at) {
            if (!seen.insert(name).second)
                throw SyntaxError("Identifier '" + narrow(name) + "' has already been declared", at->line, at->column);
            scope.lexical.push_back({name, is_const});
        };
        for (const auto& item : body) {
            const Node* n = item.get();
            if (n->kind == Node::Kind::Export) {
                auto* e = static_cast<const ExportDeclaration*>(n);
                if (e->declaration) n = e->declaration.get();
                else if (e->default_expression && (e->default_expression->kind == Node::Kind::ClassDeclaration ||
                                                   e->default_expression->kind == Node::Kind::FunctionDeclaration))
                    n = e->default_expression.get();
            }
            if (n->kind == Node::Kind::VariableDeclaration) {
                auto* d = static_cast<const VariableDeclaration*>(n);
                if (d->type == VariableDeclaration::Type::Var) continue;
                for (const auto& decl : d->declarators) {
                    std::vector<std::u16string> names;
                    bound_names(decl.target.get(), names);
                    for (auto& name : names) add(name, d->type == VariableDeclaration::Type::Const, n);
                }
            } else if (n->kind == Node::Kind::ClassDeclaration) {
                add(static_cast<const ClassDeclaration*>(n)->klass->name, false, n);
            } else if (n->kind == Node::Kind::FunctionDeclaration && !function_top) {
                auto* f = static_cast<const FunctionDeclaration*>(n)->function.get();
                add(f->name, false, n);
                scope.functions.push_back(f);
            }
        }
    }

    void declare_var(const Node* target) {
        std::vector<std::u16string> names;
        bound_names(target, names);
        for (auto& n : names)
            if (std::find(context_->var_names.begin(), context_->var_names.end(), n) == context_->var_names.end())
                context_->var_names.push_back(n);
    }

    // ---- Statements ----

    NodePtr module_item() {
        if (is_name(u"import")) {
            Token next = peek();
            if (!next.is(u"(") && !next.is(u".")) return import_declaration();
        }
        if (is_name(u"export")) return export_declaration();
        return statement(true);
    }

    NodePtr statement(bool list_item) {
        Token at = t_;
        if (t_.type == Token::Type::Identifier && !t_.escaped) {
            const auto& w = t_.value;
            if (w == u"var") {
                auto d = variable_declaration(VariableDeclaration::Type::Var, false);
                semicolon();
                return d;
            }
            if (w == u"let" || w == u"const") {
                Token next = peek();
                bool decl = w == u"const" || (next.type == Token::Type::Identifier) || next.is(u"[") || next.is(u"{");
                if (decl) {
                    if (!list_item) error("Lexical declaration cannot appear in a single-statement context");
                    auto d = variable_declaration(w == u"let" ? VariableDeclaration::Type::Let : VariableDeclaration::Type::Const, false);
                    semicolon();
                    return d;
                }
            }
            if (w == u"function") {
                if (!list_item) error("In strict mode code, functions can only be declared at top level or inside a block.");
                return function_declaration(false);
            }
            if (w == u"async") {
                Token next = peek();
                if (next.is_name(u"function") && !next.newline_before) return function_declaration(true);
            }
            if (w == u"class") {
                if (!list_item) unexpected();
                auto d = make_node<ClassDeclaration>(at);
                d->klass = class_tail(true);
                return d;
            }
            if (w == u"if") return if_statement();
            if (w == u"for") return for_statement();
            if (w == u"while") {
                advance();
                auto n = make_node<While>(at);
                expect(u"(");
                n->test = expression();
                expect(u")");
                n->body = loop_body();
                return n;
            }
            if (w == u"do") {
                advance();
                auto n = make_node<DoWhile>(at);
                n->body = loop_body();
                if (!is_name(u"while")) unexpected();
                advance();
                expect(u"(");
                n->test = expression();
                expect(u")");
                eat(u";");
                return n;
            }
            if (w == u"return") {
                if (!context_->function) error("Illegal return statement");
                advance();
                auto n = make_node<Return>(at);
                if (!t_.is(u";") && !t_.is(u"}") && t_.type != Token::Type::End && !t_.newline_before)
                    n->argument = expression();
                semicolon();
                return n;
            }
            if (w == u"break" || w == u"continue") {
                bool is_break = w == u"break";
                advance();
                auto n = std::make_unique<Jump>(is_break ? Node::Kind::Break : Node::Kind::Continue);
                n->line = at.line;
                n->column = at.column;
                if (t_.type == Token::Type::Identifier && !t_.newline_before && !is_reserved(t_.value)) {
                    n->label = t_.value;
                    if (std::find(context_->labels.begin(), context_->labels.end(), n->label) == context_->labels.end())
                        error("Undefined label '" + narrow(n->label) + "'");
                    advance();
                } else if (is_break ? context_->loop_depth + context_->switch_depth == 0 : context_->loop_depth == 0) {
                    error(is_break ? "Illegal break statement" : "Illegal continue statement: no surrounding iteration statement");
                }
                semicolon();
                return n;
            }
            if (w == u"throw") {
                advance();
                if (t_.newline_before) error("Illegal newline after throw");
                auto n = make_node<Throw>(at);
                n->argument = expression();
                semicolon();
                return n;
            }
            if (w == u"try") return try_statement();
            if (w == u"switch") return switch_statement();
            if (w == u"debugger") {
                advance();
                semicolon();
                return make_plain(Node::Kind::Debugger, at);
            }
            if (w == u"with") error("Strict mode code may not include a with statement");
            if (w == u"import" && module_) {
                Token next = peek();
                if (!next.is(u"(") && !next.is(u".")) error("Cannot use import statement here");
            }
            // A label.
            if (at_identifier() && peek().is(u":")) {
                std::u16string label = t_.value;
                advance();
                advance();
                auto n = make_node<Labelled>(at);
                n->label = label;
                context_->labels.push_back(label);
                if (is_name(u"function")) error("In strict mode code, functions can only be declared at top level or inside a block.");
                n->body = statement(false);
                context_->labels.pop_back();
                return n;
            }
        }
        if (t_.is(u"{")) return block();
        if (t_.is(u";")) {
            advance();
            return make_plain(Node::Kind::Empty, at);
        }
        auto n = make_node<ExpressionStatement>(at);
        n->expression = expression();
        semicolon();
        return n;
    }

    NodePtr loop_body() {
        context_->loop_depth++;
        NodePtr body = statement(false);
        context_->loop_depth--;
        return body;
    }

    std::unique_ptr<Block> block() {
        Token at = t_;
        expect(u"{");
        auto b = make_node<Block>(at);
        block_depth_++;
        while (!t_.is(u"}")) {
            if (t_.type == Token::Type::End) unexpected();
            b->body.push_back(statement(true));
        }
        block_depth_--;
        advance();
        scope_of(b->body, b->scope, false);
        return b;
    }

    std::unique_ptr<VariableDeclaration> variable_declaration(VariableDeclaration::Type type, bool in_for) {
        Token at = t_;
        advance();
        auto d = make_node<VariableDeclaration>(at);
        d->type = type;
        do {
            Declarator decl;
            decl.target = binding_target();
            if (type != VariableDeclaration::Type::Var) {
                std::vector<std::u16string> names;
                bound_names(decl.target.get(), names);
                for (auto& n : names)
                    if (n == u"let") error("let is disallowed as a lexically bound name");
            }
            if (eat(u"=")) {
                decl.init = assignment();
            } else if (!in_for) {
                if (type == VariableDeclaration::Type::Const) error("Missing initializer in const declaration");
                if (decl.target->kind != Node::Kind::Identifier) error("Missing initializer in destructuring declaration");
            }
            if (type == VariableDeclaration::Type::Var) declare_var(decl.target.get());
            d->declarators.push_back(std::move(decl));
        } while (eat(u","));
        return d;
    }

    NodePtr function_declaration(bool is_async) {
        Token at = t_;
        if (is_async) advance();
        advance();  // function
        bool generator = eat(u"*");
        auto f = function_rest(at, is_async, generator, false, true);
        auto d = make_node<FunctionDeclaration>(at);
        d->function = std::move(f);
        return d;
    }

    NodePtr if_statement() {
        Token at = t_;
        advance();
        auto n = make_node<If>(at);
        expect(u"(");
        n->test = expression();
        expect(u")");
        n->consequent = statement(false);
        if (is_name(u"else")) {
            advance();
            n->alternate = statement(false);
        }
        return n;
    }

    NodePtr for_statement() {
        Token at = t_;
        advance();
        bool is_await = false;
        if (is_name(u"await")) {
            if (!context_->await_allowed) unexpected();
            context_->saw_await = true;
            is_await = true;
            advance();
        }
        expect(u"(");
        NodePtr init;
        // for (let/const/var x of/in ...), or a declaration then ;
        bool declaration = is_name(u"var") || is_name(u"const") ||
                           (is_name(u"let") && [&] {
                               Token next = peek();
                               return next.type == Token::Type::Identifier || next.is(u"[") || next.is(u"{");
                           }());
        if (declaration) {
            auto type = is_name(u"var") ? VariableDeclaration::Type::Var
                        : is_name(u"let") ? VariableDeclaration::Type::Let : VariableDeclaration::Type::Const;
            init = variable_declaration(type, true);
        } else if (!t_.is(u";")) {
            no_in_ = true;
            init = expression();
            no_in_ = false;
        }
        bool of = is_name(u"of"), in = is_name(u"in");
        if (init && (of || in)) {
            if (declaration) {
                auto* d = static_cast<VariableDeclaration*>(init.get());
                if (d->declarators.size() != 1 || d->declarators[0].init)
                    error(std::string("Invalid left-hand side in for-") + (of ? "of" : "in") + " loop");
            } else {
                init = to_pattern(std::move(init), false);
            }
            advance();
            auto n = std::make_unique<ForInOf>(of ? Node::Kind::ForOf : Node::Kind::ForIn);
            n->line = at.line;
            n->column = at.column;
            n->left = std::move(init);
            n->right = of ? assignment() : expression();
            n->is_await = is_await;
            expect(u")");
            n->body = loop_body();
            return n;
        }
        if (is_await) unexpected();
        if (declaration) {
            auto* d = static_cast<VariableDeclaration*>(init.get());
            for (const auto& decl : d->declarators)
                if (!decl.init && (d->type == VariableDeclaration::Type::Const || decl.target->kind != Node::Kind::Identifier))
                    error("Missing initializer in declaration");
        }
        auto n = make_node<For>(at);
        n->init = std::move(init);
        expect(u";");
        if (!t_.is(u";")) n->test = expression();
        expect(u";");
        if (!t_.is(u")")) n->update = expression();
        expect(u")");
        n->body = loop_body();
        return n;
    }

    NodePtr try_statement() {
        Token at = t_;
        advance();
        auto n = make_node<Try>(at);
        n->block = block();
        if (is_name(u"catch")) {
            advance();
            if (eat(u"(")) {
                n->param = binding_target();
                expect(u")");
            }
            n->handler = block();
        }
        if (is_name(u"finally")) {
            advance();
            n->finalizer = block();
        }
        if (!n->handler && !n->finalizer) error("Missing catch or finally after try");
        return n;
    }

    NodePtr switch_statement() {
        Token at = t_;
        advance();
        auto n = make_node<Switch>(at);
        expect(u"(");
        n->discriminant = expression();
        expect(u")");
        expect(u"{");
        context_->switch_depth++;
        block_depth_++;
        bool seen_default = false;
        NodeList all;
        while (!eat(u"}")) {
            SwitchCase c;
            if (is_name(u"case")) {
                advance();
                c.test = expression();
            } else if (is_name(u"default")) {
                if (seen_default) error("More than one default clause in switch statement");
                seen_default = true;
                advance();
            } else {
                unexpected();
            }
            expect(u":");
            while (!t_.is(u"}") && !is_name(u"case") && !is_name(u"default")) {
                if (t_.type == Token::Type::End) unexpected();
                c.body.push_back(statement(true));
            }
            n->cases.push_back(std::move(c));
        }
        context_->switch_depth--;
        block_depth_--;
        // The whole switch block is one scope.
        NodeList view;
        for (auto& c : n->cases)
            for (auto& s : c.body) view.push_back(NodePtr(s.get()));
        try {
            scope_of(view, n->scope, false);
        } catch (...) {
            for (auto& v : view) (void)v.release();
            throw;
        }
        for (auto& v : view) (void)v.release();
        return n;
    }

    // ---- Modules ----

    std::u16string module_specifier() {
        if (t_.type != Token::Type::String) unexpected();
        std::u16string s = t_.value;
        advance();
        // Import attributes (with { type: "json" }) are read and ignored.
        if (is_name(u"with") || (is_name(u"assert") && !t_.newline_before)) {
            advance();
            expect(u"{");
            while (!eat(u"}")) {
                advance();
                expect(u":");
                advance();
                if (!t_.is(u"}")) expect(u",");
            }
        }
        return s;
    }

    std::u16string module_export_name() {
        if (t_.type == Token::Type::String) {
            std::u16string s = t_.value;
            advance();
            return s;
        }
        if (t_.type != Token::Type::Identifier) unexpected();
        std::u16string s = t_.value;
        advance();
        return s;
    }

    NodePtr import_declaration() {
        Token at = t_;
        advance();
        auto n = make_node<ImportDeclaration>(at);
        if (t_.type == Token::Type::String) {
            n->specifier = module_specifier();
            semicolon();
            return n;
        }
        if (at_identifier()) {
            n->entries.push_back({u"default", identifier()});
            if (!eat(u",")) goto from;
        }
        if (eat(u"*")) {
            if (!is_name(u"as")) unexpected();
            advance();
            n->entries.push_back({u"*", identifier()});
        } else if (eat(u"{")) {
            while (!eat(u"}")) {
                bool was_string = t_.type == Token::Type::String;
                Token name_token = t_;
                std::u16string imported = module_export_name();
                std::u16string local = imported;
                if (is_name(u"as")) {
                    advance();
                    local = identifier();
                } else if (was_string || is_reserved(imported)) {
                    t_ = name_token;
                    unexpected();
                }
                n->entries.push_back({imported, local});
                if (!t_.is(u"}")) expect(u",");
            }
        } else {
            unexpected();
        }
    from:
        if (!is_name(u"from")) unexpected();
        advance();
        n->specifier = module_specifier();
        semicolon();
        return n;
    }

    NodePtr export_declaration() {
        Token at = t_;
        advance();
        auto n = make_node<ExportDeclaration>(at);
        if (eat(u"*")) {
            n->star = true;
            std::u16string as;
            if (is_name(u"as")) {
                advance();
                as = module_export_name();
            }
            n->entries.push_back({as, u"*"});
            if (!is_name(u"from")) unexpected();
            advance();
            n->from = module_specifier();
            semicolon();
            return n;
        }
        if (is_name(u"default")) {
            advance();
            Token start = t_;
            if (is_name(u"function") || (is_name(u"async") && peek().is_name(u"function") && !peek().newline_before)) {
                bool is_async = is_name(u"async");
                if (is_async) advance();
                advance();
                bool generator = eat(u"*");
                auto f = function_rest(start, is_async, generator, false, true, true);
                auto d = make_node<FunctionDeclaration>(start);
                d->function = std::move(f);
                n->default_expression = std::move(d);
            } else if (is_name(u"class")) {
                auto d = make_node<ClassDeclaration>(start);
                d->klass = class_tail(true, true);
                n->default_expression = std::move(d);
            } else {
                n->default_expression = assignment();
                semicolon();
            }
            n->entries.push_back({u"default", u"*default*"});
            return n;
        }
        if (eat(u"{")) {
            std::vector<Token> locals;
            while (!eat(u"}")) {
                locals.push_back(t_);
                std::u16string local = module_export_name();
                std::u16string exported = local;
                if (is_name(u"as")) {
                    advance();
                    exported = module_export_name();
                }
                n->entries.push_back({exported, local});
                if (!t_.is(u"}")) expect(u",");
            }
            if (is_name(u"from")) {
                advance();
                n->from = module_specifier();
            } else {
                for (const Token& l : locals)
                    if (l.type == Token::Type::String || is_reserved(l.value))
                        throw SyntaxError("Unexpected token '" + narrow(l.value) + "'", l.line, l.column);
            }
            semicolon();
            return n;
        }
        // export var/let/const/function/class
        n->declaration = statement(true);
        Node* d = n->declaration.get();
        std::vector<std::u16string> names;
        if (d->kind == Node::Kind::VariableDeclaration) {
            for (const auto& decl : static_cast<VariableDeclaration*>(d)->declarators) bound_names(decl.target.get(), names);
        } else if (d->kind == Node::Kind::FunctionDeclaration) {
            names.push_back(static_cast<FunctionDeclaration*>(d)->function->name);
        } else if (d->kind == Node::Kind::ClassDeclaration) {
            names.push_back(static_cast<ClassDeclaration*>(d)->klass->name);
        } else {
            throw SyntaxError("Unexpected token 'export'", at.line, at.column);
        }
        for (auto& name : names) n->entries.push_back({name, name});
        return n;
    }

    // ---- Functions and classes ----

    // From the function's name (if any) to its body's end.
    std::unique_ptr<FunctionNode> function_rest(const Token& start, bool is_async, bool generator, bool is_expression,
                                                bool is_declaration, bool name_optional = false) {
        auto f = make_node<FunctionNode>(start);
        f->is_async = is_async;
        f->is_generator = generator;
        f->is_expression = is_expression;
        if (t_.type == Token::Type::Identifier && !t_.is(u"(")) {
            // A function expression's own name may be yield or await
            // only where its body would allow them.
            f->name = t_.value;
            if (is_reserved(f->name)) unexpected();
            advance();
        } else if (is_declaration && !name_optional) {
            unexpected();
        } else if (name_optional) {
            f->name = u"*default*";
        }
        function_body(*f, start);
        if (is_declaration) register_declaration(f.get());
        return f;
    }

    // A function declaration directly in a function's or script's body
    // is var-scoped and hoisted; one in a block, block-scoped.
    void register_declaration(FunctionNode* f) {
        if (block_depth_ == 0) {
            context_->hoisted.push_back(f);
            if (!module_ || context_->function) {
                if (std::find(context_->var_names.begin(), context_->var_names.end(), f->name) == context_->var_names.end())
                    context_->var_names.push_back(f->name);
            }
        }
    }

    void parameters(FunctionNode& f) {
        expect(u"(");
        while (!eat(u")")) {
            if (t_.is(u"...")) {
                Token at = t_;
                advance();
                auto rest = make_node<RestElement>(at);
                rest->target = binding_target();
                f.params.push_back(std::move(rest));
                f.simple_params = false;
                if (!t_.is(u")")) error("Rest parameter must be last formal parameter");
                continue;
            }
            NodePtr p = binding_target();
            if (p->kind != Node::Kind::Identifier) f.simple_params = false;
            if (t_.is(u"=")) {
                Token at = t_;
                advance();
                auto a = make_node<AssignmentPattern>(at);
                a->target = std::move(p);
                a->default_value = assignment();
                p = std::move(a);
                f.simple_params = false;
            }
            f.params.push_back(std::move(p));
            if (!t_.is(u")")) expect(u",");
        }
    }

    // Parameters and body, in a context of the function's own.
    void function_body(FunctionNode& f, const Token& start) {
        Context ctx;
        ctx.function = &f;
        ctx.await_allowed = f.is_async;
        ctx.yield_allowed = f.is_generator;
        Context* outer = context_;
        context_ = &ctx;
        function_stack_.push_back(&f);
        int saved_block = block_depth_;
        block_depth_ = 0;
        bool saved_no_in = no_in_;
        no_in_ = false;
        parameters(f);
        check_params(f);
        expect(u"{");
        while (!t_.is(u"}")) {
            if (t_.type == Token::Type::End) unexpected();
            f.body.push_back(statement(true));
        }
        f.source_text = std::u16string(lexer_.source().substr(start.start, t_.end - start.start));
        advance();
        finish_function(f, ctx);
        block_depth_ = saved_block;
        no_in_ = saved_no_in;
        function_stack_.pop_back();
        context_ = outer;
    }

    void check_params(FunctionNode& f) {
        std::vector<std::u16string> names;
        for (const auto& p : f.params) bound_names(p.get(), names);
        std::set<std::u16string> seen;
        for (auto& n : names)
            if (!seen.insert(n).second) error("Duplicate parameter name not allowed in this context");
        f.param_names = names;
    }

    void finish_function(FunctionNode& f, Context& ctx) {
        scope_of(f.body, f.body_scope, true);
        f.var_names = ctx.var_names;
        f.hoisted_functions = ctx.hoisted;
        for (const auto& l : f.body_scope.lexical)
            for (const auto& p : f.param_names)
                if (l.name == p) error("Identifier '" + narrow(p) + "' has already been declared");
    }

    // An arrow function, its parameters already parsed as patterns.
    NodePtr arrow_function(const Token& start, NodeList params, bool is_async) {
        if (t_.newline_before) unexpected();
        expect(u"=>");
        auto f = make_node<FunctionNode>(start);
        f->is_arrow = true;
        f->is_async = is_async;
        for (auto& p : params) {
            if (p->kind != Node::Kind::Identifier) f->simple_params = false;
            f->params.push_back(std::move(p));
        }
        check_params(*f);
        Context ctx;
        ctx.function = f.get();
        ctx.await_allowed = is_async;
        ctx.in_class_field = context_->in_class_field;
        Context* outer = context_;
        context_ = &ctx;
        function_stack_.push_back(f.get());
        int saved_block = block_depth_;
        block_depth_ = 0;
        if (t_.is(u"{")) {
            bool saved_no_in = no_in_;
            no_in_ = false;
            advance();
            while (!t_.is(u"}")) {
                if (t_.type == Token::Type::End) unexpected();
                f->body.push_back(statement(true));
            }
            f->source_text = std::u16string(lexer_.source().substr(start.start, t_.end - start.start));
            advance();
            no_in_ = saved_no_in;
        } else {
            f->expression_body = assignment();
            f->source_text = std::u16string(lexer_.source().substr(start.start, prev_end_ - start.start));
        }
        finish_function(*f, ctx);
        block_depth_ = saved_block;
        function_stack_.pop_back();
        context_ = outer;
        // arguments in an arrow is its enclosing function's.
        if (f->uses_arguments && context_->function) context_->function->uses_arguments = true;
        return f;
    }

    // A method's parameters and body: object literal methods, getters,
    // setters, and class elements.
    std::unique_ptr<FunctionNode> method(const Token& start, bool is_async, bool generator,
                                         FunctionNode::Constructor constructor = FunctionNode::Constructor::None) {
        auto f = make_node<FunctionNode>(start);
        f->is_async = is_async;
        f->is_generator = generator;
        f->is_method = true;
        if (constructor != FunctionNode::Constructor::None) {
            f->is_class_constructor = true;
            f->constructor = constructor;
        }
        function_body(*f, start);
        return f;
    }

    PropertyName property_name(bool allow_private) {
        PropertyName key;
        if (t_.is(u"[")) {
            advance();
            key.computed = assignment();
            expect(u"]");
        } else if (t_.type == Token::Type::PrivateName) {
            if (!allow_private) unexpected();
            key.name = t_.value;
            key.is_private = true;
            advance();
        } else if (t_.type == Token::Type::String) {
            key.name = t_.value;
            advance();
        } else if (t_.type == Token::Type::Number) {
            key.name = number_key(t_.number);
            advance();
        } else if (t_.type == Token::Type::Identifier) {
            key.name = t_.value;
            advance();
        } else {
            unexpected();
        }
        return key;
    }

    // A numeric property name as its key, as ToString would give it for
    // the common cases.
    static std::u16string number_key(double v) {
        if (v == static_cast<double>(static_cast<long long>(v)) && std::abs(v) < 1e21) {
            std::string s = std::to_string(static_cast<long long>(v));
            return std::u16string(s.begin(), s.end());
        }
        char buffer[40];
        for (int p = 1; p <= 17; p++) {
            std::snprintf(buffer, sizeof buffer, "%.*g", p, v);
            if (std::strtod(buffer, nullptr) == v) break;
        }
        std::string s = buffer;
        return std::u16string(s.begin(), s.end());
    }

    std::unique_ptr<ClassNode> class_tail(bool is_declaration, bool name_optional = false) {
        Token at = t_;
        advance();  // class
        auto c = make_node<ClassNode>(at);
        if (at_identifier() && !is_name(u"extends")) {
            c->name = identifier();
        } else if (is_declaration && !name_optional) {
            unexpected();
        } else if (name_optional) {
            c->name = u"*default*";
        }
        if (is_name(u"extends")) {
            advance();
            c->superclass = left_hand_side();
        }
        expect(u"{");
        std::set<std::u16string> privates;
        while (!eat(u"}")) {
            if (eat(u";")) continue;
            Token start = t_;
            ClassElement e;
            if (is_name(u"static") && !peek().is(u"(") && !peek().is(u"=") && !peek().is(u";") && !peek().is(u"}")) {
                advance();
                e.is_static = true;
                if (t_.is(u"{")) {
                    // A static initialisation block, as a method run once.
                    auto f = make_node<FunctionNode>(t_);
                    f->is_method = true;
                    Context ctx;
                    ctx.function = f.get();
                    ctx.in_class_field = true;
                    Context* outer = context_;
                    context_ = &ctx;
                    function_stack_.push_back(f.get());
                    int saved_block = block_depth_;
                    block_depth_ = 0;
                    advance();
                    while (!t_.is(u"}")) {
                        if (t_.type == Token::Type::End) unexpected();
                        f->body.push_back(statement(true));
                    }
                    advance();
                    finish_function(*f, ctx);
                    block_depth_ = saved_block;
                    function_stack_.pop_back();
                    context_ = outer;
                    e.type = ClassElement::Type::StaticBlock;
                    e.value = std::move(f);
                    c->elements.push_back(std::move(e));
                    continue;
                }
            }
            bool is_async = false, generator = false;
            ClassElement::Type type = ClassElement::Type::Method;
            if (is_name(u"async") && !peek().is(u"(") && !peek().is(u"=") && !peek().newline_before &&
                !peek().is(u";") && !peek().is(u"}")) {
                advance();
                is_async = true;
            }
            if (eat(u"*")) generator = true;
            if ((is_name(u"get") || is_name(u"set")) && !is_async && !generator) {
                Token next = peek();
                if (!next.is(u"(") && !next.is(u"=") && !next.is(u";") && !next.is(u"}")) {
                    type = is_name(u"get") ? ClassElement::Type::Getter : ClassElement::Type::Setter;
                    advance();
                }
            }
            e.key = property_name(true);
            if (e.key.is_private) {
                if (e.key.name == u"#constructor") error("Classes may not have a private field named '#constructor'");
                bool accessor_pair = false;
                if (!privates.insert(e.key.name).second) {
                    // A getter and setter may share a private name.
                    accessor_pair = type == ClassElement::Type::Getter || type == ClassElement::Type::Setter;
                    if (!accessor_pair) error("Identifier '" + narrow(e.key.name) + "' has already been declared");
                }
            }
            if (t_.is(u"(")) {
                bool is_constructor = !e.is_static && !e.key.computed && !e.key.is_private && e.key.name == u"constructor";
                if (is_constructor && (type != ClassElement::Type::Method || is_async || generator))
                    error("Class constructor may not be an accessor");
                auto f = method(start, is_async, generator,
                                !is_constructor ? FunctionNode::Constructor::None
                                : c->superclass ? FunctionNode::Constructor::Derived
                                                : FunctionNode::Constructor::Base);
                if (is_constructor) {
                    if (c->constructor) error("A class may only have one constructor");
                    f->name = c->name;
                    c->constructor = std::move(f);
                    continue;
                }
                e.type = type;
                e.value = std::move(f);
            } else {
                if (type != ClassElement::Type::Method || is_async || generator) unexpected();
                if (!e.key.computed && !e.key.is_private && (e.key.name == u"constructor" ||
                                                              (e.is_static && e.key.name == u"prototype")))
                    error("Classes may not have a field named '" + narrow(e.key.name) + "'");
                // A field: its initialiser as a method run on the instance.
                e.type = ClassElement::Type::Field;
                auto f = make_node<FunctionNode>(t_);
                f->is_method = true;
                if (eat(u"=")) {
                    Context ctx;
                    ctx.function = f.get();
                    ctx.in_class_field = true;
                    Context* outer = context_;
                    context_ = &ctx;
                    function_stack_.push_back(f.get());
                    f->expression_body = assignment();
                    function_stack_.pop_back();
                    context_ = outer;
                }
                e.value = std::move(f);
                semicolon();
            }
            c->elements.push_back(std::move(e));
        }
        c->source_text = std::u16string(lexer_.source().substr(at.start, prev_end_ - at.start));
        if (c->constructor) c->constructor->class_fields = c.get();
        return c;
    }

    // ---- Patterns ----

    NodePtr binding_target() {
        Token at = t_;
        if (t_.is(u"[") || t_.is(u"{")) {
            NodePtr literal = primary();
            return to_pattern(std::move(literal), true);
        }
        auto id = make_node<Identifier>(at);
        id->name = identifier();
        if (id->name == u"eval" || id->name == u"arguments") error("Unexpected eval or arguments in strict mode");
        return id;
    }

    // An expression reinterpreted as a pattern, as the cover grammars
    // allow: a binding pattern, or an assignment target.
    NodePtr to_pattern(NodePtr n, bool binding) {
        switch (n->kind) {
        case Node::Kind::Identifier: {
            auto& name = static_cast<Identifier*>(n.get())->name;
            if (name == u"eval" || name == u"arguments")
                throw SyntaxError("Unexpected eval or arguments in strict mode", n->line, n->column);
            return n;
        }
        case Node::Kind::Member:
            if (binding) break;
            return n;
        case Node::Kind::Assign: {
            auto* a = static_cast<Assign*>(n.get());
            if (a->op != u"=") break;
            auto p = std::make_unique<AssignmentPattern>();
            p->line = n->line;
            p->column = n->column;
            p->target = to_pattern(std::move(a->target), binding);
            p->default_value = std::move(a->value);
            return p;
        }
        case Node::Kind::AssignmentPattern:
        case Node::Kind::ObjectPattern:
        case Node::Kind::ArrayPattern: return n;
        case Node::Kind::Array: {
            auto* a = static_cast<ArrayLiteral*>(n.get());
            auto p = std::make_unique<ArrayPattern>();
            p->line = n->line;
            p->column = n->column;
            for (size_t i = 0; i < a->elements.size(); i++) {
                NodePtr& e = a->elements[i];
                if (e && e->kind == Node::Kind::Spread) {
                    if (i + 1 != a->elements.size() || trailing_comma_.count(a))
                        throw SyntaxError("Rest element must be last element", e->line, e->column);
                    p->rest = to_pattern(std::move(static_cast<Spread*>(e.get())->argument), binding);
                    if (p->rest->kind == Node::Kind::AssignmentPattern)
                        throw SyntaxError("Invalid destructuring assignment target", e->line, e->column);
                } else {
                    p->elements.push_back(e ? to_pattern(std::move(e), binding) : nullptr);
                }
            }
            return p;
        }
        case Node::Kind::Object: {
            auto* o = static_cast<ObjectLiteral*>(n.get());
            auto p = std::make_unique<ObjectPattern>();
            p->line = n->line;
            p->column = n->column;
            for (size_t i = 0; i < o->properties.size(); i++) {
                ObjectProperty& prop = o->properties[i];
                if (prop.type == ObjectProperty::Type::Spread) {
                    if (i + 1 != o->properties.size())
                        throw SyntaxError("Rest element must be last element", n->line, n->column);
                    p->rest = to_pattern(std::move(prop.value), binding);
                    if (p->rest->kind != Node::Kind::Identifier && (binding || p->rest->kind != Node::Kind::Member))
                        throw SyntaxError("`...` must be followed by an assignable reference in assignment contexts",
                                          n->line, n->column);
                    continue;
                }
                if (prop.type != ObjectProperty::Type::Value && prop.type != ObjectProperty::Type::Shorthand)
                    throw SyntaxError("Invalid destructuring assignment target", n->line, n->column);
                if (prop.type == ObjectProperty::Type::Shorthand && prop.value->kind == Node::Kind::Identifier) {
                    auto& name = static_cast<Identifier*>(prop.value.get())->name;
                    if (is_reserved(name)) throw SyntaxError("Unexpected token '" + narrow(name) + "'", n->line, n->column);
                }
                PatternProperty pp;
                pp.key = std::move(prop.key);
                pp.value = to_pattern(std::move(prop.value), binding);
                p->properties.push_back(std::move(pp));
            }
            covered_.erase(o);
            return p;
        }
        default: break;
        }
        throw SyntaxError(binding ? "Invalid destructuring assignment target" : "Invalid left-hand side in assignment",
                          n->line, n->column);
    }

    // ---- Expressions ----

    NodePtr expression() {
        Token at = t_;
        NodePtr first = assignment();
        if (!t_.is(u",")) return first;
        auto s = make_node<Sequence>(at);
        s->expressions.push_back(std::move(first));
        while (eat(u",")) s->expressions.push_back(assignment());
        return s;
    }

    static bool is_assignment_operator(const Token& t) {
        static const char16_t* const ops[] = {u"=",   u"+=",  u"-=",  u"*=",  u"/=",  u"%=",  u"**=", u"<<=",
                                              u">>=", u">>>=", u"&=", u"|=",  u"^=",  u"&&=", u"||=", u"?\?="};
        if (t.type != Token::Type::Punctuator) return false;
        for (const char16_t* op : ops)
            if (t.value == op) return true;
        return false;
    }

    NodePtr assignment() {
        Token at = t_;
        // yield
        if (is_name(u"yield") && context_->yield_allowed) return yield_expression();
        // async x => ..., x => ...
        if (is_name(u"async") && !peek().newline_before) {
            Token next = peek();
            if (next.type == Token::Type::Identifier && !is_reserved(next.value) && !next.is_name(u"function")) {
                advance();
                auto id = make_node<Identifier>(t_);
                id->name = identifier();
                NodeList params;
                params.push_back(std::move(id));
                if (!t_.is(u"=>")) unexpected();
                return arrow_function(at, std::move(params), true);
            }
        }
        if (at_identifier() && peek().is(u"=>")) {
            auto id = make_node<Identifier>(t_);
            id->name = identifier();
            NodeList params;
            params.push_back(to_pattern(std::move(id), true));
            return arrow_function(at, std::move(params), false);
        }
        NodePtr left = conditional();
        if (left->kind == Node::Kind::Function && static_cast<FunctionNode*>(left.get())->is_arrow) return left;
        if (is_assignment_operator(t_)) {
            std::u16string op = t_.value;
            if (op == u"=" && (left->kind == Node::Kind::Array || left->kind == Node::Kind::Object)) {
                left = to_pattern(std::move(left), false);
            } else if (left->kind != Node::Kind::Identifier && left->kind != Node::Kind::Member) {
                error("Invalid left-hand side in assignment");
            } else if (left->kind == Node::Kind::Identifier) {
                auto& name = static_cast<Identifier*>(left.get())->name;
                if (name == u"eval" || name == u"arguments") error("Unexpected eval or arguments in strict mode");
            }
            advance();
            auto a = make_node<Assign>(at);
            a->op = op;
            a->target = std::move(left);
            a->value = assignment();
            return a;
        }
        check_covered(left.get());
        return left;
    }

    // An object literal with a shorthand initialiser ({a = 1}) is only
    // valid as a pattern.
    void check_covered(const Node* n) {
        if (n && n->kind == Node::Kind::Object && covered_.count(n))
            throw SyntaxError("Invalid shorthand property initializer", n->line, n->column);
    }

    NodePtr yield_expression() {
        Token at = t_;
        if (context_->in_class_field) unexpected();
        advance();
        auto y = make_node<Yield>(at);
        if (!t_.newline_before) {
            if (eat(u"*")) {
                y->delegate = true;
                y->argument = assignment();
            } else if (!t_.is(u")") && !t_.is(u"]") && !t_.is(u"}") && !t_.is(u",") && !t_.is(u";") &&
                       !t_.is(u":") && t_.type != Token::Type::End && !is_name(u"in") &&
                       !(t_.type == Token::Type::Template && false)) {
                y->argument = assignment();
            }
        }
        return y;
    }

    NodePtr conditional() {
        Token at = t_;
        NodePtr test = binary(0);
        if (!t_.is(u"?")) return test;
        check_covered(test.get());
        advance();
        auto c = make_node<Conditional>(at);
        c->test = std::move(test);
        bool saved = no_in_;
        no_in_ = false;
        c->consequent = assignment();
        no_in_ = saved;
        expect(u":");
        c->alternate = assignment();
        return c;
    }

    // Binary operators by precedence; 0 is ??.
    int precedence(const Token& t) const {
        if (t.type == Token::Type::Identifier && !t.escaped) {
            if (t.value == u"instanceof") return 7;
            if (t.value == u"in" && !no_in_) return 7;
            return -1;
        }
        if (t.type != Token::Type::Punctuator) return -1;
        const auto& v = t.value;
        if (v == u"??") return 0;
        if (v == u"||") return 1;
        if (v == u"&&") return 2;
        if (v == u"|") return 3;
        if (v == u"^") return 4;
        if (v == u"&") return 5;
        if (v == u"==" || v == u"!=" || v == u"===" || v == u"!==") return 6;
        if (v == u"<" || v == u">" || v == u"<=" || v == u">=") return 7;
        if (v == u"<<" || v == u">>" || v == u">>>") return 8;
        if (v == u"+" || v == u"-") return 9;
        if (v == u"*" || v == u"/" || v == u"%") return 10;
        if (v == u"**") return 11;
        return -1;
    }

    NodePtr binary(int min) {
        Token at = t_;
        NodePtr left;
        // #x in obj
        if (t_.type == Token::Type::PrivateName) {
            std::u16string name = t_.value;
            advance();
            if (!is_name(u"in") || no_in_) unexpected();
            advance();
            auto p = make_node<PrivateIn>(at);
            p->name = name;
            p->object = binary(8);
            left = std::move(p);
        } else {
            left = unary();
        }
        for (;;) {
            int p = precedence(t_);
            if (p < 0 || p < min) return left;
            check_covered(left.get());
            std::u16string op = t_.value;
            advance();
            // ** is right-associative.
            NodePtr right = binary(op == u"**" ? p : p + 1);
            check_covered(right.get());
            if (op == u"&&" || op == u"||" || op == u"??") {
                auto l = make_node<Logical>(at);
                l->op = op;
                l->left = std::move(left);
                l->right = std::move(right);
                left = std::move(l);
            } else {
                if (op == u"**" && left->kind == Node::Kind::Unary)
                    error("Unary operator used immediately before exponentiation expression. Parenthesis must be used to disambiguate operator precedence");
                auto b = make_node<Binary>(at);
                b->op = op;
                b->left = std::move(left);
                b->right = std::move(right);
                left = std::move(b);
            }
        }
    }

    NodePtr unary() {
        Token at = t_;
        if (t_.type == Token::Type::Punctuator &&
            (t_.value == u"!" || t_.value == u"~" || t_.value == u"+" || t_.value == u"-")) {
            std::u16string op = t_.value;
            advance();
            auto u = make_node<Unary>(at);
            u->op = op;
            u->argument = unary();
            return u;
        }
        if (is_name(u"typeof") || is_name(u"void") || is_name(u"delete")) {
            std::u16string op = t_.value;
            advance();
            auto u = make_node<Unary>(at);
            u->op = op;
            u->argument = unary();
            if (op == u"delete" && u->argument->kind == Node::Kind::Identifier)
                error("Delete of an unqualified identifier in strict mode.");
            if (op == u"delete" && u->argument->kind == Node::Kind::Member &&
                static_cast<Member*>(u->argument.get())->property.is_private)
                error("Private fields can not be deleted");
            return u;
        }
        if (is_name(u"await") && context_->await_allowed) {
            if (context_->in_class_field) unexpected();
            context_->saw_await = true;
            advance();
            auto a = make_node<Await>(at);
            a->argument = unary();
            return a;
        }
        if (t_.is(u"++") || t_.is(u"--")) {
            bool inc = t_.is(u"++");
            advance();
            auto u = make_node<Update>(at);
            u->increment = inc;
            u->prefix = true;
            u->argument = unary();
            check_simple_target(u->argument.get(), "Invalid left-hand side expression in prefix operation");
            return u;
        }
        NodePtr e = left_hand_side();
        if ((t_.is(u"++") || t_.is(u"--")) && !t_.newline_before) {
            check_simple_target(e.get(), "Invalid left-hand side expression in postfix operation");
            auto u = make_node<Update>(at);
            u->increment = t_.is(u"++");
            u->prefix = false;
            u->argument = std::move(e);
            advance();
            return u;
        }
        return e;
    }

    void check_simple_target(const Node* n, const char* message) {
        if (n->kind == Node::Kind::Identifier) {
            auto& name = static_cast<const Identifier*>(n)->name;
            if (name == u"eval" || name == u"arguments") error("Unexpected eval or arguments in strict mode");
            return;
        }
        if (n->kind != Node::Kind::Member) throw SyntaxError(message, n->line, n->column);
    }

    NodeList arguments() {
        expect(u"(");
        NodeList args;
        while (!eat(u")")) {
            if (t_.is(u"...")) {
                Token at = t_;
                advance();
                auto s = make_node<Spread>(at);
                s->argument = assignment();
                args.push_back(std::move(s));
            } else {
                args.push_back(assignment());
            }
            if (!t_.is(u")")) expect(u",");
        }
        return args;
    }

    // Calls, members, new, optional chains and tagged templates.
    NodePtr left_hand_side() {
        Token at = t_;
        NodePtr e;
        if (is_name(u"new")) {
            e = new_expression();
        } else if (is_name(u"super")) {
            advance();
            if (t_.is(u"(")) {
                if (!in_derived_constructor()) error("'super' keyword unexpected here");
                auto c = make_node<Call>(at);
                c->callee = make_plain(Node::Kind::Super, at);
                c->arguments = arguments();
                e = std::move(c);
            } else if (t_.is(u".") || t_.is(u"[")) {
                if (!in_method()) error("'super' keyword unexpected here");
                e = make_plain(Node::Kind::Super, at);
            } else {
                error("'super' keyword unexpected here");
            }
        } else if (is_name(u"import")) {
            advance();
            if (eat(u".")) {
                if (!is_name(u"meta")) unexpected();
                if (!module_) error("Cannot use 'import.meta' outside a module");
                advance();
                e = make_plain(Node::Kind::ImportMeta, at);
            } else {
                expect(u"(");
                auto c = make_node<ImportCall>(at);
                c->specifier = assignment();
                if (eat(u",") && !t_.is(u")")) {
                    assignment();  // options, ignored
                    eat(u",");
                }
                expect(u")");
                e = std::move(c);
            }
        } else {
            e = primary();
        }
        bool chain = false;
        for (;;) {
            Token here = t_;
            if (t_.is(u".")) {
                advance();
                auto m = make_node<Member>(here);
                m->object = std::move(e);
                m->property = member_name();
                e = std::move(m);
            } else if (t_.is(u"?.")) {
                advance();
                chain = true;
                if (t_.is(u"(")) {
                    auto c = make_node<Call>(here);
                    c->callee = std::move(e);
                    c->arguments = arguments();
                    c->optional = true;
                    e = std::move(c);
                } else if (t_.is(u"[")) {
                    advance();
                    auto m = make_node<Member>(here);
                    m->object = std::move(e);
                    m->property.computed = expression();
                    m->optional = true;
                    expect(u"]");
                    e = std::move(m);
                } else {
                    auto m = make_node<Member>(here);
                    m->object = std::move(e);
                    m->property = member_name();
                    m->optional = true;
                    e = std::move(m);
                }
            } else if (t_.is(u"[")) {
                advance();
                auto m = make_node<Member>(here);
                m->object = std::move(e);
                bool saved = no_in_;
                no_in_ = false;
                m->property.computed = expression();
                no_in_ = saved;
                expect(u"]");
                e = std::move(m);
            } else if (t_.is(u"(")) {
                auto c = make_node<Call>(here);
                c->callee = std::move(e);
                c->arguments = arguments();
                e = std::move(c);
            } else if (t_.type == Token::Type::Template) {
                if (chain) error("Invalid tagged template on optional chain");
                auto tagged = make_node<TaggedTemplate>(here);
                tagged->tag = std::move(e);
                tagged->quasi = template_literal(true);
                e = std::move(tagged);
            } else {
                break;
            }
        }
        if (chain) {
            auto o = make_node<OptionalChain>(at);
            o->expression = std::move(e);
            return o;
        }
        return e;
    }

    PropertyName member_name() {
        PropertyName name;
        if (t_.type == Token::Type::PrivateName) {
            name.name = t_.value;
            name.is_private = true;
            advance();
            return name;
        }
        if (t_.type != Token::Type::Identifier) unexpected();
        name.name = t_.value;
        advance();
        return name;
    }

    NodePtr new_expression() {
        Token at = t_;
        advance();  // new
        if (eat(u".")) {
            if (!is_name(u"target")) unexpected();
            if (!context_->function) error("new.target expression is not allowed here");
            advance();
            return make_plain(Node::Kind::NewTarget, at);
        }
        auto n = make_node<New>(at);
        // The callee: a member expression, without calls.
        NodePtr callee;
        if (is_name(u"new")) {
            callee = new_expression();
        } else if (is_name(u"super")) {
            Token s = t_;
            advance();
            if (!in_method()) error("'super' keyword unexpected here");
            callee = make_plain(Node::Kind::Super, s);
        } else if (is_name(u"import")) {
            error("Cannot use new with import");
        } else {
            callee = primary();
        }
        for (;;) {
            Token here = t_;
            if (t_.is(u".")) {
                advance();
                auto m = make_node<Member>(here);
                m->object = std::move(callee);
                m->property = member_name();
                callee = std::move(m);
            } else if (t_.is(u"[")) {
                advance();
                auto m = make_node<Member>(here);
                m->object = std::move(callee);
                m->property.computed = expression();
                expect(u"]");
                callee = std::move(m);
            } else if (t_.type == Token::Type::Template) {
                auto tagged = make_node<TaggedTemplate>(here);
                tagged->tag = std::move(callee);
                tagged->quasi = template_literal(true);
                callee = std::move(tagged);
            } else {
                break;
            }
        }
        if (t_.is(u"?.")) error("Invalid optional chain from new expression");
        n->callee = std::move(callee);
        if (t_.is(u"(")) n->arguments = arguments();
        return n;
    }

    bool in_method() const {
        return nearest_non_arrow() && (nearest_non_arrow()->is_method || nearest_non_arrow()->is_class_constructor);
    }
    bool in_derived_constructor() const {
        const FunctionNode* f = nearest_non_arrow();
        return f && f->is_class_constructor && f->constructor == FunctionNode::Constructor::Derived;
    }
    // The function whose this and super an arrow uses.
    const FunctionNode* nearest_non_arrow() const {
        for (auto it = function_stack_.rbegin(); it != function_stack_.rend(); ++it)
            if (!(*it)->is_arrow) return *it;
        return nullptr;
    }

    std::unique_ptr<TemplateLiteral> template_literal(bool tagged) {
        auto t = make_node<TemplateLiteral>(t_);
        for (;;) {
            if (t_.cooked_invalid && !tagged) error("Invalid escape sequence in template");
            t->cooked.push_back(t_.value);
            t->raw.push_back(t_.raw);
            t->cooked_invalid.push_back(t_.cooked_invalid);
            if (t_.tail) {
                advance();
                return t;
            }
            advance();
            bool saved = no_in_;
            no_in_ = false;
            t->expressions.push_back(expression());
            no_in_ = saved;
            if (!t_.is(u"}")) unexpected();
            t_ = lexer_.template_continue(t_);
        }
    }

    NodePtr primary() {
        Token at = t_;
        switch (t_.type) {
        case Token::Type::Number: {
            auto n = make_node<NumberLiteral>(at);
            n->value = t_.number;
            advance();
            return n;
        }
        case Token::Type::String: {
            auto n = make_node<StringLiteral>(at);
            n->value = t_.value;
            advance();
            return n;
        }
        case Token::Type::Template: return template_literal(false);
        case Token::Type::Punctuator:
            if (t_.is(u"(")) return parenthesised();
            if (t_.is(u"[")) return array_literal();
            if (t_.is(u"{")) return object_literal();
            if (t_.is(u"/") || t_.is(u"/=")) {
                t_ = lexer_.regexp(t_);
                auto r = make_node<RegExpLiteral>(at);
                r->pattern = t_.value;
                r->flags = t_.flags;
                advance();
                return r;
            }
            unexpected();
        case Token::Type::Identifier: break;
        default: unexpected();
        }
        if (!t_.escaped) {
            const auto& w = t_.value;
            if (w == u"this") {
                advance();
                return make_plain(Node::Kind::This, at);
            }
            if (w == u"null") {
                advance();
                return make_plain(Node::Kind::Null, at);
            }
            if (w == u"true" || w == u"false") {
                auto b = make_node<BooleanLiteral>(at);
                b->value = w == u"true";
                advance();
                return b;
            }
            if (w == u"function") {
                advance();
                bool generator = eat(u"*");
                return function_expression(at, false, generator);
            }
            if (w == u"async" && peek().is_name(u"function") && !peek().newline_before) {
                advance();
                advance();
                bool generator = eat(u"*");
                return function_expression(at, true, generator);
            }
            if (w == u"async" && peek().is(u"(") && !peek().newline_before) {
                // async(...) is a call, unless => follows: an async arrow.
                advance();
                Token args_at = t_;
                NodeList args = arguments();
                if (t_.is(u"=>") && !t_.newline_before) {
                    NodeList params;
                    for (size_t i = 0; i < args.size(); i++) {
                        NodePtr& a = args[i];
                        if (a->kind == Node::Kind::Spread) {
                            auto rest = std::make_unique<RestElement>();
                            rest->line = a->line;
                            rest->column = a->column;
                            rest->target = to_pattern(std::move(static_cast<Spread*>(a.get())->argument), true);
                            params.push_back(std::move(rest));
                        } else {
                            params.push_back(to_pattern(std::move(a), true));
                        }
                    }
                    return arrow_function(at, std::move(params), true);
                }
                auto c = make_node<Call>(args_at);
                auto id = make_node<Identifier>(at);
                id->name = u"async";
                c->callee = std::move(id);
                c->arguments = std::move(args);
                return c;
            }
            if (w == u"class") {
                auto c = class_tail(false);
                return c;
            }
        }
        auto id = make_node<Identifier>(at);
        id->name = identifier();
        if (id->name == u"arguments") {
            for (auto it = function_stack_.rbegin(); it != function_stack_.rend(); ++it) {
                (*it)->uses_arguments = true;
                if (!(*it)->is_arrow) break;
            }
        }
        return id;
    }

    NodePtr function_expression(const Token& start, bool is_async, bool generator) {
        auto f = make_node<FunctionNode>(start);
        f->is_async = is_async;
        f->is_generator = generator;
        f->is_expression = true;
        if (t_.type == Token::Type::Identifier) {
            f->name = t_.value;
            if (is_reserved(f->name) || (f->name == u"await" && (is_async || module_))) unexpected();
            advance();
        }
        function_body(*f, start);
        return f;
    }

    // ( ... ): a parenthesised expression, or an arrow function's
    // parameters, as the cover grammar
    // CoverParenthesizedExpressionAndArrowParameterList allows.
    NodePtr parenthesised() {
        Token at = t_;
        advance();
        bool saved = no_in_;
        no_in_ = false;
        NodeList items;
        bool rest = false, trailing = false;
        while (!t_.is(u")")) {
            if (t_.is(u"...")) {
                Token r = t_;
                advance();
                auto re = make_node<RestElement>(r);
                re->target = binding_target();
                items.push_back(std::move(re));
                rest = true;
                if (!t_.is(u")")) error("Rest parameter must be last formal parameter");
                break;
            }
            items.push_back(assignment_allowing_cover());
            if (t_.is(u")")) break;
            expect(u",");
            if (t_.is(u")")) trailing = true;
        }
        advance();
        no_in_ = saved;
        if (t_.is(u"=>") && !t_.newline_before) {
            NodeList params;
            for (auto& item : items)
                params.push_back(item->kind == Node::Kind::RestElement ? std::move(item) : to_pattern(std::move(item), true));
            return arrow_function(at, std::move(params), false);
        }
        if (items.empty() || rest || trailing) throw SyntaxError("Unexpected token ')'", at.line, at.column);
        for (auto& item : items) check_covered(item.get());
        if (items.size() == 1) {
            parenthesised_.insert(items[0].get());
            return std::move(items[0]);
        }
        auto s = make_node<Sequence>(at);
        s->expressions = std::move(items);
        return s;
    }

    // An assignment expression where {a = 1} may still become a pattern.
    NodePtr assignment_allowing_cover() {
        allow_cover_++;
        NodePtr e = assignment();
        allow_cover_--;
        return e;
    }

    NodePtr array_literal() {
        Token at = t_;
        advance();
        auto a = make_node<ArrayLiteral>(at);
        while (!t_.is(u"]")) {
            if (t_.is(u",")) {
                advance();
                a->elements.push_back(nullptr);
                continue;
            }
            if (t_.is(u"...")) {
                Token s = t_;
                advance();
                auto spread = make_node<Spread>(s);
                spread->argument = assignment_allowing_cover();
                a->elements.push_back(std::move(spread));
            } else {
                a->elements.push_back(assignment_allowing_cover());
            }
            if (t_.is(u"]")) break;
            expect(u",");
            if (t_.is(u"]")) trailing_comma_.insert(a.get());
        }
        advance();
        return a;
    }

    NodePtr object_literal() {
        Token at = t_;
        advance();
        auto o = make_node<ObjectLiteral>(at);
        while (!t_.is(u"}")) {
            Token start = t_;
            ObjectProperty p;
            if (t_.is(u"...")) {
                advance();
                p.type = ObjectProperty::Type::Spread;
                p.value = assignment_allowing_cover();
                o->properties.push_back(std::move(p));
                if (!t_.is(u"}")) expect(u",");
                continue;
            }
            bool is_async = false, generator = false;
            ObjectProperty::Type accessor = ObjectProperty::Type::Value;
            if (is_name(u"async")) {
                Token next = peek();
                if (!next.is(u"(") && !next.is(u":") && !next.is(u",") && !next.is(u"}") && !next.is(u"=") &&
                    !next.newline_before) {
                    advance();
                    is_async = true;
                }
            }
            if (eat(u"*")) generator = true;
            if ((is_name(u"get") || is_name(u"set")) && !is_async && !generator) {
                Token next = peek();
                if (!next.is(u"(") && !next.is(u":") && !next.is(u",") && !next.is(u"}") && !next.is(u"=")) {
                    accessor = is_name(u"get") ? ObjectProperty::Type::Getter : ObjectProperty::Type::Setter;
                    advance();
                }
            }
            bool was_identifier = t_.type == Token::Type::Identifier;
            Token key_token = t_;
            p.key = property_name(false);
            if (accessor != ObjectProperty::Type::Value) {
                p.type = accessor;
                p.value = method(start, false, false);
            } else if (t_.is(u"(")) {
                p.type = ObjectProperty::Type::Method;
                p.value = method(start, is_async, generator);
            } else if (is_async || generator) {
                unexpected();
            } else if (eat(u":")) {
                p.value = assignment_allowing_cover();
            } else if (was_identifier && !p.key.computed) {
                // Shorthand: {a}, or {a = 1} as a pattern only.
                p.type = ObjectProperty::Type::Shorthand;
                if (is_reserved(key_token.value) || (key_token.value == u"await" && context_->await_allowed))
                    throw SyntaxError("Unexpected token '" + narrow(key_token.value) + "'", key_token.line, key_token.column);
                auto id = make_node<Identifier>(key_token);
                id->name = p.key.name;
                if (id->name == u"arguments") {
                    for (auto it = function_stack_.rbegin(); it != function_stack_.rend(); ++it) {
                        (*it)->uses_arguments = true;
                        if (!(*it)->is_arrow) break;
                    }
                }
                if (t_.is(u"=")) {
                    Token eq = t_;
                    advance();
                    auto a = make_node<Assign>(eq);
                    a->op = u"=";
                    a->target = std::move(id);
                    a->value = assignment();
                    p.value = std::move(a);
                    covered_.insert(o.get());
                } else {
                    p.value = std::move(id);
                }
            } else {
                unexpected();
            }
            o->properties.push_back(std::move(p));
            if (!t_.is(u"}")) expect(u",");
        }
        advance();
        return o;
    }

    Program& program_;
    Lexer lexer_;
    bool module_;
    Token t_;
    size_t prev_end_ = 0;
    int prev_line_ = 0;
    Context* context_ = nullptr;
    int block_depth_ = 0;
    bool no_in_ = false;
    int allow_cover_ = 0;
    std::vector<FunctionNode*> function_stack_;
    std::set<const Node*> covered_;           // object literals with {a = 1}
    std::set<const Node*> trailing_comma_;    // array literals ending in a comma
    std::set<const Node*> parenthesised_;

    friend struct FunctionScope;
};

}  // namespace

std::unique_ptr<Program> parse_script(std::u16string source, std::u16string url) {
    auto program = std::make_unique<Program>();
    program->source = std::move(source);
    program->url = std::move(url);
    Parser(*program, false).parse_program();
    return program;
}

std::unique_ptr<Program> parse_module(std::u16string source, std::u16string url) {
    auto program = std::make_unique<Program>();
    program->source = std::move(source);
    program->url = std::move(url);
    Parser(*program, true).parse_program();
    return program;
}

}  // namespace js
