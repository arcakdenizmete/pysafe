#include "compiler.hpp"
#include "ffi_bridge.hpp"
#include "lexer.hpp"
#include "parser.hpp"
#include "vm.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string_view>

namespace pysafe {

namespace {

int64_t normalize_index(int64_t idx, size_t len) {
    int64_t n = static_cast<int64_t>(len);
    if (idx < 0) idx += n;
    if (idx < 0 || idx >= n) throw PyError("IndexError", "sequence index out of range");
    return idx;
}

int64_t clamp_slice_bound(int64_t idx, int64_t len, int64_t step) {
    if (idx < 0) {
        idx += len;
        if (idx < 0) idx = (step < 0) ? -1 : 0;
    } else if (idx >= len) {
        idx = (step < 0) ? len - 1 : len;
    }
    return idx;
}

} // namespace

VM::VM() {
    heap_.set_truth_hook([](void* ctx, Value v, bool& result) -> bool {
        VM& vm = *static_cast<VM*>(ctx);
        ObjRef klass = vm.heap_.get<InstanceObj>(v).klass;
        bool found = false;
        Value m = vm.find_class_member(klass, "__bool__", found);
        if (found) { result = vm.heap_.is_truthy(vm.call_value_sync(m, {v})); return true; }
        m = vm.find_class_member(klass, "__len__", found);
        if (found) { Value r = vm.call_value_sync(m, {v}); result = r.is_int() ? r.as_int() != 0 : true; return true; }
        return false;
    }, this);
    stack_.reserve(65536);
    frames_.reserve(MAX_FRAMES + 16);
    global_values_.reserve(256);
    global_present_.reserve(256);
    init_search_paths();
    register_builtins();
    register_stdlib_modules();
    set_global("__name__", heap_.make_string("__main__"));
}

uint32_t VM::intern_global_id(const std::string& name) {
    auto it = global_ids_.find(name);
    if (it != global_ids_.end()) return it->second;
    uint32_t id = static_cast<uint32_t>(global_values_.size());
    global_ids_.emplace(name, id);
    global_values_.push_back(Value::none());
    global_present_.push_back(0);
    return id;
}

bool VM::has_global(const std::string& name) const {
    auto it = global_ids_.find(name);
    return it != global_ids_.end() && global_present_[it->second] != 0;
}

Value VM::get_global(const std::string& name) const {
    auto it = global_ids_.find(name);
    if (it == global_ids_.end() || global_present_[it->second] == 0) {
        throw PyError("NameError", "name '" + name + "' is not defined");
    }
    return global_values_[it->second];
}

void VM::set_global(const std::string& name, Value v) {
    uint32_t id = intern_global_id(name);
    global_values_[id] = v;
    global_present_[id] = 1;
}

void VM::collect_garbage() {
    for (Value v : stack_) heap_.mark_value(v);
    for (size_t i = 0; i < global_values_.size(); ++i) {
        if (global_present_[i]) heap_.mark_value(global_values_[i]);
    }
    for (const auto& [k, v] : modules_) heap_.mark_value(v);
    for (const auto& f : frames_) {
        if (f.chunk) {
            for (Value c : f.chunk->constants) heap_.mark_value(c);
        }
        heap_.mark_value(f.init_receiver);
        for (Value c : f.cells) heap_.mark_value(c);
        if (f.module_ref.generation != 0) heap_.mark_ref(f.module_ref);
        if (f.generator_ref.generation != 0) heap_.mark_ref(f.generator_ref);
    }
    heap_.sweep();
}

std::vector<Value> VM::to_vector(Value iterable) {
    std::vector<Value> out;
    if (heap_.is<ListObj>(iterable)) return heap_.get<ListObj>(iterable).items;
    if (heap_.is<TupleObj>(iterable)) return heap_.get<TupleObj>(iterable).items;
    if (heap_.is<StringObj>(iterable)) {
        const auto& s = heap_.get<StringObj>(iterable).data;
        for (size_t i = 0; i < s.size();) {
            unsigned char c = static_cast<unsigned char>(s[i]);
            size_t len = (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4));
            if (i + len > s.size()) len = s.size() - i;
            out.push_back(heap_.make_string(s.substr(i, len)));
            i += len;
        }
        return out;
    }
    if (heap_.is<BytesObj>(iterable)) {
        const auto& b = heap_.get<BytesObj>(iterable).data;
        out.reserve(b.size());
        for (unsigned char c : b) out.push_back(Value::from_int(c));
        return out;
    }
    if (heap_.is<RangeObj>(iterable)) {
        const auto& r = heap_.get<RangeObj>(iterable);
        int64_t n = r.length();
        out.reserve(static_cast<size_t>(n));
        for (int64_t i = 0; i < n; ++i) out.push_back(Value::from_int(r.start + i * r.step));
        return out;
    }
    if (heap_.is<DictObj>(iterable)) {
        const auto& d = heap_.get<DictObj>(iterable);
        out.reserve(d.live_count);
        for (const auto& e : d.entries) if (e.occupied) out.push_back(e.key);
        return out;
    }
    if (heap_.is<SetObj>(iterable)) {
        const auto& s = heap_.get<SetObj>(iterable);
        out.reserve(s.live_count);
        for (const auto& e : s.entries) if (e.occupied) out.push_back(e.key);
        return out;
    }
    if (heap_.is<IteratorObj>(iterable)) {
        auto& it = heap_.get<IteratorObj>(iterable);
        auto all = to_vector(it.iterable);
        while (it.index < all.size()) out.push_back(all[it.index++]);
        return out;
    }
    if (heap_.is<GeneratorObj>(iterable)) {
        bool yielded = false;
        while (true) {
            Value v = resume_generator(iterable, Value::none(), yielded);
            if (!yielded) break;
            out.push_back(v);
        }
        return out;
    }
    if (heap_.is<InstanceObj>(iterable)) {
        bool has_iter = false;
        Value it_m = find_class_member(heap_.get<InstanceObj>(iterable).klass, "__iter__", has_iter);
        if (has_iter) {
            Value it_obj = call_value_sync(it_m, {iterable});
            if (!heap_.is<InstanceObj>(it_obj)) return to_vector(it_obj);
            bool has_next = false;
            Value nx_m = find_class_member(heap_.get<InstanceObj>(it_obj).klass, "__next__", has_next);
            if (has_next) {
                while (true) {
                    try { out.push_back(call_value_sync(nx_m, {it_obj})); }
                    catch (const PyError& e) {
                        if (e.type_name == "StopIteration") break;
                        throw;
                    }
                }
                return out;
            }
        }
    }
    throw PyError("TypeError", "'" + heap_.type_name(iterable) + "' object is not iterable");
}

std::string VM::to_string_dunder(Value v, bool repr_mode) {
    if (heap_.is<InstanceObj>(v)) {
        bool found = false;
        Value m = find_class_member(heap_.get<InstanceObj>(v).klass, repr_mode ? "__repr__" : "__str__", found);
        if (!found && !repr_mode) m = find_class_member(heap_.get<InstanceObj>(v).klass, "__repr__", found);
        if (found) {
            Value res = call_value_sync(m, {v});
            if (heap_.is<StringObj>(res)) return heap_.get<StringObj>(res).data;
        }
    }
    return heap_.to_string(v, repr_mode);
}

std::string VM::format_value(Value v, const std::string& spec) {
    if (spec.empty()) return to_string_dunder(v, false);
    // Support common Python format specs: `.2f`, `04d`, `>10`, `<10`, `^10`, `x`, `X`, `b`, `,`
    char type_ch = spec.back();
    std::ostringstream oss;
    if (type_ch == 'f' || type_ch == 'F') {
        int prec = 6;
        auto dot = spec.find('.');
        if (dot != std::string::npos) prec = std::stoi(spec.substr(dot + 1, spec.size() - dot - 2));
        oss << std::fixed << std::setprecision(prec) << v.as_number_double();
        return oss.str();
    }
    if (type_ch == 'd' || type_ch == 'x' || type_ch == 'X' || type_ch == 'o') {
        int width = 0;
        char fill = ' ';
        size_t i = 0;
        if (spec.size() > 1 && spec[0] == '0') { fill = '0'; i = 1; }
        if (i + 1 < spec.size()) width = std::stoi(spec.substr(i, spec.size() - i - 1));
        if (type_ch == 'x') oss << std::hex;
        else if (type_ch == 'X') oss << std::hex << std::uppercase;
        else if (type_ch == 'o') oss << std::oct;
        if (width > 0) oss << std::setw(width) << std::setfill(fill);
        oss << v.as_int();
        return oss.str();
    }
    std::string base = to_string_dunder(v, false);
    if (spec.size() >= 2 && (spec[0] == '>' || spec[0] == '<' || spec[0] == '^')) {
        size_t w = static_cast<size_t>(std::stoul(spec.substr(1)));
        if (base.size() < w) {
            size_t pad = w - base.size();
            if (spec[0] == '>') return std::string(pad, ' ') + base;
            if (spec[0] == '<') return base + std::string(pad, ' ');
            return std::string(pad / 2, ' ') + base + std::string(pad - pad / 2, ' ');
        }
    }
    return base;
}

