#include "bytecode.hpp"

#include <cstring>
#include <iomanip>
#include <sstream>

namespace pysafe {

namespace {

const char* opcode_name(OpCode op) {
    switch (op) {
        case OpCode::LOAD_CONST: return "LOAD_CONST";
        case OpCode::LOAD_NONE: return "LOAD_NONE";
        case OpCode::LOAD_TRUE: return "LOAD_TRUE";
        case OpCode::LOAD_FALSE: return "LOAD_FALSE";
        case OpCode::LOAD_SMALL_INT: return "LOAD_SMALL_INT";
        case OpCode::LOAD_LOCAL: return "LOAD_LOCAL";
        case OpCode::STORE_LOCAL: return "STORE_LOCAL";
        case OpCode::LOAD_GLOBAL: return "LOAD_GLOBAL";
        case OpCode::STORE_GLOBAL: return "STORE_GLOBAL";
        case OpCode::DEL_GLOBAL: return "DEL_GLOBAL";
        case OpCode::LOAD_DEREF: return "LOAD_DEREF";
        case OpCode::STORE_DEREF: return "STORE_DEREF";
        case OpCode::MAKE_CELL: return "MAKE_CELL";
        case OpCode::MAKE_CLOSURE: return "MAKE_CLOSURE";
        case OpCode::SET_DEFAULTS: return "SET_DEFAULTS";
        case OpCode::ADD_LOCAL_IMM: return "ADD_LOCAL_IMM";
        case OpCode::FOR_RANGE_CHECK: return "FOR_RANGE_CHECK";
        case OpCode::FOR_RANGE_NEXT1: return "FOR_RANGE_NEXT1";
        case OpCode::POP: return "POP";
        case OpCode::DUP: return "DUP";
        case OpCode::ROT2: return "ROT2";
        case OpCode::ADD: return "ADD";
        case OpCode::SUB: return "SUB";
        case OpCode::MUL: return "MUL";
        case OpCode::DIV: return "DIV";
        case OpCode::FLOORDIV: return "FLOORDIV";
        case OpCode::MOD: return "MOD";
        case OpCode::POW: return "POW";
        case OpCode::MATMUL: return "MATMUL";
        case OpCode::BIT_AND: return "BIT_AND";
        case OpCode::BIT_OR: return "BIT_OR";
        case OpCode::BIT_XOR: return "BIT_XOR";
        case OpCode::LSHIFT: return "LSHIFT";
        case OpCode::RSHIFT: return "RSHIFT";
        case OpCode::NEG: return "NEG";
        case OpCode::POS: return "POS";
        case OpCode::NOT: return "NOT";
        case OpCode::BIT_NOT: return "BIT_NOT";
        case OpCode::CMP_EQ: return "CMP_EQ";
        case OpCode::CMP_NE: return "CMP_NE";
        case OpCode::CMP_LT: return "CMP_LT";
        case OpCode::CMP_LE: return "CMP_LE";
        case OpCode::CMP_GT: return "CMP_GT";
        case OpCode::CMP_GE: return "CMP_GE";
        case OpCode::CMP_IN: return "CMP_IN";
        case OpCode::CMP_NOT_IN: return "CMP_NOT_IN";
        case OpCode::CMP_IS: return "CMP_IS";
        case OpCode::CMP_IS_NOT: return "CMP_IS_NOT";
        case OpCode::JUMP: return "JUMP";
        case OpCode::JUMP_IF_FALSE: return "JUMP_IF_FALSE";
        case OpCode::JUMP_IF_TRUE: return "JUMP_IF_TRUE";
        case OpCode::JUMP_IF_FALSE_OR_POP: return "JUMP_IF_FALSE_OR_POP";
        case OpCode::JUMP_IF_TRUE_OR_POP: return "JUMP_IF_TRUE_OR_POP";
        case OpCode::GET_ITER: return "GET_ITER";
        case OpCode::FOR_ITER: return "FOR_ITER";
        case OpCode::YIELD: return "YIELD";
        case OpCode::AWAIT: return "AWAIT";
        case OpCode::BUILD_LIST: return "BUILD_LIST";
        case OpCode::BUILD_TUPLE: return "BUILD_TUPLE";
        case OpCode::BUILD_SET: return "BUILD_SET";
        case OpCode::BUILD_DICT: return "BUILD_DICT";
        case OpCode::BUILD_STRING: return "BUILD_STRING";
        case OpCode::FORMAT_VAL: return "FORMAT_VAL";
        case OpCode::LIST_APPEND: return "LIST_APPEND";
        case OpCode::LIST_EXTEND: return "LIST_EXTEND";
        case OpCode::SET_ADD: return "SET_ADD";
        case OpCode::SET_UPDATE: return "SET_UPDATE";
        case OpCode::DICT_SET: return "DICT_SET";
        case OpCode::DICT_UPDATE: return "DICT_UPDATE";
        case OpCode::UNPACK_SEQ: return "UNPACK_SEQ";
        case OpCode::UNPACK_EX: return "UNPACK_EX";
        case OpCode::GET_INDEX: return "GET_INDEX";
        case OpCode::SET_INDEX: return "SET_INDEX";
        case OpCode::DEL_INDEX: return "DEL_INDEX";
        case OpCode::GET_SLICE: return "GET_SLICE";
        case OpCode::SET_SLICE: return "SET_SLICE";
        case OpCode::DEL_SLICE: return "DEL_SLICE";
        case OpCode::GET_ATTR: return "GET_ATTR";
        case OpCode::SET_ATTR: return "SET_ATTR";
        case OpCode::DEL_ATTR: return "DEL_ATTR";
        case OpCode::CALL: return "CALL";
        case OpCode::CALL_KW: return "CALL_KW";
        case OpCode::CALL_EX: return "CALL_EX";
        case OpCode::RETURN: return "RETURN";
        case OpCode::MAKE_CLASS: return "MAKE_CLASS";
        case OpCode::SETUP_TRY: return "SETUP_TRY";
        case OpCode::POP_TRY: return "POP_TRY";
        case OpCode::RAISE: return "RAISE";
        case OpCode::MATCH_EXC: return "MATCH_EXC";
        case OpCode::ASSERT: return "ASSERT";
        case OpCode::IMPORT: return "IMPORT";
        case OpCode::IMPORT_FROM: return "IMPORT_FROM";
        case OpCode::IMPORT_STAR: return "IMPORT_STAR";
        case OpCode::HALT: return "HALT";
    }
    return "UNKNOWN";
}

template <typename T>
void write_pod(std::ostream& out, T v) {
    out.write(reinterpret_cast<const char*>(&v), sizeof(T));
}

template <typename T>
T read_pod(std::istream& in) {
    T v{};
    if (!in.read(reinterpret_cast<char*>(&v), sizeof(T))) {
        throw PyError("ValueError", "corrupted .psbc bytecode file");
    }
    return v;
}

void write_str(std::ostream& out, const std::string& s) {
    uint32_t len = static_cast<uint32_t>(s.size());
    write_pod(out, len);
    if (len > 0) out.write(s.data(), len);
}

std::string read_str(std::istream& in) {
    uint32_t len = read_pod<uint32_t>(in);
    std::string s(len, '\0');
    if (len > 0 && !in.read(s.data(), len)) {
        throw PyError("ValueError", "corrupted string in .psbc");
    }
    return s;
}

enum class ConstTag : uint8_t {
    NONE = 0, BOOL = 1, INT = 2, FLOAT = 3, STRING = 4, BYTES = 5, FUNC = 6, ELLIPSIS = 7, COMPLEX = 8
};

void write_const(std::ostream& out, Value v, const Heap& heap) {
    if (v.is_none()) { write_pod(out, ConstTag::NONE); return; }
    if (v.is_bool()) { write_pod(out, ConstTag::BOOL); write_pod<uint8_t>(out, v.as_bool() ? 1 : 0); return; }
    if (v.is_int()) { write_pod(out, ConstTag::INT); write_pod<int64_t>(out, v.as_int()); return; }
    if (v.is_float()) { write_pod(out, ConstTag::FLOAT); write_pod<double>(out, v.as_float()); return; }
    if (heap.is<StringObj>(v)) { write_pod(out, ConstTag::STRING); write_str(out, heap.get<StringObj>(v).data); return; }
    if (heap.is<BytesObj>(v)) { write_pod(out, ConstTag::BYTES); write_str(out, heap.get<BytesObj>(v).data); return; }
    if (heap.is<EllipsisObj>(v)) { write_pod(out, ConstTag::ELLIPSIS); return; }
    if (heap.is<ComplexObj>(v)) {
        const auto& c = heap.get<ComplexObj>(v);
        write_pod(out, ConstTag::COMPLEX);
        write_pod<double>(out, c.real);
        write_pod<double>(out, c.imag);
        return;
    }
    if (heap.is<FunctionObj>(v)) {
        const auto& fn = heap.get<FunctionObj>(v);
        write_pod(out, ConstTag::FUNC);
        write_str(out, fn.name);
        write_pod<uint32_t>(out, static_cast<uint32_t>(fn.params.size()));
        for (const auto& p : fn.params) write_str(out, p);
        write_pod<uint32_t>(out, static_cast<uint32_t>(fn.defaults.size()));
        for (Value dv : fn.defaults) write_const(out, dv, heap);
        write_pod<uint8_t>(out, fn.has_varargs ? 1 : 0);
        write_pod<uint8_t>(out, fn.has_varkwargs ? 1 : 0);
        write_pod<int32_t>(out, fn.varargs_slot);
        write_pod<int32_t>(out, fn.varkwargs_slot);
        write_pod<uint8_t>(out, fn.is_generator ? 1 : 0);
        write_pod<uint8_t>(out, fn.is_async ? 1 : 0);
        write_pod<uint16_t>(out, fn.local_count);
        fn.chunk->serialize(out, heap);
        return;
    }
    write_pod(out, ConstTag::NONE);
}

Value read_const(std::istream& in, Heap& heap) {
    ConstTag tag = read_pod<ConstTag>(in);
    switch (tag) {
        case ConstTag::NONE: return Value::none();
        case ConstTag::BOOL: return Value::from_bool(read_pod<uint8_t>(in) != 0);
        case ConstTag::INT: return Value::from_int(read_pod<int64_t>(in));
        case ConstTag::FLOAT: return Value::from_float(read_pod<double>(in));
        case ConstTag::STRING: return heap.make_string(read_str(in));
        case ConstTag::BYTES: return heap.make_bytes(read_str(in));
        case ConstTag::ELLIPSIS: return heap.alloc<EllipsisObj>();
        case ConstTag::COMPLEX: {
            double r = read_pod<double>(in);
            double im = read_pod<double>(in);
            return heap.alloc<ComplexObj>(ComplexObj{r, im});
        }
        case ConstTag::FUNC: {
            FunctionObj fn;
            fn.name = read_str(in);
            uint32_t pc = read_pod<uint32_t>(in);
            fn.params.reserve(pc);
            for (uint32_t i = 0; i < pc; ++i) fn.params.push_back(read_str(in));
            uint32_t dc = read_pod<uint32_t>(in);
            fn.defaults.reserve(dc);
            for (uint32_t i = 0; i < dc; ++i) fn.defaults.push_back(read_const(in, heap));
            fn.has_varargs = read_pod<uint8_t>(in) != 0;
            fn.has_varkwargs = read_pod<uint8_t>(in) != 0;
            fn.varargs_slot = read_pod<int32_t>(in);
            fn.varkwargs_slot = read_pod<int32_t>(in);
            fn.is_generator = read_pod<uint8_t>(in) != 0;
            fn.is_async = read_pod<uint8_t>(in) != 0;
            fn.local_count = read_pod<uint16_t>(in);
            fn.chunk = Chunk::deserialize(in, heap);
            return heap.alloc<FunctionObj>(std::move(fn));
        }
    }
    throw PyError("ValueError", "unknown constant tag in .psbc");
}

} // namespace

void Chunk::serialize(std::ostream& out, const Heap& heap) const {
    const char magic[4] = {'P', 'S', 'B', 'C'};
    out.write(magic, 4);
    write_pod<uint16_t>(out, 2); // version
    write_str(out, name);
    write_pod<uint16_t>(out, local_count);

    write_pod<uint32_t>(out, static_cast<uint32_t>(code.size()));
    if (!code.empty()) out.write(reinterpret_cast<const char*>(code.data()), code.size());

    write_pod<uint32_t>(out, static_cast<uint32_t>(lines.size()));
    if (!lines.empty()) out.write(reinterpret_cast<const char*>(lines.data()), lines.size() * sizeof(uint32_t));

    write_pod<uint32_t>(out, static_cast<uint32_t>(names.size()));
    for (const auto& n : names) write_str(out, n);

    write_pod<uint32_t>(out, static_cast<uint32_t>(constants.size()));
    for (Value c : constants) write_const(out, c, heap);
}

std::shared_ptr<Chunk> Chunk::deserialize(std::istream& in, Heap& heap) {
    char magic[4] = {};
    if (!in.read(magic, 4) || std::memcmp(magic, "PSBC", 4) != 0) {
        throw PyError("ValueError", "invalid .psbc bytecode magic header");
    }
    uint16_t ver = read_pod<uint16_t>(in);
    if (ver != 2) throw PyError("ValueError", "unsupported .psbc bytecode version");

    auto ch = std::make_shared<Chunk>();
    ch->name = read_str(in);
    ch->local_count = read_pod<uint16_t>(in);

    uint32_t csz = read_pod<uint32_t>(in);
    ch->code.resize(csz);
    if (csz > 0 && !in.read(reinterpret_cast<char*>(ch->code.data()), csz)) {
        throw PyError("ValueError", "corrupted bytecode stream");
    }

    uint32_t lsz = read_pod<uint32_t>(in);
    ch->lines.resize(lsz);
    if (lsz > 0 && !in.read(reinterpret_cast<char*>(ch->lines.data()), lsz * sizeof(uint32_t))) {
        throw PyError("ValueError", "corrupted line table");
    }

    uint32_t nsz = read_pod<uint32_t>(in);
    ch->names.reserve(nsz);
    for (uint32_t i = 0; i < nsz; ++i) ch->names.push_back(read_str(in));

    uint32_t ksz = read_pod<uint32_t>(in);
    ch->constants.reserve(ksz);
    for (uint32_t i = 0; i < ksz; ++i) ch->constants.push_back(read_const(in, heap));
    return ch;
}

std::string Chunk::disassemble(const Heap& heap) const {
    std::ostringstream out;
    out << "=== Disassembly: " << name << " (locals=" << local_count << ") ===\n";
    size_t i = 0;
    while (i < code.size()) {
        OpCode op = static_cast<OpCode>(code[i]);
        out << std::setw(4) << i << "  L" << std::setw(3) << lines[i] << "  "
            << std::left << std::setw(22) << opcode_name(op) << std::right;
        ++i;
        switch (op) {
            case OpCode::LOAD_CONST: {
                uint16_t idx = read_u16(i); i += 2;
                out << idx << " (" << heap.to_string(constants[idx], true) << ")";
                break;
            }
            case OpCode::LOAD_SMALL_INT: {
                int8_t v = static_cast<int8_t>(code[i++]);
                out << static_cast<int>(v);
                break;
            }
            case OpCode::LOAD_LOCAL:
            case OpCode::STORE_LOCAL:
            case OpCode::LOAD_DEREF:
            case OpCode::STORE_DEREF:
            case OpCode::MAKE_CELL:
            case OpCode::BUILD_LIST:
            case OpCode::BUILD_TUPLE:
            case OpCode::BUILD_SET:
            case OpCode::BUILD_DICT:
            case OpCode::BUILD_STRING:
            case OpCode::LIST_APPEND:
            case OpCode::LIST_EXTEND:
            case OpCode::SET_ADD:
            case OpCode::SET_UPDATE:
            case OpCode::DICT_SET:
            case OpCode::DICT_UPDATE:
            case OpCode::UNPACK_SEQ:
            case OpCode::JUMP:
            case OpCode::JUMP_IF_FALSE:
            case OpCode::JUMP_IF_TRUE:
            case OpCode::JUMP_IF_FALSE_OR_POP:
            case OpCode::JUMP_IF_TRUE_OR_POP:
            case OpCode::FOR_ITER:
            case OpCode::SETUP_TRY: {
                uint16_t v = read_u16(i); i += 2;
                out << v;
                break;
            }
            case OpCode::UNPACK_EX: {
                uint16_t b = read_u16(i); i += 2;
                uint16_t a = read_u16(i); i += 2;
                out << "before=" << b << " after=" << a;
                break;
            }
            case OpCode::MAKE_CLOSURE: {
                uint16_t f = read_u16(i); i += 2;
                uint8_t c = code[i++];
                out << "fn=" << f << " captures=" << static_cast<int>(c);
                break;
            }
            case OpCode::LOAD_GLOBAL:
            case OpCode::STORE_GLOBAL:
            case OpCode::DEL_GLOBAL:
            case OpCode::GET_ATTR:
            case OpCode::SET_ATTR:
            case OpCode::DEL_ATTR:
            case OpCode::FORMAT_VAL:
            case OpCode::MATCH_EXC:
            case OpCode::IMPORT_FROM: {
                uint16_t idx = read_u16(i); i += 2;
                out << idx << " (" << names[idx] << ")";
                break;
            }
            case OpCode::IMPORT: {
                uint16_t idx = read_u16(i); i += 2;
                uint8_t lvl = code[i++];
                out << idx << " (" << names[idx] << ") level=" << static_cast<int>(lvl);
                break;
            }
            case OpCode::ADD_LOCAL_IMM: {
                uint16_t slot = read_u16(i); i += 2;
                int8_t delta = static_cast<int8_t>(code[i++]);
                out << "slot=" << slot << " delta=" << static_cast<int>(delta);
                break;
            }
            case OpCode::FOR_RANGE_CHECK:
            case OpCode::FOR_RANGE_NEXT1: {
                uint16_t v = read_u16(i); i += 2;
                uint16_t s = read_u16(i); i += 2;
                uint16_t j = read_u16(i); i += 2;
                out << "var=" << v << " stop=" << s << " target=" << j;
                break;
            }
            case OpCode::CALL:
            case OpCode::ASSERT:
            case OpCode::SET_DEFAULTS: {
                uint8_t a = code[i++];
                out << static_cast<int>(a);
                break;
            }
            case OpCode::CALL_KW: {
                uint8_t a = code[i++];
                uint8_t k = code[i++];
                out << "argc=" << static_cast<int>(a) << " kwargc=" << static_cast<int>(k);
                break;
            }
            case OpCode::MAKE_CLASS: {
                uint16_t n = read_u16(i); i += 2;
                uint8_t bc = code[i++];
                uint16_t mc = read_u16(i); i += 2;
                uint16_t ac = read_u16(i); i += 2;
                out << names[n] << " bases=" << static_cast<int>(bc)
                    << " methods=" << mc << " attrs=" << ac;
                break;
            }
            default:
                break;
        }
        out << "\n";
    }
    return out.str();
}

} // namespace pysafe
