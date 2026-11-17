#include "js/scopes.h"

#include <algorithm>

#include "js/bytecode.h"

namespace js {

Variable* ScopeInfo::find(const std::u16string& name) const {
    for (const auto& v : variables)
        if (v->name == name) return v.get();
    return nullptr;
}

Variable* ScopeInfo::declare(const std::u16string& name, Variable::Kind kind) {
    if (Variable* existing = find(name)) return existing;
    auto v = std::make_unique<Variable>();
    v->name = name;
    v->kind = kind;
    v->scope = this;
    variables.push_back(std::move(v));
    return variables.back().get();
}

ScopeInfo* ScopeTree::scope_of(const void* node) const {
    auto it = scopes.find(node);
    return it == scopes.end() ? nullptr : it->second;
}

Resolution resolve(const ScopeInfo* from, const std::u16string& name) {
    Resolution r;
    for (const ScopeInfo* s = from; s; s = s->outer) {
        if (Variable* v = s->find(name)) {
            r.variable = v;
            return r;
        }
        if (s->is_closure()) r.crosses_closure = true;
    }
    return r;
}

void bound_names(const Node* n, std::vector<std::u16string>& out) {
    if (!n) return;
    switch (n->kind) {
    case Node::Kind::Identifier: out.push_back(static_cast<const Identifier*>(n)->name); break;
    case Node::Kind::AssignmentPattern: bound_names(static_cast<const AssignmentPattern*>(n)->target.get(), out); break;
    case Node::Kind::RestElement: bound_names(static_cast<const RestElement*>(n)->target.get(), out); break;
    case Node::Kind::ArrayPattern:
        for (const auto& e : static_cast<const ArrayPattern*>(n)->elements) bound_names(e.get(), out);
        bound_names(static_cast<const ArrayPattern*>(n)->rest.get(), out);
        break;
    case Node::Kind::ObjectPattern:
        for (const auto& p : static_cast<const ObjectPattern*>(n)->properties) bound_names(p.value.get(), out);
        bound_names(static_cast<const ObjectPattern*>(n)->rest.get(), out);
        break;
    default: break;
    }
}

namespace {

class Analyser {
public:
    explicit Analyser(ScopeTree& tree) : tree_(tree) {}

    void program(const Program& p) {
        ScopeInfo* s = push(p.is_module ? ScopeInfo::Kind::Module : ScopeInfo::Kind::Script, &p);
        tree_.top = s;
        for (const auto& item : p.body) {
            if (item->kind != Node::Kind::Import) continue;
            for (const auto& e : static_cast<const ImportDeclaration*>(item.get())->entries)
                s->declare(e.local_name, Variable::Kind::Const);
        }
        for (const auto& name : p.var_names) s->declare(name, Variable::Kind::Var);
        for (const FunctionNode* f : p.hoisted_functions) s->declare(f->name, Variable::Kind::Function);
        for (const auto& l : p.scope.lexical) s->declare(l.name, l.is_const ? Variable::Kind::Const : Variable::Kind::Let);
        if (p.is_module) s->declare(u"*default*", Variable::Kind::Const);
        for (const auto& item : p.body) statement(item.get());
        pop();
        resolve_references();
        allocate();
    }

private:
    ScopeInfo* push(ScopeInfo::Kind kind, const void* key) {
        auto s = std::make_unique<ScopeInfo>();
        s->kind = kind;
        s->outer = current_;
        s->closure = s->is_closure() ? s.get() : current_->closure;
        ScopeInfo* raw = s.get();
        tree_.all.push_back(std::move(s));
        if (key) tree_.scopes[key] = raw;
        current_ = raw;
        return raw;
    }
    void pop() { current_ = current_->outer; }
    void reference(const std::u16string& name) { references_.push_back({current_, name}); }

    // A statement list's own declarations: function declarations first,
    // as they're set when the scope begins.
    void declare_lexical(const js::Scope& scope) {
        for (const FunctionNode* f : scope.functions) current_->declare(f->name, Variable::Kind::Function);
        for (const auto& l : scope.lexical) current_->declare(l.name, l.is_const ? Variable::Kind::Const : Variable::Kind::Let);
    }