void VM::register_builtins() {
    auto add_fn = [&](const std::string& name, NativeFn fn) {
        set_global(name, heap_.alloc<BuiltinObj>(BuiltinObj{name, std::move(fn), nullptr}));
    };

    add_fn("print", [](VM& vm, const std::vector<Value>& args) -> Value {
        for (size_t i = 0; i < args.size(); ++i) {
            if (i > 0) std::cout << ' ';
            std::cout << vm.to_string_dunder(args[i], false);
        }
        std::cout << '\n';
        return Value::none();
    });

    add_fn("len", [](VM& vm, const std::vector<Value>& args) -> Value {
        if (args.size() != 1) throw PyError("TypeError", "len() takes exactly one argument");
        Value v = args[0];
        if (vm.heap().is<ListObj>(v)) return Value::from_int(static_cast<int64_t>(vm.heap().get<ListObj>(v).items.size()));
        if (vm.heap().is<TupleObj>(v)) return Value::from_int(static_cast<int64_t>(vm.heap().get<TupleObj>(v).items.size()));
        if (vm.heap().is<StringObj>(v)) return Value::from_int(static_cast<int64_t>(vm.heap().get<StringObj>(v).data.size()));
        if (vm.heap().is<BytesObj>(v)) return Value::from_int(static_cast<int64_t>(vm.heap().get<BytesObj>(v).data.size()));
        if (vm.heap().is<DictObj>(v)) return Value::from_int(static_cast<int64_t>(vm.heap().get<DictObj>(v).live_count));
        if (vm.heap().is<SetObj>(v)) return Value::from_int(static_cast<int64_t>(vm.heap().get<SetObj>(v).live_count));
        if (vm.heap().is<RangeObj>(v)) return Value::from_int(vm.heap().get<RangeObj>(v).length());
        if (vm.heap().is<InstanceObj>(v)) {
            bool found = false;
            Value m = vm.find_class_member(vm.heap().get<InstanceObj>(v).klass, "__len__", found);
            if (found) return vm.call_value_sync(m, {v});
        }
        throw PyError("TypeError", "object of type '" + vm.heap().type_name(v) + "' has no len()");
    });

    add_fn("range", [](VM& vm, const std::vector<Value>& args) -> Value {
        int64_t start = 0, stop = 0, step = 1;
        auto get_i = [](Value v) -> int64_t {
            if (v.is_int()) return v.as_int();
            if (v.is_bool()) return v.as_bool() ? 1 : 0;
            throw PyError("TypeError", "range() integer argument expected");
        };
        if (args.size() == 1) stop = get_i(args[0]);
        else if (args.size() == 2) { start = get_i(args[0]); stop = get_i(args[1]); }
        else if (args.size() == 3) {
            start = get_i(args[0]); stop = get_i(args[1]); step = get_i(args[2]);
            if (step == 0) throw PyError("ValueError", "range() arg 3 must not be zero");
        } else throw PyError("TypeError", "range expected 1 to 3 arguments");
        return vm.heap().alloc<RangeObj>(RangeObj{start, stop, step});
    });

    add_fn("int", [](VM& vm, const std::vector<Value>& args) -> Value {
        if (args.empty()) return Value::from_int(0);
        Value v = args[0];
        int base = (args.size() >= 2 && args[1].is_int()) ? static_cast<int>(args[1].as_int()) : 10;
        if (v.is_int()) return v;
        if (v.is_bool()) return Value::from_int(v.as_bool() ? 1 : 0);
        if (v.is_float()) return Value::from_int(static_cast<int64_t>(v.as_float()));
        if (vm.heap().is<StringObj>(v)) {
            try { return Value::from_int(std::stoll(vm.heap().get<StringObj>(v).data, nullptr, base)); }
            catch (...) { throw PyError("ValueError", "invalid literal for int()"); }
        }
        throw PyError("TypeError", "int() argument must be a string or number");
    });

    add_fn("float", [](VM& vm, const std::vector<Value>& args) -> Value {
        if (args.empty()) return Value::from_float(0.0);
        Value v = args[0];
        if (v.is_number()) return Value::from_float(v.as_number_double());
        if (vm.heap().is<StringObj>(v)) {
            try { return Value::from_float(std::stod(vm.heap().get<StringObj>(v).data)); }
            catch (...) { throw PyError("ValueError", "could not convert string to float"); }
        }
        throw PyError("TypeError", "float() argument must be a string or number");
    });

    add_fn("str", [](VM& vm, const std::vector<Value>& args) -> Value {
        if (args.empty()) return vm.heap().make_string("");
        if (vm.heap().is<BytesObj>(args[0]) && args.size() >= 2) {
            return vm.heap().make_string(vm.heap().get<BytesObj>(args[0]).data);
        }
        return vm.heap().make_string(vm.to_string_dunder(args[0], false));
    });

    add_fn("bytes", [](VM& vm, const std::vector<Value>& args) -> Value {
        if (args.empty()) return vm.heap().make_bytes("");
        if (vm.heap().is<BytesObj>(args[0])) return args[0];
        if (vm.heap().is<StringObj>(args[0])) return vm.heap().make_bytes(vm.heap().get<StringObj>(args[0]).data);
        if (args[0].is_int()) return vm.heap().make_bytes(std::string(static_cast<size_t>(args[0].as_int()), '\0'));
        auto items = vm.to_vector(args[0]);
        std::string out;
        out.reserve(items.size());
        for (Value it : items) out.push_back(static_cast<char>(it.as_int() & 0xFF));
        return vm.heap().make_bytes(std::move(out));
    });

    add_fn("repr", [](VM& vm, const std::vector<Value>& args) -> Value {
        return vm.heap().make_string(vm.to_string_dunder(args.at(0), true));
    });

    add_fn("bool", [](VM& vm, const std::vector<Value>& args) -> Value {
        if (args.empty()) return Value::from_bool(false);
        return Value::from_bool(vm.heap().is_truthy(args[0]));
    });

    add_fn("list", [](VM& vm, const std::vector<Value>& args) -> Value {
        if (args.empty()) return vm.heap().alloc<ListObj>();
        return vm.heap().alloc<ListObj>(ListObj{vm.to_vector(args[0])});
    });

    add_fn("tuple", [](VM& vm, const std::vector<Value>& args) -> Value {
        if (args.empty()) return vm.heap().alloc<TupleObj>();
        return vm.heap().alloc<TupleObj>(TupleObj{vm.to_vector(args[0])});
    });

    add_fn("set", [](VM& vm, const std::vector<Value>& args) -> Value {
        Value s = vm.heap().alloc<SetObj>();
        if (!args.empty()) {
            for (Value item : vm.to_vector(args[0])) vm.heap().set_add(vm.heap().get<SetObj>(s), item);
        }
        return s;
    });

    add_fn("dict", [](VM& vm, const std::vector<Value>& args) -> Value {
        Value d = vm.heap().alloc<DictObj>();
        if (!args.empty()) {
            if (vm.heap().is<DictObj>(args[0])) {
                auto entries = vm.heap().get<DictObj>(args[0]).entries;
                for (const auto& e : entries) if (e.occupied) vm.heap().dict_set(vm.heap().get<DictObj>(d), e.key, e.value);
            } else {
                for (Value pair : vm.to_vector(args[0])) {
                    auto kv = vm.to_vector(pair);
                    if (kv.size() != 2) throw PyError("ValueError", "dict update sequence element has wrong length");
                    vm.heap().dict_set(vm.heap().get<DictObj>(d), kv[0], kv[1]);
                }
            }
        }
        return d;
    });

    add_fn("iter", [](VM& vm, const std::vector<Value>& args) -> Value {
        Value obj = args.at(0);
        if (vm.heap().is<GeneratorObj>(obj) || vm.heap().is<IteratorObj>(obj)) return obj;
        if (vm.heap().is<InstanceObj>(obj)) {
            bool found = false;
            Value m = vm.find_class_member(vm.heap().get<InstanceObj>(obj).klass, "__iter__", found);
            if (found) return vm.call_value_sync(m, {obj});
        }
        return vm.heap().alloc<IteratorObj>(IteratorObj{obj, 0});
    });

    add_fn("next", [](VM& vm, const std::vector<Value>& args) -> Value {
        Value it_val = args.at(0);
        bool has_default = args.size() >= 2;
        if (vm.heap().is<GeneratorObj>(it_val)) {
            bool yielded = false;
            Value v = vm.resume_generator(it_val, Value::none(), yielded);
            if (yielded) return v;
            if (has_default) return args[1];
            throw PyError("StopIteration", "");
        }
        if (vm.heap().is<IteratorObj>(it_val)) {
            auto& it = vm.heap().get<IteratorObj>(it_val);
            auto vec = vm.to_vector(it.iterable);
            if (it.index < vec.size()) return vec[it.index++];
            if (has_default) return args[1];
            throw PyError("StopIteration", "");
        }
        if (vm.heap().is<InstanceObj>(it_val)) {
            bool found = false;
            Value m = vm.find_class_member(vm.heap().get<InstanceObj>(it_val).klass, "__next__", found);
            if (found) {
                try { return vm.call_value_sync(m, {it_val}); }
                catch (const PyError& e) {
                    if (e.type_name == "StopIteration" && has_default) return args[1];
                    throw;
                }
            }
        }
        throw PyError("TypeError", "'" + vm.heap().type_name(it_val) + "' object is not an iterator");
    });

    add_fn("abs", [](VM& vm, const auto& a) {
        Value v = a.at(0);
        if (v.is_int()) return Value::from_int(std::abs(v.as_int()));
        if (v.is_float()) return Value::from_float(std::fabs(v.as_float()));
        if (v.is_bool()) return Value::from_int(v.as_bool() ? 1 : 0);
        if (vm.heap().is<ComplexObj>(v)) {
            const auto& c = vm.heap().get<ComplexObj>(v);
            return Value::from_float(std::hypot(c.real, c.imag));
        }
        throw PyError("TypeError", "bad operand type for abs()");
    });

    add_fn("complex", [](VM& vm, const auto& a) {
        double r = (a.size() >= 1) ? a[0].as_number_double() : 0.0;
        double im = (a.size() >= 2) ? a[1].as_number_double() : 0.0;
        return vm.heap().alloc<ComplexObj>(ComplexObj{r, im});
    });

    add_fn("slice", [](VM& vm, const auto& a) {
        if (a.size() == 1) return vm.heap().alloc<SliceObj>(SliceObj{Value::none(), a[0], Value::none()});
        if (a.size() == 2) return vm.heap().alloc<SliceObj>(SliceObj{a[0], a[1], Value::none()});
        if (a.size() == 3) return vm.heap().alloc<SliceObj>(SliceObj{a[0], a[1], a[2]});
        throw PyError("TypeError", "slice expected 1 to 3 arguments");
    });

    add_fn("delattr", [](VM& vm, const auto& a) {
        Value obj = a.at(0);
        const std::string& attr = vm.heap().get<StringObj>(a.at(1)).data;
        if (vm.heap().is<InstanceObj>(obj)) {
            if (vm.heap().get<InstanceObj>(obj).fields.erase(attr) == 0) {
                throw PyError("AttributeError", attr);
            }
            return Value::none();
        }
        throw PyError("AttributeError", "cannot delete attribute");
    });

    add_fn("min", [](VM& vm, const auto& a) {
        std::vector<Value> items = (a.size() == 1) ? vm.to_vector(a[0]) : a;
        if (items.empty()) throw PyError("ValueError", "min() arg is an empty sequence");
        Value best = items[0];
        for (size_t i = 1; i < items.size(); ++i) if (vm.compare_order(items[i], best) < 0) best = items[i];
        return best;
    });

    add_fn("max", [](VM& vm, const auto& a) {
        std::vector<Value> items = (a.size() == 1) ? vm.to_vector(a[0]) : a;
        if (items.empty()) throw PyError("ValueError", "max() arg is an empty sequence");
        Value best = items[0];
        for (size_t i = 1; i < items.size(); ++i) if (vm.compare_order(items[i], best) > 0) best = items[i];
        return best;
    });

    add_fn("sum", [](VM& vm, const auto& a) {
        auto items = vm.to_vector(a.at(0));
        Value acc = (a.size() >= 2) ? a[1] : Value::from_int(0);
        for (Value item : items) {
            if (acc.is_int() && item.is_int()) {
                int64_t r = 0;
                if (safe_add_i64(acc.as_int(), item.as_int(), r)) { acc = Value::from_int(r); continue; }
            }
            if (acc.is_number() && item.is_number()) acc = Value::from_float(acc.as_number_double() + item.as_number_double());
            else acc = vm.op_add_slow(acc, item);
        }
        return acc;
    });

    add_fn("sorted", [](VM& vm, const auto& a) {
        auto items = vm.to_vector(a.at(0));
        std::stable_sort(items.begin(), items.end(), [&](Value x, Value y) { return vm.compare_order(x, y) < 0; });
        return vm.heap().alloc<ListObj>(ListObj{std::move(items)});
    });

    add_fn("reversed", [](VM& vm, const auto& a) {
        auto items = vm.to_vector(a.at(0));
        std::reverse(items.begin(), items.end());
        return vm.heap().alloc<ListObj>(ListObj{std::move(items)});
    });

    add_fn("enumerate", [](VM& vm, const auto& a) {
        int64_t start = (a.size() >= 2 && a[1].is_int()) ? a[1].as_int() : 0;
        auto items = vm.to_vector(a.at(0));
        std::vector<Value> res;
        res.reserve(items.size());
        for (size_t i = 0; i < items.size(); ++i) {
            res.push_back(vm.heap().alloc<TupleObj>(TupleObj{{Value::from_int(start + static_cast<int64_t>(i)), items[i]}}));
        }
        return vm.heap().alloc<ListObj>(ListObj{std::move(res)});
    });

    add_fn("zip", [](VM& vm, const auto& a) {
        if (a.empty()) return vm.heap().alloc<ListObj>();
        std::vector<std::vector<Value>> seqs;
        size_t min_len = std::numeric_limits<size_t>::max();
        for (Value seq : a) { seqs.push_back(vm.to_vector(seq)); min_len = std::min(min_len, seqs.back().size()); }
        std::vector<Value> res;
        res.reserve(min_len);
        for (size_t i = 0; i < min_len; ++i) {
            std::vector<Value> tup;
            tup.reserve(seqs.size());
            for (const auto& s : seqs) tup.push_back(s[i]);
            res.push_back(vm.heap().alloc<TupleObj>(TupleObj{std::move(tup)}));
        }
        return vm.heap().alloc<ListObj>(ListObj{std::move(res)});
    });

    add_fn("map", [](VM& vm, const auto& a) {
        auto items = vm.to_vector(a.at(1));
        std::vector<Value> res;
        res.reserve(items.size());
        for (Value it : items) res.push_back(vm.call_value_sync(a[0], {it}));
        return vm.heap().alloc<ListObj>(ListObj{std::move(res)});
    });

    add_fn("filter", [](VM& vm, const auto& a) {
        auto items = vm.to_vector(a.at(1));
        std::vector<Value> res;
        for (Value it : items) {
            Value ok = a[0].is_none() ? it : vm.call_value_sync(a[0], {it});
            if (vm.heap().is_truthy(ok)) res.push_back(it);
        }
        return vm.heap().alloc<ListObj>(ListObj{std::move(res)});
    });

    add_fn("all", [](VM& vm, const auto& a) {
        for (Value it : vm.to_vector(a.at(0))) if (!vm.heap().is_truthy(it)) return Value::from_bool(false);
        return Value::from_bool(true);
    });

    add_fn("any", [](VM& vm, const auto& a) {
        for (Value it : vm.to_vector(a.at(0))) if (vm.heap().is_truthy(it)) return Value::from_bool(true);
        return Value::from_bool(false);
    });

    add_fn("ord", [](VM& vm, const auto& a) {
        const auto& s = vm.heap().get<StringObj>(a.at(0)).data;
        if (s.empty()) throw PyError("TypeError", "ord() expected a character");
        // Decode first UTF-8 codepoint!
        unsigned char c0 = static_cast<unsigned char>(s[0]);
        uint32_t cp = c0;
        if ((c0 & 0xE0) == 0xC0 && s.size() >= 2) {
            cp = ((c0 & 0x1F) << 6) | (static_cast<unsigned char>(s[1]) & 0x3F);
        } else if ((c0 & 0xF0) == 0xE0 && s.size() >= 3) {
            cp = ((c0 & 0x0F) << 12) | ((static_cast<unsigned char>(s[1]) & 0x3F) << 6) | (static_cast<unsigned char>(s[2]) & 0x3F);
        } else if ((c0 & 0xF8) == 0xF0 && s.size() >= 4) {
            cp = ((c0 & 0x07) << 18) | ((static_cast<unsigned char>(s[1]) & 0x3F) << 12) |
                 ((static_cast<unsigned char>(s[2]) & 0x3F) << 6) | (static_cast<unsigned char>(s[3]) & 0x3F);
        }
        return Value::from_int(static_cast<int64_t>(cp));
    });

    add_fn("chr", [](VM& vm, const auto& a) {
        int64_t cp = a.at(0).as_int();
        if (cp < 0 || cp > 0x10FFFF) throw PyError("ValueError", "chr() arg not in range(0x110000)");
        std::string out;
        if (cp <= 0x7F) out.push_back(static_cast<char>(cp));
        else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
        return vm.heap().make_string(std::move(out));
    });

    add_fn("pow", [](VM& vm, const auto& a) {
        if (a.size() == 2) return vm.op_pow(a[0], a[1]);
        int64_t base = a.at(0).as_int(), exp = a.at(1).as_int(), mod = a.at(2).as_int();
        if (mod == 0) throw PyError("ValueError", "pow() 3rd argument cannot be 0");
        int64_t res = 1 % mod;
        base = py_mod(base, mod);
        while (exp > 0) {
            if (exp & 1) res = py_mod(res * base, mod);
            base = py_mod(base * base, mod);
            exp >>= 1;
        }
        return Value::from_int(res);
    });

    add_fn("round", [](VM&, const auto& a) {
        if (a.at(0).is_int()) return a[0];
        double d = a[0].as_number_double();
        if (a.size() == 1) return Value::from_int(static_cast<int64_t>(std::llround(d)));
        double factor = std::pow(10.0, static_cast<double>(a[1].as_int()));
        return Value::from_float(std::round(d * factor) / factor);
    });

    add_fn("divmod", [](VM& vm, const auto& a) {
        if (a.at(0).is_int() && a.at(1).is_int()) {
            int64_t x = a[0].as_int(), y = a[1].as_int();
            return vm.heap().alloc<TupleObj>(TupleObj{{Value::from_int(py_floordiv(x, y)), Value::from_int(py_mod(x, y))}});
        }
        double x = a[0].as_number_double(), y = a[1].as_number_double();
        if (y == 0.0) throw PyError("ZeroDivisionError", "float divmod()");
        double q = std::floor(x / y);
        return vm.heap().alloc<TupleObj>(TupleObj{{Value::from_float(q), Value::from_float(x - q * y)}});
    });

    add_fn("type", [](VM& vm, const auto& a) { return vm.type_of(a.at(0)); });

    add_fn("frozenset", [](VM& vm, const std::vector<Value>& args) -> Value {
        Value s = vm.heap().alloc<SetObj>();
        if (!args.empty()) {
            for (Value item : vm.to_vector(args[0])) vm.heap().set_add(vm.heap().get<SetObj>(s), item);
        }
        return s;
    });

    add_fn("issubclass", [](VM& vm, const auto& a) {
        Value sub = a.at(0), cls = a.at(1);
        auto one = [&](Value c) -> bool {
            if (vm.heap().is<ClassObj>(sub) && vm.heap().is<ClassObj>(c)) {
                if (vm.is_subclass(sub.as_obj(), c.as_obj())) return true;
            }
            if (vm.heap().is<BuiltinObj>(sub) && vm.heap().is<BuiltinObj>(c)) {
                const auto& sn = vm.heap().get<BuiltinObj>(sub).name;
                const auto& cn = vm.heap().get<BuiltinObj>(c).name;
                if (sn == cn || cn == "object" || (cn == "int" && sn == "bool")) return true;
            }
            if (vm.heap().is<ClassObj>(sub) && vm.heap().is<BuiltinObj>(c)) {
                if (vm.heap().get<BuiltinObj>(c).name == "object") return true;
            }
            if (vm.heap().is<ClassObj>(c)) {
                bool found = false;
                Value sc = vm.find_class_member(c.as_obj(), "__subclasscheck__", found);
                if (found) {
                    Value res = vm.call_value_sync(sc, {c, sub});
                    return vm.heap().is_truthy(res);
                }
                Value sh = vm.find_class_member(c.as_obj(), "__subclasshook__", found);
                if (found) {
                    Value res = vm.call_value_sync(sh, {sub});
                    if (res.is_bool()) return res.as_bool();
                }
            }
            return false;
        };
        if (vm.heap().is<TupleObj>(cls)) {
            for (Value c : vm.heap().get<TupleObj>(cls).items) if (one(c)) return Value::from_bool(true);
            return Value::from_bool(false);
        }
        if (!vm.heap().is<ClassObj>(sub) && !vm.heap().is<BuiltinObj>(sub))
            throw PyError("TypeError", "issubclass() arg 1 must be a class");
        return Value::from_bool(one(cls));
    });

    add_fn("isinstance", [](VM& vm, const auto& a) {
        Value obj = a.at(0), cls = a.at(1);
        auto check_one = [&](Value c) -> bool {
            if (vm.heap().is<InstanceObj>(obj) && vm.heap().is<ClassObj>(c)) {
                if (vm.is_subclass(vm.heap().get<InstanceObj>(obj).klass, c.as_obj())) return true;
            }
            if (vm.heap().is<BuiltinObj>(c)) {
                const auto& cname = vm.heap().get<BuiltinObj>(c).name;
                std::string tname = vm.heap().type_name(obj);
                if (cname == tname) return true;
                if (cname == "int" && tname == "bool") return true;
                if (cname == "frozenset" && tname == "set") return true;
                if (cname == "object") return true;
                return false;
            }
            if (vm.heap().is<ClassObj>(c)) {
                bool found = false;
                Value ic = vm.find_class_member(c.as_obj(), "__instancecheck__", found);
                if (found) {
                    Value res = vm.call_value_sync(ic, {c, obj});
                    return vm.heap().is_truthy(res);
                }
                Value sc = vm.find_class_member(c.as_obj(), "__subclasscheck__", found);
                if (found) {
                    Value res = vm.call_value_sync(sc, {c, vm.type_of(obj)});
                    return vm.heap().is_truthy(res);
                }
                Value sh = vm.find_class_member(c.as_obj(), "__subclasshook__", found);
                if (found) {
                    Value res = vm.call_value_sync(sh, {vm.type_of(obj)});
                    if (res.is_bool()) return res.as_bool();
                }
            }
            return false;
        };
        if (vm.heap().is<TupleObj>(cls)) {
            for (Value c : vm.heap().get<TupleObj>(cls).items) if (check_one(c)) return Value::from_bool(true);
            return Value::from_bool(false);
        }
        return Value::from_bool(check_one(cls));
    });

    add_fn("callable", [](VM& vm, const auto& a) {
        Value v = a.at(0);
        if (vm.heap().is<FunctionObj>(v) || vm.heap().is<BuiltinObj>(v) ||
            vm.heap().is<ClassObj>(v) || vm.heap().is<BoundMethodObj>(v) ||
            vm.heap().is<FFIFuncObj>(v)) {
            return Value::from_bool(true);
        }
        if (vm.heap().is<InstanceObj>(v)) {
            bool found = false;
            vm.find_class_member(vm.heap().get<InstanceObj>(v).klass, "__call__", found);
            return Value::from_bool(found);
        }
        return Value::from_bool(false);
    });

    add_fn("getattr", [](VM& vm, const auto& a) {
        std::string attr = vm.heap().get<StringObj>(a.at(1)).data;
        try { return vm.op_get_attr(a.at(0), attr); }
        catch (const PyError&) {
            if (a.size() >= 3) return a[2];
            throw;
        }
    });

    add_fn("setattr", [](VM& vm, const auto& a) {
        vm.op_set_attr(a.at(0), vm.heap().get<StringObj>(a.at(1)).data, a.at(2));
        return Value::none();
    });

    add_fn("hasattr", [](VM& vm, const auto& a) {
        const std::string& an = vm.heap().get<StringObj>(a.at(1)).data;
        try { vm.op_get_attr(a.at(0), an); return Value::from_bool(true); }
        catch (...) { return Value::from_bool(vm.has_dunder_slot(a.at(0), an)); }
    });

    add_fn("staticmethod", [](VM& vm, const auto& a) { return vm.heap().alloc<StaticMethodObj>(StaticMethodObj{a.at(0)}); });
    add_fn("classmethod", [](VM& vm, const auto& a) { return vm.heap().alloc<ClassMethodObj>(ClassMethodObj{a.at(0)}); });
    add_fn("property", [](VM& vm, const auto& a) {
        return vm.heap().alloc<PropertyObj>(PropertyObj{a.at(0), a.size() >= 2 ? a[1] : Value::none()});
    });

    add_fn("super", [](VM& vm, const auto& a) {
        if (a.size() >= 2 && vm.heap().is<ClassObj>(a[0])) {
            return vm.heap().alloc<SuperObj>(SuperObj{a[0].as_obj(), a[1]});
        }
        // 0-arg super(): find `self` or `cls` in current frame slot 0
        if (!vm.frames_.empty()) {
            const auto& f = vm.frames_.back();
            if (f.base_slot < vm.stack_.size()) {
                Value first = vm.stack_[f.base_slot];
                if (vm.heap().is<InstanceObj>(first)) {
                    return vm.heap().alloc<SuperObj>(SuperObj{vm.heap().get<InstanceObj>(first).klass, first});
                }
                if (vm.heap().is<ClassObj>(first)) {
                    return vm.heap().alloc<SuperObj>(SuperObj{first.as_obj(), first});
                }
            }
        }
        throw PyError("RuntimeError", "super(): no arguments");
    });

    set_global("object", heap_.alloc<ClassObj>(ClassObj{"object", {}, {}, {}}));
    set_global("Ellipsis", heap_.alloc<EllipsisObj>());
    set_global("NotImplemented", heap_.alloc<ClassObj>(ClassObj{"NotImplementedType", {}, {}, {}}));

    add_fn("globals", [](VM& vm, const auto&) {
        Value d = vm.heap().alloc<DictObj>();
        auto& dict = vm.heap().get<DictObj>(d);
        if (!vm.frames_.empty() && vm.frames_.back().module_ref.generation != 0) {
            Value mod_v = Value::from_obj(vm.frames_.back().module_ref);
            if (vm.heap().is<ModuleObj>(mod_v)) {
                for (const auto& [k, v] : vm.heap().get<ModuleObj>(mod_v).attrs) {
                    vm.heap().dict_set(dict, vm.heap().make_string(k), v);
                }
                return d;
            }
        }
        for (const auto& [k, id] : vm.global_ids_) {
            if (id < vm.global_present_.size() && vm.global_present_[id]) {
                vm.heap().dict_set(dict, vm.heap().make_string(k), vm.global_values_[id]);
            }
        }
        return d;
    });
    add_fn("locals", [](VM& vm, const auto&) {
        return vm.call_value_sync(vm.get_global("globals"), {});
    });
    add_fn("vars", [](VM& vm, const auto& a) {
        if (a.empty()) return vm.call_value_sync(vm.get_global("locals"), {});
        Value d = vm.heap().alloc<DictObj>();
        auto& dict = vm.heap().get<DictObj>(d);
        if (vm.heap().is<ModuleObj>(a[0])) {
            for (const auto& [k, v] : vm.heap().get<ModuleObj>(a[0]).attrs)
                vm.heap().dict_set(dict, vm.heap().make_string(k), v);
        } else if (vm.heap().is<InstanceObj>(a[0])) {
            for (const auto& [k, v] : vm.heap().get<InstanceObj>(a[0]).fields)
                vm.heap().dict_set(dict, vm.heap().make_string(k), v);
        } else if (vm.heap().is<ClassObj>(a[0])) {
            for (const auto& [k, v] : vm.heap().get<ClassObj>(a[0]).methods)
                vm.heap().dict_set(dict, vm.heap().make_string(k), v);
        }
        return d;
    });
    add_fn("dir", [](VM& vm, const auto& a) {
        std::vector<Value> keys;
        Value d = a.empty() ? vm.call_value_sync(vm.get_global("locals"), {})
                            : vm.call_value_sync(vm.get_global("vars"), {a[0]});
        if (vm.heap().is<DictObj>(d)) {
            for (const auto& e : vm.heap().get<DictObj>(d).entries) {
                if (e.occupied) keys.push_back(e.key);
            }
        }
        return vm.heap().alloc<ListObj>(ListObj{std::move(keys)});
    });
    add_fn("ascii", [](VM& vm, const auto& a) {
        return vm.heap().make_string(vm.to_string_dunder(a.at(0), true));
    });
    add_fn("bytearray", [](VM& vm, const auto& a) {
        if (a.empty()) return vm.heap().make_bytes("");
        if (a[0].is_int()) return vm.heap().make_bytes(std::string(static_cast<size_t>(std::max<int64_t>(0, a[0].as_int())), '\0'));
        if (vm.heap().is<BytesObj>(a[0])) return vm.heap().make_bytes(vm.heap().get<BytesObj>(a[0]).data);
        if (vm.heap().is<StringObj>(a[0])) return vm.heap().make_bytes(vm.heap().get<StringObj>(a[0]).data);
        return vm.heap().make_bytes("");
    });
    add_fn("memoryview", [](VM&, const auto& a) { return a.at(0); });
    add_fn("__import__", [](VM& vm, const auto& a) {
        return vm.import_module(vm.heap().get<StringObj>(a.at(0)).data);
    });
    add_fn("compile", [](VM&, const auto& a) { return a.at(0); });
    add_fn("eval", [](VM& vm, const auto& a) {
        std::string src = vm.heap().get<StringObj>(a.at(0)).data;
        Lexer lex(src);
        Parser parser(lex.tokenize());
        auto mod = parser.parse_module();
        Compiler comp(vm.heap());
        auto chunk = comp.compile_module(mod, "<eval>");
        return vm.execute(chunk);
    });
    add_fn("exec", [](VM& vm, const auto& a) {
        std::string src = vm.heap().get<StringObj>(a.at(0)).data;
        Lexer lex(src);
        Parser parser(lex.tokenize());
        auto mod = parser.parse_module();
        Compiler comp(vm.heap());
        auto chunk = comp.compile_module(mod, "<exec>");
        vm.execute(chunk);
        return Value::none();
    });

    add_fn("open", [](VM& vm, const auto& a) {
        std::string path = vm.heap().get<StringObj>(a.at(0)).data;
        std::string mode = (a.size() >= 2) ? vm.heap().get<StringObj>(a[1]).data : "r";
        auto content = std::make_shared<std::string>();
        auto is_write = (mode.find('w') != std::string::npos || mode.find('a') != std::string::npos);
        auto is_binary = (mode.find('b') != std::string::npos);
        auto fs_ptr = std::make_shared<std::fstream>();
        std::ios::openmode om = is_binary ? std::ios::binary : std::ios::openmode(0);
        if (mode.find('w') != std::string::npos) om |= std::ios::out | std::ios::trunc;
        else if (mode.find('a') != std::string::npos) om |= std::ios::out | std::ios::app;
        else om |= std::ios::in;
        fs_ptr->open(path, om);
        if (!fs_ptr->is_open()) throw PyError("FileNotFoundError", "cannot open file: " + path);

        ModuleObj fobj;
        fobj.name = "<file>";
        fobj.attrs["read"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"file.read", [fs_ptr, is_binary](VM& vm2, const auto&) {
            std::ostringstream oss;
            oss << fs_ptr->rdbuf();
            return is_binary ? vm2.heap().make_bytes(oss.str()) : vm2.heap().make_string(oss.str());
        }});
        fobj.attrs["write"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"file.write", [fs_ptr, is_write](VM& vm2, const auto& wa) {
            (void)is_write;
            std::string s = vm2.heap().is<BytesObj>(wa.at(0)) ? vm2.heap().get<BytesObj>(wa[0]).data : vm2.heap().get<StringObj>(wa[0]).data;
            fs_ptr->write(s.data(), static_cast<std::streamsize>(s.size()));
            return Value::from_int(static_cast<int64_t>(s.size()));
        }});
        fobj.attrs["close"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"file.close", [fs_ptr](VM&, const auto&) {
            if (fs_ptr->is_open()) fs_ptr->close();
            return Value::none();
        }});
        Value fval = vm.heap().alloc<ModuleObj>(std::move(fobj));
        vm.heap().get<ModuleObj>(fval).attrs["__enter__"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"file.__enter__", [fval](VM&, const auto&) {
            return fval;
        }});
        vm.heap().get<ModuleObj>(fval).attrs["__exit__"] = vm.heap().alloc<BuiltinObj>(BuiltinObj{"file.__exit__", [fs_ptr](VM&, const auto&) {
            if (fs_ptr->is_open()) fs_ptr->close();
            return Value::from_bool(false);
        }});
        return fval;
    });

    add_fn("id", [](VM&, const auto& a) { return Value::from_int(static_cast<int64_t>(a.at(0).raw_bits() & 0x0000'7FFF'FFFF'FFFFULL)); });
    add_fn("hash", [](VM& vm, const auto& a) { return Value::from_int(static_cast<int64_t>(vm.heap().hash_value(a.at(0)) & 0x0000'7FFF'FFFF'FFFFULL)); });
    add_fn("hex", [](VM& vm, const auto& a) {
        int64_t v = a.at(0).as_int();
        std::ostringstream oss;
        if (v < 0) oss << "-0x" << std::hex << (-v); else oss << "0x" << std::hex << v;
        return vm.heap().make_string(oss.str());
    });
    add_fn("bin", [](VM& vm, const auto& a) {
        int64_t v = a.at(0).as_int();
        if (v == 0) return vm.heap().make_string("0b0");
        bool neg = v < 0;
        uint64_t u = neg ? static_cast<uint64_t>(-v) : static_cast<uint64_t>(v);
        std::string bits;
        while (u > 0) { bits.push_back((u & 1) ? '1' : '0'); u >>= 1; }
        std::reverse(bits.begin(), bits.end());
        return vm.heap().make_string((neg ? "-0b" : "0b") + bits);
    });
    add_fn("format", [](VM& vm, const auto& a) {
        std::string spec = a.size() >= 2 ? vm.heap().get<StringObj>(a[1]).data : "";
        return vm.heap().make_string(vm.format_value(a.at(0), spec));
    });
    add_fn("input", [](VM& vm, const auto& a) {
        if (!a.empty()) std::cout << vm.to_string_dunder(a[0], false) << std::flush;
        std::string line; std::getline(std::cin, line);
        return vm.heap().make_string(std::move(line));
    });

    for (const char* exc_name : {"BaseException", "Exception", "ValueError", "TypeError", "RuntimeError",
                                 "ZeroDivisionError", "KeyError", "IndexError", "AttributeError",
                                 "AssertionError", "NameError", "StopIteration", "StopAsyncIteration",
                                 "ImportError", "ModuleNotFoundError", "NotImplementedError",
                                 "FileNotFoundError", "FileExistsError", "PermissionError",
                                 "IsADirectoryError", "NotADirectoryError", "TimeoutError",
                                 "OSError", "IOError", "EnvironmentError", "EOFError",
                                 "ArithmeticError", "LookupError", "OverflowError", "FloatingPointError",
                                 "MemoryError", "RecursionError", "SystemError", "SystemExit",
                                 "KeyboardInterrupt", "GeneratorExit", "SyntaxError",
                                 "IndentationError", "TabError", "UnboundLocalError",
                                 "UnicodeError", "UnicodeDecodeError", "UnicodeEncodeError",
                                 "ConnectionError", "BrokenPipeError", "BufferError",
                                 "BlockingIOError", "ChildProcessError", "ProcessLookupError",
                                 "InterruptedError", "ReferenceError",
                                 "Warning", "UserWarning", "DeprecationWarning", "FutureWarning",
                                 "RuntimeWarning", "ImportWarning", "ResourceWarning",
                                 "SyntaxWarning", "PendingDeprecationWarning", "BytesWarning",
                                 "UnicodeWarning", "EncodingWarning",
                                 "ExceptionGroup", "BaseExceptionGroup"}) {
        std::string ename = exc_name;
        add_fn(ename, [ename](VM& vm, const auto& a) {
            std::string msg = a.empty() ? "" : vm.to_string_dunder(a[0], false);
            return vm.heap().make_string(ename + ":" + msg);
        });
    }
}

Value VM::find_class_member(ObjRef cls_ref, const std::string& name, bool& found) {
    // BFS over class hierarchy (C3-like breadth-first MRO)
    std::vector<ObjRef> queue = {cls_ref};
    for (size_t i = 0; i < queue.size(); ++i) {
        ObjRef cur = queue[i];
        if (cur.generation == 0) continue;
        const auto& cls = heap_.get<ClassObj>(cur);
        auto mit = cls.methods.find(name);
        if (mit != cls.methods.end()) { found = true; return mit->second; }
        auto ait = cls.class_attrs.find(name);
        if (ait != cls.class_attrs.end()) { found = true; return ait->second; }
        for (ObjRef b : cls.bases) queue.push_back(b);
    }
    found = false;
    return Value::none();
}

Value VM::call_unary_dunder(Value a, const char* dunder) {
    bool found = false;
    Value m = find_class_member(heap_.get<InstanceObj>(a).klass, dunder, found);
    if (!found) throw PyError("TypeError", std::string("bad operand type for unary op: '") + heap_.type_name(a) + "'");
    return call_value_sync(m, {a});
}

bool VM::try_dunder_binop(Value a, Value b, const char* dunder, Value& out) {
    if (heap_.is<InstanceObj>(a)) {
        bool found = false;
        Value m = find_class_member(heap_.get<InstanceObj>(a).klass, dunder, found);
        if (found) {
            out = call_value_sync(m, {a, b});
            if (!(heap_.is<EllipsisObj>(out) && false)) return true;
        }
    }
    if (heap_.is<InstanceObj>(b)) {
        // Reflected operand: __add__ -> __radd__, __lt__ -> __gt__, __eq__ -> __eq__ ...
        static const std::pair<const char*, const char*> kReflect[] = {
            {"__add__", "__radd__"}, {"__sub__", "__rsub__"}, {"__mul__", "__rmul__"}, {"__truediv__", "__rtruediv__"},
            {"__floordiv__", "__rfloordiv__"}, {"__mod__", "__rmod__"}, {"__pow__", "__rpow__"}, {"__matmul__", "__rmatmul__"},
            {"__and__", "__rand__"}, {"__or__", "__ror__"}, {"__xor__", "__rxor__"}, {"__lshift__", "__rlshift__"},
            {"__rshift__", "__rrshift__"}, {"__eq__", "__eq__"}, {"__lt__", "__gt__"}, {"__gt__", "__lt__"},
            {"__le__", "__ge__"}, {"__ge__", "__le__"}};
        for (const auto& [fwd, rev] : kReflect) {
            if (std::string_view(fwd) != dunder) continue;
            bool found = false;
            Value m = find_class_member(heap_.get<InstanceObj>(b).klass, rev, found);
            if (found) {
                out = call_value_sync(m, {b, a});
                return true;
            }
            break;
        }
    }
    return false;
}

Value VM::op_add_slow(Value a, Value b) {
    Value dunder_out;
    if (try_dunder_binop(a, b, "__add__", dunder_out)) return dunder_out;
    if (heap_.is<ComplexObj>(a) || heap_.is<ComplexObj>(b)) {
        double ar = heap_.is<ComplexObj>(a) ? heap_.get<ComplexObj>(a).real : a.as_number_double();
        double ai = heap_.is<ComplexObj>(a) ? heap_.get<ComplexObj>(a).imag : 0.0;
        double br = heap_.is<ComplexObj>(b) ? heap_.get<ComplexObj>(b).real : b.as_number_double();
        double bi = heap_.is<ComplexObj>(b) ? heap_.get<ComplexObj>(b).imag : 0.0;
        return heap_.alloc<ComplexObj>(ComplexObj{ar + br, ai + bi});
    }
    if (a.is_number() && b.is_number()) return Value::from_float(a.as_number_double() + b.as_number_double());
    if (heap_.is<StringObj>(a) && heap_.is<StringObj>(b)) {
        return heap_.make_string(heap_.get<StringObj>(a).data + heap_.get<StringObj>(b).data);
    }
    if (heap_.is<BytesObj>(a) && heap_.is<BytesObj>(b)) {
        return heap_.make_bytes(heap_.get<BytesObj>(a).data + heap_.get<BytesObj>(b).data);
    }
    if (heap_.is<ListObj>(a) && heap_.is<ListObj>(b)) {
        const auto& la = heap_.get<ListObj>(a).items;
        const auto& lb = heap_.get<ListObj>(b).items;
        std::vector<Value> res;
        res.reserve(la.size() + lb.size());
        res.insert(res.end(), la.begin(), la.end());
        res.insert(res.end(), lb.begin(), lb.end());
        return heap_.alloc<ListObj>(ListObj{std::move(res)});
    }
    if (heap_.is<TupleObj>(a) && heap_.is<TupleObj>(b)) {
        const auto& ta = heap_.get<TupleObj>(a).items;
        const auto& tb = heap_.get<TupleObj>(b).items;
        std::vector<Value> res;
        res.reserve(ta.size() + tb.size());
        res.insert(res.end(), ta.begin(), ta.end());
        res.insert(res.end(), tb.begin(), tb.end());
        return heap_.alloc<TupleObj>(TupleObj{std::move(res)});
    }
    throw PyError("TypeError", "unsupported operand type(s) for +: '" + heap_.type_name(a) + "' and '" + heap_.type_name(b) + "'");
}

Value VM::op_sub_slow(Value a, Value b) {
    Value dunder_out;
    if (try_dunder_binop(a, b, "__sub__", dunder_out)) return dunder_out;
    if (heap_.is<ComplexObj>(a) || heap_.is<ComplexObj>(b)) {
        double ar = heap_.is<ComplexObj>(a) ? heap_.get<ComplexObj>(a).real : a.as_number_double();
        double ai = heap_.is<ComplexObj>(a) ? heap_.get<ComplexObj>(a).imag : 0.0;
        double br = heap_.is<ComplexObj>(b) ? heap_.get<ComplexObj>(b).real : b.as_number_double();
        double bi = heap_.is<ComplexObj>(b) ? heap_.get<ComplexObj>(b).imag : 0.0;
        return heap_.alloc<ComplexObj>(ComplexObj{ar - br, ai - bi});
    }
    if (heap_.is<SetObj>(a) && heap_.is<SetObj>(b)) {
        Value res = heap_.alloc<SetObj>();
        for (const auto& e : heap_.get<SetObj>(a).entries) {
            if (e.occupied && !heap_.set_has(heap_.get<SetObj>(b), e.key)) {
                heap_.set_add(heap_.get<SetObj>(res), e.key);
            }
        }
        return res;
    }
    throw PyError("TypeError", "unsupported operand type(s) for -");
}

Value VM::op_mul_slow(Value a, Value b) {
    Value dunder_out;
    if (try_dunder_binop(a, b, "__mul__", dunder_out)) return dunder_out;
    if (heap_.is<ComplexObj>(a) || heap_.is<ComplexObj>(b)) {
        double ar = heap_.is<ComplexObj>(a) ? heap_.get<ComplexObj>(a).real : a.as_number_double();
        double ai = heap_.is<ComplexObj>(a) ? heap_.get<ComplexObj>(a).imag : 0.0;
        double br = heap_.is<ComplexObj>(b) ? heap_.get<ComplexObj>(b).real : b.as_number_double();
        double bi = heap_.is<ComplexObj>(b) ? heap_.get<ComplexObj>(b).imag : 0.0;
        return heap_.alloc<ComplexObj>(ComplexObj{ar * br - ai * bi, ar * bi + ai * br});
    }
    if (a.is_number() && b.is_number()) return Value::from_float(a.as_number_double() * b.as_number_double());
    if ((heap_.is<StringObj>(a) && b.is_int()) || (a.is_int() && heap_.is<StringObj>(b))) {
        const std::string& s = heap_.is<StringObj>(a) ? heap_.get<StringObj>(a).data : heap_.get<StringObj>(b).data;
        int64_t n = a.is_int() ? a.as_int() : b.as_int();
        if (n <= 0) return heap_.make_string("");
        std::string res; res.reserve(s.size() * static_cast<size_t>(n));
        for (int64_t i = 0; i < n; ++i) res += s;
        return heap_.make_string(std::move(res));
    }
    if ((heap_.is<ListObj>(a) && b.is_int()) || (a.is_int() && heap_.is<ListObj>(b))) {
        auto items = heap_.is<ListObj>(a) ? heap_.get<ListObj>(a).items : heap_.get<ListObj>(b).items;
        int64_t n = a.is_int() ? a.as_int() : b.as_int();
        if (n <= 0) return heap_.alloc<ListObj>();
        std::vector<Value> res; res.reserve(items.size() * static_cast<size_t>(n));
        for (int64_t i = 0; i < n; ++i) res.insert(res.end(), items.begin(), items.end());
        return heap_.alloc<ListObj>(ListObj{std::move(res)});
    }
    throw PyError("TypeError", "unsupported operand type(s) for *");
}

Value VM::op_pow(Value a, Value b) {
    if (a.is_int() && b.is_int() && b.as_int() >= 0) {
        int64_t base = a.as_int(), exp = b.as_int(), res = 1;
        bool overflow = false;
        while (exp > 0) {
            if (exp & 1) { if (!safe_mul_i64(res, base, res)) { overflow = true; break; } }
            exp >>= 1;
            if (exp > 0) { if (!safe_mul_i64(base, base, base)) { overflow = true; break; } }
        }
        if (!overflow) return Value::from_int(res);
    }
    if (a.is_number() && b.is_number()) return Value::from_float(std::pow(a.as_number_double(), b.as_number_double()));
    throw PyError("TypeError", "unsupported operand type(s) for **");
}

int VM::compare_order(Value a, Value b) {
    if (a.is_int() && b.is_int()) { int64_t x = a.as_int(), y = b.as_int(); return (x < y) ? -1 : (x > y ? 1 : 0); }
    if (a.is_number() && b.is_number()) { double x = a.as_number_double(), y = b.as_number_double(); return (x < y) ? -1 : (x > y ? 1 : 0); }
    if (heap_.is<StringObj>(a) && heap_.is<StringObj>(b)) {
        int c = heap_.get<StringObj>(a).data.compare(heap_.get<StringObj>(b).data);
        return (c < 0) ? -1 : (c > 0 ? 1 : 0);
    }
    if (heap_.is<TupleObj>(a) && heap_.is<TupleObj>(b)) {
        const auto& ta = heap_.get<TupleObj>(a).items;
        const auto& tb = heap_.get<TupleObj>(b).items;
        size_t n = std::min(ta.size(), tb.size());
        for (size_t i = 0; i < n; ++i) { int c = compare_order(ta[i], tb[i]); if (c != 0) return c; }
        return (ta.size() < tb.size()) ? -1 : (ta.size() > tb.size() ? 1 : 0);
    }
    if (heap_.is<ListObj>(a) && heap_.is<ListObj>(b)) {
        const auto& la = heap_.get<ListObj>(a).items;
        const auto& lb = heap_.get<ListObj>(b).items;
        size_t n = std::min(la.size(), lb.size());
        for (size_t i = 0; i < n; ++i) { int c = compare_order(la[i], lb[i]); if (c != 0) return c; }
        return (la.size() < lb.size()) ? -1 : (la.size() > lb.size() ? 1 : 0);
    }
    if (heap_.is<InstanceObj>(a)) {
        Value r;
        if (try_dunder_binop(a, b, "__lt__", r)) {
            if (heap_.is_truthy(r)) return -1;
            if (try_dunder_binop(a, b, "__eq__", r) && heap_.is_truthy(r)) return 0;
            return 1;
        }
    }
    throw PyError("TypeError", "ordering not supported between instances of '" + heap_.type_name(a) + "' and '" + heap_.type_name(b) + "'");
}

bool VM::op_in(Value item, Value container) {
    if (heap_.is<StringObj>(container) && heap_.is<StringObj>(item)) {
        return heap_.get<StringObj>(container).data.find(heap_.get<StringObj>(item).data) != std::string::npos;
    }
    if (heap_.is<ListObj>(container)) {
        for (Value v : heap_.get<ListObj>(container).items) if (heap_.values_equal(item, v)) return true;
        return false;
    }
    if (heap_.is<TupleObj>(container)) {
        for (Value v : heap_.get<TupleObj>(container).items) if (heap_.values_equal(item, v)) return true;
        return false;
    }
    if (heap_.is<DictObj>(container)) { Value d; return heap_.dict_get(heap_.get<DictObj>(container), item, d); }
    if (heap_.is<SetObj>(container)) return heap_.set_has(heap_.get<SetObj>(container), item);
    if (heap_.is<RangeObj>(container) && item.is_int()) {
        const auto& r = heap_.get<RangeObj>(container);
        int64_t x = item.as_int();
        if (r.step > 0) return x >= r.start && x < r.stop && ((x - r.start) % r.step == 0);
        if (r.step < 0) return x <= r.start && x > r.stop && ((r.start - x) % (-r.step) == 0);
        return false;
    }
    if (heap_.is<InstanceObj>(container)) {
        Value r;
        if (try_dunder_binop(container, item, "__contains__", r)) return heap_.is_truthy(r);
    }
    throw PyError("TypeError", "argument of type '" + heap_.type_name(container) + "' is not iterable");
}

Value VM::op_get_index(Value obj, Value idx) {
    if (heap_.is<SliceObj>(idx)) {
        const auto sl = heap_.get<SliceObj>(idx);
        return op_get_slice(obj, sl.start, sl.stop, sl.step);
    }
    if (heap_.is<ListObj>(obj)) {
        const auto& items = heap_.get<ListObj>(obj).items;
        return items[static_cast<size_t>(normalize_index(idx.as_int(), items.size()))];
    }
    if (heap_.is<TupleObj>(obj)) {
        const auto& items = heap_.get<TupleObj>(obj).items;
        return items[static_cast<size_t>(normalize_index(idx.as_int(), items.size()))];
    }
    if (heap_.is<StringObj>(obj)) {
        const auto& s = heap_.get<StringObj>(obj).data;
        return heap_.make_string(std::string(1, s[static_cast<size_t>(normalize_index(idx.as_int(), s.size()))]));
    }
    if (heap_.is<BytesObj>(obj)) {
        const auto& b = heap_.get<BytesObj>(obj).data;
        return Value::from_int(static_cast<unsigned char>(b[static_cast<size_t>(normalize_index(idx.as_int(), b.size()))]));
    }
    if (heap_.is<DictObj>(obj)) {
        Value out;
        if (!heap_.dict_get(heap_.get<DictObj>(obj), idx, out)) throw PyError("KeyError", heap_.to_string(idx, true));
        return out;
    }
    if (heap_.is<RangeObj>(obj)) {
        const auto& r = heap_.get<RangeObj>(obj);
        int64_t i = normalize_index(idx.as_int(), static_cast<size_t>(r.length()));
        return Value::from_int(r.start + i * r.step);
    }
    if (heap_.is<InstanceObj>(obj)) {
        Value r;
        if (try_dunder_binop(obj, idx, "__getitem__", r)) return r;
    }
    if (heap_.is<ClassObj>(obj) || heap_.is<BuiltinObj>(obj)) {
        // PEP 585 generic type subscripting like `list[int]`, `tuple[int, int]`, `dict[str, int]`
        return obj;
    }
    throw PyError("TypeError", "'" + heap_.type_name(obj) + "' object is not subscriptable");
}

void VM::op_set_index(Value obj, Value idx, Value val) {
    if (heap_.is<ListObj>(obj)) {
        auto& items = heap_.get<ListObj>(obj).items;
        items[static_cast<size_t>(normalize_index(idx.as_int(), items.size()))] = val;
        return;
    }
    if (heap_.is<DictObj>(obj)) { heap_.dict_set(heap_.get<DictObj>(obj), idx, val); return; }
    if (heap_.is<InstanceObj>(obj)) {
        bool found = false;
        Value m = find_class_member(heap_.get<InstanceObj>(obj).klass, "__setitem__", found);
        if (found) { call_value_sync(m, {obj, idx, val}); return; }
    }
    throw PyError("TypeError", "'" + heap_.type_name(obj) + "' object does not support item assignment");
}

void VM::op_del_index(Value obj, Value idx) {
    if (heap_.is<ListObj>(obj)) {
        auto& items = heap_.get<ListObj>(obj).items;
        items.erase(items.begin() + static_cast<ptrdiff_t>(normalize_index(idx.as_int(), items.size())));
        return;
    }
    if (heap_.is<DictObj>(obj)) {
        if (!heap_.dict_del(heap_.get<DictObj>(obj), idx)) throw PyError("KeyError", heap_.to_string(idx, true));
        return;
    }
    throw PyError("TypeError", "'" + heap_.type_name(obj) + "' object does not support item deletion");
}

Value VM::op_get_slice(Value obj, Value start_v, Value stop_v, Value step_v) {
    int64_t step = step_v.is_none() ? 1 : step_v.as_int();
    if (step == 0) throw PyError("ValueError", "slice step cannot be zero");
    auto compute_bounds = [&](size_t ulen, int64_t& start, int64_t& stop) {
        int64_t len = static_cast<int64_t>(ulen);
        start = start_v.is_none() ? (step > 0 ? 0 : len - 1) : clamp_slice_bound(start_v.as_int(), len, step);
        stop  = stop_v.is_none()  ? (step > 0 ? len : -1)   : clamp_slice_bound(stop_v.as_int(), len, step);
    };
    if (heap_.is<ListObj>(obj)) {
        const auto& src = heap_.get<ListObj>(obj).items;
        int64_t start, stop; compute_bounds(src.size(), start, stop);
        std::vector<Value> res;
        for (int64_t i = start; (step > 0 ? i < stop : i > stop); i += step) res.push_back(src[static_cast<size_t>(i)]);
        return heap_.alloc<ListObj>(ListObj{std::move(res)});
    }
    if (heap_.is<TupleObj>(obj)) {
        const auto& src = heap_.get<TupleObj>(obj).items;
        int64_t start, stop; compute_bounds(src.size(), start, stop);
        std::vector<Value> res;
        for (int64_t i = start; (step > 0 ? i < stop : i > stop); i += step) res.push_back(src[static_cast<size_t>(i)]);
        return heap_.alloc<TupleObj>(TupleObj{std::move(res)});
    }
    if (heap_.is<StringObj>(obj)) {
        const auto& src = heap_.get<StringObj>(obj).data;
        int64_t start, stop; compute_bounds(src.size(), start, stop);
        std::string res;
        for (int64_t i = start; (step > 0 ? i < stop : i > stop); i += step) res.push_back(src[static_cast<size_t>(i)]);
        return heap_.make_string(std::move(res));
    }
    if (heap_.is<BytesObj>(obj)) {
        const auto& src = heap_.get<BytesObj>(obj).data;
        int64_t start, stop; compute_bounds(src.size(), start, stop);
        std::string res;
        for (int64_t i = start; (step > 0 ? i < stop : i > stop); i += step) res.push_back(src[static_cast<size_t>(i)]);
        return heap_.make_bytes(std::move(res));
    }
    throw PyError("TypeError", "'" + heap_.type_name(obj) + "' object is not subscriptable");
}

bool VM::is_subclass(ObjRef sub, ObjRef target) {
    std::vector<ObjRef> work = {sub};
    std::vector<ObjRef> seen;
    while (!work.empty()) {
        ObjRef cur = work.back(); work.pop_back();
        if (cur == target) return true;
        if (std::find(seen.begin(), seen.end(), cur) != seen.end()) continue;
        seen.push_back(cur);
        for (ObjRef b : heap_.get<ClassObj>(cur).bases) work.push_back(b);
        // Virtual subclasses registered through ABC.register()
        const auto& tgt = heap_.get<ClassObj>(target);
        auto rit = tgt.class_attrs.find("_abc_registry");
        if (rit != tgt.class_attrs.end() && heap_.is<ListObj>(rit->second)) {
            for (Value r : heap_.get<ListObj>(rit->second).items) {
                if (heap_.is<ClassObj>(r) && r.as_obj() == cur) return true;
            }
        }
    }
    return false;
}

Value VM::type_of(Value v) {
    if (heap_.is<InstanceObj>(v)) return Value::from_obj(heap_.get<InstanceObj>(v).klass);
    if (heap_.is<ClassObj>(v)) {
        if (has_global("type")) return get_global("type");
    }
    std::string tn = heap_.type_name(v);
    if (tn == "NoneType") tn = "NoneType";
    if (has_global(tn)) {
        Value g = get_global(tn);
        if (heap_.is<BuiltinObj>(g) || heap_.is<ClassObj>(g)) return g;
    }
    // No first-class object for this type: synthesize a class object carrying the type name.
    ClassObj c;
    c.name = tn;
    return heap_.alloc<ClassObj>(std::move(c));
}

bool VM::has_dunder_slot(Value obj, const std::string& name) {
    if (name.size() < 5 || name.substr(0, 2) != "__") return false;
    const std::string tn = heap_.type_name(obj);
    auto in = [&](std::initializer_list<const char*> l) { for (const char* t : l) if (tn == t) return true; return false; };
    const bool seq = in({"list", "tuple", "str", "bytes", "range"});
    const bool coll = seq || in({"dict", "set"});
    if (name == "__getitem__" || name == "__reversed__") return seq || (name == "__getitem__" && tn == "dict");
    if (name == "__setitem__" || name == "__delitem__") return tn == "list" || tn == "dict";
    if (name == "__len__" || name == "__contains__" || name == "__iter__") return coll;
    if (name == "__hash__") return !in({"list", "dict", "set"});
    if (name == "__add__" || name == "__mul__") return seq || in({"int", "float", "bool", "complex"});
    if (name == "__eq__" || name == "__ne__" || name == "__repr__" || name == "__str__" || name == "__class__") return true;
    if (name == "__lt__" || name == "__le__" || name == "__gt__" || name == "__ge__") return seq || in({"int", "float", "bool", "set"});
    if (name == "__sub__" || name == "__truediv__" || name == "__floordiv__" || name == "__mod__" || name == "__pow__" ||
        name == "__neg__" || name == "__abs__" || name == "__index__" || name == "__int__" || name == "__float__")
        return in({"int", "float", "bool"});
    if (name == "__call__") return in({"function", "builtin_function_or_method", "method", "type"});
    return false;
}

Value VM::op_get_attr(Value obj, const std::string& name) {
    if (heap_.is<FFILibObj>(obj) || heap_.is<FFIFuncObj>(obj) || heap_.is<CDataObj>(obj)) {
        return ffi_get_attr(*this, obj, name);
    }
    if (heap_.is<SuperObj>(obj)) {
        const auto sup = heap_.get<SuperObj>(obj);
        const auto& cls = heap_.get<ClassObj>(sup.start_class);
        for (ObjRef b : cls.bases) {
            bool found = false;
            Value m = find_class_member(b, name, found);
            if (found) {
                if (heap_.is<FunctionObj>(m)) return heap_.alloc<BoundMethodObj>(BoundMethodObj{sup.instance, m});
                return m;
            }
        }
        if (name == "__new__") {
            return heap_.alloc<BuiltinObj>(BuiltinObj{"object.__new__", [](VM& vm, const auto& a) {
                Value cls = a.at(0);
                if (vm.heap().is<ClassObj>(cls)) return vm.heap().alloc<InstanceObj>(InstanceObj{cls.as_obj(), {}});
                return Value::none();
            }, nullptr});
        }
        throw PyError("AttributeError", "'super' object has no attribute '" + name + "'");
    }
    if (heap_.is<PropertyObj>(obj)) {
        if (name == "setter" || name == "getter" || name == "deleter") {
            return heap_.alloc<BuiltinObj>(BuiltinObj{"property." + name, [obj, name](VM& vm, const auto& a) {
                PropertyObj p = vm.heap().get<PropertyObj>(obj);
                if (name == "setter") p.fset = a.at(0);
                else if (name == "getter") p.fget = a.at(0);
                return vm.heap().alloc<PropertyObj>(std::move(p));
            }, nullptr});
        }
        if (name == "fget") return heap_.get<PropertyObj>(obj).fget;
        if (name == "fset") return heap_.get<PropertyObj>(obj).fset;
    }
    if (heap_.is<BuiltinObj>(obj)) {
        const std::string& bn = heap_.get<BuiltinObj>(obj).name;
        if (name == "__name__" || name == "__qualname__") {
            auto dot = bn.rfind('.');
            return heap_.make_string(dot == std::string::npos ? bn : bn.substr(dot + 1));
        }
        if (bn == "object" && name == "__new__") {
            return heap_.alloc<BuiltinObj>(BuiltinObj{"object.__new__", [](VM& vm, const auto& a) {
                Value cls = a.at(0);
                if (vm.heap().is<ClassObj>(cls)) return vm.heap().alloc<InstanceObj>(InstanceObj{cls.as_obj(), {}});
                return Value::none();
            }, nullptr});
        }
    }
    if (heap_.is<FunctionObj>(obj) && (name == "__name__" || name == "__qualname__")) {
        const std::string& fnm = heap_.get<FunctionObj>(obj).name;
        auto dot = fnm.rfind('.');
        return heap_.make_string(name == "__name__" && dot != std::string::npos ? fnm.substr(dot + 1) : fnm);
    }
    if (heap_.is<InstanceObj>(obj)) {
        const auto& inst = heap_.get<InstanceObj>(obj);
        auto it = inst.fields.find(name);
        if (it != inst.fields.end()) return it->second;
        if (name == "__class__") return Value::from_obj(inst.klass);
        if (name == "__dict__") {
            Value d = heap_.alloc<DictObj>();
            for (const auto& [k, v] : heap_.get<InstanceObj>(obj).fields) heap_.dict_set(heap_.get<DictObj>(d), heap_.make_string(k), v);
            return d;
        }
        bool found = false;
        Value member = find_class_member(inst.klass, name, found);
        if (found) {
            if (heap_.is<StaticMethodObj>(member)) return heap_.get<StaticMethodObj>(member).fn;
            if (heap_.is<ClassMethodObj>(member)) {
                return heap_.alloc<BoundMethodObj>(BoundMethodObj{Value::from_obj(inst.klass), heap_.get<ClassMethodObj>(member).fn});
            }
            if (heap_.is<PropertyObj>(member)) {
                return call_value_sync(heap_.get<PropertyObj>(member).fget, {obj});
            }
            if (heap_.is<FunctionObj>(member) || heap_.is<BuiltinObj>(member)) return heap_.alloc<BoundMethodObj>(BoundMethodObj{obj, member});
            return member;
        }
        throw PyError("AttributeError", "'" + heap_.type_name(obj) + "' object has no attribute '" + name + "'");
    }
    if (heap_.is<ClassObj>(obj)) {
        if (name == "__name__" || name == "__qualname__") return heap_.make_string(heap_.get<ClassObj>(obj).name);
        if (name == "__module__") return heap_.make_string("__main__");
        if (name == "__doc__") return Value::none();
        if (name == "__bases__" || name == "__mro__") {
            std::vector<Value> items;
            if (name == "__mro__") {
                std::vector<ObjRef> order;
                std::vector<ObjRef> work = {obj.as_obj()};
                while (!work.empty()) {
                    ObjRef cur = work.front(); work.erase(work.begin());
                    if (std::find(order.begin(), order.end(), cur) != order.end()) continue;
                    order.push_back(cur);
                    for (ObjRef b : heap_.get<ClassObj>(cur).bases) work.push_back(b);
                }
                for (ObjRef o : order) items.push_back(Value::from_obj(o));
            } else {
                for (ObjRef b : heap_.get<ClassObj>(obj).bases) items.push_back(Value::from_obj(b));
            }
            return heap_.alloc<TupleObj>(TupleObj{std::move(items)});
        }
        if (name == "__dict__") {
            Value d = heap_.alloc<DictObj>();
            const auto& co = heap_.get<ClassObj>(obj);
            std::vector<std::pair<std::string, Value>> kv(co.class_attrs.begin(), co.class_attrs.end());
            kv.insert(kv.end(), co.methods.begin(), co.methods.end());
            for (const auto& [k, v] : kv) heap_.dict_set(heap_.get<DictObj>(d), heap_.make_string(k), v);
            return d;
        }
        if (name == "register") {
            ObjRef self = obj.as_obj();
            return heap_.alloc<BuiltinObj>(BuiltinObj{"register", [self](VM& vm, const auto& a) {
                auto& attrs = vm.heap().get<ClassObj>(self).class_attrs;
                auto rit = attrs.find("_abc_registry");
                if (rit == attrs.end()) rit = attrs.emplace("_abc_registry", vm.heap().alloc<ListObj>()).first;
                vm.heap().get<ListObj>(rit->second).items.push_back(a.at(0));
                return a.at(0);
            }, nullptr});
        }
        bool found = false;
        Value member = find_class_member(obj.as_obj(), name, found);
        if (found) {
            if (heap_.is<StaticMethodObj>(member)) return heap_.get<StaticMethodObj>(member).fn;
            if (heap_.is<ClassMethodObj>(member)) {
                return heap_.alloc<BoundMethodObj>(BoundMethodObj{obj, heap_.get<ClassMethodObj>(member).fn});
            }
            return member;
        }
        if (name == "__new__") {
            return heap_.alloc<BuiltinObj>(BuiltinObj{"object.__new__", [](VM& vm, const auto& a) {
                Value cls = a.at(0);
                if (vm.heap().is<ClassObj>(cls)) return vm.heap().alloc<InstanceObj>(InstanceObj{cls.as_obj(), {}});
                return Value::none();
            }, nullptr});
        }
        if (name == "__new__") {
            return heap_.alloc<BuiltinObj>(BuiltinObj{"object.__new__", [](VM& vm, const auto& a) {
                Value cls = a.at(0);
                if (vm.heap().is<ClassObj>(cls)) return vm.heap().alloc<InstanceObj>(InstanceObj{cls.as_obj(), {}});
                return Value::none();
            }, nullptr});
        }
        throw PyError("AttributeError", "class has no attribute '" + name + "'");
    }
    if (heap_.is<ComplexObj>(obj)) {
        const auto& c = heap_.get<ComplexObj>(obj);
        if (name == "real") return Value::from_float(c.real);
        if (name == "imag") return Value::from_float(c.imag);
        if (name == "conjugate") {
            return heap_.alloc<BuiltinObj>(BuiltinObj{"complex.conjugate", [obj](VM& vm, const auto&) {
                const auto& co = vm.heap().get<ComplexObj>(obj);
                return vm.heap().alloc<ComplexObj>(ComplexObj{co.real, -co.imag});
            }, nullptr});
        }
    }
    if (heap_.is<ModuleObj>(obj)) {
        const auto& mod = heap_.get<ModuleObj>(obj);
        auto it = mod.attrs.find(name);
        if (it != mod.attrs.end()) return it->second;
        throw PyError("AttributeError", "module '" + mod.name + "' has no attribute '" + name + "'");
    }
    // Set methods
    if (heap_.is<SetObj>(obj)) {
        auto make_m = [&](NativeFn f) { return heap_.alloc<BuiltinObj>(BuiltinObj{"set." + name, std::move(f), nullptr}); };
        if (name == "add") return make_m([obj](VM& vm, const auto& a) { vm.heap().set_add(vm.heap().get<SetObj>(obj), a.at(0)); return Value::none(); });
        if (name == "remove") return make_m([obj](VM& vm, const auto& a) {
            if (!vm.heap().set_remove(vm.heap().get<SetObj>(obj), a.at(0))) throw PyError("KeyError", vm.heap().to_string(a[0], true));
            return Value::none();
        });
        if (name == "discard") return make_m([obj](VM& vm, const auto& a) { vm.heap().set_remove(vm.heap().get<SetObj>(obj), a.at(0)); return Value::none(); });
        if (name == "union") return make_m([obj](VM& vm, const auto& a) {
            Value r = vm.heap().alloc<SetObj>(vm.heap().get<SetObj>(obj));
            for (Value item : vm.to_vector(a.at(0))) vm.heap().set_add(vm.heap().get<SetObj>(r), item);
            return r;
        });
        if (name == "intersection") return make_m([obj](VM& vm, const auto& a) {
            Value r = vm.heap().alloc<SetObj>();
            for (Value item : vm.to_vector(a.at(0))) {
                if (vm.heap().set_has(vm.heap().get<SetObj>(obj), item)) vm.heap().set_add(vm.heap().get<SetObj>(r), item);
            }
            return r;
        });
        if (name == "difference") return make_m([obj](VM& vm, const auto& a) {
            Value other = vm.heap().alloc<SetObj>();
            for (Value item : vm.to_vector(a.at(0))) vm.heap().set_add(vm.heap().get<SetObj>(other), item);
            Value r = vm.heap().alloc<SetObj>();
            for (const auto& e : vm.heap().get<SetObj>(obj).entries) {
                if (e.occupied && !vm.heap().set_has(vm.heap().get<SetObj>(other), e.key)) vm.heap().set_add(vm.heap().get<SetObj>(r), e.key);
            }
            return r;
        });
    }
    // List methods
    if (heap_.is<ListObj>(obj)) {
        auto make_m = [&](NativeFn f) { return heap_.alloc<BuiltinObj>(BuiltinObj{"list." + name, std::move(f), nullptr}); };
        if (name == "append") return make_m([obj](VM& vm, const auto& a) { vm.heap().get<ListObj>(obj).items.push_back(a.at(0)); return Value::none(); });
        if (name == "pop") return make_m([obj](VM& vm, const auto& a) {
            auto& items = vm.heap().get<ListObj>(obj).items;
            if (items.empty()) throw PyError("IndexError", "pop from empty list");
            if (a.empty()) { Value v = items.back(); items.pop_back(); return v; }
            int64_t i = normalize_index(a[0].as_int(), items.size());
            Value v = items[static_cast<size_t>(i)];
            items.erase(items.begin() + static_cast<ptrdiff_t>(i));
            return v;
        });
        if (name == "extend") return make_m([obj](VM& vm, const auto& a) {
            auto extra = vm.to_vector(a.at(0));
            auto& items = vm.heap().get<ListObj>(obj).items;
            items.insert(items.end(), extra.begin(), extra.end());
            return Value::none();
        });
        if (name == "clear") return make_m([obj](VM& vm, const auto&) { vm.heap().get<ListObj>(obj).items.clear(); return Value::none(); });
        if (name == "copy") return make_m([obj](VM& vm, const auto&) { auto items = vm.heap().get<ListObj>(obj).items; return vm.heap().alloc<ListObj>(ListObj{std::move(items)}); });
        if (name == "reverse") return make_m([obj](VM& vm, const auto&) { auto& items = vm.heap().get<ListObj>(obj).items; std::reverse(items.begin(), items.end()); return Value::none(); });
        if (name == "sort") return make_m([obj](VM& vm, const auto&) {
            auto& items = vm.heap().get<ListObj>(obj).items;
            std::stable_sort(items.begin(), items.end(), [&](Value x, Value y) { return vm.compare_order(x, y) < 0; });
            return Value::none();
        });
        if (name == "insert") return make_m([obj](VM& vm, const auto& a) {
            auto& items = vm.heap().get<ListObj>(obj).items;
            int64_t idx = a.at(0).as_int();
            if (idx < 0) idx = std::max<int64_t>(0, static_cast<int64_t>(items.size()) + idx);
            if (idx > static_cast<int64_t>(items.size())) idx = static_cast<int64_t>(items.size());
            items.insert(items.begin() + static_cast<ptrdiff_t>(idx), a.at(1));
            return Value::none();
        });
        if (name == "count") return make_m([obj](VM& vm, const auto& a) {
            int64_t c = 0;
            for (Value v : vm.heap().get<ListObj>(obj).items) if (vm.heap().values_equal(v, a.at(0))) ++c;
            return Value::from_int(c);
        });
        if (name == "index") return make_m([obj](VM& vm, const auto& a) {
            const auto& items = vm.heap().get<ListObj>(obj).items;
            for (size_t i = 0; i < items.size(); ++i) if (vm.heap().values_equal(items[i], a.at(0))) return Value::from_int(static_cast<int64_t>(i));
            throw PyError("ValueError", "value is not in list");
        });
    }
    // String methods
    if (heap_.is<StringObj>(obj)) {
        auto make_m = [&](NativeFn f) { return heap_.alloc<BuiltinObj>(BuiltinObj{"str." + name, std::move(f), nullptr}); };
        if (name == "upper") return make_m([obj](VM& vm, const auto&) {
            std::string s = vm.heap().get<StringObj>(obj).data;
            for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return vm.heap().make_string(std::move(s));
        });
        if (name == "lower") return make_m([obj](VM& vm, const auto&) {
            std::string s = vm.heap().get<StringObj>(obj).data;
            for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return vm.heap().make_string(std::move(s));
        });
        if (name == "strip") return make_m([obj](VM& vm, const auto& a) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            size_t b = 0, e = s.size();
            if (a.empty() || a[0].is_none()) {
                while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
                while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
            } else {
                const auto& chs = vm.heap().get<StringObj>(a[0]).data;
                while (b < e && chs.find(s[b]) != std::string::npos) ++b;
                while (e > b && chs.find(s[e - 1]) != std::string::npos) --e;
            }
            return vm.heap().make_string(s.substr(b, e - b));
        });
        if (name == "lstrip") return make_m([obj](VM& vm, const auto& a) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            size_t b = 0, e = s.size();
            if (a.empty() || a[0].is_none()) {
                while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
            } else {
                const auto& chs = vm.heap().get<StringObj>(a[0]).data;
                while (b < e && chs.find(s[b]) != std::string::npos) ++b;
            }
            return vm.heap().make_string(s.substr(b));
        });
        if (name == "rstrip") return make_m([obj](VM& vm, const auto& a) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            size_t e = s.size();
            if (a.empty() || a[0].is_none()) {
                while (e > 0 && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
            } else {
                const auto& chs = vm.heap().get<StringObj>(a[0]).data;
                while (e > 0 && chs.find(s[e - 1]) != std::string::npos) --e;
            }
            return vm.heap().make_string(s.substr(0, e));
        });
        if (name == "encode") return make_m([obj](VM& vm, const auto&) {
            return vm.heap().make_bytes(vm.heap().get<StringObj>(obj).data);
        });
        if (name == "split") return make_m([obj](VM& vm, const auto& a) {
            const std::string& s = vm.heap().get<StringObj>(obj).data;
            int64_t maxsplit = (a.size() >= 2 && a[1].is_int()) ? a[1].as_int() : -1;
            std::vector<Value> parts;
            if (a.empty() || a[0].is_none()) {
                size_t i = 0;
                int64_t splits = 0;
                while (i < s.size()) {
                    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
                    if (i >= s.size()) break;
                    if (maxsplit >= 0 && splits >= maxsplit) {
                        parts.push_back(vm.heap().make_string(s.substr(i)));
                        break;
                    }
                    size_t start = i;
                    while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
                    parts.push_back(vm.heap().make_string(s.substr(start, i - start)));
                    ++splits;
                }
            } else {
                const std::string& sep = vm.heap().get<StringObj>(a[0]).data;
                size_t start = 0;
                int64_t splits = 0;
                while (true) {
                    if (maxsplit >= 0 && splits >= maxsplit) {
                        parts.push_back(vm.heap().make_string(s.substr(start)));
                        break;
                    }
                    size_t pos = s.find(sep, start);
                    if (pos == std::string::npos) { parts.push_back(vm.heap().make_string(s.substr(start))); break; }
                    parts.push_back(vm.heap().make_string(s.substr(start, pos - start)));
                    start = pos + sep.size();
                    ++splits;
                }
            }
            return vm.heap().alloc<ListObj>(ListObj{std::move(parts)});
        });
        if (name == "join") return make_m([obj](VM& vm, const auto& a) {
            const std::string sep = vm.heap().get<StringObj>(obj).data;
            auto items = vm.to_vector(a.at(0));
            std::string out;
            for (size_t i = 0; i < items.size(); ++i) {
                if (i > 0) out += sep;
                out += vm.heap().get<StringObj>(items[i]).data;
            }
            return vm.heap().make_string(std::move(out));
        });
        if (name == "replace") return make_m([obj](VM& vm, const auto& a) {
            std::string s = vm.heap().get<StringObj>(obj).data;
            const std::string& from = vm.heap().get<StringObj>(a.at(0)).data;
            const std::string& to = vm.heap().get<StringObj>(a.at(1)).data;
            if (from.empty()) return vm.heap().make_string(std::move(s));
            std::string out; size_t pos = 0;
            while (true) {
                size_t found = s.find(from, pos);
                if (found == std::string::npos) { out.append(s, pos); break; }
                out.append(s, pos, found - pos); out.append(to); pos = found + from.size();
            }
            return vm.heap().make_string(std::move(out));
        });
        if (name == "startswith") return make_m([obj](VM& vm, const auto& a) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            const auto& p = vm.heap().get<StringObj>(a.at(0)).data;
            return Value::from_bool(s.size() >= p.size() && s.compare(0, p.size(), p) == 0);
        });
        if (name == "endswith") return make_m([obj](VM& vm, const auto& a) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            const auto& p = vm.heap().get<StringObj>(a.at(0)).data;
            return Value::from_bool(s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0);
        });
        if (name == "find") return make_m([obj](VM& vm, const auto& a) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            const auto& p = vm.heap().get<StringObj>(a.at(0)).data;
            size_t pos = s.find(p);
            return Value::from_int(pos == std::string::npos ? -1 : static_cast<int64_t>(pos));
        });
        if (name == "isascii") return make_m([obj](VM& vm, const auto&) {
            for (unsigned char c : vm.heap().get<StringObj>(obj).data) if (c >= 128) return Value::from_bool(false);
            return Value::from_bool(true);
        });
        if (name == "isdigit") return make_m([obj](VM& vm, const auto&) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            if (s.empty()) return Value::from_bool(false);
            for (unsigned char c : s) if (!std::isdigit(c)) return Value::from_bool(false);
            return Value::from_bool(true);
        });
        if (name == "isalpha") return make_m([obj](VM& vm, const auto&) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            if (s.empty()) return Value::from_bool(false);
            for (unsigned char c : s) if (!std::isalpha(c)) return Value::from_bool(false);
            return Value::from_bool(true);
        });
        if (name == "isalnum") return make_m([obj](VM& vm, const auto&) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            if (s.empty()) return Value::from_bool(false);
            for (unsigned char c : s) if (!std::isalnum(c)) return Value::from_bool(false);
            return Value::from_bool(true);
        });
        if (name == "isspace") return make_m([obj](VM& vm, const auto&) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            if (s.empty()) return Value::from_bool(false);
            for (unsigned char c : s) if (!std::isspace(c)) return Value::from_bool(false);
            return Value::from_bool(true);
        });
        if (name == "isupper") return make_m([obj](VM& vm, const auto&) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            bool has_cased = false;
            for (unsigned char c : s) {
                if (std::islower(c)) return Value::from_bool(false);
                if (std::isupper(c)) has_cased = true;
            }
            return Value::from_bool(has_cased);
        });
        if (name == "islower") return make_m([obj](VM& vm, const auto&) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            bool has_cased = false;
            for (unsigned char c : s) {
                if (std::isupper(c)) return Value::from_bool(false);
                if (std::islower(c)) has_cased = true;
            }
            return Value::from_bool(has_cased);
        });
        if (name == "rfind") return make_m([obj](VM& vm, const auto& a) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            const auto& p = vm.heap().get<StringObj>(a.at(0)).data;
            size_t pos = s.rfind(p);
            return Value::from_int(pos == std::string::npos ? -1 : static_cast<int64_t>(pos));
        });
        if (name == "count") return make_m([obj](VM& vm, const auto& a) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            const auto& sub = vm.heap().get<StringObj>(a.at(0)).data;
            if (sub.empty()) return Value::from_int(static_cast<int64_t>(s.size() + 1));
            int64_t cnt = 0; size_t pos = 0;
            while ((pos = s.find(sub, pos)) != std::string::npos) { ++cnt; pos += sub.size(); }
            return Value::from_int(cnt);
        });
        if (name == "removeprefix") return make_m([obj](VM& vm, const auto& a) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            const auto& p = vm.heap().get<StringObj>(a.at(0)).data;
            if (s.size() >= p.size() && s.compare(0, p.size(), p) == 0) return vm.heap().make_string(s.substr(p.size()));
            return obj;
        });
        if (name == "removesuffix") return make_m([obj](VM& vm, const auto& a) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            const auto& p = vm.heap().get<StringObj>(a.at(0)).data;
            if (!p.empty() && s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0)
                return vm.heap().make_string(s.substr(0, s.size() - p.size()));
            return obj;
        });
        if (name == "splitlines") return make_m([obj](VM& vm, const auto&) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            std::vector<Value> lines;
            size_t start = 0;
            for (size_t i = 0; i < s.size(); ++i) {
                if (s[i] == '\n' || s[i] == '\r') {
                    lines.push_back(vm.heap().make_string(s.substr(start, i - start)));
                    if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n') ++i;
                    start = i + 1;
                }
            }
            if (start < s.size()) lines.push_back(vm.heap().make_string(s.substr(start)));
            return vm.heap().alloc<ListObj>(ListObj{std::move(lines)});
        });
        if (name == "partition") return make_m([obj](VM& vm, const auto& a) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            const auto& sep = vm.heap().get<StringObj>(a.at(0)).data;
            size_t pos = s.find(sep);
            if (pos == std::string::npos) {
                return vm.heap().alloc<TupleObj>(TupleObj{{obj, vm.heap().make_string(""), vm.heap().make_string("")}});
            }
            return vm.heap().alloc<TupleObj>(TupleObj{{
                vm.heap().make_string(s.substr(0, pos)),
                vm.heap().make_string(sep),
                vm.heap().make_string(s.substr(pos + sep.size()))
            }});
        });
        if (name == "zfill") return make_m([obj](VM& vm, const auto& a) {
            const auto& s = vm.heap().get<StringObj>(obj).data;
            int64_t w = a.at(0).as_int();
            if (w <= static_cast<int64_t>(s.size())) return obj;
            size_t pad = static_cast<size_t>(w) - s.size();
            if (!s.empty() && (s[0] == '+' || s[0] == '-')) {
                return vm.heap().make_string(std::string(1, s[0]) + std::string(pad, '0') + s.substr(1));
            }
            return vm.heap().make_string(std::string(pad, '0') + s);
        });
    }
    // Bytes methods
    if (heap_.is<BytesObj>(obj)) {
        auto make_m = [&](NativeFn f) { return heap_.alloc<BuiltinObj>(BuiltinObj{"bytes." + name, std::move(f), nullptr}); };
        if (name == "decode") return make_m([obj](VM& vm, const auto&) {
            return vm.heap().make_string(vm.heap().get<BytesObj>(obj).data);
        });
        if (name == "hex") return make_m([obj](VM& vm, const auto&) {
            static constexpr char kHex[] = "0123456789abcdef";
            const auto& b = vm.heap().get<BytesObj>(obj).data;
            std::string out;
            out.reserve(b.size() * 2);
            for (unsigned char c : b) {
                out.push_back(kHex[(c >> 4) & 0xF]);
                out.push_back(kHex[c & 0xF]);
            }
            return vm.heap().make_string(std::move(out));
        });
    }
    // Dict methods
    if (heap_.is<DictObj>(obj)) {
        auto make_m = [&](NativeFn f) { return heap_.alloc<BuiltinObj>(BuiltinObj{"dict." + name, std::move(f), nullptr}); };
        if (name == "get") return make_m([obj](VM& vm, const auto& a) {
            Value out;
            if (vm.heap().dict_get(vm.heap().get<DictObj>(obj), a.at(0), out)) return out;
            return a.size() >= 2 ? a[1] : Value::none();
        });
        if (name == "setdefault") return make_m([obj](VM& vm, const auto& a) {
            Value out;
            if (vm.heap().dict_get(vm.heap().get<DictObj>(obj), a.at(0), out)) return out;
            Value def = a.size() >= 2 ? a[1] : Value::none();
            vm.heap().dict_set(vm.heap().get<DictObj>(obj), a[0], def);
            return def;
        });
        if (name == "keys") return make_m([obj](VM& vm, const auto&) {
            std::vector<Value> ks;
            for (const auto& e : vm.heap().get<DictObj>(obj).entries) if (e.occupied) ks.push_back(e.key);
            return vm.heap().alloc<ListObj>(ListObj{std::move(ks)});
        });
        if (name == "values") return make_m([obj](VM& vm, const auto&) {
            std::vector<Value> vs;
            for (const auto& e : vm.heap().get<DictObj>(obj).entries) if (e.occupied) vs.push_back(e.value);
            return vm.heap().alloc<ListObj>(ListObj{std::move(vs)});
        });
        if (name == "items") return make_m([obj](VM& vm, const auto&) {
            auto entries = vm.heap().get<DictObj>(obj).entries;
            std::vector<Value> res;
            for (const auto& e : entries) if (e.occupied) res.push_back(vm.heap().alloc<TupleObj>(TupleObj{{e.key, e.value}}));
            return vm.heap().alloc<ListObj>(ListObj{std::move(res)});
        });
        if (name == "pop") return make_m([obj](VM& vm, const auto& a) {
            Value out;
            if (vm.heap().dict_get(vm.heap().get<DictObj>(obj), a.at(0), out)) {
                vm.heap().dict_del(vm.heap().get<DictObj>(obj), a[0]); return out;
            }
            if (a.size() >= 2) return a[1];
            throw PyError("KeyError", vm.heap().to_string(a.at(0), true));
        });
        if (name == "update") return make_m([obj](VM& vm, const auto& a) {
            auto entries = vm.heap().get<DictObj>(a.at(0)).entries;
            for (const auto& e : entries) if (e.occupied) vm.heap().dict_set(vm.heap().get<DictObj>(obj), e.key, e.value);
            return Value::none();
        });
        if (name == "clear") return make_m([obj](VM& vm, const auto&) {
            auto& d = vm.heap().get<DictObj>(obj);
            d.entries.clear(); d.buckets.clear(); d.live_count = 0;
            return Value::none();
        });
    }

    throw PyError("AttributeError", "'" + heap_.type_name(obj) + "' object has no attribute '" + name + "'");
}

