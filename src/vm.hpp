#pragma once

#include "bytecode.hpp"
#include "value.hpp"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace pysafe {

struct EmbeddedModule {
    const char* name;
    const char* source;
    bool is_pkg;
};
// Pure-Python stdlib modules compiled into the binary (src/embedded_py.cpp).
const EmbeddedModule* find_embedded_module(const std::string& name);


class VM {
public:
    VM();

    Heap& heap() noexcept { return heap_; }
    const Heap& heap() const noexcept { return heap_; }

    Value execute(std::shared_ptr<Chunk> module_chunk, ObjRef module_ref = ObjRef{});
    Value call_value_sync(Value callee, const std::vector<Value>& args,
                          const std::vector<std::pair<std::string, Value>>& kwargs = {});
    Value resume_generator(Value gen_val, Value send_val, bool& yielded);

    void collect_garbage();
    bool has_global(const std::string& name) const;
    Value get_global(const std::string& name) const;
    void set_global(const std::string& name, Value v);

    // Module system (pure C++23 stdlib + direct .py / pip site-packages loader!)
    void set_executable_path(const std::string& exe_path);
    const std::string& executable_path() const noexcept { return exe_path_; }
    void add_search_path(const std::string& dir);
    const std::vector<std::string>& search_paths() const noexcept { return search_paths_; }
    Value import_module(const std::string& name, int relative_level = 0, const std::string& current_pkg = "");
    std::unordered_map<std::string, Value>& modules() noexcept { return modules_; }

    // Helpers exposed to stdlib_modules.cpp & module_loader.cpp
    std::vector<Value> to_vector(Value iterable);
    int compare_order(Value a, Value b);
    std::string format_value(Value v, const std::string& spec);
    std::string to_string_dunder(Value v, bool repr_mode = false);
    Value op_get_index(Value obj, Value idx);
    void op_set_index(Value obj, Value idx, Value val);
    Value op_get_attr(Value obj, const std::string& name);
    void op_set_attr(Value obj, const std::string& name, Value val);
    bool is_subclass(ObjRef sub, ObjRef target);
    Value type_of(Value v);
    bool has_dunder_slot(Value obj, const std::string& name);

private:
    static constexpr size_t MAX_FRAMES = 1000;
    static constexpr size_t MAX_STACK  = 1 << 20;

    struct TryHandler {
        size_t frame_depth = 0;
        size_t handler_ip = 0;
        size_t stack_depth = 0;
    };

    struct CallFrame {
        std::shared_ptr<Chunk> chunk;
        size_t ip = 0;
        size_t base_slot = 0;
        bool is_init_call = false;
        Value init_receiver = Value::none();
        std::vector<Value> cells;
        ObjRef module_ref{};
        ObjRef generator_ref{}; // non-zero if running inside a GeneratorObj
    };

    Heap heap_;
    std::vector<Value> stack_;
    std::vector<CallFrame> frames_;
    std::vector<TryHandler> handlers_;
    std::vector<Value> global_values_;
    std::vector<uint8_t> global_present_;
    std::unordered_map<std::string, uint32_t> global_ids_;
    std::unordered_map<std::string, Value> modules_;
    std::vector<std::string> search_paths_;
    std::string exe_path_;
    std::string active_exc_type_;
    std::string active_exc_msg_;

    uint32_t intern_global_id(const std::string& name);
    void register_builtins();
    void register_stdlib_modules();
    void init_search_paths();

    Value run(size_t target_frame_depth, bool* yielded_out = nullptr);

    // Module-scoped vs main-scoped global lookup
    Value load_global_for_frame(const CallFrame& frame, uint16_t name_idx);
    void store_global_for_frame(const CallFrame& frame, uint16_t name_idx, Value v);
    void del_global_for_frame(const CallFrame& frame, uint16_t name_idx);

    // Slow paths & dunders
    bool try_dunder_binop(Value a, Value b, const char* dunder, Value& out);
    Value call_unary_dunder(Value a, const char* dunder);
    Value op_add_slow(Value a, Value b);
    Value op_sub_slow(Value a, Value b);
    Value op_mul_slow(Value a, Value b);
    Value op_pow(Value a, Value b);
    bool op_in(Value item, Value container);
    void op_del_index(Value obj, Value idx);
    Value op_get_slice(Value obj, Value start, Value stop, Value step);
    Value find_class_member(ObjRef cls_ref, const std::string& name, bool& found);

    void prepare_call(Value callee, const std::vector<Value>& args,
                      const std::vector<std::pair<std::string, Value>>& kwargs,
                      bool& pushed_frame, Value& immediate_result);

    bool handle_exception(const PyError& err, size_t min_frame_depth);
};

} // namespace pysafe