    void function(const FunctionNode* f) {
        ScopeInfo* fs = push(ScopeInfo::Kind::Function, f);
        fs->function = f;
        for (const auto& name : f->param_names) fs->declare(name, Variable::Kind::Parameter);
        if (!f->is_arrow) {
            fs->declare(u".this", Variable::Kind::This);
            fs->declare(u".new_target", Variable::Kind::NewTarget);
            fs->declare(u".function", Variable::Kind::Closure);
        }
        // arguments, unless a parameter, or (with simple parameters) a
        // function or lexical declaration, takes the name.
        auto has = [](const auto& list, const std::u16string& name) {
            return std::find(list.begin(), list.end(), name) != list.end();
        };
        bool arguments_needed = f->uses_arguments && !f->is_arrow && !has(f->param_names, u"arguments");
        if (arguments_needed && f->simple_params) {
            for (const auto* h : f->hoisted_functions)
                if (h->name == u"arguments") arguments_needed = false;
            for (const auto& l : f->body_scope.lexical)
                if (l.name == u"arguments") arguments_needed = false;
        }
        if (arguments_needed) fs->declare(u"arguments", Variable::Kind::Arguments);
        // A function expression's own name, unless its body declares it.
        if (f->is_expression && !f->name.empty() && !f->is_arrow) {
            bool shadowed = has(f->param_names, f->name) || has(f->var_names, f->name);
            for (const auto& l : f->body_scope.lexical) shadowed = shadowed || l.name == f->name;
            if (!shadowed) fs->declare(f->name, Variable::Kind::FunctionName);
        }
        for (const auto& p : f->params) pattern(p.get());
        ScopeInfo* body = fs;
        if (!f->simple_params) {
            body = push(ScopeInfo::Kind::FunctionBody, nullptr);
            tree_.body_scopes[f] = body;
        }
        for (const auto& name : f->var_names) body->declare(name, Variable::Kind::Var);
        for (const FunctionNode* h : f->hoisted_functions) body->declare(h->name, Variable::Kind::Function);
        for (const auto& l : f->body_scope.lexical)
            body->declare(l.name, l.is_const ? Variable::Kind::Const : Variable::Kind::Let);
        if (f->expression_body) expression(f->expression_body.get());
        for (const auto& s : f->body) statement(s.get());
        if (!f->simple_params) pop();
        pop();
    }

    void klass(const ClassNode* c) {
        ScopeInfo* cs = push(ScopeInfo::Kind::Class, c);
        if (!c->name.empty()) cs->declare(c->name, Variable::Kind::ClassBinding);
        for (const auto& e : c->elements)
            if (e.key.is_private) cs->declare(e.key.name, Variable::Kind::PrivateName);
        if (c->superclass) expression(c->superclass.get());
        if (c->constructor) function(c->constructor.get());
        for (const auto& e : c->elements) {
            property_name(e.key);
            function(static_cast<const FunctionNode*>(e.value.get()));
        }
        pop();
    }

    void property_name(const PropertyName& p) {
        if (p.computed) expression(p.computed.get());
    }

    // A binding or assignment target: its names are references too,
    // as a write from an inner function captures what it writes.
    void pattern(const Node* n) {
        if (!n) return;
        switch (n->kind) {
        case Node::Kind::Identifier: reference(static_cast<const Identifier*>(n)->name); break;
        case Node::Kind::AssignmentPattern: {
            auto* a = static_cast<const AssignmentPattern*>(n);
            pattern(a->target.get());
            expression(a->default_value.get());
            break;
        }
        case Node::Kind::RestElement: pattern(static_cast<const RestElement*>(n)->target.get()); break;
        case Node::Kind::ArrayPattern:
            for (const auto& e : static_cast<const ArrayPattern*>(n)->elements) pattern(e.get());
            pattern(static_cast<const ArrayPattern*>(n)->rest.get());
            break;
        case Node::Kind::ObjectPattern:
            for (const auto& p : static_cast<const ObjectPattern*>(n)->properties) {
                property_name(p.key);
                pattern(p.value.get());
            }
            pattern(static_cast<const ObjectPattern*>(n)->rest.get());
            break;
        default: expression(n); break;  // a member expression
        }
    }