void VM::op_set_attr(Value obj, const std::string& name, Value val) {
    if (heap_.is<FFIFuncObj>(obj) || heap_.is<CDataObj>(obj)) {
        ffi_set_attr(*this, obj, name, val);
        return;
    }
    if (heap_.is<InstanceObj>(obj)) {
        bool found = false;
        Value prop = find_class_member(heap_.get<InstanceObj>(obj).klass, name, found);
        if (found && heap_.is<PropertyObj>(prop) && !heap_.get<PropertyObj>(prop).fset.is_none()) {
            call_value_sync(heap_.get<PropertyObj>(prop).fset, {obj, val});
            return;
        }
        heap_.get<InstanceObj>(obj).fields[name] = val;
        return;
    }
    if (heap_.is<ClassObj>(obj)) {
        if (name == "__name__" && heap_.is<StringObj>(val)) {
            heap_.get<ClassObj>(obj).name = heap_.get<StringObj>(val).data;
        }
        heap_.get<ClassObj>(obj).class_attrs[name] = val;
        return;
    }
    if (heap_.is<FunctionObj>(obj)) {
        if (name == "__name__" && heap_.is<StringObj>(val)) {
            heap_.get<FunctionObj>(obj).name = heap_.get<StringObj>(val).data;
        }
        return;
    }
    if (heap_.is<ModuleObj>(obj)) { heap_.get<ModuleObj>(obj).attrs[name] = val; return; }
    throw PyError("AttributeError", "'" + heap_.type_name(obj) + "' object attribute '" + name + "' is read-only");
}

