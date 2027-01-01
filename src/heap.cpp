#include "bytecode.hpp"
#include "value.hpp"

#include <cmath>
#include <iomanip>
#include <sstream>

namespace pysafe {

namespace {

uint64_t fnv1a_hash(std::string_view sv) noexcept {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : sv) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

uint64_t mix64(uint64_t x) noexcept {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
}

} // namespace

int64_t RangeObj::length() const noexcept {
    if (step > 0) {
        if (start >= stop) return 0;
        return (stop - start - 1) / step + 1;
    } else if (step < 0) {
        if (start <= stop) return 0;
        return (start - stop - 1) / (-step) + 1;
    }
    return 0;
}

Value Heap::make_string(std::string s) {
    uint64_t h = fnv1a_hash(s);
    return alloc<StringObj>(StringObj{std::move(s), h});
}

Value Heap::make_bytes(std::string b) {
    uint64_t h = fnv1a_hash(b);
    return alloc<BytesObj>(BytesObj{std::move(b), h});
}

bool Heap::is_truthy(Value v) const {
    if (v.is_none()) return false;
    if (v.is_bool()) return v.as_bool();
    if (v.is_int()) return v.as_int() != 0;
    if (v.is_float()) return v.as_float() != 0.0;
    if (v.is_obj()) {
        const auto& var = get_variant(v.as_obj());
        if (auto* s = std::get_if<StringObj>(&var)) return !s->data.empty();
        if (auto* b = std::get_if<BytesObj>(&var)) return !b->data.empty();
        if (auto* l = std::get_if<ListObj>(&var)) return !l->items.empty();
        if (auto* t = std::get_if<TupleObj>(&var)) return !t->items.empty();
        if (auto* d = std::get_if<DictObj>(&var)) return d->live_count > 0;
        if (auto* st = std::get_if<SetObj>(&var)) return st->live_count > 0;
        if (auto* r = std::get_if<RangeObj>(&var)) return r->length() > 0;
        if (auto* c = std::get_if<ComplexObj>(&var)) return c->real != 0.0 || c->imag != 0.0;
        if (std::holds_alternative<InstanceObj>(var) && truth_hook_) {
            bool result = true;
            if (truth_hook_(truth_ctx_, v, result)) return result;
        }
        return true;
    }
    return true;
}

bool Heap::values_equal(Value a, Value b) const {
    if (a.raw_equal(b)) {
        if (a.is_float() && std::isnan(a.as_float())) return false;
        return true;
    }
    if (a.is_number() && b.is_number()) {
        if ((a.is_int() || a.is_bool()) && (b.is_int() || b.is_bool())) {
            int64_t av = a.is_int() ? a.as_int() : (a.as_bool() ? 1 : 0);
            int64_t bv = b.is_int() ? b.as_int() : (b.as_bool() ? 1 : 0);
            return av == bv;
        }
        return a.as_number_double() == b.as_number_double();
    }
    if (a.is_number() && is<ComplexObj>(b)) {
        const auto& c = get<ComplexObj>(b);
        return c.imag == 0.0 && a.as_number_double() == c.real;
    }
    if (is<ComplexObj>(a) && b.is_number()) {
        const auto& c = get<ComplexObj>(a);
        return c.imag == 0.0 && b.as_number_double() == c.real;
    }
    if (!a.is_obj() || !b.is_obj()) return false;
    const auto& va = get_variant(a.as_obj());
    const auto& vb = get_variant(b.as_obj());
    if (va.index() != vb.index()) return false;

    if (auto* sa = std::get_if<StringObj>(&va)) {
        const auto& sb = std::get<StringObj>(vb);
        return sa->hash == sb.hash && sa->data == sb.data;
    }
    if (auto* ba = std::get_if<BytesObj>(&va)) {
        const auto& bb = std::get<BytesObj>(vb);
        return ba->hash == bb.hash && ba->data == bb.data;
    }
    if (auto* la = std::get_if<ListObj>(&va)) {
        const auto& lb = std::get<ListObj>(vb);
        if (la->items.size() != lb.items.size()) return false;
        for (size_t i = 0; i < la->items.size(); ++i) {
            if (!values_equal(la->items[i], lb.items[i])) return false;
        }
        return true;
    }
    if (auto* ta = std::get_if<TupleObj>(&va)) {
        const auto& tb = std::get<TupleObj>(vb);
        if (ta->items.size() != tb.items.size()) return false;
        for (size_t i = 0; i < ta->items.size(); ++i) {
            if (!values_equal(ta->items[i], tb.items[i])) return false;
        }
        return true;
    }
    if (auto* da = std::get_if<DictObj>(&va)) {
        const auto& db = std::get<DictObj>(vb);
        if (da->live_count != db.live_count) return false;
        for (const auto& e : da->entries) {
            if (!e.occupied) continue;
            Value other_val;
            if (!dict_get(db, e.key, other_val)) return false;
            if (!values_equal(e.value, other_val)) return false;
        }
        return true;
    }
    if (auto* sa = std::get_if<SetObj>(&va)) {
        const auto& sb = std::get<SetObj>(vb);
        if (sa->live_count != sb.live_count) return false;
        for (const auto& e : sa->entries) {
            if (!e.occupied) continue;
            if (!set_has(sb, e.key)) return false;
        }
        return true;
    }
    if (auto* ra = std::get_if<RangeObj>(&va)) {
        const auto& rb = std::get<RangeObj>(vb);
        int64_t lena = ra->length();
        int64_t lenb = rb.length();
        if (lena != lenb) return false;
        if (lena == 0) return true;
        if (ra->start != rb.start) return false;
        if (lena == 1) return true;
        return ra->step == rb.step;
    }
    if (std::holds_alternative<EllipsisObj>(va)) return true;
    if (auto* ca = std::get_if<ComplexObj>(&va)) {
        const auto& cb = std::get<ComplexObj>(vb);
        return ca->real == cb.real && ca->imag == cb.imag;
    }
    if (auto* sa = std::get_if<SliceObj>(&va)) {
        const auto& sb = std::get<SliceObj>(vb);
        return values_equal(sa->start, sb.start) && values_equal(sa->stop, sb.stop) && values_equal(sa->step, sb.step);
    }
    return false;
}

uint64_t Heap::hash_value(Value v) const {
    if (v.is_none()) return 0x9e3779b97f4a7c15ULL;
    if (v.is_bool()) return mix64(v.as_bool() ? 1ULL : 0ULL);
    if (v.is_int()) return mix64(static_cast<uint64_t>(v.as_int()));
    if (v.is_float()) {
        double d = v.as_float();
        if (d == 0.0) d = 0.0;
        if (std::isfinite(d) && std::floor(d) == d &&
            d >= static_cast<double>(INT48_MIN_VAL) &&
            d <= static_cast<double>(INT48_MAX_VAL)) {
            return mix64(static_cast<uint64_t>(static_cast<int64_t>(d)));
        }
        return mix64(std::bit_cast<uint64_t>(d));
    }
    if (v.is_obj()) {
        const auto& var = get_variant(v.as_obj());
        if (auto* s = std::get_if<StringObj>(&var)) return s->hash;
        if (auto* b = std::get_if<BytesObj>(&var)) return b->hash;
        if (auto* t = std::get_if<TupleObj>(&var)) {
            uint64_t h = 0x345678ULL;
            for (const auto& item : t->items) {
                h ^= hash_value(item) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            }
            return h;
        }
        if (std::holds_alternative<ListObj>(var)) throw PyError("TypeError", "unhashable type: 'list'");
        if (std::holds_alternative<DictObj>(var)) throw PyError("TypeError", "unhashable type: 'dict'");
        if (std::holds_alternative<SetObj>(var)) throw PyError("TypeError", "unhashable type: 'set'");
        return mix64(v.raw_bits());
    }
    return mix64(v.raw_bits());
}

std::string Heap::to_string(Value v, bool repr_mode) const {
    if (v.is_none()) return "None";
    if (v.is_bool()) return v.as_bool() ? "True" : "False";
    if (v.is_int()) return std::to_string(v.as_int());
    if (v.is_float()) {
        double d = v.as_float();
        if (std::isnan(d)) return "nan";
        if (std::isinf(d)) return d < 0 ? "-inf" : "inf";
        std::ostringstream oss;
        oss << std::setprecision(16) << d;
        std::string s = oss.str();
        if (s.find('.') == std::string::npos && s.find('e') == std::string::npos && s.find('E') == std::string::npos) {
            s += ".0";
        }
        return s;
    }
    const auto& var = get_variant(v.as_obj());
    if (auto* s = std::get_if<StringObj>(&var)) {
        if (!repr_mode) return s->data;
        std::string out = "'";
        for (char c : s->data) {
            switch (c) {
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                case '\\': out += "\\\\"; break;
                case '\'': out += "\\'"; break;
                default: out.push_back(c); break;
            }
        }
        out.push_back('\'');
        return out;
    }
    if (auto* b = std::get_if<BytesObj>(&var)) {
        std::string out = "b'";
        for (unsigned char c : b->data) {
            if (c == '\n') out += "\\n";
            else if (c == '\r') out += "\\r";
            else if (c == '\t') out += "\\t";
            else if (c == '\\') out += "\\\\";
            else if (c == '\'') out += "\\'";
            else if (c >= 32 && c < 127) out.push_back(static_cast<char>(c));
            else {
                std::ostringstream hx;
                hx << "\\x" << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(c);
                out += hx.str();
            }
        }
        out.push_back('\'');
        return out;
    }
    if (auto* l = std::get_if<ListObj>(&var)) {
        std::string out = "[";
        for (size_t i = 0; i < l->items.size(); ++i) {
            if (i > 0) out += ", ";
            out += to_string(l->items[i], true);
        }
        out += "]";
        return out;
    }
    if (auto* t = std::get_if<TupleObj>(&var)) {
        std::string out = "(";
        for (size_t i = 0; i < t->items.size(); ++i) {
            if (i > 0) out += ", ";
            out += to_string(t->items[i], true);
        }
        if (t->items.size() == 1) out += ",";
        out += ")";
        return out;
    }
    if (auto* d = std::get_if<DictObj>(&var)) {
        std::string out = "{";
        bool first = true;
        for (const auto& e : d->entries) {
            if (!e.occupied) continue;
            if (!first) out += ", ";
            first = false;
            out += to_string(e.key, true) + ": " + to_string(e.value, true);
        }
        out += "}";
        return out;
    }
    if (auto* st = std::get_if<SetObj>(&var)) {
        if (st->live_count == 0) return "set()";
        std::string out = "{";
        bool first = true;
        for (const auto& e : st->entries) {
            if (!e.occupied) continue;
            if (!first) out += ", ";
            first = false;
            out += to_string(e.key, true);
        }
        out += "}";
        return out;
    }
    if (auto* fn = std::get_if<FunctionObj>(&var)) return "<function " + fn->name + ">";
    if (std::holds_alternative<GeneratorObj>(var)) return "<generator object>";
    if (auto* b = std::get_if<BuiltinObj>(&var)) {
        static const char* const kTypeNames[] = {"int", "float", "str", "bytes", "bytearray", "list", "tuple", "dict", "set",
                                                 "frozenset", "bool", "object", "type", "complex", "range", "slice"};
        for (const char* tn : kTypeNames) if (b->name == tn) return std::string("<class '") + tn + "'>";
        return "<built-in function " + b->name + ">";
    }
    if (auto* c = std::get_if<ClassObj>(&var)) return "<class '" + c->name + "'>";
    if (auto* inst = std::get_if<InstanceObj>(&var)) {
        return "<" + get<ClassObj>(inst->klass).name + " object>";
    }
    if (auto* bm = std::get_if<BoundMethodObj>(&var)) {
        return "<bound method " + to_string(bm->method, false) + ">";
    }
    if (std::holds_alternative<EllipsisObj>(var)) return "Ellipsis";
    if (auto* c = std::get_if<ComplexObj>(&var)) {
        std::ostringstream oss;
        oss << std::setprecision(16);
        if (c->real == 0.0) {
            oss << c->imag << "j";
        } else {
            oss << "(" << c->real << (c->imag >= 0 ? "+" : "") << c->imag << "j)";
        }
        return oss.str();
    }
    if (auto* sl = std::get_if<SliceObj>(&var)) {
        return "slice(" + to_string(sl->start, true) + ", " + to_string(sl->stop, true) + ", " + to_string(sl->step, true) + ")";
    }
    if (auto* lib = std::get_if<FFILibObj>(&var)) return "<CDLL '" + lib->path + "'>";
    if (auto* fn = std::get_if<FFIFuncObj>(&var)) return "<_FuncPtr '" + fn->name + "'>";
    if (std::holds_alternative<CDataObj>(var)) return "<cdata>";
    if (auto* r = std::get_if<RangeObj>(&var)) {
        if (r->step == 1) return "range(" + std::to_string(r->start) + ", " + std::to_string(r->stop) + ")";
        return "range(" + std::to_string(r->start) + ", " + std::to_string(r->stop) + ", " + std::to_string(r->step) + ")";
    }
    if (auto* m = std::get_if<ModuleObj>(&var)) return "<module '" + m->name + "'>";
    return "<object>";
}

std::string Heap::type_name(Value v) const {
    if (v.is_none()) return "NoneType";
    if (v.is_bool()) return "bool";
    if (v.is_int()) return "int";
    if (v.is_float()) return "float";
    const auto& var = get_variant(v.as_obj());
    if (std::holds_alternative<StringObj>(var)) return "str";
    if (std::holds_alternative<BytesObj>(var)) return "bytes";
    if (std::holds_alternative<ListObj>(var)) return "list";
    if (std::holds_alternative<TupleObj>(var)) return "tuple";
    if (std::holds_alternative<DictObj>(var)) return "dict";
    if (std::holds_alternative<SetObj>(var)) return "set";
    if (std::holds_alternative<FunctionObj>(var)) return "function";
    if (std::holds_alternative<GeneratorObj>(var)) return "generator";
    if (std::holds_alternative<BuiltinObj>(var)) return "builtin_function_or_method";
    if (std::holds_alternative<ClassObj>(var)) return "type";
    if (auto* inst = std::get_if<InstanceObj>(&var)) return get<ClassObj>(inst->klass).name;
    if (std::holds_alternative<BoundMethodObj>(var)) return "method";
    if (std::holds_alternative<EllipsisObj>(var)) return "ellipsis";
    if (std::holds_alternative<ComplexObj>(var)) return "complex";
    if (std::holds_alternative<SliceObj>(var)) return "slice";
    if (std::holds_alternative<CDataObj>(var)) return "cdata";
    if (std::holds_alternative<FFILibObj>(var)) return "CDLL";
    if (std::holds_alternative<FFIFuncObj>(var)) return "CFuncPtr";
    if (std::holds_alternative<RangeObj>(var)) return "range";
    if (std::holds_alternative<ModuleObj>(var)) return "module";
    return "object";
}

bool Heap::dict_get(const DictObj& d, Value key, Value& out) const {
    uint64_t h = hash_value(key);
    auto it = d.buckets.find(h);
    if (it == d.buckets.end()) return false;
    for (size_t idx : it->second) {
        const auto& e = d.entries[idx];
        if (e.occupied && values_equal(e.key, key)) {
            out = e.value;
            return true;
        }
    }
    return false;
}

void Heap::dict_set(DictObj& d, Value key, Value val) {
    uint64_t h = hash_value(key);
    auto& bucket = d.buckets[h];
    for (size_t idx : bucket) {
        auto& e = d.entries[idx];
        if (e.occupied && values_equal(e.key, key)) {
            e.value = val;
            return;
        }
    }
    size_t new_idx = d.entries.size();
    d.entries.push_back(DictEntry{key, val, true});
    bucket.push_back(new_idx);
    ++d.live_count;
}

bool Heap::dict_del(DictObj& d, Value key) {
    uint64_t h = hash_value(key);
    auto it = d.buckets.find(h);
    if (it == d.buckets.end()) return false;
    auto& bucket = it->second;
    for (size_t i = 0; i < bucket.size(); ++i) {
        auto& e = d.entries[bucket[i]];
        if (e.occupied && values_equal(e.key, key)) {
            e.occupied = false;
            e.key = Value::none();
            e.value = Value::none();
            bucket.erase(bucket.begin() + static_cast<ptrdiff_t>(i));
            if (bucket.empty()) d.buckets.erase(it);
            --d.live_count;
            return true;
        }
    }
    return false;
}

bool Heap::set_has(const SetObj& s, Value key) const {
    uint64_t h = hash_value(key);
    auto it = s.buckets.find(h);
    if (it == s.buckets.end()) return false;
    for (size_t idx : it->second) {
        const auto& e = s.entries[idx];
        if (e.occupied && values_equal(e.key, key)) return true;
    }
    return false;
}

void Heap::set_add(SetObj& s, Value key) {
    uint64_t h = hash_value(key);
    auto& bucket = s.buckets[h];
    for (size_t idx : bucket) {
        const auto& e = s.entries[idx];
        if (e.occupied && values_equal(e.key, key)) return;
    }
    size_t new_idx = s.entries.size();
    s.entries.push_back(SetEntry{key, true});
    bucket.push_back(new_idx);
    ++s.live_count;
}

bool Heap::set_remove(SetObj& s, Value key) {
    uint64_t h = hash_value(key);
    auto it = s.buckets.find(h);
    if (it == s.buckets.end()) return false;
    auto& bucket = it->second;
    for (size_t i = 0; i < bucket.size(); ++i) {
        auto& e = s.entries[bucket[i]];
        if (e.occupied && values_equal(e.key, key)) {
            e.occupied = false;
            e.key = Value::none();
            bucket.erase(bucket.begin() + static_cast<ptrdiff_t>(i));
            if (bucket.empty()) s.buckets.erase(it);
            --s.live_count;
            return true;
        }
    }
    return false;
}

void Heap::mark_value(Value v) {
    if (v.is_obj()) mark_ref(v.as_obj());
}

void Heap::mark_ref(ObjRef ref) {
    if (ref.generation == 0 || ref.index >= slots_.size()) return;
    Slot& s = slots_[ref.index];
    if (!s.alive || s.generation != ref.generation || s.marked) return;
    s.marked = true;
    gray_stack_.push_back(ref.index);
}

void Heap::trace_gray() {
    while (!gray_stack_.empty()) {
        uint32_t idx = gray_stack_.back();
        gray_stack_.pop_back();
        const Slot& s = slots_[idx];
        if (!s.alive) continue;

        const auto& var = s.data;
        if (auto* l = std::get_if<ListObj>(&var)) {
            for (Value item : l->items) mark_value(item);
        } else if (auto* t = std::get_if<TupleObj>(&var)) {
            for (Value item : t->items) mark_value(item);
        } else if (auto* d = std::get_if<DictObj>(&var)) {
            for (const auto& e : d->entries) {
                if (e.occupied) { mark_value(e.key); mark_value(e.value); }
            }
        } else if (auto* st = std::get_if<SetObj>(&var)) {
            for (const auto& e : st->entries) {
                if (e.occupied) mark_value(e.key);
            }
        } else if (auto* cell = std::get_if<CellObj>(&var)) {
            mark_value(cell->value);
        } else if (auto* fn = std::get_if<FunctionObj>(&var)) {
            for (Value dv : fn->defaults) mark_value(dv);
            for (Value cv : fn->cells) mark_value(cv);
            if (fn->module_ref.generation != 0) mark_ref(fn->module_ref);
            if (fn->chunk) {
                for (Value c : fn->chunk->constants) mark_value(c);
            }
        } else if (auto* gen = std::get_if<GeneratorObj>(&var)) {
            for (Value lv : gen->locals) mark_value(lv);
            for (Value sv : gen->eval_stack) mark_value(sv);
            for (Value cv : gen->cells) mark_value(cv);
            mark_value(gen->return_value);
            if (gen->module_ref.generation != 0) mark_ref(gen->module_ref);
            if (gen->chunk) {
                for (Value c : gen->chunk->constants) mark_value(c);
            }
        } else if (auto* c = std::get_if<ClassObj>(&var)) {
            for (ObjRef b : c->bases) mark_ref(b);
            for (const auto& [k, mv] : c->methods) mark_value(mv);
            for (const auto& [k, av] : c->class_attrs) mark_value(av);
        } else if (auto* inst = std::get_if<InstanceObj>(&var)) {
            mark_ref(inst->klass);
            for (const auto& [k, fv] : inst->fields) mark_value(fv);
        } else if (auto* bm = std::get_if<BoundMethodObj>(&var)) {
            mark_value(bm->receiver);
            mark_value(bm->method);
        } else if (auto* sup = std::get_if<SuperObj>(&var)) {
            mark_ref(sup->start_class);
            mark_value(sup->instance);
        } else if (auto* sm = std::get_if<StaticMethodObj>(&var)) {
            mark_value(sm->fn);
        } else if (auto* cm = std::get_if<ClassMethodObj>(&var)) {
            mark_value(cm->fn);
        } else if (auto* pr = std::get_if<PropertyObj>(&var)) {
            mark_value(pr->fget);
            mark_value(pr->fset);
        } else if (auto* sl = std::get_if<SliceObj>(&var)) {
            mark_value(sl->start);
            mark_value(sl->stop);
            mark_value(sl->step);
        } else if (auto* lib = std::get_if<FFILibObj>(&var)) {
            for (const auto& [k, fv] : lib->symbol_cache) mark_value(fv);
        } else if (auto* m = std::get_if<ModuleObj>(&var)) {
            for (const auto& [k, av] : m->attrs) mark_value(av);
        } else if (auto* it = std::get_if<IteratorObj>(&var)) {
            mark_value(it->iterable);
        }
    }
}

void Heap::sweep() {
    trace_gray();
    for (uint32_t i = 0; i < slots_.size(); ++i) {
        Slot& s = slots_[i];
        if (!s.alive) continue;
        if (s.marked) {
            s.marked = false;
        } else {
            s.alive = false;
            s.data.emplace<std::monostate>();
            ++s.generation;
            if (s.generation == 0) s.generation = 1;
            free_slots_.push_back(i);
            --live_objects_;
        }
    }
    ++gc_runs_;
    gc_threshold_ = std::max<size_t>(16384, live_objects_ * 2);
}

} // namespace pysafe
