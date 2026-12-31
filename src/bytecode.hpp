#pragma once

#include "value.hpp"

#include <cstdint>
#include <istream>
#include <ostream>
#include <string>
#include <vector>

namespace pysafe {

enum class OpCode : uint8_t {
    // Constants & immediates
    LOAD_CONST,
    LOAD_NONE,
    LOAD_TRUE,
    LOAD_FALSE,
    LOAD_SMALL_INT, // i8

    // Variables & closures
    LOAD_LOCAL,     // u16
    STORE_LOCAL,    // u16
    LOAD_GLOBAL,    // u16 name_idx
    STORE_GLOBAL,   // u16 name_idx
    DEL_GLOBAL,     // u16 name_idx
    LOAD_DEREF,     // u16 cell_slot (reads cell->value from local slot holding CellObj)
    STORE_DEREF,    // u16 cell_slot
    MAKE_CELL,      // u16 local_slot (wraps current local in CellObj)
    MAKE_CLOSURE,   // u16 fn_const_idx, u8 capture_count (pops capture_count CellObjs)
    SET_DEFAULTS,   // u8 default_count (pops default_count values, binds onto fn on stack)

    // Specialized fast-path ops
    ADD_LOCAL_IMM,      // u16 slot, i8 delta
    FOR_RANGE_CHECK,    // u16 var_slot, u16 stop_slot, u16 jump_end
    FOR_RANGE_NEXT1,    // u16 var_slot, u16 stop_slot, u16 loop_start

    // Stack ops
    POP,
    DUP,
    ROT2,

    // Arithmetic & bitwise
    ADD,
    SUB,
    MUL,
    DIV,
    FLOORDIV,
    MOD,
    POW,
    MATMUL,
    BIT_AND,
    BIT_OR,
    BIT_XOR,
    LSHIFT,
    RSHIFT,
    NEG,
    POS,
    NOT,
    BIT_NOT,

    // Comparisons
    CMP_EQ,
    CMP_NE,
    CMP_LT,
    CMP_LE,
    CMP_GT,
    CMP_GE,
    CMP_IN,
    CMP_NOT_IN,
    CMP_IS,
    CMP_IS_NOT,

    // Control flow
    JUMP,
    JUMP_IF_FALSE,
    JUMP_IF_TRUE,
    JUMP_IF_FALSE_OR_POP,
    JUMP_IF_TRUE_OR_POP,

    // Iteration & generators
    GET_ITER,
    FOR_ITER,             // u16 jump_end
    YIELD,
    AWAIT,

    // Collections & attributes
    BUILD_LIST,           // u16 count
    BUILD_TUPLE,          // u16 count
    BUILD_SET,            // u16 count
    BUILD_DICT,           // u16 pair_count
    BUILD_STRING,         // u16 count
    FORMAT_VAL,           // u16 spec_name_idx
    LIST_APPEND,          // u16 depth
    LIST_EXTEND,          // u16 depth
    SET_ADD,              // u16 depth
    SET_UPDATE,           // u16 depth
    DICT_SET,             // u16 depth
    DICT_UPDATE,          // u16 depth
    UNPACK_SEQ,           // u16 count
    UNPACK_EX,            // u16 before, u16 after
    GET_INDEX,
    SET_INDEX,
    DEL_INDEX,
    GET_SLICE,
    SET_SLICE,
    DEL_SLICE,
    GET_ATTR,             // u16 name_idx
    SET_ATTR,             // u16 name_idx
    DEL_ATTR,             // u16 name_idx

    // Calls & functions & classes
    CALL,                 // u8 argc
    CALL_KW,              // u8 argc, u8 kwargc
    CALL_EX,              // stack: [callee, args_list, kwargs_dict]
    RETURN,
    MAKE_CLASS,           // u16 name_idx, u8 base_count, u16 method_count, u16 attr_count

    // Exceptions & modules
    SETUP_TRY,            // u16 handler_ip
    POP_TRY,
    RAISE,
    MATCH_EXC,            // u16 type_name_idx
    ASSERT,               // u8 has_msg
    IMPORT,               // u16 mod_name_idx, u8 relative_level
    IMPORT_FROM,          // u16 attr_name_idx
    IMPORT_STAR,          // pops module, imports all public attrs

    HALT
};

struct Chunk {
    std::string name = "<module>";
    std::vector<uint8_t> code;
    std::vector<uint32_t> lines;
    std::vector<Value> constants;
    std::vector<std::string> names;
    mutable std::vector<int32_t> global_cache;
    uint16_t local_count = 0;

    void emit(OpCode op, uint32_t line) {
        code.push_back(static_cast<uint8_t>(op));
        lines.push_back(line);
    }
    void emit_u8(uint8_t v, uint32_t line) {
        code.push_back(v);
        lines.push_back(line);
    }
    void emit_i8(int8_t v, uint32_t line) {
        code.push_back(static_cast<uint8_t>(v));
        lines.push_back(line);
    }
    void emit_u16(uint16_t v, uint32_t line) {
        code.push_back(static_cast<uint8_t>(v & 0xFF));
        code.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        lines.push_back(line);
        lines.push_back(line);
    }

    size_t emit_jump(OpCode op, uint32_t line) {
        emit(op, line);
        size_t patch_pos = code.size();
        emit_u16(0, line);
        return patch_pos;
    }

    void patch_jump(size_t patch_pos, uint16_t target) {
        code[patch_pos] = static_cast<uint8_t>(target & 0xFF);
        code[patch_pos + 1] = static_cast<uint8_t>((target >> 8) & 0xFF);
    }

    uint16_t add_const(Value v) {
        for (size_t i = 0; i < constants.size(); ++i) {
            if (constants[i].raw_equal(v)) return static_cast<uint16_t>(i);
        }
        constants.push_back(v);
        return static_cast<uint16_t>(constants.size() - 1);
    }

    uint16_t add_name(const std::string& n) {
        for (size_t i = 0; i < names.size(); ++i) {
            if (names[i] == n) return static_cast<uint16_t>(i);
        }
        names.push_back(n);
        return static_cast<uint16_t>(names.size() - 1);
    }

    uint16_t read_u16(size_t offset) const noexcept {
        return static_cast<uint16_t>(code[offset]) |
               (static_cast<uint16_t>(code[offset + 1]) << 8);
    }

    std::string disassemble(const Heap& heap) const;

    // Binary .psbc serialization / deserialization
    void serialize(std::ostream& out, const Heap& heap) const;
    static std::shared_ptr<Chunk> deserialize(std::istream& in, Heap& heap);
};

} // namespace pysafe