void VM::prepare_call(Value callee, const std::vector<Value>& args,
                      const std::vector<std::pair<std::string, Value>>& kwargs,
                      bool& pushed_frame, Value& immediate_result) {
    pushed_frame = false;

    if (heap_.is<FFIFuncObj>(callee)) {
        const auto fn_copy = heap_.get<FFIFuncObj>(callee);
        immediate_result = ffi_invoke(*this, fn_copy, args);
        return;
    }

    if (heap_.is<BuiltinObj>(callee)) {
        const auto& b = heap_.get<BuiltinObj>(callee);
        if (b.name == "print" && !kwargs.empty()) {
            std::string sep = " ", end = "\n";
            for (const auto& [k, v] : kwargs) {
                if (k == "sep") sep = to_string_dunder(v, false);
                else if (k == "end") end = to_string_dunder(v, false);
            }
            for (size_t i = 0; i < args.size(); ++i) {
                if (i > 0) std::cout << sep;
                std::cout << to_string_dunder(args[i], false);
            }
            std::cout << end;
            immediate_result = Value::none();
            return;
        }
        if (b.name == "sorted" && !kwargs.empty()) {
            bool rev = false;
            Value key_fn = Value::none();
            for (const auto& [k, v] : kwargs) {
                if (k == "reverse") rev = heap_.is_truthy(v);
                else if (k == "key") key_fn = v;
            }
            auto items = to_vector(args.at(0));
            if (key_fn.is_none()) {
                std::stable_sort(items.begin(), items.end(), [&](Value x, Value y) {
                    int c = compare_order(x, y); return rev ? (c > 0) : (c < 0);
                });
            } else {
                std::vector<std::pair<Value, Value>> keyed;
                keyed.reserve(items.size());
                for (Value it : items) keyed.emplace_back(call_value_sync(key_fn, {it}), it);
                std::stable_sort(keyed.begin(), keyed.end(), [&](const auto& x, const auto& y) {
                    int c = compare_order(x.first, y.first); return rev ? (c > 0) : (c < 0);
                });
                for (size_t i = 0; i < items.size(); ++i) items[i] = keyed[i].second;
            }
            immediate_result = heap_.alloc<ListObj>(ListObj{std::move(items)});
            return;
        }
        if (b.kw_fn) {
            auto fn_copy = b.kw_fn;
            immediate_result = fn_copy(*this, args, kwargs);
            return;
        }
        auto fn_copy = b.fn;
        immediate_result = fn_copy(*this, args);
        return;
    }

    if (heap_.is<BoundMethodObj>(callee)) {
        const auto bm = heap_.get<BoundMethodObj>(callee);
        std::vector<Value> bound_args;
        bound_args.reserve(args.size() + 1);
        bound_args.push_back(bm.receiver);
        bound_args.insert(bound_args.end(), args.begin(), args.end());
        prepare_call(bm.method, bound_args, kwargs, pushed_frame, immediate_result);
        return;
    }

    if (heap_.is<InstanceObj>(callee)) {
        bool found = false;
        Value call_m = find_class_member(heap_.get<InstanceObj>(callee).klass, "__call__", found);
        if (found) {
            std::vector<Value> cargs;
            cargs.reserve(args.size() + 1);
            cargs.push_back(callee);
            cargs.insert(cargs.end(), args.begin(), args.end());
            prepare_call(call_m, cargs, kwargs, pushed_frame, immediate_result);
            return;
        }
    }

    if (heap_.is<ClassObj>(callee)) {
        ObjRef cls_ref = callee.as_obj();
        bool has_new = false;
        Value new_fn = find_class_member(cls_ref, "__new__", has_new);
        Value inst = Value::none();
        if (has_new) {
            if (heap_.is<StaticMethodObj>(new_fn)) new_fn = heap_.get<StaticMethodObj>(new_fn).fn;
            else if (heap_.is<ClassMethodObj>(new_fn)) new_fn = heap_.get<ClassMethodObj>(new_fn).fn;
            std::vector<Value> new_args;
            new_args.reserve(args.size() + 1);
            new_args.push_back(callee);
            new_args.insert(new_args.end(), args.begin(), args.end());
            inst = call_value_sync(new_fn, new_args, kwargs);
            if (!heap_.is<InstanceObj>(inst) || !is_subclass(heap_.get<InstanceObj>(inst).klass, cls_ref)) {
                immediate_result = inst;
                return;
            }
        } else {
            inst = heap_.alloc<InstanceObj>(InstanceObj{cls_ref, {}});
        }
        bool found = false;
        Value init_fn = find_class_member(cls_ref, "__init__", found);
        if (!found) { immediate_result = inst; return; }
        std::vector<Value> init_args;
        init_args.reserve(args.size() + 1);
        init_args.push_back(inst);
        init_args.insert(init_args.end(), args.begin(), args.end());
        prepare_call(init_fn, init_args, kwargs, pushed_frame, immediate_result);
        if (pushed_frame) {
            frames_.back().is_init_call = true;
            frames_.back().init_receiver = inst;
        } else {
            immediate_result = inst;
        }
        return;
    }

    if (heap_.is<FunctionObj>(callee)) {
        const auto fn = heap_.get<FunctionObj>(callee);
        std::vector<Value> locals(fn.local_count, Value::none());

        size_t reg_count = fn.params.size();
        size_t req_count = reg_count - fn.defaults.size();

        for (size_t i = 0; i < std::min(args.size(), reg_count); ++i) locals[i] = args[i];
        for (size_t i = args.size(); i < reg_count; ++i) {
            if (i >= req_count) locals[i] = fn.defaults[i - req_count];
        }

        if (fn.has_varargs && fn.varargs_slot >= 0) {
            std::vector<Value> extra;
            if (args.size() > reg_count) extra.assign(args.begin() + static_cast<ptrdiff_t>(reg_count), args.end());
            locals[static_cast<size_t>(fn.varargs_slot)] = heap_.alloc<TupleObj>(TupleObj{std::move(extra)});
        }

        Value kw_dict = Value::none();
        if (fn.has_varkwargs && fn.varkwargs_slot >= 0) {
            kw_dict = heap_.alloc<DictObj>();
            locals[static_cast<size_t>(fn.varkwargs_slot)] = kw_dict;
        }

        for (const auto& [k, v] : kwargs) {
            bool matched = false;
            for (size_t i = 0; i < reg_count; ++i) {
                if (fn.params[i] == k) { locals[i] = v; matched = true; break; }
            }
            if (!matched) {
                if (!kw_dict.is_none()) heap_.dict_set(heap_.get<DictObj>(kw_dict), heap_.make_string(k), v);
                else throw PyError("TypeError", fn.name + "() got an unexpected keyword argument '" + k + "'");
            }
        }

        if (fn.is_generator || fn.is_async) {
            GeneratorObj gen;
            gen.chunk = fn.chunk;
            gen.ip = 0;
            gen.locals = std::move(locals);
            gen.cells = fn.cells;
            gen.module_ref = fn.module_ref;
            gen.finished = false;
            gen.is_coroutine = fn.is_async;
            immediate_result = heap_.alloc<GeneratorObj>(std::move(gen));
            return;
        }

        if (frames_.size() >= MAX_FRAMES) throw PyError("RecursionError", "maximum recursion depth exceeded");
        size_t base = stack_.size();
        if (base + fn.local_count + 64 >= MAX_STACK) throw PyError("MemoryError", "VM value stack overflow");
        stack_.insert(stack_.end(), locals.begin(), locals.end());
        frames_.push_back(CallFrame{fn.chunk, 0, base, false, Value::none(), fn.cells, fn.module_ref, ObjRef{}});
        pushed_frame = true;
        return;
    }

    throw PyError("TypeError", "'" + heap_.type_name(callee) + "' object is not callable");
}