    void declaration_targets(const VariableDeclaration* d) {
        for (const auto& decl : d->declarators) {
            pattern(decl.target.get());
            if (decl.init) expression(decl.init.get());
        }
    }

    void statement(const Node* n) {
        if (!n) return;
        switch (n->kind) {
        case Node::Kind::VariableDeclaration: declaration_targets(static_cast<const VariableDeclaration*>(n)); break;
        case Node::Kind::FunctionDeclaration: function(static_cast<const FunctionDeclaration*>(n)->function.get()); break;
        case Node::Kind::ClassDeclaration: {
            auto* c = static_cast<const ClassDeclaration*>(n)->klass.get();
            reference(c->name);
            klass(c);
            break;
        }
        case Node::Kind::ExpressionStatement: expression(static_cast<const ExpressionStatement*>(n)->expression.get()); break;
        case Node::Kind::Block: {
            auto* b = static_cast<const Block*>(n);
            push(ScopeInfo::Kind::Block, b);
            declare_lexical(b->scope);
            for (const auto& s : b->body) statement(s.get());
            pop();
            break;
        }
        case Node::Kind::If: {
            auto* i = static_cast<const If*>(n);
            expression(i->test.get());
            statement(i->consequent.get());
            statement(i->alternate.get());
            break;
        }
        case Node::Kind::For: {
            auto* f = static_cast<const For*>(n);
            auto* d = f->init && f->init->kind == Node::Kind::VariableDeclaration ? static_cast<const VariableDeclaration*>(f->init.get()) : nullptr;
            bool lexical = d && d->type != VariableDeclaration::Type::Var;
            if (lexical) declare_loop(f, d);
            if (d) declaration_targets(d);
            else if (f->init) expression(f->init.get());
            if (f->test) expression(f->test.get());
            if (f->update) expression(f->update.get());
            statement(f->body.get());
            if (lexical) pop();
            break;
        }
        case Node::Kind::ForIn:
        case Node::Kind::ForOf: {
            auto* f = static_cast<const ForInOf*>(n);
            auto* d = f->left->kind == Node::Kind::VariableDeclaration ? static_cast<const VariableDeclaration*>(f->left.get()) : nullptr;
            bool lexical = d && d->type != VariableDeclaration::Type::Var;
            if (lexical) declare_loop(f, d);
            expression(f->right.get());
            if (d) declaration_targets(d);
            else pattern(f->left.get());
            statement(f->body.get());
            if (lexical) pop();
            break;
        }
        case Node::Kind::While: {
            auto* w = static_cast<const While*>(n);
            expression(w->test.get());
            statement(w->body.get());
            break;
        }
        case Node::Kind::DoWhile: {
            auto* d = static_cast<const DoWhile*>(n);
            statement(d->body.get());
            expression(d->test.get());
            break;
        }
        case Node::Kind::Return: expression(static_cast<const Return*>(n)->argument.get()); break;
        case Node::Kind::Throw: expression(static_cast<const Throw*>(n)->argument.get()); break;
        case Node::Kind::Try: {
            auto* t = static_cast<const Try*>(n);
            statement(t->block.get());
            if (t->handler) {
                ScopeInfo* cs = push(ScopeInfo::Kind::Catch, t);
                std::vector<std::u16string> names;
                bound_names(t->param.get(), names);
                for (const auto& name : names) cs->declare(name, Variable::Kind::CatchParameter);
                pattern(t->param.get());
                statement(t->handler.get());
                pop();
            }
            statement(t->finalizer.get());
            break;
        }
        case Node::Kind::Switch: {
            auto* s = static_cast<const Switch*>(n);
            expression(s->discriminant.get());
            push(ScopeInfo::Kind::Switch, s);
            declare_lexical(s->scope);
            for (const auto& c : s->cases) {
                if (c.test) expression(c.test.get());
                for (const auto& st : c.body) statement(st.get());
            }
            pop();
            break;
        }
        case Node::Kind::Labelled: statement(static_cast<const Labelled*>(n)->body.get()); break;
        case Node::Kind::Export: {
            auto* e = static_cast<const ExportDeclaration*>(n);
            if (e->declaration) statement(e->declaration.get());
            if (e->default_expression) {
                const Node* d = e->default_expression.get();
                if (d->kind == Node::Kind::FunctionDeclaration || d->kind == Node::Kind::ClassDeclaration) statement(d);
                else expression(d);
            }
            for (const auto& entry : e->entries)
                if (e->from.empty() && !e->star && !entry.local_name.empty()) reference(entry.local_name);
            break;
        }
        default:
            if (n->kind < Node::Kind::ObjectPattern) expression(n);
            break;
        }
    }

