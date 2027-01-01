#include "compiler.hpp"

#include <algorithm>
#include <cmath>

namespace pysafe {

Compiler::Compiler(Heap& heap) : heap_(heap) {}

int Compiler::resolve_local(const std::string& name) const {
    const auto& s = scopes_.back();
    if (!s.is_function) return -1;
    if (s.globals.count(name) || s.nonlocals.count(name)) return -1;
    auto it = s.locals.find(name);
    if (it != s.locals.end()) return static_cast<int>(it->second);
    return -1;
}

int Compiler::resolve_free(size_t scope_idx, const std::string& name) {
    if (scope_idx == 0) return -1;
    Scope& sc = scopes_[scope_idx];
    if (!sc.is_function || sc.globals.count(name)) return -1;

    auto fit = sc.free_vars.find(name);
    if (fit != sc.free_vars.end()) return static_cast<int>(fit->second);

    Scope& parent = scopes_[scope_idx - 1];
    if (!parent.is_function) return -1;

    // Check if parent owns this local (class-body scopes are never visible to nested functions)
    auto pit = parent.locals.find(name);
    if (!parent.is_class_body && pit != parent.locals.end() && !parent.globals.count(name) && !parent.nonlocals.count(name)) {
        parent.cell_locals.insert(name);
        uint16_t cell_idx = static_cast<uint16_t>(sc.captures.size());
        sc.captures.push_back(CaptureInfo{true, pit->second});
        sc.free_vars[name] = cell_idx;
        return static_cast<int>(cell_idx);
    }

    // Recurse up to grandparent
    int parent_free = resolve_free(scope_idx - 1, name);
    if (parent_free >= 0) {
        uint16_t cell_idx = static_cast<uint16_t>(sc.captures.size());
        sc.captures.push_back(CaptureInfo{false, static_cast<uint16_t>(parent_free)});
        sc.free_vars[name] = cell_idx;
        return static_cast<int>(cell_idx);
    }
    return -1;
}

uint16_t Compiler::alloc_hidden_local() {
    auto& s = cur();
    uint16_t slot = s.next_hidden_local++;
    if (s.chunk->local_count < s.next_hidden_local) {
        s.chunk->local_count = s.next_hidden_local;
    }
    return slot;
}

void Compiler::collect_target_names(const Expr& target, Scope& scope) {
    if (auto* v = std::get_if<VarExpr>(&target.node)) {
        if (!scope.globals.count(v->name) && !scope.nonlocals.count(v->name) && !scope.locals.count(v->name)) {
            scope.locals[v->name] = scope.next_hidden_local++;
        }
    } else if (auto* st = std::get_if<StarredExpr>(&target.node)) {
        collect_target_names(*st->value, scope);
    } else if (auto* t = std::get_if<TupleExpr>(&target.node)) {
        for (const auto& e : t->elements) collect_target_names(*e, scope);
    } else if (auto* l = std::get_if<ListExpr>(&target.node)) {
        for (const auto& e : l->elements) collect_target_names(*e, scope);
    }
}

void Compiler::collect_pattern_names(const MatchPattern& pat, Scope& scope) {
    auto add_n = [&](const std::string& n) {
        if (!n.empty() && n != "_" && !scope.globals.count(n) && !scope.nonlocals.count(n) && !scope.locals.count(n)) {
            scope.locals[n] = scope.next_hidden_local++;
        }
    };
    if (pat.kind == MatchPattern::Kind::CAPTURE || pat.kind == MatchPattern::Kind::STAR) add_n(pat.capture_name);
    add_n(pat.as_name);
    add_n(pat.mapping_rest);
    for (const auto& sp : pat.sub_patterns) collect_pattern_names(sp, scope);
    for (const auto& [k, vp] : pat.mapping_items) collect_pattern_names(*vp, scope);
    for (const auto& [k, vp] : pat.class_kwargs) collect_pattern_names(*vp, scope);
}

void Compiler::prescan_locals(const std::vector<StmtPtr>& stmts, Scope& scope) {
    // Pass 1: global & nonlocal declarations
    for (const auto& st : stmts) {
        if (auto* g = std::get_if<GlobalStmt>(&st->node)) {
            for (const auto& n : g->names) scope.globals.insert(n);
        } else if (auto* nl = std::get_if<NonlocalStmt>(&st->node)) {
            for (const auto& n : nl->names) scope.nonlocals.insert(n);
        }
    }
    // Pass 2: collect assigned locals
    auto add_local = [&](const std::string& n) {
        if (!scope.globals.count(n) && !scope.nonlocals.count(n) && !scope.locals.count(n)) {
            scope.locals[n] = scope.next_hidden_local++;
        }
    };
    for (const auto& st : stmts) {
        if (auto* a = std::get_if<AssignStmt>(&st->node)) {
            for (const auto& tgt : a->targets) collect_target_names(*tgt, scope);
        } else if (auto* an = std::get_if<AnnAssignStmt>(&st->node)) {
            if (an->value) add_local(an->name);
            if (scope.is_class_body) add_local("__annotations__");
        } else if (auto* aa = std::get_if<AugAssignStmt>(&st->node)) {
            collect_target_names(*aa->target, scope);
        } else if (auto* f = std::get_if<ForStmt>(&st->node)) {
            collect_target_names(*f->target, scope);
            prescan_locals(f->body, scope);
            prescan_locals(f->else_body, scope);
        } else if (auto* w = std::get_if<WhileStmt>(&st->node)) {
            prescan_locals(w->body, scope);
            prescan_locals(w->else_body, scope);
        } else if (auto* ifs = std::get_if<IfStmt>(&st->node)) {
            for (const auto& br : ifs->branches) prescan_locals(br.body, scope);
            prescan_locals(ifs->else_body, scope);
        } else if (auto* fd = std::get_if<FuncDefStmt>(&st->node)) {
            add_local(fd->name);
        } else if (auto* cd = std::get_if<ClassDefStmt>(&st->node)) {
            add_local(cd->name);
        } else if (auto* ts = std::get_if<TryStmt>(&st->node)) {
            prescan_locals(ts->try_body, scope);
            for (const auto& ec : ts->excepts) {
                if (!ec.var_name.empty()) add_local(ec.var_name);
                prescan_locals(ec.body, scope);
            }
            prescan_locals(ts->else_body, scope);
            prescan_locals(ts->finally_body, scope);
        } else if (auto* ws = std::get_if<WithStmt>(&st->node)) {
            for (const auto& it : ws->items) {
                if (it.var_target) collect_target_names(*it.var_target, scope);
            }
            prescan_locals(ws->body, scope);
        } else if (auto* ms = std::get_if<MatchStmt>(&st->node)) {
            for (const auto& c : ms->cases) {
                collect_pattern_names(c.pattern, scope);
                prescan_locals(c.body, scope);
            }
        } else if (auto* imp = std::get_if<ImportStmt>(&st->node)) {
            for (const auto& item : imp->items) add_local(item.alias);
        } else if (auto* fimp = std::get_if<FromImportStmt>(&st->node)) {
            for (const auto& [orig, alias] : fimp->names) add_local(alias);
        }
    }
    scope.chunk->local_count = scope.next_hidden_local;
}

bool Compiler::expr_contains_yield(const Expr& e) const {
    if (std::holds_alternative<YieldExpr>(e.node)) return true;
    if (auto* u = std::get_if<UnaryExpr>(&e.node)) return expr_contains_yield(*u->operand);
    if (auto* b = std::get_if<BinaryExpr>(&e.node)) return expr_contains_yield(*b->left) || expr_contains_yield(*b->right);
    if (auto* t = std::get_if<TernaryExpr>(&e.node)) {
        return expr_contains_yield(*t->cond) || expr_contains_yield(*t->then_expr) || expr_contains_yield(*t->else_expr);
    }
    return false;
}

bool Compiler::contains_yield(const std::vector<StmtPtr>& stmts) const {
    for (const auto& s : stmts) {
        if (auto* es = std::get_if<ExprStmt>(&s->node)) {
            if (expr_contains_yield(*es->expr)) return true;
        } else if (auto* as = std::get_if<AssignStmt>(&s->node)) {
            if (expr_contains_yield(*as->value)) return true;
        } else if (auto* an = std::get_if<AnnAssignStmt>(&s->node)) {
            if (an->value && expr_contains_yield(*an->value)) return true;
        } else if (auto* ifs = std::get_if<IfStmt>(&s->node)) {
            for (const auto& br : ifs->branches) if (contains_yield(br.body)) return true;
            if (contains_yield(ifs->else_body)) return true;
        } else if (auto* ws = std::get_if<WhileStmt>(&s->node)) {
            if (contains_yield(ws->body) || contains_yield(ws->else_body)) return true;
        } else if (auto* fs = std::get_if<ForStmt>(&s->node)) {
            if (contains_yield(fs->body) || contains_yield(fs->else_body)) return true;
        } else if (auto* ts = std::get_if<TryStmt>(&s->node)) {
            if (contains_yield(ts->try_body) || contains_yield(ts->else_body) || contains_yield(ts->finally_body)) return true;
            for (const auto& ec : ts->excepts) if (contains_yield(ec.body)) return true;
        } else if (auto* withs = std::get_if<WithStmt>(&s->node)) {
            if (contains_yield(withs->body)) return true;
        } else if (auto* ms = std::get_if<MatchStmt>(&s->node)) {
            for (const auto& c : ms->cases) if (contains_yield(c.body)) return true;
        }
    }
    return false;
}

bool Compiler::try_eval_const(const Expr& e, Value& out) {
    if (auto* i = std::get_if<IntLitExpr>(&e.node)) {
        out = fits_int48(i->value) ? Value::from_int(i->value) : Value::from_float(static_cast<double>(i->value));
        return true;
    }
    if (auto* f = std::get_if<FloatLitExpr>(&e.node)) { out = Value::from_float(f->value); return true; }
    if (auto* im = std::get_if<ImagLitExpr>(&e.node)) { out = heap_.alloc<ComplexObj>(ComplexObj{0.0, im->imag}); return true; }
    if (auto* b = std::get_if<BoolLitExpr>(&e.node)) { out = Value::from_bool(b->value); return true; }
    if (std::holds_alternative<NoneLitExpr>(e.node)) { out = Value::none(); return true; }
    if (std::holds_alternative<EllipsisExpr>(e.node)) { out = heap_.alloc<EllipsisObj>(); return true; }
    if (auto* s = std::get_if<StringLitExpr>(&e.node)) { out = heap_.make_string(s->value); return true; }
    if (auto* bs = std::get_if<BytesLitExpr>(&e.node)) { out = heap_.make_bytes(bs->value); return true; }
    if (auto* u = std::get_if<UnaryExpr>(&e.node)) {
        Value v;
        if (!try_eval_const(*u->operand, v)) return false;
        switch (u->op) {
            case UnaryOp::NEG:
                if (v.is_int() && fits_int48(-v.as_int())) { out = Value::from_int(-v.as_int()); return true; }
                if (v.is_float()) { out = Value::from_float(-v.as_float()); return true; }
                return false;
            case UnaryOp::POS:
                if (v.is_int() || v.is_float()) { out = v; return true; }
                return false;
            case UnaryOp::NOT:
                out = Value::from_bool(!heap_.is_truthy(v)); return true;
            case UnaryOp::BIT_NOT:
                if (v.is_int() && fits_int48(~v.as_int())) { out = Value::from_int(~v.as_int()); return true; }
                return false;
        }
    }
    if (auto* bin = std::get_if<BinaryExpr>(&e.node)) {
        Value lv, rv;
        if (!try_eval_const(*bin->left, lv) || !try_eval_const(*bin->right, rv)) return false;
        if (lv.is_int() && rv.is_int()) {
            int64_t a = lv.as_int(), b = rv.as_int(), res = 0;
            switch (bin->op) {
                case BinaryOp::ADD: if (safe_add_i64(a, b, res)) { out = Value::from_int(res); return true; } break;
                case BinaryOp::SUB: if (safe_sub_i64(a, b, res)) { out = Value::from_int(res); return true; } break;
                case BinaryOp::MUL: if (safe_mul_i64(a, b, res)) { out = Value::from_int(res); return true; } break;
                case BinaryOp::DIV: if (b != 0) { out = Value::from_float(static_cast<double>(a) / static_cast<double>(b)); return true; } break;
                case BinaryOp::FLOORDIV: if (b != 0) { out = Value::from_int(py_floordiv(a, b)); return true; } break;
                case BinaryOp::MOD: if (b != 0) { out = Value::from_int(py_mod(a, b)); return true; } break;
                case BinaryOp::BIT_AND: out = Value::from_int(a & b); return true;
                case BinaryOp::BIT_OR: out = Value::from_int(a | b); return true;
                case BinaryOp::BIT_XOR: out = Value::from_int(a ^ b); return true;
                default: break;
            }
        } else if (lv.is_number() && rv.is_number()) {
            double a = lv.as_number_double(), b = rv.as_number_double();
            switch (bin->op) {
                case BinaryOp::ADD: out = Value::from_float(a + b); return true;
                case BinaryOp::SUB: out = Value::from_float(a - b); return true;
                case BinaryOp::MUL: out = Value::from_float(a * b); return true;
                case BinaryOp::DIV: if (b != 0.0) { out = Value::from_float(a / b); return true; } break;
                default: break;
            }
        } else if (bin->op == BinaryOp::ADD && heap_.is<StringObj>(lv) && heap_.is<StringObj>(rv)) {
            out = heap_.make_string(heap_.get<StringObj>(lv).data + heap_.get<StringObj>(rv).data);
            return true;
        }
    }
    return false;
}

void Compiler::emit_value_const(Value v, uint32_t line) {
    if (v.is_none()) chunk().emit(OpCode::LOAD_NONE, line);
    else if (v.is_bool()) chunk().emit(v.as_bool() ? OpCode::LOAD_TRUE : OpCode::LOAD_FALSE, line);
    else if (v.is_int() && v.as_int() >= -128 && v.as_int() <= 127) {
        chunk().emit(OpCode::LOAD_SMALL_INT, line);
        chunk().emit_i8(static_cast<int8_t>(v.as_int()), line);
    } else {
        uint16_t idx = chunk().add_const(v);
        chunk().emit(OpCode::LOAD_CONST, line);
        chunk().emit_u16(idx, line);
    }
}

void Compiler::compile_load_var(const std::string& name, uint32_t line) {
    int slot = resolve_local(name);
    if (slot >= 0 && (!cur().is_class_body || cur().bound_in_class.count(name))) {
        if (cur().cell_locals.count(name)) {
            chunk().emit(OpCode::LOAD_DEREF, line);
            chunk().emit_u16(static_cast<uint16_t>(slot), line);
        } else {
            chunk().emit(OpCode::LOAD_LOCAL, line);
            chunk().emit_u16(static_cast<uint16_t>(slot), line);
        }
        return;
    }
    int free_idx = resolve_free(scopes_.size() - 1, name);
    if (free_idx >= 0) {
        // Free vars are stored at high bit 0x8000 | free_idx for LOAD_DEREF!
        chunk().emit(OpCode::LOAD_DEREF, line);
        chunk().emit_u16(static_cast<uint16_t>(0x8000 | free_idx), line);
        return;
    }
    uint16_t idx = chunk().add_name(name);
    chunk().emit(OpCode::LOAD_GLOBAL, line);
    chunk().emit_u16(idx, line);
}

void Compiler::compile_store_var(const std::string& name, uint32_t line) {
    int slot = resolve_local(name);
    if (slot >= 0) {
        if (cur().is_class_body) cur().bound_in_class.insert(name);
        if (cur().cell_locals.count(name)) {
            chunk().emit(OpCode::STORE_DEREF, line);
            chunk().emit_u16(static_cast<uint16_t>(slot), line);
        } else {
            chunk().emit(OpCode::STORE_LOCAL, line);
            chunk().emit_u16(static_cast<uint16_t>(slot), line);
        }
        return;
    }
    if (cur().nonlocals.count(name)) {
        int free_idx = resolve_free(scopes_.size() - 1, name);
        if (free_idx < 0) throw PyError("SyntaxError", "no binding for nonlocal '" + name + "' found", line);
        chunk().emit(OpCode::STORE_DEREF, line);
        chunk().emit_u16(static_cast<uint16_t>(0x8000 | free_idx), line);
        return;
    }
    uint16_t idx = chunk().add_name(name);
    chunk().emit(OpCode::STORE_GLOBAL, line);
    chunk().emit_u16(idx, line);
}

void Compiler::compile_assign_target(const Expr& target, uint32_t line) {
    if (auto* v = std::get_if<VarExpr>(&target.node)) {
        compile_store_var(v->name, line);
    } else if (auto* st = std::get_if<StarredExpr>(&target.node)) {
        compile_assign_target(*st->value, line);
    } else if (auto* attr = std::get_if<AttrExpr>(&target.node)) {
        compile_expr(*attr->object);
        chunk().emit(OpCode::ROT2, line);
        uint16_t idx = chunk().add_name(attr->attr);
        chunk().emit(OpCode::SET_ATTR, line);
        chunk().emit_u16(idx, line);
    } else if (auto* idx_e = std::get_if<IndexExpr>(&target.node)) {
        compile_expr(*idx_e->object);
        chunk().emit(OpCode::ROT2, line);
        compile_expr(*idx_e->index);
        chunk().emit(OpCode::ROT2, line);
        chunk().emit(OpCode::SET_INDEX, line);
    } else if (auto* sl = std::get_if<SliceExpr>(&target.node)) {
        // Value is on stack; SET_SLICE expects [obj, start, stop, step, val]
        uint16_t tmp = alloc_hidden_local();
        chunk().emit(OpCode::STORE_LOCAL, line); chunk().emit_u16(tmp, line);
        compile_expr(*sl->object);
        if (sl->start) compile_expr(*sl->start); else chunk().emit(OpCode::LOAD_NONE, line);
        if (sl->stop) compile_expr(*sl->stop); else chunk().emit(OpCode::LOAD_NONE, line);
        if (sl->step) compile_expr(*sl->step); else chunk().emit(OpCode::LOAD_NONE, line);
        chunk().emit(OpCode::LOAD_LOCAL, line); chunk().emit_u16(tmp, line);
        chunk().emit(OpCode::SET_SLICE, line);
    } else if (std::holds_alternative<TupleExpr>(target.node) || std::holds_alternative<ListExpr>(target.node)) {
        const auto& elems = std::holds_alternative<TupleExpr>(target.node)
                                ? std::get<TupleExpr>(target.node).elements
                                : std::get<ListExpr>(target.node).elements;
        int star_idx = -1;
        for (size_t i = 0; i < elems.size(); ++i) {
            if (std::holds_alternative<StarredExpr>(elems[i]->node)) {
                star_idx = static_cast<int>(i);
                break;
            }
        }
        if (star_idx >= 0) {
            uint16_t before = static_cast<uint16_t>(star_idx);
            uint16_t after = static_cast<uint16_t>(elems.size() - 1 - star_idx);
            chunk().emit(OpCode::UNPACK_EX, line);
            chunk().emit_u16(before, line);
            chunk().emit_u16(after, line);
        } else {
            chunk().emit(OpCode::UNPACK_SEQ, line);
            chunk().emit_u16(static_cast<uint16_t>(elems.size()), line);
        }
        for (const auto& elem : elems) compile_assign_target(*elem, line);
    } else {
        throw PyError("SyntaxError", "cannot assign to expression", line);
    }
}

void Compiler::emit_binary_op(BinaryOp op, uint32_t line) {
    switch (op) {
        case BinaryOp::ADD: chunk().emit(OpCode::ADD, line); break;
        case BinaryOp::SUB: chunk().emit(OpCode::SUB, line); break;
        case BinaryOp::MUL: chunk().emit(OpCode::MUL, line); break;
        case BinaryOp::DIV: chunk().emit(OpCode::DIV, line); break;
        case BinaryOp::FLOORDIV: chunk().emit(OpCode::FLOORDIV, line); break;
        case BinaryOp::MOD: chunk().emit(OpCode::MOD, line); break;
        case BinaryOp::POW: chunk().emit(OpCode::POW, line); break;
        case BinaryOp::MATMUL: chunk().emit(OpCode::MATMUL, line); break;
        case BinaryOp::BIT_AND: chunk().emit(OpCode::BIT_AND, line); break;
        case BinaryOp::BIT_OR: chunk().emit(OpCode::BIT_OR, line); break;
        case BinaryOp::BIT_XOR: chunk().emit(OpCode::BIT_XOR, line); break;
        case BinaryOp::LSHIFT: chunk().emit(OpCode::LSHIFT, line); break;
        case BinaryOp::RSHIFT: chunk().emit(OpCode::RSHIFT, line); break;
    }
}

void Compiler::emit_compare_op(CompareOp op, uint32_t line) {
    switch (op) {
        case CompareOp::EQ: chunk().emit(OpCode::CMP_EQ, line); break;
        case CompareOp::NE: chunk().emit(OpCode::CMP_NE, line); break;
        case CompareOp::LT: chunk().emit(OpCode::CMP_LT, line); break;
        case CompareOp::LE: chunk().emit(OpCode::CMP_LE, line); break;
        case CompareOp::GT: chunk().emit(OpCode::CMP_GT, line); break;
        case CompareOp::GE: chunk().emit(OpCode::CMP_GE, line); break;
        case CompareOp::IN: chunk().emit(OpCode::CMP_IN, line); break;
        case CompareOp::NOT_IN: chunk().emit(OpCode::CMP_NOT_IN, line); break;
        case CompareOp::IS: chunk().emit(OpCode::CMP_IS, line); break;
        case CompareOp::IS_NOT: chunk().emit(OpCode::CMP_IS_NOT, line); break;
    }
}

void Compiler::compile_function_and_push(const std::string& name, const std::vector<ParamDef>& params,
                                         const std::vector<StmtPtr>& body, bool is_async, uint32_t line,
                                         const std::vector<std::string>* class_ns_names) {
    FunctionObj fn;
    fn.name = name;
    fn.is_async = is_async;
    fn.is_generator = contains_yield(body);
    fn.chunk = std::make_shared<Chunk>();
    fn.chunk->name = name;

    Scope sc;
    sc.chunk = fn.chunk;
    sc.is_function = true;
    sc.is_class_body = class_ns_names != nullptr;

    bool has_dynamic_defaults = false;
    std::vector<const Expr*> default_exprs;
    for (const auto& p : params) {
        uint16_t slot = sc.next_hidden_local++;
        sc.locals[p.name] = slot;
        if (p.is_varargs) {
            fn.has_varargs = true;
            fn.varargs_slot = static_cast<int>(slot);
        } else if (p.is_varkwargs) {
            fn.has_varkwargs = true;
            fn.varkwargs_slot = static_cast<int>(slot);
        } else {
            fn.params.push_back(p.name);
            if (p.default_val) {
                default_exprs.push_back(p.default_val.get());
                Value dv;
                if (try_eval_const(*p.default_val, dv)) {
                    fn.defaults.push_back(dv);
                } else {
                    has_dynamic_defaults = true;
                    fn.defaults.push_back(Value::none());
                }
            }
        }
    }

    prescan_locals(body, sc);
    scopes_.push_back(std::move(sc));
    if (class_ns_names && cur().locals.count("__annotations__")) {
        chunk().emit(OpCode::BUILD_DICT, line);
        chunk().emit_u16(0, line);
        compile_store_var("__annotations__", line);
    }
    compile_stmts(body);
    if (class_ns_names) {
        // Class body epilogue: return {name: value, ...} for every name bound in the class namespace.
        uint16_t emitted = 0;
        for (const auto& n : *class_ns_names) {
            if (!cur().bound_in_class.count(n)) continue;
            emit_value_const(heap_.make_string(n), line);
            compile_load_var(n, line);
            ++emitted;
        }
        chunk().emit(OpCode::BUILD_DICT, line);
        chunk().emit_u16(emitted, line);
        chunk().emit(OpCode::RETURN, line);
    }

    // If any local in this function was captured by an inner function, prepend MAKE_CELL instructions
    // Wait: we can rewrite LOAD_LOCAL/STORE_LOCAL for cell_locals cleanly:
    // Actually, because inner functions are compiled *during* compile_stmts, if a local is used *before*
    // the inner `def`, it might have been emitted as LOAD_LOCAL before `cell_locals` knew about it!
    // Let's handle that simply: if `cell_locals` is non-empty, patch any `LOAD_LOCAL`/`STORE_LOCAL` for those slots
    // to `LOAD_DEREF`/`STORE_DEREF` AND prepend `MAKE_CELL` for each cell local!
    if (!cur().cell_locals.empty()) {
        std::unordered_set<uint16_t> cell_slots;
        for (const auto& cname : cur().cell_locals) {
            cell_slots.insert(cur().locals[cname]);
        }
        // Build prefix of MAKE_CELL instructions (3 bytes each)
        uint16_t prefix_len = static_cast<uint16_t>(cell_slots.size() * 3);
        std::vector<uint8_t> new_code;
        std::vector<uint32_t> new_lines;
        new_code.reserve(prefix_len + chunk().code.size());
        new_lines.reserve(prefix_len + chunk().lines.size());
        for (uint16_t sl : cell_slots) {
            new_code.push_back(static_cast<uint8_t>(OpCode::MAKE_CELL));
            new_code.push_back(static_cast<uint8_t>(sl & 0xFF));
            new_code.push_back(static_cast<uint8_t>((sl >> 8) & 0xFF));
            new_lines.push_back(line); new_lines.push_back(line); new_lines.push_back(line);
        }
        // Copy old code while patching LOAD_LOCAL/STORE_LOCAL on cell slots and adjusting jump targets!
        const auto& old = chunk().code;
        size_t i = 0;
        while (i < old.size()) {
            OpCode op = static_cast<OpCode>(old[i]);
            uint32_t ln = chunk().lines[i];
            auto copy_bytes = [&](size_t n) {
                for (size_t k = 0; k < n; ++k) {
                    new_code.push_back(old[i + k]);
                    new_lines.push_back(chunk().lines[i + k]);
                }
                i += n;
            };
            auto emit_patched_u16 = [&](uint16_t v) {
                new_code.push_back(static_cast<uint8_t>(v & 0xFF));
                new_code.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
                new_lines.push_back(ln); new_lines.push_back(ln);
            };

            if (op == OpCode::LOAD_LOCAL || op == OpCode::STORE_LOCAL) {
                uint16_t sl = chunk().read_u16(i + 1);
                if (cell_slots.count(sl)) {
                    new_code.push_back(static_cast<uint8_t>(op == OpCode::LOAD_LOCAL ? OpCode::LOAD_DEREF : OpCode::STORE_DEREF));
                    new_lines.push_back(ln);
                    emit_patched_u16(sl);
                    i += 3;
                    continue;
                }
                copy_bytes(3);
            } else if (op == OpCode::JUMP || op == OpCode::JUMP_IF_FALSE || op == OpCode::JUMP_IF_TRUE ||
                       op == OpCode::JUMP_IF_FALSE_OR_POP || op == OpCode::JUMP_IF_TRUE_OR_POP ||
                       op == OpCode::FOR_ITER || op == OpCode::SETUP_TRY) {
                uint16_t tgt = chunk().read_u16(i + 1);
                new_code.push_back(old[i]);
                new_lines.push_back(ln);
                emit_patched_u16(static_cast<uint16_t>(tgt + prefix_len));
                i += 3;
            } else if (op == OpCode::FOR_RANGE_CHECK || op == OpCode::FOR_RANGE_NEXT1) {
                uint16_t v = chunk().read_u16(i + 1);
                uint16_t s = chunk().read_u16(i + 3);
                uint16_t tgt = chunk().read_u16(i + 5);
                new_code.push_back(old[i]); new_lines.push_back(ln);
                emit_patched_u16(v); emit_patched_u16(s);
                emit_patched_u16(static_cast<uint16_t>(tgt + prefix_len));
                i += 7;
            } else if (op == OpCode::LOAD_CONST || op == OpCode::LOAD_GLOBAL || op == OpCode::STORE_GLOBAL ||
                       op == OpCode::DEL_GLOBAL || op == OpCode::LOAD_DEREF || op == OpCode::STORE_DEREF ||
                       op == OpCode::MAKE_CELL || op == OpCode::BUILD_LIST || op == OpCode::BUILD_TUPLE ||
                       op == OpCode::BUILD_SET || op == OpCode::BUILD_DICT || op == OpCode::BUILD_STRING ||
                       op == OpCode::FORMAT_VAL || op == OpCode::LIST_APPEND || op == OpCode::LIST_EXTEND ||
                       op == OpCode::SET_ADD || op == OpCode::SET_UPDATE || op == OpCode::DICT_SET || op == OpCode::DICT_UPDATE ||
                       op == OpCode::UNPACK_SEQ || op == OpCode::GET_ATTR || op == OpCode::SET_ATTR || op == OpCode::DEL_ATTR ||
                       op == OpCode::MATCH_EXC || op == OpCode::IMPORT_FROM) {
                copy_bytes(3);
            } else if (op == OpCode::LOAD_SMALL_INT || op == OpCode::CALL || op == OpCode::ASSERT || op == OpCode::SET_DEFAULTS) {
                copy_bytes(2);
            } else if (op == OpCode::CALL_KW) {
                copy_bytes(3);
            } else if (op == OpCode::ADD_LOCAL_IMM || op == OpCode::MAKE_CLOSURE || op == OpCode::IMPORT) {
                copy_bytes(4);
            } else if (op == OpCode::UNPACK_EX) {
                copy_bytes(5);
            } else if (op == OpCode::MAKE_CLASS) {
                copy_bytes(8);
            } else {
                copy_bytes(1);
            }
        }
        chunk().code = std::move(new_code);
        chunk().lines = std::move(new_lines);
    }

    chunk().emit(OpCode::LOAD_NONE, line);
    chunk().emit(OpCode::RETURN, line);
    fn.local_count = cur().chunk->local_count;
    auto captures = std::move(cur().captures);
    scopes_.pop_back();

    Value fn_val = heap_.alloc<FunctionObj>(std::move(fn));
    if (captures.empty()) {
        emit_value_const(fn_val, line);
    } else {
        // Push each captured CellObj onto stack, then MAKE_CLOSURE
        for (const auto& cap : captures) {
            if (cap.from_parent_local) {
                // 0x4000 flag: load the CellObj itself from parent's local slot (do not rewrite to LOAD_DEREF)
                chunk().emit(OpCode::LOAD_LOCAL, line);
                chunk().emit_u16(static_cast<uint16_t>(0x4000 | cap.index), line);
            } else {
                // 0x8000 flag: load CellObj from parent's cells[]
                chunk().emit(OpCode::LOAD_LOCAL, line);
                chunk().emit_u16(static_cast<uint16_t>(0x8000 | cap.index), line);
            }
        }
        uint16_t fn_idx = chunk().add_const(fn_val);
        chunk().emit(OpCode::MAKE_CLOSURE, line);
        chunk().emit_u16(fn_idx, line);
        chunk().emit_u8(static_cast<uint8_t>(captures.size()), line);
    }
    if (has_dynamic_defaults) {
        for (const Expr* de : default_exprs) compile_expr(*de);
        chunk().emit(OpCode::SET_DEFAULTS, line);
        chunk().emit_u8(static_cast<uint8_t>(default_exprs.size()), line);
    }
}

std::shared_ptr<Chunk> Compiler::compile_module(const std::vector<StmtPtr>& stmts, const std::string& name) {
    Scope sc;
    sc.chunk = std::make_shared<Chunk>();
    sc.chunk->name = name;
    sc.is_function = false;
    scopes_.push_back(std::move(sc));

    compile_stmts(stmts);
    chunk().emit(OpCode::HALT, 0);

    auto result = cur().chunk;
    scopes_.pop_back();
    return result;
}

void Compiler::compile_stmts(const std::vector<StmtPtr>& stmts) {
    for (const auto& s : stmts) {
        compile_stmt(*s);
        if (std::holds_alternative<ReturnStmt>(s->node) ||
            std::holds_alternative<BreakStmt>(s->node) ||
            std::holds_alternative<ContinueStmt>(s->node)) {
            break;
        }
    }
}

void Compiler::compile_match_pattern(const MatchPattern& pat, uint16_t subj_slot,
                                     std::vector<size_t>& fail_jumps, uint32_t line) {
    auto bind_as = [&]() {
        if (!pat.as_name.empty() && pat.as_name != "_") {
            chunk().emit(OpCode::LOAD_LOCAL, line);
            chunk().emit_u16(subj_slot, line);
            compile_store_var(pat.as_name, line);
        }
    };

    switch (pat.kind) {
        case MatchPattern::Kind::WILDCARD:
            bind_as();
            return;
        case MatchPattern::Kind::CAPTURE:
        case MatchPattern::Kind::STAR:
            if (!pat.capture_name.empty() && pat.capture_name != "_") {
                chunk().emit(OpCode::LOAD_LOCAL, line);
                chunk().emit_u16(subj_slot, line);
                compile_store_var(pat.capture_name, line);
            }
            bind_as();
            return;
        case MatchPattern::Kind::LITERAL:
        case MatchPattern::Kind::VALUE:
            chunk().emit(OpCode::LOAD_LOCAL, line);
            chunk().emit_u16(subj_slot, line);
            compile_expr(*pat.literal);
            chunk().emit(OpCode::CMP_EQ, line);
            fail_jumps.push_back(chunk().emit_jump(OpCode::JUMP_IF_FALSE, line));
            bind_as();
            return;
        case MatchPattern::Kind::OR: {
            std::vector<size_t> ok_jumps;
            for (const auto& sub : pat.sub_patterns) {
                std::vector<size_t> sub_fails;
                compile_match_pattern(sub, subj_slot, sub_fails, line);
                ok_jumps.push_back(chunk().emit_jump(OpCode::JUMP, line));
                uint16_t next_ip = static_cast<uint16_t>(chunk().code.size());
                for (size_t fj : sub_fails) chunk().patch_jump(fj, next_ip);
            }
            fail_jumps.push_back(chunk().emit_jump(OpCode::JUMP, line));
            uint16_t ok_ip = static_cast<uint16_t>(chunk().code.size());
            for (size_t oj : ok_jumps) chunk().patch_jump(oj, ok_ip);
            bind_as();
            return;
        }
        case MatchPattern::Kind::SEQUENCE: {
            compile_load_var("isinstance", line);
            chunk().emit(OpCode::LOAD_LOCAL, line); chunk().emit_u16(subj_slot, line);
            compile_load_var("list", line);
            chunk().emit(OpCode::CALL, line); chunk().emit_u8(2, line);
            size_t is_list = chunk().emit_jump(OpCode::JUMP_IF_TRUE, line);
            compile_load_var("isinstance", line);
            chunk().emit(OpCode::LOAD_LOCAL, line); chunk().emit_u16(subj_slot, line);
            compile_load_var("tuple", line);
            chunk().emit(OpCode::CALL, line); chunk().emit_u8(2, line);
            fail_jumps.push_back(chunk().emit_jump(OpCode::JUMP_IF_FALSE, line));
            chunk().patch_jump(is_list, static_cast<uint16_t>(chunk().code.size()));

            int star_pos = -1;
            for (size_t i = 0; i < pat.sub_patterns.size(); ++i) {
                if (pat.sub_patterns[i].kind == MatchPattern::Kind::STAR) { star_pos = static_cast<int>(i); break; }
            }

            compile_load_var("len", line);
            chunk().emit(OpCode::LOAD_LOCAL, line); chunk().emit_u16(subj_slot, line);
            chunk().emit(OpCode::CALL, line); chunk().emit_u8(1, line);
            if (star_pos < 0) {
                emit_value_const(Value::from_int(static_cast<int64_t>(pat.sub_patterns.size())), line);
                chunk().emit(OpCode::CMP_EQ, line);
            } else {
                emit_value_const(Value::from_int(static_cast<int64_t>(pat.sub_patterns.size() - 1)), line);
                chunk().emit(OpCode::CMP_GE, line);
            }
            fail_jumps.push_back(chunk().emit_jump(OpCode::JUMP_IF_FALSE, line));

            uint16_t elem_slot = alloc_hidden_local();
            if (star_pos < 0) {
                for (size_t i = 0; i < pat.sub_patterns.size(); ++i) {
                    chunk().emit(OpCode::LOAD_LOCAL, line); chunk().emit_u16(subj_slot, line);
                    emit_value_const(Value::from_int(static_cast<int64_t>(i)), line);
                    chunk().emit(OpCode::GET_INDEX, line);
                    chunk().emit(OpCode::STORE_LOCAL, line); chunk().emit_u16(elem_slot, line);
                    compile_match_pattern(pat.sub_patterns[i], elem_slot, fail_jumps, line);
                }
            } else {
                size_t before = static_cast<size_t>(star_pos);
                size_t after = pat.sub_patterns.size() - 1 - before;
                chunk().emit(OpCode::LOAD_LOCAL, line); chunk().emit_u16(subj_slot, line);
                chunk().emit(OpCode::UNPACK_EX, line);
                chunk().emit_u16(static_cast<uint16_t>(before), line);
                chunk().emit_u16(static_cast<uint16_t>(after), line);
                // Stack top -> bottom: before[0]..before[b-1], mid_list, after[0]..after[a-1]
                for (size_t i = 0; i < pat.sub_patterns.size(); ++i) {
                    chunk().emit(OpCode::STORE_LOCAL, line); chunk().emit_u16(elem_slot, line);
                    compile_match_pattern(pat.sub_patterns[i], elem_slot, fail_jumps, line);
                }
            }
            bind_as();
            return;
        }
        case MatchPattern::Kind::MAPPING: {
            compile_load_var("isinstance", line);
            chunk().emit(OpCode::LOAD_LOCAL, line); chunk().emit_u16(subj_slot, line);
            compile_load_var("dict", line);
            chunk().emit(OpCode::CALL, line); chunk().emit_u8(2, line);
            fail_jumps.push_back(chunk().emit_jump(OpCode::JUMP_IF_FALSE, line));

            uint16_t val_slot = alloc_hidden_local();
            for (const auto& [kexpr, vpat] : pat.mapping_items) {
                compile_expr(*kexpr);
                chunk().emit(OpCode::LOAD_LOCAL, line); chunk().emit_u16(subj_slot, line);
                chunk().emit(OpCode::CMP_IN, line);
                fail_jumps.push_back(chunk().emit_jump(OpCode::JUMP_IF_FALSE, line));

                chunk().emit(OpCode::LOAD_LOCAL, line); chunk().emit_u16(subj_slot, line);
                compile_expr(*kexpr);
                chunk().emit(OpCode::GET_INDEX, line);
                chunk().emit(OpCode::STORE_LOCAL, line); chunk().emit_u16(val_slot, line);
                compile_match_pattern(*vpat, val_slot, fail_jumps, line);
            }
            if (!pat.mapping_rest.empty()) {
                // Build copy of dict minus matched keys
                compile_load_var("dict", line);
                chunk().emit(OpCode::LOAD_LOCAL, line); chunk().emit_u16(subj_slot, line);
                chunk().emit(OpCode::CALL, line); chunk().emit_u8(1, line);
                for (const auto& [kexpr, vpat] : pat.mapping_items) {
                    chunk().emit(OpCode::DUP, line);
                    compile_expr(*kexpr);
                    chunk().emit(OpCode::DEL_INDEX, line);
                }
                compile_store_var(pat.mapping_rest, line);
            }
            bind_as();
            return;
        }
        case MatchPattern::Kind::CLASS: {
            compile_load_var("isinstance", line);
            chunk().emit(OpCode::LOAD_LOCAL, line); chunk().emit_u16(subj_slot, line);
            compile_load_var(pat.class_name, line);
            chunk().emit(OpCode::CALL, line); chunk().emit_u8(2, line);
            fail_jumps.push_back(chunk().emit_jump(OpCode::JUMP_IF_FALSE, line));
            uint16_t attr_slot = alloc_hidden_local();
            for (const auto& [attr_name, vpat] : pat.class_kwargs) {
                compile_load_var("hasattr", line);
                chunk().emit(OpCode::LOAD_LOCAL, line); chunk().emit_u16(subj_slot, line);
                emit_value_const(heap_.make_string(attr_name), line);
                chunk().emit(OpCode::CALL, line); chunk().emit_u8(2, line);
                fail_jumps.push_back(chunk().emit_jump(OpCode::JUMP_IF_FALSE, line));

                chunk().emit(OpCode::LOAD_LOCAL, line); chunk().emit_u16(subj_slot, line);
                uint16_t aidx = chunk().add_name(attr_name);
                chunk().emit(OpCode::GET_ATTR, line); chunk().emit_u16(aidx, line);
                chunk().emit(OpCode::STORE_LOCAL, line); chunk().emit_u16(attr_slot, line);
                compile_match_pattern(*vpat, attr_slot, fail_jumps, line);
            }
            bind_as();
            return;
        }
    }
}

void Compiler::compile_stmt(const Stmt& stmt) {
    uint32_t ln = stmt.line;

    if (auto* es = std::get_if<ExprStmt>(&stmt.node)) {
        compile_expr(*es->expr);
        chunk().emit(OpCode::POP, ln);
        return;
    }

    if (auto* as = std::get_if<AssignStmt>(&stmt.node)) {
        compile_expr(*as->value);
        for (size_t i = 0; i < as->targets.size(); ++i) {
            if (i + 1 < as->targets.size()) chunk().emit(OpCode::DUP, ln);
            compile_assign_target(*as->targets[i], ln);
        }
        return;
    }

    if (auto* an = std::get_if<AnnAssignStmt>(&stmt.node)) {
        if (an->value) {
            compile_expr(*an->value);
            compile_store_var(an->name, ln);
        }
        if (cur().is_class_body && cur().locals.count("__annotations__")) {
            compile_load_var("__annotations__", ln);
            emit_value_const(heap_.make_string(an->name), ln);
            emit_value_const(heap_.make_string(an->annotation), ln);
            chunk().emit(OpCode::SET_INDEX, ln);
        }
        return;
    }

    if (auto* aas = std::get_if<AugAssignStmt>(&stmt.node)) {
        if ((aas->op == BinaryOp::ADD || aas->op == BinaryOp::SUB) &&
            std::holds_alternative<VarExpr>(aas->target->node)) {
            const auto& v = std::get<VarExpr>(aas->target->node);
            int slot = resolve_local(v.name);
            Value cv;
            if (slot >= 0 && !cur().cell_locals.count(v.name) && try_eval_const(*aas->value, cv) && cv.is_int()) {
                int64_t delta = (aas->op == BinaryOp::ADD) ? cv.as_int() : -cv.as_int();
                if (delta >= -128 && delta <= 127) {
                    chunk().emit(OpCode::ADD_LOCAL_IMM, ln);
                    chunk().emit_u16(static_cast<uint16_t>(slot), ln);
                    chunk().emit_i8(static_cast<int8_t>(delta), ln);
                    return;
                }
            }
        }
        if (auto* v = std::get_if<VarExpr>(&aas->target->node)) {
            compile_load_var(v->name, ln);
            compile_expr(*aas->value);
            emit_binary_op(aas->op, ln);
            compile_store_var(v->name, ln);
        } else if (auto* idx_e = std::get_if<IndexExpr>(&aas->target->node)) {
            compile_expr(*idx_e->object);
            compile_expr(*idx_e->index);
            compile_expr(*aas->target);
            compile_expr(*aas->value);
            emit_binary_op(aas->op, ln);
            chunk().emit(OpCode::SET_INDEX, ln);
        } else if (auto* attr = std::get_if<AttrExpr>(&aas->target->node)) {
            compile_expr(*attr->object);
            chunk().emit(OpCode::DUP, ln);
            uint16_t name_idx = chunk().add_name(attr->attr);
            chunk().emit(OpCode::GET_ATTR, ln);
            chunk().emit_u16(name_idx, ln);
            compile_expr(*aas->value);
            emit_binary_op(aas->op, ln);
            chunk().emit(OpCode::SET_ATTR, ln);
            chunk().emit_u16(name_idx, ln);
        } else {
            throw PyError("SyntaxError", "invalid augmented assignment target", ln);
        }
        return;
    }

    if (auto* ifs = std::get_if<IfStmt>(&stmt.node)) {
        std::vector<size_t> end_jumps;
        for (const auto& br : ifs->branches) {
            Value cv;
            if (try_eval_const(*br.cond, cv)) {
                if (heap_.is_truthy(cv)) {
                    compile_stmts(br.body);
                    for (size_t j : end_jumps) chunk().patch_jump(j, static_cast<uint16_t>(chunk().code.size()));
                    return;
                } else continue;
            }
            compile_expr(*br.cond);
            size_t false_jmp = chunk().emit_jump(OpCode::JUMP_IF_FALSE, br.cond->line);
            compile_stmts(br.body);
            end_jumps.push_back(chunk().emit_jump(OpCode::JUMP, ln));
            chunk().patch_jump(false_jmp, static_cast<uint16_t>(chunk().code.size()));
        }
        if (!ifs->else_body.empty()) compile_stmts(ifs->else_body);
        uint16_t end_ip = static_cast<uint16_t>(chunk().code.size());
        for (size_t j : end_jumps) chunk().patch_jump(j, end_ip);
        return;
    }

    if (auto* ws = std::get_if<WhileStmt>(&stmt.node)) {
        size_t loop_start = chunk().code.size();
        cur().loops.push_back(LoopContext{loop_start, false, {}, {}});

        compile_expr(*ws->cond);
        size_t exit_jmp = chunk().emit_jump(OpCode::JUMP_IF_FALSE, ws->cond->line);
        compile_stmts(ws->body);
        chunk().emit(OpCode::JUMP, ln);
        chunk().emit_u16(static_cast<uint16_t>(loop_start), ln);

        chunk().patch_jump(exit_jmp, static_cast<uint16_t>(chunk().code.size()));
        if (!ws->else_body.empty()) compile_stmts(ws->else_body);

        uint16_t end_ip = static_cast<uint16_t>(chunk().code.size());
        for (size_t bp : cur().loops.back().break_patches) chunk().patch_jump(bp, end_ip);
        cur().loops.pop_back();
        return;
    }

    if (auto* fs = std::get_if<ForStmt>(&stmt.node)) {
        // Fast path for `for i in range(...)` when inside a function and no else_body
        if (cur().is_function && fs->else_body.empty()) {
            if (auto* v = std::get_if<VarExpr>(&fs->target->node)) {
                int var_slot = resolve_local(v->name);
                if (var_slot >= 0 && !cur().cell_locals.count(v->name)) {
                    if (auto* call = std::get_if<CallExpr>(&fs->iter->node)) {
                        if (auto* callee = std::get_if<VarExpr>(&call->callee->node)) {
                            if (callee->name == "range" && resolve_local("range") < 0 &&
                                call->kwargs.empty() && (call->args.size() == 1 || call->args.size() == 2) &&
                                !call->args[0].is_star && (call->args.size() == 1 || !call->args[1].is_star)) {
                                uint16_t stop_slot = alloc_hidden_local();
                                if (call->args.size() == 1) {
                                    emit_value_const(Value::from_int(0), ln);
                                    chunk().emit(OpCode::STORE_LOCAL, ln);
                                    chunk().emit_u16(static_cast<uint16_t>(var_slot), ln);
                                    compile_expr(*call->args[0].value);
                                    chunk().emit(OpCode::STORE_LOCAL, ln);
                                    chunk().emit_u16(stop_slot, ln);
                                } else {
                                    compile_expr(*call->args[0].value);
                                    chunk().emit(OpCode::STORE_LOCAL, ln);
                                    chunk().emit_u16(static_cast<uint16_t>(var_slot), ln);
                                    compile_expr(*call->args[1].value);
                                    chunk().emit(OpCode::STORE_LOCAL, ln);
                                    chunk().emit_u16(stop_slot, ln);
                                }
                                chunk().emit(OpCode::FOR_RANGE_CHECK, ln);
                                chunk().emit_u16(static_cast<uint16_t>(var_slot), ln);
                                chunk().emit_u16(stop_slot, ln);
                                size_t exit_patch = chunk().code.size();
                                chunk().emit_u16(0, ln);

                                uint16_t body_start = static_cast<uint16_t>(chunk().code.size());
                                cur().loops.push_back(LoopContext{0, true, {}, {}});
                                compile_stmts(fs->body);

                                uint16_t next_ip = static_cast<uint16_t>(chunk().code.size());
                                for (size_t cp : cur().loops.back().continue_patches) chunk().patch_jump(cp, next_ip);

                                chunk().emit(OpCode::FOR_RANGE_NEXT1, ln);
                                chunk().emit_u16(static_cast<uint16_t>(var_slot), ln);
                                chunk().emit_u16(stop_slot, ln);
                                chunk().emit_u16(body_start, ln);

                                uint16_t end_ip = static_cast<uint16_t>(chunk().code.size());
                                chunk().patch_jump(exit_patch, end_ip);
                                for (size_t bp : cur().loops.back().break_patches) chunk().patch_jump(bp, end_ip);
                                cur().loops.pop_back();
                                return;
                            }
                        }
                    }
                }
            }
        }

        compile_expr(*fs->iter);
        chunk().emit(OpCode::GET_ITER, ln);
        size_t loop_start = chunk().code.size();
        cur().loops.push_back(LoopContext{loop_start, false, {}, {}});

        size_t exit_jmp = chunk().emit_jump(OpCode::FOR_ITER, ln);
        compile_assign_target(*fs->target, ln);
        compile_stmts(fs->body);
        chunk().emit(OpCode::JUMP, ln);
        chunk().emit_u16(static_cast<uint16_t>(loop_start), ln);

        chunk().patch_jump(exit_jmp, static_cast<uint16_t>(chunk().code.size()));
        if (!fs->else_body.empty()) compile_stmts(fs->else_body);

        if (!cur().loops.back().break_patches.empty()) {
            size_t normal_end = chunk().emit_jump(OpCode::JUMP, ln);
            uint16_t break_cleanup = static_cast<uint16_t>(chunk().code.size());
            chunk().emit(OpCode::POP, ln); // pop iterator
            for (size_t bp : cur().loops.back().break_patches) chunk().patch_jump(bp, break_cleanup);
            chunk().patch_jump(normal_end, static_cast<uint16_t>(chunk().code.size()));
        }
        cur().loops.pop_back();
        return;
    }

    if (auto* fd = std::get_if<FuncDefStmt>(&stmt.node)) {
        for (const auto& dec : fd->decorators) compile_expr(*dec);
        compile_function_and_push(fd->name, fd->params, fd->body, fd->is_async, ln);
        for (size_t i = 0; i < fd->decorators.size(); ++i) {
            chunk().emit(OpCode::CALL, ln);
            chunk().emit_u8(1, ln);
        }
        compile_store_var(fd->name, ln);
        return;
    }

    if (auto* cd = std::get_if<ClassDefStmt>(&stmt.node)) {
        for (const auto& dec : cd->decorators) compile_expr(*dec);
        for (const auto& base : cd->bases) compile_expr(*base);
        Scope probe;
        probe.chunk = std::make_shared<Chunk>();
        probe.is_function = true;
        probe.is_class_body = true;
        prescan_locals(cd->body, probe);
        std::vector<std::pair<uint16_t, std::string>> ordered;
        for (const auto& [n, slot] : probe.locals) ordered.emplace_back(slot, n);
        std::sort(ordered.begin(), ordered.end());
        std::vector<std::string> ns_names;
        for (const auto& [slot, n] : ordered) ns_names.push_back(n);
        compile_function_and_push(cd->name, {}, cd->body, false, ln, &ns_names);
        chunk().emit(OpCode::CALL, ln);
        chunk().emit_u8(0, ln);
        uint16_t method_count = 0xFFFF; // sentinel: namespace dict is on the stack
        uint16_t attr_count = 0;
        uint16_t name_idx = chunk().add_name(cd->name);
        chunk().emit(OpCode::MAKE_CLASS, ln);
        chunk().emit_u16(name_idx, ln);
        chunk().emit_u8(static_cast<uint8_t>(cd->bases.size()), ln);
        chunk().emit_u16(method_count, ln);
        chunk().emit_u16(attr_count, ln);
        for (size_t i = 0; i < cd->decorators.size(); ++i) {
            chunk().emit(OpCode::CALL, ln);
            chunk().emit_u8(1, ln);
        }
        compile_store_var(cd->name, ln);
        return;
    }

    if (auto* ws = std::get_if<WithStmt>(&stmt.node)) {
        // Compile nested `with` items: save mgr, call __enter__(), run body in try, call __exit__()
        std::vector<uint16_t> mgr_slots;
        for (const auto& item : ws->items) {
            uint16_t mgr_slot = alloc_hidden_local();
            mgr_slots.push_back(mgr_slot);
            compile_expr(*item.context_expr);
            chunk().emit(OpCode::DUP, ln);
            chunk().emit(OpCode::STORE_LOCAL, ln);
            chunk().emit_u16(mgr_slot, ln);
            uint16_t enter_idx = chunk().add_name("__enter__");
            chunk().emit(OpCode::GET_ATTR, ln);
            chunk().emit_u16(enter_idx, ln);
            chunk().emit(OpCode::CALL, ln);
            chunk().emit_u8(0, ln);
            if (item.var_target) compile_assign_target(*item.var_target, ln);
            else chunk().emit(OpCode::POP, ln);
        }

        size_t try_patch = chunk().emit_jump(OpCode::SETUP_TRY, ln);
        compile_stmts(ws->body);
        chunk().emit(OpCode::POP_TRY, ln);

        // Normal exit: call __exit__(None, None, None) in reverse order
        for (size_t i = mgr_slots.size(); i > 0; --i) {
            chunk().emit(OpCode::LOAD_LOCAL, ln);
            chunk().emit_u16(mgr_slots[i - 1], ln);
            uint16_t exit_idx = chunk().add_name("__exit__");
            chunk().emit(OpCode::GET_ATTR, ln);
            chunk().emit_u16(exit_idx, ln);
            chunk().emit(OpCode::LOAD_NONE, ln);
            chunk().emit(OpCode::LOAD_NONE, ln);
            chunk().emit(OpCode::LOAD_NONE, ln);
            chunk().emit(OpCode::CALL, ln);
            chunk().emit_u8(3, ln);
            chunk().emit(OpCode::POP, ln);
        }
        size_t end_jmp = chunk().emit_jump(OpCode::JUMP, ln);

        // Exception path: stack has [exc_msg, exc_type]
        chunk().patch_jump(try_patch, static_cast<uint16_t>(chunk().code.size()));
        uint16_t exc_type_slot = alloc_hidden_local();
        uint16_t exc_msg_slot = alloc_hidden_local();
        chunk().emit(OpCode::STORE_LOCAL, ln);
        chunk().emit_u16(exc_type_slot, ln);
        chunk().emit(OpCode::STORE_LOCAL, ln);
        chunk().emit_u16(exc_msg_slot, ln);
        uint16_t suppressed_slot = alloc_hidden_local();
        chunk().emit(OpCode::LOAD_FALSE, ln);
        chunk().emit(OpCode::STORE_LOCAL, ln);
        chunk().emit_u16(suppressed_slot, ln);

        for (size_t i = mgr_slots.size(); i > 0; --i) {
            chunk().emit(OpCode::LOAD_LOCAL, ln);
            chunk().emit_u16(mgr_slots[i - 1], ln);
            uint16_t exit_idx = chunk().add_name("__exit__");
            chunk().emit(OpCode::GET_ATTR, ln);
            chunk().emit_u16(exit_idx, ln);
            chunk().emit(OpCode::LOAD_LOCAL, ln);
            chunk().emit_u16(exc_type_slot, ln);
            chunk().emit(OpCode::LOAD_LOCAL, ln);
            chunk().emit_u16(exc_msg_slot, ln);
            chunk().emit(OpCode::LOAD_NONE, ln);
            chunk().emit(OpCode::CALL, ln);
            chunk().emit_u8(3, ln);
            size_t not_sup = chunk().emit_jump(OpCode::JUMP_IF_FALSE, ln);
            chunk().emit(OpCode::LOAD_TRUE, ln);
            chunk().emit(OpCode::STORE_LOCAL, ln);
            chunk().emit_u16(suppressed_slot, ln);
            chunk().patch_jump(not_sup, static_cast<uint16_t>(chunk().code.size()));
        }
        chunk().emit(OpCode::LOAD_LOCAL, ln);
        chunk().emit_u16(suppressed_slot, ln);
        size_t sup_ok = chunk().emit_jump(OpCode::JUMP_IF_TRUE, ln);
        chunk().emit(OpCode::LOAD_NONE, ln);
        chunk().emit(OpCode::RAISE, ln); // re-raise active exception

        chunk().patch_jump(sup_ok, static_cast<uint16_t>(chunk().code.size()));
        chunk().patch_jump(end_jmp, static_cast<uint16_t>(chunk().code.size()));
        return;
    }

    if (auto* ms = std::get_if<MatchStmt>(&stmt.node)) {
        uint16_t subj_slot = alloc_hidden_local();
        compile_expr(*ms->subject);
        chunk().emit(OpCode::STORE_LOCAL, ln);
        chunk().emit_u16(subj_slot, ln);

        std::vector<size_t> end_jumps;
        for (const auto& mc : ms->cases) {
            std::vector<size_t> fail_jumps;
            compile_match_pattern(mc.pattern, subj_slot, fail_jumps, ln);
            if (mc.guard) {
                compile_expr(*mc.guard);
                fail_jumps.push_back(chunk().emit_jump(OpCode::JUMP_IF_FALSE, ln));
            }
            compile_stmts(mc.body);
            end_jumps.push_back(chunk().emit_jump(OpCode::JUMP, ln));
            uint16_t next_case = static_cast<uint16_t>(chunk().code.size());
            for (size_t fj : fail_jumps) chunk().patch_jump(fj, next_case);
        }
        uint16_t end_ip = static_cast<uint16_t>(chunk().code.size());
        for (size_t ej : end_jumps) chunk().patch_jump(ej, end_ip);
        return;
    }

    if (auto* rs = std::get_if<ReturnStmt>(&stmt.node)) {
        if (rs->value) compile_expr(*rs->value);
        else chunk().emit(OpCode::LOAD_NONE, ln);
        chunk().emit(OpCode::RETURN, ln);
        return;
    }

    if (std::holds_alternative<BreakStmt>(stmt.node)) {
        if (cur().loops.empty()) throw PyError("SyntaxError", "'break' outside loop", ln);
        cur().loops.back().break_patches.push_back(chunk().emit_jump(OpCode::JUMP, ln));
        return;
    }

    if (std::holds_alternative<ContinueStmt>(stmt.node)) {
        if (cur().loops.empty()) throw PyError("SyntaxError", "'continue' not properly in loop", ln);
        if (cur().loops.back().is_range_loop) {
            cur().loops.back().continue_patches.push_back(chunk().emit_jump(OpCode::JUMP, ln));
        } else {
            chunk().emit(OpCode::JUMP, ln);
            chunk().emit_u16(static_cast<uint16_t>(cur().loops.back().continue_target), ln);
        }
        return;
    }

    if (std::holds_alternative<PassStmt>(stmt.node) ||
        std::holds_alternative<GlobalStmt>(stmt.node) ||
        std::holds_alternative<NonlocalStmt>(stmt.node)) {
        return;
    }

    if (auto* ts = std::get_if<TryStmt>(&stmt.node)) {
        size_t try_patch = chunk().emit_jump(OpCode::SETUP_TRY, ln);
        compile_stmts(ts->try_body);
        chunk().emit(OpCode::POP_TRY, ln);
        if (!ts->else_body.empty()) compile_stmts(ts->else_body);
        size_t end_try_jmp = chunk().emit_jump(OpCode::JUMP, ln);

        uint16_t handler_ip = static_cast<uint16_t>(chunk().code.size());
        chunk().patch_jump(try_patch, handler_ip);

        std::vector<size_t> handled_jumps;
        for (const auto& ec : ts->excepts) {
            std::vector<size_t> match_ok_jumps;
            size_t next_clause_patch = 0;
            bool is_catch_all = ec.exc_types.empty();
            for (const auto& t : ec.exc_types) {
                if (t == "Exception" || t == "BaseException") is_catch_all = true;
            }
            if (!is_catch_all) {
                for (const auto& t : ec.exc_types) {
                    uint16_t type_idx = chunk().add_name(t);
                    chunk().emit(OpCode::MATCH_EXC, ln);
                    chunk().emit_u16(type_idx, ln);
                    match_ok_jumps.push_back(chunk().emit_jump(OpCode::JUMP_IF_TRUE, ln));
                }
                next_clause_patch = chunk().emit_jump(OpCode::JUMP, ln);
                uint16_t ok_ip = static_cast<uint16_t>(chunk().code.size());
                for (size_t mj : match_ok_jumps) chunk().patch_jump(mj, ok_ip);
            }
            chunk().emit(OpCode::POP, ln); // pop exc_type
            if (!ec.var_name.empty()) compile_store_var(ec.var_name, ln);
            else chunk().emit(OpCode::POP, ln);
            compile_stmts(ec.body);
            handled_jumps.push_back(chunk().emit_jump(OpCode::JUMP, ln));
            if (!is_catch_all) {
                chunk().patch_jump(next_clause_patch, static_cast<uint16_t>(chunk().code.size()));
            }
        }
        chunk().emit(OpCode::POP, ln); // pop exc_type
        chunk().emit(OpCode::POP, ln); // pop exc_msg
        chunk().emit(OpCode::LOAD_NONE, ln);
        chunk().emit(OpCode::RAISE, ln); // re-raise active exception

        uint16_t after_except = static_cast<uint16_t>(chunk().code.size());
        chunk().patch_jump(end_try_jmp, after_except);
        for (size_t hj : handled_jumps) chunk().patch_jump(hj, after_except);

        if (!ts->finally_body.empty()) compile_stmts(ts->finally_body);
        return;
    }

    if (auto* rs = std::get_if<RaiseStmt>(&stmt.node)) {
        if (rs->exc) compile_expr(*rs->exc);
        else chunk().emit(OpCode::LOAD_NONE, ln);
        chunk().emit(OpCode::RAISE, ln);
        return;
    }

    if (auto* as = std::get_if<AssertStmt>(&stmt.node)) {
        compile_expr(*as->cond);
        if (as->msg) { compile_expr(*as->msg); chunk().emit(OpCode::ASSERT, ln); chunk().emit_u8(1, ln); }
        else { chunk().emit(OpCode::ASSERT, ln); chunk().emit_u8(0, ln); }
        return;
    }

    if (auto* ds = std::get_if<DelStmt>(&stmt.node)) {
        for (const auto& tgt : ds->targets) {
            if (auto* idx_e = std::get_if<IndexExpr>(&tgt->node)) {
                compile_expr(*idx_e->object);
                compile_expr(*idx_e->index);
                chunk().emit(OpCode::DEL_INDEX, ln);
            } else if (auto* sl = std::get_if<SliceExpr>(&tgt->node)) {
                compile_expr(*sl->object);
                if (sl->start) compile_expr(*sl->start); else chunk().emit(OpCode::LOAD_NONE, ln);
                if (sl->stop) compile_expr(*sl->stop); else chunk().emit(OpCode::LOAD_NONE, ln);
                if (sl->step) compile_expr(*sl->step); else chunk().emit(OpCode::LOAD_NONE, ln);
                chunk().emit(OpCode::DEL_SLICE, ln);
            } else if (auto* attr = std::get_if<AttrExpr>(&tgt->node)) {
                compile_expr(*attr->object);
                uint16_t aidx = chunk().add_name(attr->attr);
                chunk().emit(OpCode::DEL_ATTR, ln);
                chunk().emit_u16(aidx, ln);
            } else if (auto* v = std::get_if<VarExpr>(&tgt->node)) {
                int slot = resolve_local(v->name);
                if (slot >= 0) {
                    chunk().emit(OpCode::LOAD_NONE, ln);
                    chunk().emit(OpCode::STORE_LOCAL, ln);
                    chunk().emit_u16(static_cast<uint16_t>(slot), ln);
                } else {
                    uint16_t idx = chunk().add_name(v->name);
                    chunk().emit(OpCode::DEL_GLOBAL, ln);
                    chunk().emit_u16(idx, ln);
                }
            }
        }
        return;
    }

    if (auto* imp = std::get_if<ImportStmt>(&stmt.node)) {
        for (const auto& item : imp->items) {
            uint16_t idx = chunk().add_name(item.module_name);
            chunk().emit(OpCode::IMPORT, ln);
            chunk().emit_u16(idx, ln);
            chunk().emit_u8(0, ln);
            auto dot = item.module_name.find('.');
            if (dot != std::string::npos && item.alias == item.module_name.substr(0, dot)) {
                chunk().emit(OpCode::POP, ln);
                uint16_t top_idx = chunk().add_name(item.alias);
                chunk().emit(OpCode::IMPORT, ln);
                chunk().emit_u16(top_idx, ln);
                chunk().emit_u8(0, ln);
            }
            compile_store_var(item.alias, ln);
        }
        return;
    }

    if (auto* fimp = std::get_if<FromImportStmt>(&stmt.node)) {
        uint16_t mod_idx = chunk().add_name(fimp->module_name);
        chunk().emit(OpCode::IMPORT, ln);
        chunk().emit_u16(mod_idx, ln);
        chunk().emit_u8(static_cast<uint8_t>(fimp->relative_level), ln);
        if (fimp->is_star) {
            chunk().emit(OpCode::IMPORT_STAR, ln);
        } else {
            for (const auto& [orig, alias] : fimp->names) {
                chunk().emit(OpCode::DUP, ln);
                uint16_t attr_idx = chunk().add_name(orig);
                chunk().emit(OpCode::IMPORT_FROM, ln);
                chunk().emit_u16(attr_idx, ln);
                compile_store_var(alias, ln);
            }
            chunk().emit(OpCode::POP, ln);
        }
        return;
    }
}

void Compiler::compile_comp_clauses(const std::vector<CompClause>& clauses, size_t idx,
                                    uint16_t container_depth, const std::function<void(uint16_t)>& emit_body,
                                    uint32_t line) {
    if (idx >= clauses.size()) {
        emit_body(container_depth);
        return;
    }
    const auto& cl = clauses[idx];
    if (cur().is_function) {
        collect_target_names(*cl.target, cur());
        cur().chunk->local_count = cur().next_hidden_local;
    }
    compile_expr(*cl.iter);
    chunk().emit(OpCode::GET_ITER, line);
    uint16_t loop_start = static_cast<uint16_t>(chunk().code.size());
    size_t exit_jmp = chunk().emit_jump(OpCode::FOR_ITER, line);
    compile_assign_target(*cl.target, line);

    std::vector<size_t> skip_jumps;
    for (const auto& cond : cl.ifs) {
        compile_expr(*cond);
        skip_jumps.push_back(chunk().emit_jump(OpCode::JUMP_IF_FALSE, line));
    }

    compile_comp_clauses(clauses, idx + 1, static_cast<uint16_t>(container_depth + 1), emit_body, line);

    uint16_t cont_ip = static_cast<uint16_t>(chunk().code.size());
    for (size_t sj : skip_jumps) chunk().patch_jump(sj, cont_ip);
    chunk().emit(OpCode::JUMP, line);
    chunk().emit_u16(loop_start, line);
    chunk().patch_jump(exit_jmp, static_cast<uint16_t>(chunk().code.size()));
}

void Compiler::compile_expr(const Expr& expr) {
    uint32_t ln = expr.line;

    Value folded;
    if (try_eval_const(expr, folded)) {
        emit_value_const(folded, ln);
        return;
    }

    if (auto* fs = std::get_if<FStringExpr>(&expr.node)) {
        if (fs->parts.empty()) { emit_value_const(heap_.make_string(""), ln); return; }
        for (const auto& part : fs->parts) {
            if (part.is_expr) {
                if (part.conversion == 'r' || part.conversion == 'a') {
                    compile_load_var("repr", ln);
                    compile_expr(*part.expr);
                    chunk().emit(OpCode::CALL, ln); chunk().emit_u8(1, ln);
                } else if (part.conversion == 's') {
                    compile_load_var("str", ln);
                    compile_expr(*part.expr);
                    chunk().emit(OpCode::CALL, ln); chunk().emit_u8(1, ln);
                } else {
                    compile_expr(*part.expr);
                }
                if (!part.format_spec.empty()) {
                    uint16_t sp_idx = chunk().add_name(part.format_spec);
                    chunk().emit(OpCode::FORMAT_VAL, ln);
                    chunk().emit_u16(sp_idx, ln);
                }
            } else {
                emit_value_const(heap_.make_string(part.literal), ln);
            }
        }
        chunk().emit(OpCode::BUILD_STRING, ln);
        chunk().emit_u16(static_cast<uint16_t>(fs->parts.size()), ln);
        return;
    }

    if (auto* v = std::get_if<VarExpr>(&expr.node)) { compile_load_var(v->name, ln); return; }

    if (auto* w = std::get_if<WalrusExpr>(&expr.node)) {
        if (cur().is_function && !cur().globals.count(w->name) && !cur().nonlocals.count(w->name) && !cur().locals.count(w->name)) {
            cur().locals[w->name] = alloc_hidden_local();
        }
        compile_expr(*w->value);
        chunk().emit(OpCode::DUP, ln);
        compile_store_var(w->name, ln);
        return;
    }

    if (auto* st = std::get_if<StarredExpr>(&expr.node)) { compile_expr(*st->value); return; }

    if (auto* u = std::get_if<UnaryExpr>(&expr.node)) {
        compile_expr(*u->operand);
        switch (u->op) {
            case UnaryOp::NEG: chunk().emit(OpCode::NEG, ln); break;
            case UnaryOp::POS: chunk().emit(OpCode::POS, ln); break;
            case UnaryOp::NOT: chunk().emit(OpCode::NOT, ln); break;
            case UnaryOp::BIT_NOT: chunk().emit(OpCode::BIT_NOT, ln); break;
        }
        return;
    }

    if (auto* b = std::get_if<BinaryExpr>(&expr.node)) {
        compile_expr(*b->left);
        compile_expr(*b->right);
        emit_binary_op(b->op, ln);
        return;
    }

    if (auto* l = std::get_if<LogicalExpr>(&expr.node)) {
        compile_expr(*l->left);
        size_t jmp = chunk().emit_jump(l->is_and ? OpCode::JUMP_IF_FALSE_OR_POP : OpCode::JUMP_IF_TRUE_OR_POP, ln);
        compile_expr(*l->right);
        chunk().patch_jump(jmp, static_cast<uint16_t>(chunk().code.size()));
        return;
    }

    if (auto* c = std::get_if<CompareExpr>(&expr.node)) {
        compile_expr(*c->left);
        if (c->ops.size() == 1) {
            compile_expr(*c->comparators[0]);
            emit_compare_op(c->ops[0], ln);
            return;
        }
        std::vector<size_t> false_jumps;
        for (size_t i = 0; i < c->ops.size(); ++i) {
            compile_expr(*c->comparators[i]);
            emit_compare_op(c->ops[i], ln);
            if (i + 1 < c->ops.size()) {
                false_jumps.push_back(chunk().emit_jump(OpCode::JUMP_IF_FALSE, ln));
                compile_expr(*c->comparators[i]);
            }
        }
        if (!false_jumps.empty()) {
            size_t end_jmp = chunk().emit_jump(OpCode::JUMP, ln);
            uint16_t false_ip = static_cast<uint16_t>(chunk().code.size());
            chunk().emit(OpCode::LOAD_FALSE, ln);
            for (size_t fj : false_jumps) chunk().patch_jump(fj, false_ip);
            chunk().patch_jump(end_jmp, static_cast<uint16_t>(chunk().code.size()));
        }
        return;
    }

    if (auto* t = std::get_if<TernaryExpr>(&expr.node)) {
        compile_expr(*t->cond);
        size_t else_jmp = chunk().emit_jump(OpCode::JUMP_IF_FALSE, ln);
        compile_expr(*t->then_expr);
        size_t end_jmp = chunk().emit_jump(OpCode::JUMP, ln);
        chunk().patch_jump(else_jmp, static_cast<uint16_t>(chunk().code.size()));
        compile_expr(*t->else_expr);
        chunk().patch_jump(end_jmp, static_cast<uint16_t>(chunk().code.size()));
        return;
    }

    if (auto* lst = std::get_if<ListExpr>(&expr.node)) {
        bool has_star = false;
        for (const auto& e : lst->elements) if (std::holds_alternative<StarredExpr>(e->node)) has_star = true;
        if (!has_star) {
            for (const auto& e : lst->elements) compile_expr(*e);
            chunk().emit(OpCode::BUILD_LIST, ln);
            chunk().emit_u16(static_cast<uint16_t>(lst->elements.size()), ln);
        } else {
            chunk().emit(OpCode::BUILD_LIST, ln);
            chunk().emit_u16(0, ln);
            for (const auto& e : lst->elements) {
                if (auto* st = std::get_if<StarredExpr>(&e->node)) {
                    compile_expr(*st->value);
                    chunk().emit(OpCode::LIST_EXTEND, ln);
                    chunk().emit_u16(1, ln);
                } else {
                    compile_expr(*e);
                    chunk().emit(OpCode::LIST_APPEND, ln);
                    chunk().emit_u16(1, ln);
                }
            }
        }
        return;
    }

    if (auto* tup = std::get_if<TupleExpr>(&expr.node)) {
        bool has_star = false;
        for (const auto& e : tup->elements) if (std::holds_alternative<StarredExpr>(e->node)) has_star = true;
        if (!has_star) {
            for (const auto& e : tup->elements) compile_expr(*e);
            chunk().emit(OpCode::BUILD_TUPLE, ln);
            chunk().emit_u16(static_cast<uint16_t>(tup->elements.size()), ln);
        } else {
            compile_load_var("tuple", ln);
            chunk().emit(OpCode::BUILD_LIST, ln); chunk().emit_u16(0, ln);
            for (const auto& e : tup->elements) {
                if (auto* st = std::get_if<StarredExpr>(&e->node)) {
                    compile_expr(*st->value);
                    chunk().emit(OpCode::LIST_EXTEND, ln); chunk().emit_u16(1, ln);
                } else {
                    compile_expr(*e);
                    chunk().emit(OpCode::LIST_APPEND, ln); chunk().emit_u16(1, ln);
                }
            }
            chunk().emit(OpCode::CALL, ln); chunk().emit_u8(1, ln);
        }
        return;
    }

    if (auto* st = std::get_if<SetExpr>(&expr.node)) {
        bool has_star = false;
        for (const auto& e : st->elements) if (std::holds_alternative<StarredExpr>(e->node)) has_star = true;
        if (!has_star) {
            for (const auto& e : st->elements) compile_expr(*e);
            chunk().emit(OpCode::BUILD_SET, ln);
            chunk().emit_u16(static_cast<uint16_t>(st->elements.size()), ln);
        } else {
            chunk().emit(OpCode::BUILD_SET, ln); chunk().emit_u16(0, ln);
            for (const auto& e : st->elements) {
                if (auto* se = std::get_if<StarredExpr>(&e->node)) {
                    compile_expr(*se->value);
                    chunk().emit(OpCode::SET_UPDATE, ln); chunk().emit_u16(1, ln);
                } else {
                    compile_expr(*e);
                    chunk().emit(OpCode::SET_ADD, ln); chunk().emit_u16(1, ln);
                }
            }
        }
        return;
    }

    if (auto* dct = std::get_if<DictExpr>(&expr.node)) {
        bool has_unpack = false;
        for (const auto& [k, v] : dct->entries) if (!k) has_unpack = true;
        if (!has_unpack) {
            for (const auto& [k, v] : dct->entries) { compile_expr(*k); compile_expr(*v); }
            chunk().emit(OpCode::BUILD_DICT, ln);
            chunk().emit_u16(static_cast<uint16_t>(dct->entries.size()), ln);
        } else {
            chunk().emit(OpCode::BUILD_DICT, ln); chunk().emit_u16(0, ln);
            for (const auto& [k, v] : dct->entries) {
                if (!k) {
                    compile_expr(*v);
                    chunk().emit(OpCode::DICT_UPDATE, ln); chunk().emit_u16(1, ln);
                } else {
                    compile_expr(*k); compile_expr(*v);
                    chunk().emit(OpCode::DICT_SET, ln); chunk().emit_u16(2, ln);
                }
            }
        }
        return;
    }

    if (auto* lc = std::get_if<ListCompExpr>(&expr.node)) {
        chunk().emit(OpCode::BUILD_LIST, ln); chunk().emit_u16(0, ln);
        compile_comp_clauses(lc->clauses, 0, 1, [&](uint16_t depth) {
            compile_expr(*lc->element);
            chunk().emit(OpCode::LIST_APPEND, ln);
            chunk().emit_u16(depth, ln);
        }, ln);
        return;
    }

    if (auto* sc = std::get_if<SetCompExpr>(&expr.node)) {
        chunk().emit(OpCode::BUILD_SET, ln); chunk().emit_u16(0, ln);
        compile_comp_clauses(sc->clauses, 0, 1, [&](uint16_t depth) {
            compile_expr(*sc->element);
            chunk().emit(OpCode::SET_ADD, ln);
            chunk().emit_u16(depth, ln);
        }, ln);
        return;
    }

    if (auto* dc = std::get_if<DictCompExpr>(&expr.node)) {
        chunk().emit(OpCode::BUILD_DICT, ln); chunk().emit_u16(0, ln);
        compile_comp_clauses(dc->clauses, 0, 1, [&](uint16_t depth) {
            compile_expr(*dc->key);
            compile_expr(*dc->value);
            chunk().emit(OpCode::DICT_SET, ln);
            chunk().emit_u16(static_cast<uint16_t>(depth + 1), ln);
        }, ln);
        return;
    }

    if (auto* ge = std::get_if<GenExpr>(&expr.node)) {
        // Compile generator expression as eager list for now or true generator function!
        // True lazy generator: wrap in a 0-arg generator FunctionObj and call it!
        FunctionObj fn;
        fn.name = "<genexpr>";
        fn.is_generator = true;
        fn.chunk = std::make_shared<Chunk>();
        fn.chunk->name = "<genexpr>";
        Scope sc;
        sc.chunk = fn.chunk;
        sc.is_function = true;
        scopes_.push_back(std::move(sc));
        compile_comp_clauses(ge->clauses, 0, 0, [&](uint16_t) {
            compile_expr(*ge->element);
            chunk().emit(OpCode::YIELD, ln);
            chunk().emit(OpCode::POP, ln);
        }, ln);
        chunk().emit(OpCode::LOAD_NONE, ln);
        chunk().emit(OpCode::RETURN, ln);
        fn.local_count = cur().chunk->local_count;
        auto captures = std::move(cur().captures);
        scopes_.pop_back();

        Value fn_val = heap_.alloc<FunctionObj>(std::move(fn));
        if (captures.empty()) {
            emit_value_const(fn_val, ln);
        } else {
            for (const auto& cap : captures) {
                chunk().emit(OpCode::LOAD_LOCAL, ln);
                chunk().emit_u16(cap.from_parent_local ? static_cast<uint16_t>(0x4000 | cap.index) : static_cast<uint16_t>(0x8000 | cap.index), ln);
            }
            uint16_t fn_idx = chunk().add_const(fn_val);
            chunk().emit(OpCode::MAKE_CLOSURE, ln);
            chunk().emit_u16(fn_idx, ln);
            chunk().emit_u8(static_cast<uint8_t>(captures.size()), ln);
        }
        chunk().emit(OpCode::CALL, ln);
        chunk().emit_u8(0, ln);
        return;
    }

    if (auto* ye = std::get_if<YieldExpr>(&expr.node)) {
        if (ye->is_from) {
            compile_expr(*ye->value);
            chunk().emit(OpCode::GET_ITER, ln);
            uint16_t ls = static_cast<uint16_t>(chunk().code.size());
            size_t exit_j = chunk().emit_jump(OpCode::FOR_ITER, ln);
            chunk().emit(OpCode::YIELD, ln);
            chunk().emit(OpCode::POP, ln);
            chunk().emit(OpCode::JUMP, ln);
            chunk().emit_u16(ls, ln);
            chunk().patch_jump(exit_j, static_cast<uint16_t>(chunk().code.size()));
            chunk().emit(OpCode::LOAD_NONE, ln);
        } else {
            if (ye->value) compile_expr(*ye->value);
            else chunk().emit(OpCode::LOAD_NONE, ln);
            chunk().emit(OpCode::YIELD, ln);
        }
        return;
    }

    if (auto* aw = std::get_if<AwaitExpr>(&expr.node)) {
        compile_expr(*aw->value);
        chunk().emit(OpCode::AWAIT, ln);
        return;
    }

    if (auto* call = std::get_if<CallExpr>(&expr.node)) {
        bool has_unpack = false;
        for (const auto& a : call->args) if (a.is_star) has_unpack = true;
        for (const auto& kw : call->kwargs) if (kw.is_dstar) has_unpack = true;

        compile_expr(*call->callee);
        if (!has_unpack) {
            for (const auto& a : call->args) compile_expr(*a.value);
            if (call->kwargs.empty()) {
                chunk().emit(OpCode::CALL, ln);
                chunk().emit_u8(static_cast<uint8_t>(call->args.size()), ln);
            } else {
                for (const auto& kw : call->kwargs) {
                    emit_value_const(heap_.make_string(kw.name), ln);
                    compile_expr(*kw.value);
                }
                chunk().emit(OpCode::CALL_KW, ln);
                chunk().emit_u8(static_cast<uint8_t>(call->args.size()), ln);
                chunk().emit_u8(static_cast<uint8_t>(call->kwargs.size()), ln);
            }
        } else {
            // Build args_list and kwargs_dict, then CALL_EX
            chunk().emit(OpCode::BUILD_LIST, ln); chunk().emit_u16(0, ln);
            for (const auto& a : call->args) {
                compile_expr(*a.value);
                chunk().emit(a.is_star ? OpCode::LIST_EXTEND : OpCode::LIST_APPEND, ln);
                chunk().emit_u16(1, ln);
            }
            chunk().emit(OpCode::BUILD_DICT, ln); chunk().emit_u16(0, ln);
            for (const auto& kw : call->kwargs) {
                if (kw.is_dstar) {
                    compile_expr(*kw.value);
                    chunk().emit(OpCode::DICT_UPDATE, ln); chunk().emit_u16(1, ln);
                } else {
                    emit_value_const(heap_.make_string(kw.name), ln);
                    compile_expr(*kw.value);
                    chunk().emit(OpCode::DICT_SET, ln); chunk().emit_u16(2, ln);
                }
            }
            chunk().emit(OpCode::CALL_EX, ln);
        }
        return;
    }

    if (auto* idx = std::get_if<IndexExpr>(&expr.node)) {
        compile_expr(*idx->object);
        compile_expr(*idx->index);
        chunk().emit(OpCode::GET_INDEX, ln);
        return;
    }

    if (auto* sl = std::get_if<SliceExpr>(&expr.node)) {
        compile_expr(*sl->object);
        if (sl->start) compile_expr(*sl->start); else chunk().emit(OpCode::LOAD_NONE, ln);
        if (sl->stop) compile_expr(*sl->stop); else chunk().emit(OpCode::LOAD_NONE, ln);
        if (sl->step) compile_expr(*sl->step); else chunk().emit(OpCode::LOAD_NONE, ln);
        chunk().emit(OpCode::GET_SLICE, ln);
        return;
    }

    if (auto* attr = std::get_if<AttrExpr>(&expr.node)) {
        compile_expr(*attr->object);
        uint16_t idx = chunk().add_name(attr->attr);
        chunk().emit(OpCode::GET_ATTR, ln);
        chunk().emit_u16(idx, ln);
        return;
    }

    if (auto* lam = std::get_if<LambdaExpr>(&expr.node)) {
        FunctionObj fn;
        fn.name = "<lambda>";
        fn.chunk = std::make_shared<Chunk>();
        fn.chunk->name = "<lambda>";
        Scope sc;
        sc.chunk = fn.chunk;
        sc.is_function = true;
        for (const auto& p : lam->params) {
            uint16_t slot = sc.next_hidden_local++;
            sc.locals[p.name] = slot;
            if (p.is_varargs) { fn.has_varargs = true; fn.varargs_slot = slot; }
            else if (p.is_varkwargs) { fn.has_varkwargs = true; fn.varkwargs_slot = slot; }
            else {
                fn.params.push_back(p.name);
                if (p.default_val) {
                    Value dv;
                    fn.defaults.push_back(try_eval_const(*p.default_val, dv) ? dv : Value::none());
                }
            }
        }
        sc.chunk->local_count = sc.next_hidden_local;
        scopes_.push_back(std::move(sc));
        compile_expr(*lam->body);
        chunk().emit(OpCode::RETURN, ln);
        fn.local_count = cur().chunk->local_count;
        auto captures = std::move(cur().captures);
        scopes_.pop_back();

        Value fn_val = heap_.alloc<FunctionObj>(std::move(fn));
        if (captures.empty()) {
            emit_value_const(fn_val, ln);
        } else {
            for (const auto& cap : captures) {
                chunk().emit(OpCode::LOAD_LOCAL, ln);
                chunk().emit_u16(cap.from_parent_local ? static_cast<uint16_t>(0x4000 | cap.index) : static_cast<uint16_t>(0x8000 | cap.index), ln);
            }
            uint16_t fn_idx = chunk().add_const(fn_val);
            chunk().emit(OpCode::MAKE_CLOSURE, ln);
            chunk().emit_u16(fn_idx, ln);
            chunk().emit_u8(static_cast<uint8_t>(captures.size()), ln);
        }
        return;
    }
}

} // namespace pysafe