Value VM::resume_generator(Value gen_val, Value send_val, bool& yielded) {
    yielded = false;
    auto& gen = heap_.get<GeneratorObj>(gen_val);
    if (gen.finished) return gen.return_value;

    size_t target_depth = frames_.size();
    size_t base = stack_.size();
    stack_.insert(stack_.end(), gen.locals.begin(), gen.locals.end());
    stack_.insert(stack_.end(), gen.eval_stack.begin(), gen.eval_stack.end());
    if (gen.ip > 0) stack_.push_back(send_val); // result of previous YIELD expression

    frames_.push_back(CallFrame{gen.chunk, gen.ip, base, false, Value::none(), gen.cells, gen.module_ref, gen_val.as_obj()});
    return run(target_depth, &yielded);
}

bool VM::handle_exception(const PyError& err, size_t min_frame_depth) {
    while (!handlers_.empty() && handlers_.back().frame_depth > min_frame_depth) {
        TryHandler h = handlers_.back();
        handlers_.pop_back();
        while (frames_.size() > h.frame_depth) {
            stack_.resize(frames_.back().base_slot);
            frames_.pop_back();
        }
        stack_.resize(h.stack_depth);
        active_exc_type_ = err.type_name;
        active_exc_msg_ = err.what();
        stack_.push_back(heap_.make_string(err.what()));
        stack_.push_back(heap_.make_string(err.type_name));
        frames_.back().ip = h.handler_ip;
        return true;
    }
    while (frames_.size() > min_frame_depth) {
        stack_.resize(frames_.back().base_slot);
        frames_.pop_back();
    }
    return false;
}