    void declare_loop(const Node* loop, const VariableDeclaration* d) {
        ScopeInfo* ls = push(ScopeInfo::Kind::Loop, loop);
        std::vector<std::u16string> names;
        for (const auto& decl : d->declarators) bound_names(decl.target.get(), names);
        for (const auto& name : names)
            ls->declare(name, d->type == VariableDeclaration::Type::Const ? Variable::Kind::Const : Variable::Kind::Let);
    }

    void arguments(const NodeList& list) {
        for (const auto& a : list) expression(a.get());
    }

    void expression(const Node* n) {
        if (!n) return;
        switch (n->kind) {
        case Node::Kind::Identifier: reference(static_cast<const Identifier*>(n)->name); break;
        case Node::Kind::This: reference(u".this"); break;
        case Node::Kind::NewTarget: reference(u".new_target"); break;
        case Node::Kind::Super:
            reference(u".function");
            reference(u".this");
            break;
        case Node::Kind::Template:
            for (const auto& e : static_cast<const TemplateLiteral*>(n)->expressions) expression(e.get());
            break;
        case Node::Kind::TaggedTemplate: {
            auto* t = static_cast<const TaggedTemplate*>(n);
            expression(t->tag.get());
            for (const auto& e : t->quasi->expressions) expression(e.get());
            break;
        }
        case Node::Kind::Array:
            for (const auto& e : static_cast<const ArrayLiteral*>(n)->elements) expression(e.get());
            break;
        case Node::Kind::Object:
            for (const auto& p : static_cast<const ObjectLiteral*>(n)->properties) {
                property_name(p.key);
                if (p.type == ObjectProperty::Type::Method || p.type == ObjectProperty::Type::Getter ||
                    p.type == ObjectProperty::Type::Setter)
                    function(static_cast<const FunctionNode*>(p.value.get()));
                else
                    expression(p.value.get());
            }
            break;
        case Node::Kind::Function: function(static_cast<const FunctionNode*>(n)); break;
        case Node::Kind::Class: klass(static_cast<const ClassNode*>(n)); break;
        case Node::Kind::Unary: expression(static_cast<const Unary*>(n)->argument.get()); break;
        case Node::Kind::Update: expression(static_cast<const Update*>(n)->argument.get()); break;
        case Node::Kind::Binary: {
            auto* b = static_cast<const Binary*>(n);
            expression(b->left.get());
            expression(b->right.get());
            break;
        }
        case Node::Kind::Logical: {
            auto* l = static_cast<const Logical*>(n);
            expression(l->left.get());
            expression(l->right.get());
            break;
        }
        case Node::Kind::Assign: {
            auto* a = static_cast<const Assign*>(n);
            pattern(a->target.get());
            expression(a->value.get());
            break;
        }
        case Node::Kind::Conditional: {
            auto* c = static_cast<const Conditional*>(n);
            expression(c->test.get());
            expression(c->consequent.get());
            expression(c->alternate.get());
            break;
        }
        case Node::Kind::Call: {
            auto* c = static_cast<const Call*>(n);
            if (c->callee->kind == Node::Kind::Super) reference(u".new_target");
            expression(c->callee.get());
            arguments(c->arguments);
            break;
        }
        case Node::Kind::New: {
            auto* nw = static_cast<const New*>(n);
            expression(nw->callee.get());
            arguments(nw->arguments);
            break;
        }
        case Node::Kind::Member: {
            auto* m = static_cast<const Member*>(n);
            expression(m->object.get());
            if (m->property.is_private) reference(m->property.name);
            property_name(m->property);
            break;
        }
        case Node::Kind::OptionalChain: expression(static_cast<const OptionalChain*>(n)->expression.get()); break;
        case Node::Kind::Sequence:
            for (const auto& e : static_cast<const Sequence*>(n)->expressions) expression(e.get());
            break;
        case Node::Kind::Spread: expression(static_cast<const Spread*>(n)->argument.get()); break;
        case Node::Kind::Yield: expression(static_cast<const Yield*>(n)->argument.get()); break;
        case Node::Kind::Await: expression(static_cast<const Await*>(n)->argument.get()); break;
        case Node::Kind::ImportCall: expression(static_cast<const ImportCall*>(n)->specifier.get()); break;
        case Node::Kind::PrivateIn: {
            auto* p = static_cast<const PrivateIn*>(n);
            reference(p->name);
            expression(p->object.get());
            break;
        }
        case Node::Kind::ObjectPattern:
        case Node::Kind::ArrayPattern:
        case Node::Kind::AssignmentPattern:
        case Node::Kind::RestElement: pattern(n); break;
        default: break;
        }
    }