Value VM::call_value_sync(Value callee, const std::vector<Value>& args,
                          const std::vector<std::pair<std::string, Value>>& kwargs) {
    size_t target_depth = frames_.size();
    bool pushed = false;
    Value res = Value::none();
    prepare_call(callee, args, kwargs, pushed, res);
    if (!pushed) return res;
    return run(target_depth);
}

Value VM::execute(std::shared_ptr<Chunk> module_chunk, ObjRef module_ref) {
    size_t target_depth = frames_.size();
    size_t base = stack_.size();
    stack_.resize(base + module_chunk->local_count, Value::none());
    frames_.push_back(CallFrame{std::move(module_chunk), 0, base, false, Value::none(), {}, module_ref, ObjRef{}});
    return run(target_depth);
}

Value VM::load_global_for_frame(const CallFrame& frame, uint16_t name_idx) {
    const std::string& name = frame.chunk->names[name_idx];
    if (frame.module_ref.generation != 0) {
        const auto& attrs = heap_.get<ModuleObj>(frame.module_ref).attrs;
        auto it = attrs.find(name);
        if (it != attrs.end()) return it->second;
    }
    auto& cache = frame.chunk->global_cache;
    if (cache.size() != frame.chunk->names.size()) cache.assign(frame.chunk->names.size(), -1);
    int32_t gid = cache[name_idx];
    if (gid < 0) {
        gid = static_cast<int32_t>(intern_global_id(name));
        cache[name_idx] = gid;
    }
    if (!global_present_[static_cast<size_t>(gid)]) {
        throw PyError("NameError", "name '" + name + "' is not defined");
    }
    return global_values_[static_cast<size_t>(gid)];
}

void VM::store_global_for_frame(const CallFrame& frame, uint16_t name_idx, Value v) {
    if (frame.module_ref.generation != 0) {
        heap_.get<ModuleObj>(frame.module_ref).attrs[frame.chunk->names[name_idx]] = v;
        return;
    }
    auto& cache = frame.chunk->global_cache;
    if (cache.size() != frame.chunk->names.size()) cache.assign(frame.chunk->names.size(), -1);
    int32_t gid = cache[name_idx];
    if (gid < 0) {
        gid = static_cast<int32_t>(intern_global_id(frame.chunk->names[name_idx]));
        cache[name_idx] = gid;
    }
    global_values_[static_cast<size_t>(gid)] = v;
    global_present_[static_cast<size_t>(gid)] = 1;
}