    void resolve_references() {
        for (const auto& [scope, name] : references_) {
            Resolution r = resolve(scope, name);
            if (r.variable && r.crosses_closure) r.variable->captured = true;
        }
    }

    // Where each variable lives: by name at a script's or module's top
    // level; in a context slot if an inner function uses it; else in a
    // register, the fixed ones where a frame already has the value.
    void allocate() {
        for (const auto& owned : tree_.all) {
            ScopeInfo* s = owned.get();
            ScopeInfo* c = s->closure;
            uint32_t params = c->function ? static_cast<uint32_t>(c->function->params.size()) : 0;
            for (const auto& owned_var : s->variables) {
                Variable* v = owned_var.get();
                if (s->kind == ScopeInfo::Kind::Script) {
                    v->location = Variable::Location::Global;
                    continue;
                }
                if (s->kind == ScopeInfo::Kind::Module) {
                    v->location = Variable::Location::Module;
                    continue;
                }
                if (v->captured) {
                    v->location = Variable::Location::Context;
                    v->index = s->context_slots++;
                    continue;
                }
                v->location = Variable::Location::Register;
                switch (v->kind) {
                case Variable::Kind::This: v->index = kThisRegister; break;
                case Variable::Kind::NewTarget: v->index = kNewTargetRegister; break;
                case Variable::Kind::Closure:
                case Variable::Kind::FunctionName: v->index = kClosureRegister; break;
                case Variable::Kind::Parameter:
                    if (s->kind == ScopeInfo::Kind::Function && s->function->simple_params) {
                        const auto& names = s->function->param_names;
                        v->index = kFirstParameterRegister +
                                   static_cast<uint32_t>(std::find(names.begin(), names.end(), v->name) - names.begin());
                        break;
                    }
                    [[fallthrough]];
                default: v->index = kFirstParameterRegister + params + c->register_count++; break;
                }
            }
        }
    }

    ScopeTree& tree_;
    ScopeInfo* current_ = nullptr;
    std::vector<std::pair<ScopeInfo*, std::u16string>> references_;
};

}  // namespace

std::unique_ptr<ScopeTree> analyse_scopes(const Program& program) {
    auto tree = std::make_unique<ScopeTree>();
    Analyser(*tree).program(program);
    return tree;
}

}  // namespace js