void VM::del_global_for_frame(const CallFrame& frame, uint16_t name_idx) {
    const std::string& name = frame.chunk->names[name_idx];
    if (frame.module_ref.generation != 0) {
        heap_.get<ModuleObj>(frame.module_ref).attrs.erase(name);
        return;
    }
    auto it = global_ids_.find(name);
    if (it == global_ids_.end() || !global_present_[it->second]) {
        throw PyError("NameError", "name '" + name + "' is not defined");
    }
    global_present_[it->second] = 0;
    global_values_[it->second] = Value::none();
}

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#endif
Value VM::run(size_t target_frame_depth, bool* yielded_out) {
    auto push = [&](Value v) { stack_.push_back(v); };
    auto pop = [&]() -> Value { Value v = stack_.back(); stack_.pop_back(); return v; };

    CallFrame* frame = &frames_.back();
    const uint8_t* code = frame->chunk->code.data();
    const Value* consts = frame->chunk->constants.data();
    size_t ip = frame->ip;
    size_t base = frame->base_slot;

    auto sync_frame = [&]() {
        frame = &frames_.back();
        code = frame->chunk->code.data();
        consts = frame->chunk->constants.data();
        ip = frame->ip;
        base = frame->base_slot;
    };

    auto read_u16 = [&]() noexcept -> uint16_t {
        uint16_t v = static_cast<uint16_t>(code[ip]) | (static_cast<uint16_t>(code[ip + 1]) << 8);
        ip += 2;
        return v;
    };

    while (true) {
        try {
#if defined(__GNUC__) || defined(__clang__)
            static void* dispatch_table[] = {
                &&L_LOAD_CONST, &&L_LOAD_NONE, &&L_LOAD_TRUE, &&L_LOAD_FALSE, &&L_LOAD_SMALL_INT,
                &&L_LOAD_LOCAL, &&L_STORE_LOCAL, &&L_LOAD_GLOBAL, &&L_STORE_GLOBAL, &&L_DEL_GLOBAL,
                &&L_LOAD_DEREF, &&L_STORE_DEREF, &&L_MAKE_CELL, &&L_MAKE_CLOSURE, &&L_SET_DEFAULTS,
                &&L_ADD_LOCAL_IMM, &&L_FOR_RANGE_CHECK, &&L_FOR_RANGE_NEXT1,
                &&L_POP, &&L_DUP, &&L_ROT2,
                &&L_ADD, &&L_SUB, &&L_MUL, &&L_DIV, &&L_FLOORDIV, &&L_MOD, &&L_POW, &&L_MATMUL,
                &&L_BIT_AND, &&L_BIT_OR, &&L_BIT_XOR, &&L_LSHIFT, &&L_RSHIFT,
                &&L_NEG, &&L_POS, &&L_NOT, &&L_BIT_NOT,
                &&L_CMP_EQ, &&L_CMP_NE, &&L_CMP_LT, &&L_CMP_LE, &&L_CMP_GT, &&L_CMP_GE,
                &&L_CMP_IN, &&L_CMP_NOT_IN, &&L_CMP_IS, &&L_CMP_IS_NOT,
                &&L_JUMP, &&L_JUMP_IF_FALSE, &&L_JUMP_IF_TRUE, &&L_JUMP_IF_FALSE_OR_POP, &&L_JUMP_IF_TRUE_OR_POP,
                &&L_GET_ITER, &&L_FOR_ITER, &&L_YIELD, &&L_AWAIT,
                &&L_BUILD_LIST, &&L_BUILD_TUPLE, &&L_BUILD_SET, &&L_BUILD_DICT, &&L_BUILD_STRING, &&L_FORMAT_VAL,
                &&L_LIST_APPEND, &&L_LIST_EXTEND, &&L_SET_ADD, &&L_SET_UPDATE, &&L_DICT_SET, &&L_DICT_UPDATE,
                &&L_UNPACK_SEQ, &&L_UNPACK_EX, &&L_GET_INDEX, &&L_SET_INDEX, &&L_DEL_INDEX, &&L_GET_SLICE, &&L_SET_SLICE, &&L_DEL_SLICE,
                &&L_GET_ATTR, &&L_SET_ATTR, &&L_DEL_ATTR,
                &&L_CALL, &&L_CALL_KW, &&L_CALL_EX, &&L_RETURN, &&L_MAKE_CLASS,
                &&L_SETUP_TRY, &&L_POP_TRY, &&L_RAISE, &&L_MATCH_EXC, &&L_ASSERT,
                &&L_IMPORT, &&L_IMPORT_FROM, &&L_IMPORT_STAR,
                &&L_HALT
            };
#define DISPATCH() do { goto *dispatch_table[code[ip++]]; } while (0)
#define CASE(name) L_##name
            DISPATCH();
#else
#define DISPATCH() continue
#define CASE(name) case OpCode::name
            while (true) {
                switch (static_cast<OpCode>(code[ip++])) {
#endif

            CASE(LOAD_CONST): { push(consts[read_u16()]); } DISPATCH();
            CASE(LOAD_NONE): { push(Value::none()); } DISPATCH();
            CASE(LOAD_TRUE): { push(Value::from_bool(true)); } DISPATCH();
            CASE(LOAD_FALSE): { push(Value::from_bool(false)); } DISPATCH();
            CASE(LOAD_SMALL_INT): { push(Value::from_int(static_cast<int8_t>(code[ip++]))); } DISPATCH();

            CASE(LOAD_LOCAL): {
                uint16_t slot = read_u16();
                if (slot & 0x8000) push(frame->cells[slot & 0x7FFF]);
                else push(stack_[base + (slot & 0x3FFF)]);
            } DISPATCH();
            CASE(STORE_LOCAL): { stack_[base + read_u16()] = pop(); } DISPATCH();
            CASE(LOAD_GLOBAL): {
                uint16_t idx = read_u16();
                if (frame->module_ref.generation == 0 && frame->chunk->global_cache.size() == frame->chunk->names.size()) {
                    int32_t gid = frame->chunk->global_cache[idx];
                    if (gid >= 0 && global_present_[static_cast<size_t>(gid)]) {
                        push(global_values_[static_cast<size_t>(gid)]);
                        DISPATCH();
                    }
                }
                push(load_global_for_frame(*frame, idx));
            } DISPATCH();
            CASE(STORE_GLOBAL): { store_global_for_frame(*frame, read_u16(), pop()); } DISPATCH();
            CASE(DEL_GLOBAL): { del_global_for_frame(*frame, read_u16()); } DISPATCH();

            CASE(LOAD_DEREF): {
                uint16_t slot = read_u16();
                Value cell = (slot & 0x8000) ? frame->cells[slot & 0x7FFF] : stack_[base + slot];
                push(heap_.get<CellObj>(cell).value);
            } DISPATCH();
            CASE(STORE_DEREF): {
                uint16_t slot = read_u16();
                Value cell = (slot & 0x8000) ? frame->cells[slot & 0x7FFF] : stack_[base + slot];
                heap_.get<CellObj>(cell).value = pop();
            } DISPATCH();
            CASE(MAKE_CELL): {
                uint16_t slot = read_u16();
                stack_[base + slot] = heap_.alloc<CellObj>(CellObj{stack_[base + slot]});
            } DISPATCH();
            CASE(MAKE_CLOSURE): {
                uint16_t fn_idx = read_u16();
                uint8_t ncaps = code[ip++];
                FunctionObj fn_copy = heap_.get<FunctionObj>(consts[fn_idx]);
                size_t start = stack_.size() - ncaps;
                fn_copy.cells.assign(stack_.begin() + static_cast<ptrdiff_t>(start), stack_.end());
                stack_.resize(start);
                if (fn_copy.module_ref.generation == 0) fn_copy.module_ref = frame->module_ref;
                push(heap_.alloc<FunctionObj>(std::move(fn_copy)));
            } DISPATCH();
            CASE(SET_DEFAULTS): {
                uint8_t n = code[ip++];
                size_t start = stack_.size() - n;
                std::vector<Value> defs(stack_.begin() + static_cast<ptrdiff_t>(start), stack_.end());
                stack_.resize(start);
                Value fn_val = pop();
                FunctionObj fn_copy = heap_.get<FunctionObj>(fn_val);
                fn_copy.defaults = std::move(defs);
                push(heap_.alloc<FunctionObj>(std::move(fn_copy)));
            } DISPATCH();

            CASE(ADD_LOCAL_IMM): {
                uint16_t slot = read_u16();
                int8_t delta = static_cast<int8_t>(code[ip++]);
                Value& cur = stack_[base + slot];
                if (cur.is_int()) {
                    int64_t r = 0;
                    if (safe_add_i64(cur.as_int(), delta, r)) cur = Value::from_int(r);
                    else cur = Value::from_float(static_cast<double>(cur.as_int()) + delta);
                } else if (cur.is_number()) cur = Value::from_float(cur.as_number_double() + delta);
                else cur = op_add_slow(cur, Value::from_int(delta));
            } DISPATCH();
            CASE(FOR_RANGE_CHECK): {
                uint16_t vslot = read_u16(), sslot = read_u16(), jump_end = read_u16();
                if (stack_[base + vslot].as_int() >= stack_[base + sslot].as_int()) ip = jump_end;
            } DISPATCH();
            CASE(FOR_RANGE_NEXT1): {
                uint16_t vslot = read_u16(), sslot = read_u16(), loop_start = read_u16();
                int64_t nv = stack_[base + vslot].as_int() + 1;
                if (nv < stack_[base + sslot].as_int()) { stack_[base + vslot] = Value::from_int(nv); ip = loop_start; }
            } DISPATCH();

            CASE(POP): { stack_.pop_back(); } DISPATCH();
            CASE(DUP): { stack_.push_back(stack_.back()); } DISPATCH();
            CASE(ROT2): { size_t n = stack_.size(); std::swap(stack_[n - 1], stack_[n - 2]); } DISPATCH();

            CASE(ADD): {
                Value b = pop(), a = pop();
                if (a.is_int() && b.is_int()) {
                    int64_t r = 0;
                    if (safe_add_i64(a.as_int(), b.as_int(), r)) push(Value::from_int(r));
                    else push(Value::from_float(static_cast<double>(a.as_int()) + static_cast<double>(b.as_int())));
                } else if (a.is_number() && b.is_number()) push(Value::from_float(a.as_number_double() + b.as_number_double()));
                else push(op_add_slow(a, b));
            } DISPATCH();
            CASE(SUB): {
                Value b = pop(), a = pop();
                if (a.is_int() && b.is_int()) {
                    int64_t r = 0;
                    if (safe_sub_i64(a.as_int(), b.as_int(), r)) push(Value::from_int(r));
                    else push(Value::from_float(static_cast<double>(a.as_int()) - static_cast<double>(b.as_int())));
                } else if (a.is_number() && b.is_number()) push(Value::from_float(a.as_number_double() - b.as_number_double()));
                else push(op_sub_slow(a, b));
            } DISPATCH();
            CASE(MUL): {
                Value b = pop(), a = pop();
                if (a.is_int() && b.is_int()) {
                    int64_t r = 0;
                    if (safe_mul_i64(a.as_int(), b.as_int(), r)) push(Value::from_int(r));
                    else push(Value::from_float(static_cast<double>(a.as_int()) * static_cast<double>(b.as_int())));
                } else if (a.is_number() && b.is_number()) push(Value::from_float(a.as_number_double() * b.as_number_double()));
                else push(op_mul_slow(a, b));
            } DISPATCH();
            CASE(DIV): {
                Value b = pop(), a = pop();
                Value dr;
                if (try_dunder_binop(a, b, "__truediv__", dr)) { push(dr); }
                else if (heap_.is<ComplexObj>(a) || heap_.is<ComplexObj>(b)) {
                    double ar = heap_.is<ComplexObj>(a) ? heap_.get<ComplexObj>(a).real : a.as_number_double();
                    double ai = heap_.is<ComplexObj>(a) ? heap_.get<ComplexObj>(a).imag : 0.0;
                    double br = heap_.is<ComplexObj>(b) ? heap_.get<ComplexObj>(b).real : b.as_number_double();
                    double bi = heap_.is<ComplexObj>(b) ? heap_.get<ComplexObj>(b).imag : 0.0;
                    double denom = br * br + bi * bi;
                    if (denom == 0.0) throw PyError("ZeroDivisionError", "complex division by zero");
                    push(heap_.alloc<ComplexObj>(ComplexObj{(ar * br + ai * bi) / denom, (ai * br - ar * bi) / denom}));
                } else {
                    double bd = b.as_number_double();
                    if (bd == 0.0) throw PyError("ZeroDivisionError", "division by zero");
                    push(Value::from_float(a.as_number_double() / bd));
                }
            } DISPATCH();
            CASE(FLOORDIV): {
                Value b = pop(), a = pop();
                if (heap_.is<InstanceObj>(a) || heap_.is<InstanceObj>(b)) { Value ovr; if (try_dunder_binop(a, b, "__floordiv__", ovr)) { push(ovr); DISPATCH(); } }
                if (a.is_int() && b.is_int()) push(Value::from_int(py_floordiv(a.as_int(), b.as_int())));
                else {
                    double bd = b.as_number_double();
                    if (bd == 0.0) throw PyError("ZeroDivisionError", "float floor division by zero");
                    push(Value::from_float(std::floor(a.as_number_double() / bd)));
                }
            } DISPATCH();
            CASE(MOD): {
                Value b = pop(), a = pop();
                if (heap_.is<InstanceObj>(a) || heap_.is<InstanceObj>(b)) { Value ovr; if (try_dunder_binop(a, b, "__mod__", ovr)) { push(ovr); DISPATCH(); } }
                if (a.is_int() && b.is_int()) push(Value::from_int(py_mod(a.as_int(), b.as_int())));
                else if (a.is_number() && b.is_number()) {
                    double ad = a.as_number_double(), bd = b.as_number_double();
                    if (bd == 0.0) throw PyError("ZeroDivisionError", "float modulo");
                    double r = std::fmod(ad, bd);
                    if (r != 0.0 && ((r < 0.0) != (bd < 0.0))) r += bd;
                    push(Value::from_float(r));
                } else if (heap_.is<StringObj>(a)) {
                    // Python printf-style string formatting: `"%03x" % n`, `"%s=%d" % (k, v)`
                    const std::string& fmt = heap_.get<StringObj>(a).data;
                    std::vector<Value> vals = heap_.is<TupleObj>(b) ? heap_.get<TupleObj>(b).items : std::vector<Value>{b};
                    std::string out;
                    size_t vi = 0;
                    for (size_t i = 0; i < fmt.size(); ++i) {
                        if (fmt[i] == '%' && i + 1 < fmt.size()) {
                            if (fmt[i + 1] == '%') { out.push_back('%'); ++i; continue; }
                            size_t start = ++i;
                            while (i < fmt.size() && (std::isdigit(static_cast<unsigned char>(fmt[i])) || fmt[i] == '.' || fmt[i] == '-' || fmt[i] == '+')) ++i;
                            if (i < fmt.size() && vi < vals.size()) {
                                std::string spec = fmt.substr(start, i - start + 1);
                                if (fmt[i] == 's') out += to_string_dunder(vals[vi++], false);
                                else if (fmt[i] == 'r') out += to_string_dunder(vals[vi++], true);
                                else out += format_value(vals[vi++], spec);
                            }
                        } else {
                            out.push_back(fmt[i]);
                        }
                    }
                    push(heap_.make_string(std::move(out)));
                } else throw PyError("TypeError", "unsupported operand type(s) for %");
            } DISPATCH();
            CASE(POW): { Value b = pop(), a = pop(); push(op_pow(a, b)); } DISPATCH();
            CASE(MATMUL): {
                Value b = pop(), a = pop(), r;
                if (try_dunder_binop(a, b, "__matmul__", r)) push(r);
                else throw PyError("TypeError", "unsupported operand type(s) for @");
            } DISPATCH();
            CASE(BIT_AND): {
                Value b = pop(), a = pop();
                if (heap_.is<InstanceObj>(a) || heap_.is<InstanceObj>(b)) { Value ovr; if (try_dunder_binop(a, b, "__and__", ovr)) { push(ovr); DISPATCH(); } }
                if (a.is_int() && b.is_int()) push(Value::from_int(a.as_int() & b.as_int()));
                else if (heap_.is<SetObj>(a) && heap_.is<SetObj>(b)) {
                    Value r = heap_.alloc<SetObj>();
                    for (const auto& e : heap_.get<SetObj>(a).entries) {
                        if (e.occupied && heap_.set_has(heap_.get<SetObj>(b), e.key)) heap_.set_add(heap_.get<SetObj>(r), e.key);
                    }
                    push(r);
                } else throw PyError("TypeError", "unsupported operand type(s) for &");
            } DISPATCH();
            CASE(BIT_OR): {
                Value b = pop(), a = pop();
                if (heap_.is<InstanceObj>(a) || heap_.is<InstanceObj>(b)) { Value ovr; if (try_dunder_binop(a, b, "__or__", ovr)) { push(ovr); DISPATCH(); } }
                if (a.is_int() && b.is_int()) push(Value::from_int(a.as_int() | b.as_int()));
                else if (heap_.is<SetObj>(a) && heap_.is<SetObj>(b)) {
                    Value r = heap_.alloc<SetObj>(heap_.get<SetObj>(a));
                    for (const auto& e : heap_.get<SetObj>(b).entries) if (e.occupied) heap_.set_add(heap_.get<SetObj>(r), e.key);
                    push(r);
                } else if (heap_.is<DictObj>(a) && heap_.is<DictObj>(b)) {
                    Value r = heap_.alloc<DictObj>();
                    for (const auto& e : heap_.get<DictObj>(a).entries) if (e.occupied) heap_.dict_set(heap_.get<DictObj>(r), e.key, e.value);
                    for (const auto& e : heap_.get<DictObj>(b).entries) if (e.occupied) heap_.dict_set(heap_.get<DictObj>(r), e.key, e.value);
                    push(r);
                } else throw PyError("TypeError", "unsupported operand type(s) for |");
            } DISPATCH();
            CASE(BIT_XOR): {
                Value b = pop(), a = pop();
                if (heap_.is<InstanceObj>(a) || heap_.is<InstanceObj>(b)) { Value ovr; if (try_dunder_binop(a, b, "__xor__", ovr)) { push(ovr); DISPATCH(); } }
                if (a.is_int() && b.is_int()) push(Value::from_int(a.as_int() ^ b.as_int()));
                else if (heap_.is<SetObj>(a) && heap_.is<SetObj>(b)) {
                    Value r = heap_.alloc<SetObj>();
                    for (const auto& e : heap_.get<SetObj>(a).entries) if (e.occupied && !heap_.set_has(heap_.get<SetObj>(b), e.key)) heap_.set_add(heap_.get<SetObj>(r), e.key);
                    for (const auto& e : heap_.get<SetObj>(b).entries) if (e.occupied && !heap_.set_has(heap_.get<SetObj>(a), e.key)) heap_.set_add(heap_.get<SetObj>(r), e.key);
                    push(r);
                } else throw PyError("TypeError", "unsupported operand type(s) for ^");
            } DISPATCH();
            CASE(LSHIFT): { Value b = pop(), a = pop(); { Value ovr; if ((heap_.is<InstanceObj>(a) || heap_.is<InstanceObj>(b)) && try_dunder_binop(a, b, "__lshift__", ovr)) { push(ovr); DISPATCH(); } } push(Value::from_int(b.as_int() >= 48 ? 0 : (a.as_int() << b.as_int()))); } DISPATCH();
            CASE(RSHIFT): { Value b = pop(), a = pop(); { Value ovr; if ((heap_.is<InstanceObj>(a) || heap_.is<InstanceObj>(b)) && try_dunder_binop(a, b, "__rshift__", ovr)) { push(ovr); DISPATCH(); } } push(Value::from_int(b.as_int() >= 48 ? (a.as_int() < 0 ? -1 : 0) : (a.as_int() >> b.as_int()))); } DISPATCH();
            CASE(NEG): {
                Value a = pop();
                if (heap_.is<InstanceObj>(a)) { push(call_unary_dunder(a, "__neg__")); DISPATCH(); }
                if (a.is_int()) push(Value::from_int(-a.as_int()));
                else if (a.is_float()) push(Value::from_float(-a.as_float()));
                else if (heap_.is<ComplexObj>(a)) {
                    const auto& c = heap_.get<ComplexObj>(a);
                    push(heap_.alloc<ComplexObj>(ComplexObj{-c.real, -c.imag}));
                } else push(Value::from_int(a.as_bool() ? -1 : 0));
            } DISPATCH();
            CASE(POS): { Value a = pop(); if (heap_.is<InstanceObj>(a)) { push(call_unary_dunder(a, "__pos__")); DISPATCH(); } push(a.is_bool() ? Value::from_int(a.as_bool() ? 1 : 0) : a); } DISPATCH();
            CASE(NOT): { push(Value::from_bool(!heap_.is_truthy(pop()))); } DISPATCH();
            CASE(BIT_NOT): { Value a = pop(); if (heap_.is<InstanceObj>(a)) { push(call_unary_dunder(a, "__invert__")); DISPATCH(); } push(Value::from_int(~a.as_int())); } DISPATCH();

            CASE(CMP_EQ): {
                Value b = pop(), a = pop(), dr;
                if (a.is_int() && b.is_int()) push(Value::from_bool(a.as_int() == b.as_int()));
                else if (try_dunder_binop(a, b, "__eq__", dr)) push(Value::from_bool(heap_.is_truthy(dr)));
                else push(Value::from_bool(heap_.values_equal(a, b)));
            } DISPATCH();
            CASE(CMP_NE): {
                Value b = pop(), a = pop(), dr;
                if (a.is_int() && b.is_int()) push(Value::from_bool(a.as_int() != b.as_int()));
                else if (try_dunder_binop(a, b, "__eq__", dr)) push(Value::from_bool(!heap_.is_truthy(dr)));
                else push(Value::from_bool(!heap_.values_equal(a, b)));
            } DISPATCH();
            CASE(CMP_LT): {
                Value b = pop(), a = pop();
                if (a.is_int() && b.is_int()) push(Value::from_bool(a.as_int() < b.as_int()));
                else if (a.is_number() && b.is_number()) push(Value::from_bool(a.as_number_double() < b.as_number_double()));
                else push(Value::from_bool(compare_order(a, b) < 0));
            } DISPATCH();
            CASE(CMP_LE): {
                Value b = pop(), a = pop();
                if (a.is_int() && b.is_int()) push(Value::from_bool(a.as_int() <= b.as_int()));
                else if (a.is_number() && b.is_number()) push(Value::from_bool(a.as_number_double() <= b.as_number_double()));
                else push(Value::from_bool(compare_order(a, b) <= 0));
            } DISPATCH();
            CASE(CMP_GT): {
                Value b = pop(), a = pop();
                if (a.is_int() && b.is_int()) push(Value::from_bool(a.as_int() > b.as_int()));
                else if (a.is_number() && b.is_number()) push(Value::from_bool(a.as_number_double() > b.as_number_double()));
                else push(Value::from_bool(compare_order(a, b) > 0));
            } DISPATCH();
            CASE(CMP_GE): {
                Value b = pop(), a = pop();
                if (a.is_int() && b.is_int()) push(Value::from_bool(a.as_int() >= b.as_int()));
                else if (a.is_number() && b.is_number()) push(Value::from_bool(a.as_number_double() >= b.as_number_double()));
                else push(Value::from_bool(compare_order(a, b) >= 0));
            } DISPATCH();
            CASE(CMP_IN): { Value b = pop(), a = pop(); push(Value::from_bool(op_in(a, b))); } DISPATCH();
            CASE(CMP_NOT_IN): { Value b = pop(), a = pop(); push(Value::from_bool(!op_in(a, b))); } DISPATCH();
            CASE(CMP_IS): {
                Value b = pop(), a = pop();
                bool eq = a.raw_equal(b) || (heap_.is<EllipsisObj>(a) && heap_.is<EllipsisObj>(b));
                push(Value::from_bool(eq));
            } DISPATCH();
            CASE(CMP_IS_NOT): {
                Value b = pop(), a = pop();
                bool eq = a.raw_equal(b) || (heap_.is<EllipsisObj>(a) && heap_.is<EllipsisObj>(b));
                push(Value::from_bool(!eq));
            } DISPATCH();

            CASE(JUMP): { ip = read_u16(); } DISPATCH();
            CASE(JUMP_IF_FALSE): { uint16_t t = read_u16(); if (!heap_.is_truthy(pop())) ip = t; } DISPATCH();
            CASE(JUMP_IF_TRUE): { uint16_t t = read_u16(); if (heap_.is_truthy(pop())) ip = t; } DISPATCH();
            CASE(JUMP_IF_FALSE_OR_POP): { uint16_t t = read_u16(); if (!heap_.is_truthy(stack_.back())) ip = t; else stack_.pop_back(); } DISPATCH();
            CASE(JUMP_IF_TRUE_OR_POP): { uint16_t t = read_u16(); if (heap_.is_truthy(stack_.back())) ip = t; else stack_.pop_back(); } DISPATCH();

            CASE(GET_ITER): {
                Value seq = pop();
                if (heap_.is<GeneratorObj>(seq)) {
                    push(seq);
                } else if (heap_.is<DictObj>(seq)) {
                    std::vector<Value> ks;
                    for (const auto& e : heap_.get<DictObj>(seq).entries) if (e.occupied) ks.push_back(e.key);
                    push(heap_.alloc<IteratorObj>(IteratorObj{heap_.alloc<ListObj>(ListObj{std::move(ks)}), 0}));
                } else if (heap_.is<SetObj>(seq)) {
                    std::vector<Value> ks;
                    for (const auto& e : heap_.get<SetObj>(seq).entries) if (e.occupied) ks.push_back(e.key);
                    push(heap_.alloc<IteratorObj>(IteratorObj{heap_.alloc<ListObj>(ListObj{std::move(ks)}), 0}));
                } else if (heap_.is<InstanceObj>(seq)) {
                    bool found = false;
                    Value m = find_class_member(heap_.get<InstanceObj>(seq).klass, "__iter__", found);
                    if (found) push(call_value_sync(m, {seq}));
                    else throw PyError("TypeError", "'" + heap_.type_name(seq) + "' object is not iterable");
                } else {
                    push(heap_.alloc<IteratorObj>(IteratorObj{seq, 0}));
                }
            } DISPATCH();
            CASE(FOR_ITER): {
                uint16_t jump_end = read_u16();
                Value it_val = stack_.back();
                bool has_next = false;
                Value next_val = Value::none();

                if (heap_.is<GeneratorObj>(it_val)) {
                    frame->ip = ip;
                    next_val = resume_generator(it_val, Value::none(), has_next);
                    sync_frame();
                } else if (heap_.is<InstanceObj>(it_val)) {
                    bool found = false;
                    Value m = find_class_member(heap_.get<InstanceObj>(it_val).klass, "__next__", found);
                    if (!found) throw PyError("TypeError", "iterator has no __next__");
                    frame->ip = ip;
                    try { next_val = call_value_sync(m, {it_val}); has_next = true; }
                    catch (const PyError& e) { if (e.type_name != "StopIteration") throw; has_next = false; }
                    sync_frame();
                } else {
                    auto& it = heap_.get<IteratorObj>(it_val);
                    if (heap_.is<ListObj>(it.iterable)) {
                        const auto& items = heap_.get<ListObj>(it.iterable).items;
                        if (it.index < items.size()) { next_val = items[it.index++]; has_next = true; }
                    } else if (heap_.is<TupleObj>(it.iterable)) {
                        const auto& items = heap_.get<TupleObj>(it.iterable).items;
                        if (it.index < items.size()) { next_val = items[it.index++]; has_next = true; }
                    } else if (heap_.is<RangeObj>(it.iterable)) {
                        const auto& r = heap_.get<RangeObj>(it.iterable);
                        if (static_cast<int64_t>(it.index) < r.length()) {
                            next_val = Value::from_int(r.start + static_cast<int64_t>(it.index) * r.step);
                            ++it.index; has_next = true;
                        }
                    } else if (heap_.is<StringObj>(it.iterable)) {
                        const auto& s = heap_.get<StringObj>(it.iterable).data;
                        if (it.index < s.size()) {
                            unsigned char c = static_cast<unsigned char>(s[it.index]);
                            size_t len = (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4));
                            if (it.index + len > s.size()) len = s.size() - it.index;
                            next_val = heap_.make_string(s.substr(it.index, len));
                            it.index += len;
                            has_next = true;
                        }
                    } else if (heap_.is<BytesObj>(it.iterable)) {
                        const auto& b = heap_.get<BytesObj>(it.iterable).data;
                        if (it.index < b.size()) {
                            next_val = Value::from_int(static_cast<unsigned char>(b[it.index++]));
                            has_next = true;
                        }
                    } else {
                        throw PyError("TypeError", "'" + heap_.type_name(it.iterable) + "' object is not iterable");
                    }
                }
                if (has_next) push(next_val);
                else { stack_.pop_back(); ip = jump_end; }
            } DISPATCH();

            CASE(YIELD): {
                Value yielded_val = pop();
                if (frame->generator_ref.generation == 0) throw PyError("SyntaxError", "'yield' outside generator");
                auto& gen = heap_.get<GeneratorObj>(frame->generator_ref);
                gen.ip = ip;
                size_t loc_end = base + frame->chunk->local_count;
                gen.locals.assign(stack_.begin() + static_cast<ptrdiff_t>(base), stack_.begin() + static_cast<ptrdiff_t>(loc_end));
                gen.eval_stack.assign(stack_.begin() + static_cast<ptrdiff_t>(loc_end), stack_.end());
                stack_.resize(base);
                frames_.pop_back();
                if (yielded_out) *yielded_out = true;
                return yielded_val;
            }
            CASE(AWAIT): {
                Value awaitable = pop();
                if (heap_.is<GeneratorObj>(awaitable)) {
                    frame->ip = ip;
                    bool y = false;
                    Value res = Value::none();
                    while (true) {
                        res = resume_generator(awaitable, Value::none(), y);
                        if (!y) break;
                    }
                    sync_frame();
                    push(res);
                } else {
                    push(awaitable);
                }
            } DISPATCH();

            CASE(BUILD_LIST): {
                uint16_t count = read_u16();
                std::vector<Value> items(stack_.end() - count, stack_.end());
                stack_.resize(stack_.size() - count);
                push(heap_.alloc<ListObj>(ListObj{std::move(items)}));
            } DISPATCH();
            CASE(BUILD_TUPLE): {
                uint16_t count = read_u16();
                std::vector<Value> items(stack_.end() - count, stack_.end());
                stack_.resize(stack_.size() - count);
                push(heap_.alloc<TupleObj>(TupleObj{std::move(items)}));
            } DISPATCH();
            CASE(BUILD_SET): {
                uint16_t count = read_u16();
                Value s = heap_.alloc<SetObj>();
                size_t start = stack_.size() - count;
                for (size_t i = 0; i < count; ++i) heap_.set_add(heap_.get<SetObj>(s), stack_[start + i]);
                stack_.resize(start);
                push(s);
            } DISPATCH();
            CASE(BUILD_DICT): {
                uint16_t pairs = read_u16();
                Value d = heap_.alloc<DictObj>();
                size_t start = stack_.size() - static_cast<size_t>(pairs) * 2;
                auto& dobj = heap_.get<DictObj>(d);
                for (size_t i = 0; i < pairs; ++i) heap_.dict_set(dobj, stack_[start + i * 2], stack_[start + i * 2 + 1]);
                stack_.resize(start);
                push(d);
            } DISPATCH();
            CASE(BUILD_STRING): {
                uint16_t count = read_u16();
                size_t start = stack_.size() - count;
                std::string out;
                for (size_t i = 0; i < count; ++i) out += to_string_dunder(stack_[start + i], false);
                stack_.resize(start);
                push(heap_.make_string(std::move(out)));
            } DISPATCH();
            CASE(FORMAT_VAL): {
                uint16_t spec_idx = read_u16();
                Value v = pop();
                push(heap_.make_string(format_value(v, frame->chunk->names[spec_idx])));
            } DISPATCH();
            CASE(LIST_APPEND): {
                uint16_t depth = read_u16();
                Value val = pop();
                heap_.get<ListObj>(stack_[stack_.size() - depth]).items.push_back(val);
            } DISPATCH();
            CASE(LIST_EXTEND): {
                uint16_t depth = read_u16();
                Value seq = pop();
                auto extra = to_vector(seq);
                auto& dst = heap_.get<ListObj>(stack_[stack_.size() - depth]).items;
                dst.insert(dst.end(), extra.begin(), extra.end());
            } DISPATCH();
            CASE(SET_ADD): {
                uint16_t depth = read_u16();
                Value val = pop();
                heap_.set_add(heap_.get<SetObj>(stack_[stack_.size() - depth]), val);
            } DISPATCH();
            CASE(SET_UPDATE): {
                uint16_t depth = read_u16();
                Value seq = pop();
                auto items = to_vector(seq);
                auto& dst = heap_.get<SetObj>(stack_[stack_.size() - depth]);
                for (Value it : items) heap_.set_add(dst, it);
            } DISPATCH();
            CASE(DICT_SET): {
                uint16_t depth = read_u16();
                Value val = pop(), key = pop();
                heap_.dict_set(heap_.get<DictObj>(stack_[stack_.size() - (depth - 1)]), key, val);
            } DISPATCH();
            CASE(DICT_UPDATE): {
                uint16_t depth = read_u16();
                Value src = pop();
                auto entries = heap_.get<DictObj>(src).entries;
                auto& dst = heap_.get<DictObj>(stack_[stack_.size() - depth]);
                for (const auto& e : entries) if (e.occupied) heap_.dict_set(dst, e.key, e.value);
            } DISPATCH();
            CASE(UNPACK_SEQ): {
                uint16_t count = read_u16();
                auto items = to_vector(pop());
                if (items.size() != count) throw PyError("ValueError", "cannot unpack sequence of length " + std::to_string(items.size()) + " into " + std::to_string(count));
                for (size_t i = count; i > 0; --i) push(items[i - 1]);
            } DISPATCH();
            CASE(UNPACK_EX): {
                uint16_t before = read_u16(), after = read_u16();
                auto items = to_vector(pop());
                if (items.size() < static_cast<size_t>(before) + after) {
                    throw PyError("ValueError", "not enough values to unpack");
                }
                size_t mid_end = items.size() - after;
                std::vector<Value> mid(items.begin() + before, items.begin() + static_cast<ptrdiff_t>(mid_end));
                Value mid_list = heap_.alloc<ListObj>(ListObj{std::move(mid)});
                for (size_t i = items.size(); i > mid_end; --i) push(items[i - 1]);
                push(mid_list);
                for (size_t i = before; i > 0; --i) push(items[i - 1]);
            } DISPATCH();
            CASE(GET_INDEX): { Value idx = pop(), obj = pop(); push(op_get_index(obj, idx)); } DISPATCH();
            CASE(SET_INDEX): { Value val = pop(), idx = pop(), obj = pop(); op_set_index(obj, idx, val); } DISPATCH();
            CASE(DEL_INDEX): { Value idx = pop(), obj = pop(); op_del_index(obj, idx); } DISPATCH();
            CASE(GET_SLICE): { Value st = pop(), sp = pop(), s = pop(), obj = pop(); push(op_get_slice(obj, s, sp, st)); } DISPATCH();
            CASE(SET_SLICE): {
                Value val = pop(), st = pop(), sp = pop(), s = pop(), obj = pop();
                if (!heap_.is<ListObj>(obj)) throw PyError("TypeError", "object does not support slice assignment");
                auto repl = to_vector(val);
                auto& items = heap_.get<ListObj>(obj).items;
                int64_t step = st.is_none() ? 1 : st.as_int();
                if (step == 0) throw PyError("ValueError", "slice step cannot be zero");
                int64_t len = static_cast<int64_t>(items.size());
                int64_t start = s.is_none() ? (step > 0 ? 0 : len - 1) : clamp_slice_bound(s.as_int(), len, step);
                int64_t stop  = sp.is_none() ? (step > 0 ? len : -1)   : clamp_slice_bound(sp.as_int(), len, step);
                if (step == 1) {
                    if (stop < start) stop = start;
                    items.erase(items.begin() + static_cast<ptrdiff_t>(start), items.begin() + static_cast<ptrdiff_t>(stop));
                    items.insert(items.begin() + static_cast<ptrdiff_t>(start), repl.begin(), repl.end());
                } else {
                    std::vector<size_t> idxs;
                    for (int64_t i = start; (step > 0 ? i < stop : i > stop); i += step) idxs.push_back(static_cast<size_t>(i));
                    if (idxs.size() != repl.size()) throw PyError("ValueError", "attempt to assign sequence of wrong size to extended slice");
                    for (size_t k = 0; k < idxs.size(); ++k) items[idxs[k]] = repl[k];
                }
            } DISPATCH();
            CASE(DEL_SLICE): {
                Value st = pop(), sp = pop(), s = pop(), obj = pop();
                if (!heap_.is<ListObj>(obj)) throw PyError("TypeError", "object does not support slice deletion");
                auto& items = heap_.get<ListObj>(obj).items;
                int64_t step = st.is_none() ? 1 : st.as_int();
                if (step == 0) throw PyError("ValueError", "slice step cannot be zero");
                int64_t len = static_cast<int64_t>(items.size());
                int64_t start = s.is_none() ? (step > 0 ? 0 : len - 1) : clamp_slice_bound(s.as_int(), len, step);
                int64_t stop  = sp.is_none() ? (step > 0 ? len : -1)   : clamp_slice_bound(sp.as_int(), len, step);
                if (step == 1) {
                    if (stop > start) items.erase(items.begin() + static_cast<ptrdiff_t>(start), items.begin() + static_cast<ptrdiff_t>(stop));
                } else {
                    std::vector<size_t> idxs;
                    for (int64_t i = start; (step > 0 ? i < stop : i > stop); i += step) idxs.push_back(static_cast<size_t>(i));
                    std::sort(idxs.begin(), idxs.end(), std::greater<>());
                    for (size_t idx : idxs) items.erase(items.begin() + static_cast<ptrdiff_t>(idx));
                }
            } DISPATCH();
            CASE(GET_ATTR): { uint16_t idx = read_u16(); push(op_get_attr(pop(), frame->chunk->names[idx])); } DISPATCH();
            CASE(SET_ATTR): { uint16_t idx = read_u16(); Value v = pop(), o = pop(); op_set_attr(o, frame->chunk->names[idx], v); } DISPATCH();
            CASE(DEL_ATTR): {
                uint16_t idx = read_u16();
                Value o = pop();
                const std::string& attr = frame->chunk->names[idx];
                if (heap_.is<InstanceObj>(o)) {
                    if (heap_.get<InstanceObj>(o).fields.erase(attr) == 0) throw PyError("AttributeError", attr);
                } else throw PyError("AttributeError", "cannot delete attribute");
            } DISPATCH();

            CASE(CALL): {
                uint8_t argc = code[ip++];
                size_t callee_pos = stack_.size() - argc - 1;
                Value callee = stack_[callee_pos];

                bool fast_done = false;
                if (heap_.is<FunctionObj>(callee)) {
                    const auto& fn = heap_.get<FunctionObj>(callee);
                    if (!fn.has_varargs && !fn.has_varkwargs && !fn.is_generator && !fn.is_async &&
                        argc <= fn.params.size() && argc + fn.defaults.size() >= fn.params.size()) {
                        if (frames_.size() >= MAX_FRAMES) throw PyError("RecursionError", "maximum recursion depth exceeded");
                        frame->ip = ip;
                        size_t new_base = callee_pos;
                        for (uint8_t i = 0; i < argc; ++i) stack_[new_base + i] = stack_[new_base + 1 + i];
                        stack_.resize(new_base + fn.local_count, Value::none());
                        size_t req = fn.params.size() - fn.defaults.size();
                        for (size_t i = argc; i < fn.params.size(); ++i) stack_[new_base + i] = fn.defaults[i - req];
                        frames_.push_back(CallFrame{fn.chunk, 0, new_base, false, Value::none(), fn.cells, fn.module_ref, ObjRef{}});
                        sync_frame();
                        fast_done = true;
                    }
                }
                if (!fast_done) {
                    std::vector<Value> args(stack_.begin() + static_cast<ptrdiff_t>(callee_pos + 1), stack_.end());
                    stack_.resize(callee_pos);
                    frame->ip = ip;
                    bool pushed = false; Value res = Value::none();
                    prepare_call(callee, args, {}, pushed, res);
                    sync_frame();
                    if (!pushed) { push(res); if (heap_.should_gc()) collect_garbage(); }
                }
            } DISPATCH();
            CASE(CALL_KW): {
                uint8_t argc = code[ip++], kwargc = code[ip++];
                size_t total_slots = static_cast<size_t>(argc) + static_cast<size_t>(kwargc) * 2;
                size_t callee_pos = stack_.size() - total_slots - 1;
                Value callee = stack_[callee_pos];
                std::vector<Value> args(stack_.begin() + static_cast<ptrdiff_t>(callee_pos + 1),
                                        stack_.begin() + static_cast<ptrdiff_t>(callee_pos + 1 + argc));
                std::vector<std::pair<std::string, Value>> kwargs;
                kwargs.reserve(kwargc);
                size_t kw_start = callee_pos + 1 + argc;
                for (uint8_t i = 0; i < kwargc; ++i) {
                    kwargs.emplace_back(heap_.get<StringObj>(stack_[kw_start + i * 2]).data, stack_[kw_start + i * 2 + 1]);
                }
                stack_.resize(callee_pos);
                frame->ip = ip;
                bool pushed = false; Value res = Value::none();
                prepare_call(callee, args, kwargs, pushed, res);
                sync_frame();
                if (!pushed) { push(res); if (heap_.should_gc()) collect_garbage(); }
            } DISPATCH();
            CASE(CALL_EX): {
                Value kw_dict = pop(), args_list = pop(), callee = pop();
                std::vector<Value> args = heap_.get<ListObj>(args_list).items;
                std::vector<std::pair<std::string, Value>> kwargs;
                for (const auto& e : heap_.get<DictObj>(kw_dict).entries) {
                    if (e.occupied) kwargs.emplace_back(heap_.get<StringObj>(e.key).data, e.value);
                }
                frame->ip = ip;
                bool pushed = false; Value res = Value::none();
                prepare_call(callee, args, kwargs, pushed, res);
                sync_frame();
                if (!pushed) { push(res); if (heap_.should_gc()) collect_garbage(); }
            } DISPATCH();
            CASE(RETURN): {
                Value ret = pop();
                if (frame->is_init_call) ret = frame->init_receiver;
                if (frame->generator_ref.generation != 0) {
                    auto& gen = heap_.get<GeneratorObj>(frame->generator_ref);
                    gen.finished = true;
                    gen.return_value = ret;
                }
                size_t pop_to = frame->base_slot;
                while (!handlers_.empty() && handlers_.back().frame_depth >= frames_.size()) {
                    handlers_.pop_back();
                }
                frames_.pop_back();
                stack_.resize(pop_to);
                if (frames_.size() <= target_frame_depth) return ret;
                push(ret);
                sync_frame();
            } DISPATCH();
            CASE(MAKE_CLASS): {
                uint16_t name_idx = read_u16();
                uint8_t base_count = code[ip++];
                uint16_t mcount = read_u16();
                uint16_t acount = read_u16();
                ClassObj cls;
                cls.name = frame->chunk->names[name_idx];
                if (mcount == 0xFFFF) {
                    Value ns = pop();
                    size_t bs = stack_.size() - base_count;
                    for (size_t i = 0; i < base_count; ++i) {
                        if (heap_.is<ClassObj>(stack_[bs + i])) cls.bases.push_back(stack_[bs + i].as_obj());
                    }
                    stack_.resize(bs);
                    for (const auto& e : heap_.get<DictObj>(ns).entries) {
                        if (!e.occupied || !heap_.is<StringObj>(e.key)) continue;
                        const std::string& k = heap_.get<StringObj>(e.key).data;
                        if (heap_.is<FunctionObj>(e.value) || heap_.is<StaticMethodObj>(e.value) ||
                            heap_.is<ClassMethodObj>(e.value) || heap_.is<PropertyObj>(e.value)) cls.methods[k] = e.value;
                        else cls.class_attrs[k] = e.value;
                    }
                    push(heap_.alloc<ClassObj>(std::move(cls)));
                } else {
                    size_t a_start = stack_.size() - static_cast<size_t>(acount) * 2;
                    for (size_t i = 0; i < acount; ++i) {
                        cls.class_attrs[heap_.get<StringObj>(stack_[a_start + i * 2]).data] = stack_[a_start + i * 2 + 1];
                    }
                    stack_.resize(a_start);
                    size_t m_start = stack_.size() - static_cast<size_t>(mcount) * 2;
                    for (size_t i = 0; i < mcount; ++i) {
                        cls.methods[heap_.get<StringObj>(stack_[m_start + i * 2]).data] = stack_[m_start + i * 2 + 1];
                    }
                    stack_.resize(m_start);
                    size_t b_start = stack_.size() - base_count;
                    for (size_t i = 0; i < base_count; ++i) {
                        if (heap_.is<ClassObj>(stack_[b_start + i])) cls.bases.push_back(stack_[b_start + i].as_obj());
                    }
                    stack_.resize(b_start);
                    push(heap_.alloc<ClassObj>(std::move(cls)));
                }
            } DISPATCH();

            CASE(SETUP_TRY): { handlers_.push_back(TryHandler{frames_.size(), read_u16(), stack_.size()}); } DISPATCH();
            CASE(POP_TRY): { if (!handlers_.empty() && handlers_.back().frame_depth == frames_.size()) handlers_.pop_back(); } DISPATCH();
            CASE(RAISE): {
                Value exc_val = pop();
                if (exc_val.is_none()) {
                    if (!active_exc_type_.empty()) {
                        throw PyError(active_exc_type_, active_exc_msg_);
                    }
                    throw PyError("RuntimeError", "No active exception to reraise");
                }
                if (heap_.is<BuiltinObj>(exc_val)) {
                    throw PyError(heap_.get<BuiltinObj>(exc_val).name, "");
                }
                if (heap_.is<ClassObj>(exc_val)) {
                    throw PyError(heap_.get<ClassObj>(exc_val).name, "");
                }
                if (heap_.is<InstanceObj>(exc_val)) {
                    std::string ename = heap_.get<ClassObj>(heap_.get<InstanceObj>(exc_val).klass).name;
                    std::string msg = to_string_dunder(exc_val, false);
                    throw PyError(ename, msg);
                }
                std::string s = to_string_dunder(exc_val, false);
                auto colon = s.find(':');
                if (colon != std::string::npos) throw PyError(s.substr(0, colon), s.substr(colon + 1));
                throw PyError("RuntimeError", s);
            }
            CASE(MATCH_EXC): {
                const std::string& expected = frame->chunk->names[read_u16()];
                const std::string& actual = heap_.get<StringObj>(stack_.back()).data;
                bool ok = (expected == actual || expected == "Exception" || expected == "BaseException" ||
                           (expected == "ImportError" && actual == "ModuleNotFoundError") ||
                           (expected == "LookupError" && (actual == "KeyError" || actual == "IndexError")) ||
                           (expected == "ArithmeticError" && (actual == "ZeroDivisionError" || actual == "OverflowError" || actual == "FloatingPointError")) ||
                           (expected == "UnicodeError" && (actual == "UnicodeDecodeError" || actual == "UnicodeEncodeError")) ||
                           (expected == "SyntaxError" && (actual == "IndentationError" || actual == "TabError")) ||
                           (expected == "NameError" && actual == "UnboundLocalError") ||
                           (expected == "RuntimeError" && (actual == "NotImplementedError" || actual == "RecursionError")) ||
                           (expected == "Warning" && actual.size() >= 7 && actual.ends_with("Warning")) ||
                           ((expected == "OSError" || expected == "IOError" || expected == "EnvironmentError") &&
                            (actual == "FileNotFoundError" || actual == "FileExistsError" || actual == "PermissionError" ||
                             actual == "IsADirectoryError" || actual == "NotADirectoryError" || actual == "TimeoutError" ||
                             actual == "IOError" || actual == "OSError" || actual == "ConnectionError" || actual == "BrokenPipeError")));
                push(Value::from_bool(ok));
            } DISPATCH();
            CASE(ASSERT): {
                uint8_t has_msg = code[ip++];
                std::string msg = has_msg ? to_string_dunder(pop(), false) : "assertion failed";
                if (!heap_.is_truthy(pop())) throw PyError("AssertionError", msg);
            } DISPATCH();
            CASE(IMPORT): {
                uint16_t mod_idx = read_u16();
                uint8_t rel_lvl = code[ip++];
                std::string cur_pkg;
                if (frame->module_ref.generation != 0) {
                    const auto& attrs = heap_.get<ModuleObj>(frame->module_ref).attrs;
                    auto pit = attrs.find("__package__");
                    if (pit != attrs.end() && heap_.is<StringObj>(pit->second)) cur_pkg = heap_.get<StringObj>(pit->second).data;
                }
                frame->ip = ip;
                Value m = import_module(frame->chunk->names[mod_idx], rel_lvl, cur_pkg);
                sync_frame();
                push(m);
            } DISPATCH();
            CASE(IMPORT_FROM): {
                uint16_t attr_idx = read_u16();
                Value mod = pop();
                const std::string& attr = frame->chunk->names[attr_idx];
                try {
                    push(op_get_attr(mod, attr));
                } catch (const PyError&) {
                    // Try importing submodule `mod.attr`
                    if (heap_.is<ModuleObj>(mod)) {
                        std::string sub = heap_.get<ModuleObj>(mod).name + "." + attr;
                        frame->ip = ip;
                        Value sm = import_module(sub, 0, "");
                        sync_frame();
                        push(sm);
                    } else throw;
                }
            } DISPATCH();
            CASE(IMPORT_STAR): {
                Value mod = pop();
                if (heap_.is<ModuleObj>(mod)) {
                    auto attrs = heap_.get<ModuleObj>(mod).attrs;
                    for (const auto& [k, v] : attrs) {
                        if (!k.empty() && k[0] == '_') continue;
                        if (frame->module_ref.generation != 0) heap_.get<ModuleObj>(frame->module_ref).attrs[k] = v;
                        else set_global(k, v);
                    }
                }
            } DISPATCH();

            CASE(HALT): {
                size_t pop_to = frame->base_slot;
                while (!handlers_.empty() && handlers_.back().frame_depth >= frames_.size()) {
                    handlers_.pop_back();
                }
                frames_.pop_back();
                stack_.resize(pop_to);
                return Value::none();
            }

#if !(defined(__GNUC__) || defined(__clang__))
                }
            }
#endif
        } catch (PyError& err) {
            frame->ip = ip;
            if (err.line == 0 && ip > 0 && ip - 1 < frame->chunk->lines.size()) {
                err.line = frame->chunk->lines[ip - 1];
            }
            if (handle_exception(err, target_frame_depth)) {
                sync_frame();
                continue;
            }
            while (!handlers_.empty() && handlers_.back().frame_depth > target_frame_depth) handlers_.pop_back();
            while (frames_.size() > target_frame_depth) {
                stack_.resize(frames_.back().base_slot);
                frames_.pop_back();
            }
            throw;
        }
    }
}
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

} // namespace pysafe
