#include "native_encoding.h"
#include "native_ops.h"
#include "native_pins.h"
#include "native_machine.h"
#include "native_target.h"
#include "numeric.h"
#include "rows.h"
#include "rest_pack_layout.h"
#include "text_view_list_layout.h"

static Cold *slow_path(Encoder *e, Instruction *op, Reason reason) {
    if (reason && e->cold && e->cold->reason == reason && e->cold->upper_dirty == e->upper_dirty &&
        e->cold->op->pins == op->pins &&
        e->cold->op->token->line == op->token->line && e->cold->op->target == op->target)
        return e->cold;
    Cold *c = allocate(sizeof(Cold));
    c->op = op;
    c->reason = reason;
    c->upper_dirty = e->upper_dirty;
    c->next = e->cold;
    e->cold = c;
    return c;
}

static void immediate(Encoder *e, unsigned reg, uint64_t value) {
    if (short_code(e->encoding) && signed_bits(value) >= INT8_MIN && signed_bits(value) <= INT8_MAX) {
        encode(e, 0x6a, (unsigned char)value);
        if (reg >= 8) byte(e, 0x41);
        byte(e, 0x58 | (reg & 7));
    } else if (value <= UINT32_MAX) {
        if (reg >= 8) byte(e, 0x41);
        byte(e, 0xb8 | (reg & 7));
        word(e, (uint32_t)value);
    } else if (signed_bits(value) >= INT32_MIN && signed_bits(value) <= INT32_MAX) {
        encode(e, reg >= 8 ? 0x49 : 0x48, 0xc7, 0xc0 | (reg & 7));
        word(e, (uint32_t)value);
    } else {
        encode(e, reg >= 8 ? 0x49 : 0x48, 0xb8 | (reg & 7));
        append(&e->code, &value, 8);
    }
}

void load_constant(Encoder *e, unsigned reg, uint64_t value) {
    if (value) immediate(e, reg, value);
    else {
        if (reg >= 8) byte(e, 0x45);
        encode(e, 0x31, operands(reg, reg));
    }
}

static void element_address(Encoder *e, unsigned reg, unsigned pointer, int scale, unsigned offset) {
    unsigned base = pointer & 7;
    bool sib = scale >= 0 || base == SP;
    unsigned mode = offset > 127 ? 0x80 : offset || base == BP ? 0x40 : 0;
    byte(e, mode | ((reg & 7) << 3) | (sib ? SP : base));
    if (sib) byte(e, (scale >= 0 ? (scale << 6) | (CX << 3) : SP << 3) | base);
    if (mode == 0x40) byte(e, (unsigned char)offset);
    if (mode == 0x80) word(e, offset);
}

static void rex(Encoder *e, bool wide, unsigned reg, unsigned base) {
    if (wide || reg >= 8 || base >= 8)
        byte(e, 0x40 | (wide ? 8 : 0) | (reg >= 8 ? 4 : 0) | (base >= 8));
}

static void copy_register(Encoder *e, unsigned dst, unsigned src, bool wide) {
    if (dst == src) return;
    rex(e, wide, src, dst);
    encode(e, 0x89, operands(src, dst));
}

static void extend(Encoder *e, unsigned dst, unsigned src) {
    if (dst == AX && src == AX && short_code(e->encoding)) {
        encode(e, 0x48, 0x98);
        return;
    }
    rex(e, true, dst, src);
    encode(e, 0x63, operands(dst, src));
}

void move_scalar(Encoder *e, unsigned dst, unsigned src, bool narrow) {
    if (narrow) extend(e, dst, src);
    else copy_register(e, dst, src, true);
}

static void stack_operand(Encoder *e, unsigned opcode, unsigned reg, unsigned offset, bool wide) {
    rex(e, wide, reg, e->frame_base);
    byte(e, opcode);
    frame_bytes(e, reg, offset);
}

static void memory(Encoder *e, unsigned opcode, unsigned reg, unsigned offset) {
    stack_operand(e, opcode, reg, offset, true);
}

void preserve_pins(Encoder *e, unsigned pins, bool restore) {
    while (pins) {
        unsigned k = (unsigned)__builtin_ctz(pins);
        int slot = e->function->pin_slots[k];
        memory(e, restore ? 0x8b : 0x89, physical_register(k), displacement(e, slot));
        pins &= pins - 1;
    }
}

static void load(Encoder *e, unsigned reg, int slot, bool wide) {
    if (e->frame_mode == TYPED_BORROWED_SPILLS && typed_text_argument(e->function, slot - 1)) {
        if (!wide) fatal("narrow load of borrowed whole text");
        encode(e, reg >= 8 ? 0x4c : 0x48, 0x8b);
        address_bytes(e, BX, reg, (unsigned)typed_argument_packet_offset(typed_pair_arguments(e->function), (size_t)slot - 1));
        return;
    }
    Storage v = e->function->storage[slot];
    if (v.reg == IMMEDIATE) load_constant(e, reg, wide ? v.immediate : (uint32_t)v.immediate);
    else if (v.narrow && wide) extend(e, reg, v.reg);
    else if (v.reg) copy_register(e, reg, v.reg, wide);
    else stack_operand(e, 0x8b, reg, displacement(e, slot), wide);
}

void load_scalar(Encoder *e, unsigned reg, int slot) {
    load(e, reg, slot, true);
}

static unsigned operand(Encoder *e, unsigned scratch, int slot, bool wide) {
    Storage v = e->function->storage[slot];
    if (v.reg && v.reg != IMMEDIATE && (!v.narrow || !wide)) return v.reg;
    load(e, scratch, slot, wide);
    return scratch;
}

void store_scalar(Encoder *e, int slot, unsigned reg) {
    Storage v = e->function->storage[slot];
    if (v.reg == IMMEDIATE) fatal("invalid write to immediate");
    if (v.reg) copy_register(e, v.reg, reg, !v.narrow);
    else memory(e, 0x89, reg, displacement(e, slot));
}

static void normalize_ax(Encoder *e, Type type) {
    switch (unqualified(type) & ~WRAP) {
    case I8: encode(e, 0x48, 0x0f, 0xbe, 0xc0); break;
    case U8: encode(e, 0x0f, 0xb6, 0xc0); break;
    case I16: encode(e, 0x48, 0x0f, 0xbf, 0xc0); break;
    case U16: encode(e, 0x0f, 0xb7, 0xc0); break;
    case I32: encode(e, 0x48, 0x63, 0xc0); break;
    case U32: encode(e, 0x89, 0xc0); break;
    default: break;
    }
}

void load_real(Encoder *e, unsigned dst, int slot, bool single) {
    if (e->scalar) {
        unsigned reg = scalar_real(e, slot, single);
        if (reg) {
            if (reg != dst) xmm(e, false, 0, 0x28, dst, 0, reg);
            return;
        }
    }
    Storage loc = e->function->storage[slot];
    if (!loc.reg) {
        vector_frame(e, false, 3, single ? 0x5a : 0x10, dst, displacement(e, slot));
        return;
    }
    if (single && loc.reg == IMMEDIATE) {
        float value = (float)real_bits(loc.immediate);
        uint32_t bits;
        memcpy(&bits, &value, sizeof(bits));
        immediate(e, AX, bits);
        xmm(e, false, 1, 0x6e, dst, 0, AX);
        return;
    }
    unsigned reg = operand(e, AX, slot, true);
    xmm(e, true, 1, 0x6e, dst, 0, reg);
    if (single) xmm(e, false, 3, 0x5a, dst, dst, dst);
}

void store_real(Encoder *e, int slot, unsigned src, bool single) {
    if (e->scalar) {
        unsigned dst = scalar_real(e, slot, single);
        if (dst) {
            if (src != dst) xmm(e, false, 0, 0x28, dst, 0, src);
            return;
        }
    }
    if (single) {
        xmm(e, false, 2, 0x5a, 6, src, src);
        src = 6;
    }
    unsigned reg = e->function->storage[slot].reg;
    if (reg == IMMEDIATE) fatal("invalid write to immediate");
    if (!reg) {
        vector_frame(e, false, 3, 0x11, src, displacement(e, slot));
        return;
    }
    xmm(e, true, 1, 0x7e, src, 0, reg);
}

static void reciprocal(Encoder *e, Instruction *op, Type type, bool single) {
    double value = 1.0 / as_real(type, op->divisor);
    if (single) {
        float narrowed = (float)value;
        uint32_t bits;
        memcpy(&bits, &narrowed, sizeof(bits));
        immediate(e, AX, bits);
    } else immediate(e, AX, bits_real(value));
    xmm(e, !single, 1, 0x6e, 1, 0, AX);
}

static unsigned real_operand(Encoder *e, unsigned scratch, int slot, bool single) {
    unsigned reg = e->scalar ? scalar_real(e, slot, single) : 0;
    if (reg) return reg;
    load_real(e, scratch, slot, single);
    return scratch;
}

static void real_intrinsic(Encoder *e, Instruction *op, Intrinsic kind) {
    bool single = unqualified(op->imm & 255) == F32;
    unsigned dst = e->scalar ? scalar_real(e, op->dst, single) : 0;
    if (kind == SQUARE_ROOT) {
        unsigned src = real_operand(e, 0, op->a, single);
        xmm(e, false, single ? 2 : 3, 0x51, dst, src, src);
    } else {
        unsigned b = real_operand(e, 1, op->b, single);
        unsigned c = real_operand(e, 2, op->c, single);
        if (dst && (dst == b || dst == c) && dst != scalar_real(e, op->a, single)) dst = 0;
        load_real(e, dst, op->a, single);
        if (evex_only(e->encoding)) evex_scalar(e, 2, !single, 1, 0xa9, dst, b, c);
        else {
            e->features |= ISA_FMA;
            vex(e, false, !single, 2, 1, 0xa9, dst, b, c);
        }
    }
    store_real(e, op->dst, dst, single);
}

static void floating_math(Encoder *e, Instruction *op, Type type, Operator kind) {
    static const unsigned char code[] = {[ADD] = 0x58, [SUB] = 0x5c, [MUL] = 0x59, [DIV] = 0x5e};
    if (kind == POS || kind == NEG) {
        load_scalar(e, AX, op->a);
        if (kind == NEG) encode(e, 0x48, 0x0f, 0xba, 0xf8, 63);
        store_scalar(e, op->dst, AX);
        return;
    }
    bool single = unqualified(type) == F32;
    unsigned dst = e->scalar ? scalar_real(e, op->dst, single) : 0;
    unsigned rhs = 1;
    if (op->form == CONSTANT_DIVISOR) {
        reciprocal(e, op, type, single);
        kind = MUL;
    } else rhs = real_operand(e, 1, op->b, single);
    unsigned lhs;
    if (vex_only(e->encoding) || evex_only(e->encoding)) lhs = real_operand(e, 0, op->a, single);
    else {
        if (dst && dst == rhs && dst != scalar_real(e, op->a, single)) dst = 0;
        load_real(e, dst, op->a, single);
        lhs = dst;
    }
    xmm(e, false, single ? 2 : 3, code[kind], dst, lhs, rhs);
    store_real(e, op->dst, dst, single);
}

static bool short_immediate(uint64_t bits, bool wide) {
    int64_t value = wide ? signed_bits(bits) : (int32_t)bits;
    return value >= INT8_MIN && value <= INT8_MAX;
}

static bool encodable(Storage v, bool wide) {
    if (v.reg != IMMEDIATE) return false;
    return !wide || (signed_bits(v.immediate) >= INT32_MIN && signed_bits(v.immediate) <= INT32_MAX);
}

static void binary_immediate(Encoder *e, unsigned dst, unsigned digit, uint64_t bits, bool wide) {
    bool small = short_immediate(bits, wide);
    rex(e, wide, digit, dst);
    if (short_code(e->encoding) && dst == AX && !small) byte(e, (digit << 3) | 5);
    else encode(e, small ? 0x83 : 0x81, operands(digit, dst));
    if (small) byte(e, (unsigned char)bits);
    else word(e, (uint32_t)bits);
}

static Reason overflow(Instruction *op) {
    return op->reasons & ABSENT_MASK ? R_ABSENT : op->reasons & (1u << P_OVERFLOW) ? P_OVERFLOW : R_OK;
}

static void small_result(Encoder *e, Instruction *op, Type type) {
    Reason checked = overflow(op);
    if (checked) copy_register(e, DX, AX, false);
    normalize_ax(e, type);
    if (checked) {
        encode(e, 0x39, 0xc2);
        branch(e, 0x85, &slow_path(e, op, checked)->start);
    }
}

static void unsigned_ratio(Encoder *e, uint64_t divisor, bool small, bool remainder) {
    if (divisor > INT64_MAX) {
        immediate(e, DX, divisor);
        if (remainder) {
            copy_register(e, CX, AX, true);
            encode(e, 0x48, 0x29, 0xd0, 0x48, 0x0f, 0x42, 0xc1);
        } else encode(e, 0x48, 0x39, 0xd0, 0x0f, 0x93, 0xc0, 0x0f, 0xb6, 0xc0);
        return;
    }
    if (!small || remainder) copy_register(e, CX, AX, true);
    immediate(e, DX, UINT64_MAX / divisor + small);
    encode(e, 0x48, 0xf7, 0xe2);
    if (!small || remainder) {
        if (divisor <= INT32_MAX) {
            bool tiny = divisor <= INT8_MAX;
            encode(e, 0x48, tiny ? 0x6b : 0x69, 0xc2);
            if (tiny) byte(e, divisor);
            else word(e, (uint32_t)divisor);
        } else {
            immediate(e, AX, divisor);
            encode(e, 0x48, 0x0f, 0xaf, 0xc2);
        }
        encode(e, 0x48, 0x29, 0xc1);
    }
    if (small) copy_register(e, AX, remainder ? CX : DX, true);
    else if (remainder) {
        immediate(e, AX, divisor);
        encode(e, 0x48, 0x29, 0xc1, 0x48, 0x19, 0xd2, 0x48, 0x21, 0xd0, 0x48, 0x01, 0xc8);
    } else {
        if (divisor <= INT32_MAX) binary_immediate(e, CX, 7, divisor, true);
        else {
            immediate(e, AX, divisor);
            encode(e, 0x48, 0x39, 0xc1);
        }
        encode(e, 0x48, 0x83, 0xda, 0xff, 0x48, 0x89, 0xd0);
    }
}

static void constant_division(Encoder *e, Instruction *op, Type type, bool remainder) {
    bool uns = unsigned_type(type);
    bool neg = negative(type, op->divisor);
    uint64_t divisor = neg ? -op->divisor : op->divisor;
    unsigned bits = width(type);
    if (divisor == 1) {
        if (remainder) encode(e, 0x31, 0xc0);
        else if (neg) {
            if (bits == 64) byte(e, 0x48);
            encode(e, 0xf7, 0xd8);
            if (bits < 32) small_result(e, op, type);
            else {
                if (overflow(op)) branch(e, 0x80, &slow_path(e, op, P_OVERFLOW)->start);
                if (bits == 32 && !e->function->storage[op->dst].narrow) extend(e, AX, AX);
            }
        }
        return;
    }
    bool power = !(divisor & (divisor - 1));
    if (power && remainder) {
        if (neg) encode(e, 0x48, 0xf7, 0xd8);
        if (divisor - 1 <= INT32_MAX) binary_immediate(e, AX, 4, divisor - 1, true);
        else {
            immediate(e, CX, divisor - 1);
            encode(e, 0x48, 0x21, 0xc8);
        }
        if (neg) encode(e, 0x48, 0xf7, 0xd8);
        return;
    }
    if (power && !neg) {
        encode(e, 0x48, 0xc1, uns ? 0xe8 : 0xf8, __builtin_ctzll(divisor));
        return;
    }
    if (!uns) {
        if (neg) encode(e, 0x31, 0xf6, 0x48, 0xf7, 0xd8, 0x40, 0x0f, 0x9c, 0xc6, 0x48, 0xf7, 0xde);
        else encode(e, 0x48, 0x89, 0xc6, 0x48, 0xc1, 0xfe, 63);
        encode(e, 0x48, 0x31, 0xf0);
    }
    if (power) encode(e, 0x48, 0xc1, 0xe8, __builtin_ctzll(divisor));
    else unsigned_ratio(e, divisor, bits <= 32, remainder);
    if (uns) return;
    if (!remainder) encode(e, 0x48, 0x31, 0xf0);
    else {
        immediate(e, DX, divisor - 1);
        encode(e, 0x48, 0x29, 0xc2, 0x48, 0x85, 0xf6, 0x48, 0x0f, 0x48, 0xc2);
        if (neg) encode(e, 0x48, 0xf7, 0xd8);
    }
}

static void division(Encoder *e, Instruction *op, Type type, Operator kind) {
    unsigned bits = width(type);
    bool wide = bits == 64;
    bool uns = unsigned_type(type);
    bool constant = op->form == CONSTANT_DIVISOR;
    load(e, AX, op->a, wide || kind == DIV || constant);
    if (constant && kind != DIV) {
        constant_division(e, op, type, kind == MOD);
        return;
    }
    if (!constant) load(e, CX, op->b, wide || kind == DIV);
    if (op->reasons & (1u << P_ZERO)) {
        if (wide) byte(e, 0x48);
        encode(e, 0x85, 0xc9);
        branch(e, 0x84, &slow_path(e, op, P_ZERO)->start);
    }
    if (kind == DIV) {
        xmm(e, true, 3, 0x2a, 0, 0, AX);
        if (constant) reciprocal(e, op, type, false);
        else xmm(e, true, 3, 0x2a, 1, 1, CX);
        xmm(e, false, 3, constant ? 0x59 : 0x5e, 0, 0, 1);
        if (bits <= 16) {
            xmm(e, false, 3, 0x5a, 0, 0, 0);
            xmm(e, false, 2, 0x5a, 0, 0, 0);
        }
        xmm(e, true, 1, 0x7e, 0, 0, AX);
        return;
    }
    if (uns) {
        encode(e, 0x31, 0xd2);
        if (wide) byte(e, 0x48);
        encode(e, 0xf7, 0xf1);
        if (kind == MOD) copy_register(e, AX, DX, wide);
        return;
    }
    Label *done = NULL;
    Storage divisor = e->function->storage[op->b];
    if (bits >= 32 && (divisor.reg != IMMEDIATE || divisor.immediate == UINT64_MAX)) {
        done = allocate(sizeof(Label));
        Label *ordinary = allocate(sizeof(Label));
        binary_immediate(e, CX, 7, UINT64_MAX, wide);
        branch(e, 0x85, ordinary);
        if (kind == MOD) encode(e, 0x31, 0xc0);
        else {
            if (wide) byte(e, 0x48);
            encode(e, 0xf7, 0xd8);
            if (op->reasons & (1u << P_OVERFLOW))
                branch(e, 0x80, &slow_path(e, op, P_OVERFLOW)->start);
        }
        branch(e, 0, done);
        mark(e, ordinary);
    }
    if (wide) byte(e, 0x48);
    byte(e, 0x99);
    if (wide) byte(e, 0x48);
    encode(e, 0xf7, 0xf9);
    copy_register(e, SI, DX, wide);
    if (wide) byte(e, 0x48);
    encode(e, 0x31, 0xce);
    if (wide) byte(e, 0x48);
    encode(e, 0xc1, 0xfe, wide ? 63 : 31);
    if (kind == MOD) {
        if (wide) byte(e, 0x48);
        encode(e, 0x21, 0xce);
        copy_register(e, AX, DX, wide);
    }
    if (wide) byte(e, 0x48);
    encode(e, 0x85, 0xd2);
    if (wide) byte(e, 0x48);
    encode(e, 0x0f, 0x44, 0xf2);
    if (wide) byte(e, 0x48);
    encode(e, 0x01, 0xf0);
    if (done) mark(e, done);
    if (bits < 32) small_result(e, op, type);
    else if (!wide && !e->function->storage[op->dst].narrow) extend(e, AX, AX);
}

static unsigned bmi2_shift(Encoder *e, Instruction *op, Type type, Operator kind) {
    e->features |= ISA_BMI2;
    unsigned bits = width(type);
    bool wide = bits == 64;
    unsigned src = operand(e, AX, op->a, wide);
    unsigned count = operand(e, CX, op->b, wide);
    if (op->reasons & (1u << P_SHIFT)) {
        binary_immediate(e, count, 7, bits, wide);
        branch(e, 0x83, &slow_path(e, op, P_SHIFT)->start);
    } else if (bits < 32) {
        copy_register(e, CX, count, false);
        binary_immediate(e, CX, 4, bits - 1, false);
        count = CX;
    }
    Storage out = e->function->storage[op->dst];
    unsigned dst = bits < 32 ? AX : out.reg;
    bool check = bits >= 32 && (op->reasons & (1u << P_OVERFLOW));
    if (check && (dst == src || dst == count)) dst = DX;
    unsigned right = unsigned_type(type) ? 3 : 2;
    vex(e, false, wide, 2, kind == LEFT ? 1 : right, 0xf7, dst, count, src);
    if (check) {
        vex(e, false, wide, 2, right, 0xf7, SI, count, dst);
        rex(e, wide, src, SI);
        encode(e, 0x39, operands(src, SI));
        branch(e, 0x85, &slow_path(e, op, P_OVERFLOW)->start);
    }
    if (bits < 32) small_result(e, op, type);
    if (bits == 32 && !unsigned_type(type) && !out.narrow) extend(e, dst, dst);
    return dst;
}

static void shift(Encoder *e, Instruction *op, Type type, Operator kind) {
    unsigned bits = width(type);
    bool wide = bits == 64;
    bool checked = (op->reasons & (1u << P_OVERFLOW)) != 0;
    unsigned reverse = unsigned_type(type) ? 5 : 7;
    load(e, AX, op->a, wide);
    load(e, CX, op->b, wide);
    if (op->reasons & (1u << P_SHIFT)) {
        binary_immediate(e, CX, 7, bits, wide);
        branch(e, 0x83, &slow_path(e, op, P_SHIFT)->start);
    } else if (bits < 32) binary_immediate(e, CX, 4, bits - 1, false);
    if (checked && bits >= 32) copy_register(e, DX, AX, wide);
    if (wide) byte(e, 0x48);
    encode(e, 0xd3, operands(kind == LEFT ? 4 : reverse, AX));
    if (bits < 32) {
        small_result(e, op, type);
        return;
    }
    if (checked) {
        copy_register(e, SI, AX, wide);
        if (wide) byte(e, 0x48);
        encode(e, 0xd3, operands(reverse, SI));
        if (wide) byte(e, 0x48);
        encode(e, 0x39, 0xd6);
        branch(e, 0x85, &slow_path(e, op, P_OVERFLOW)->start);
    }
    if (!wide && !unsigned_type(type) && !e->function->storage[op->dst].narrow) extend(e, AX, AX);
}

static void lea(Encoder *e, bool wide, unsigned dst, int base, unsigned index, unsigned scale, int32_t addend) {
    unsigned low = base < 0 ? BP : ((unsigned)base & 7);
    unsigned mode = base < 0 || (!addend && low != BP) ? 0 : short_immediate((uint32_t)addend, false) ? 1 : 2;
    unsigned ext = (wide << 3) | ((dst >> 3) << 2) | ((index >> 3) << 1) | (base >= 8);
    bool sib = index != SP || low == SP;
    if (ext) byte(e, 0x40 | ext);
    encode(e, 0x8d, (mode << 6) | ((dst & 7) << 3) | (sib ? SP : low));
    if (sib) byte(e, (scale << 6) | ((index & 7) << 3) | low);
    if (mode == 1) byte(e, (unsigned char)addend);
    else if (mode == 2 || base < 0) word(e, (uint32_t)addend);
}

static void check_constant(Encoder *e, unsigned reg, bool wide, uint64_t value, bool add) {
    if (!wide || signed_bits(value) == (int32_t)value) {
        binary_immediate(e, reg, add ? 0 : 7, value, wide);
    } else {
        immediate(e, CX, value);
        rex(e, wide, CX, reg);
        encode(e, add ? 0x01 : 0x39, operands(CX, reg));
    }
}

static unsigned lea_sum(Encoder *e, Instruction *op, Type type, unsigned left, unsigned dst, Reason check) {
    bool wide = width(type) == 64;
    bool uns = unsigned_type(type);
    Storage rhs = e->function->storage[op->b];
    if (encodable(rhs, wide)) {
        uint64_t n = rhs.immediate;
        if (check && n) {
            bool neg = negative(type, n);
            check_constant(e, left, wide, (neg ? -negative_limit(type) : maximum(type)) - n, false);
            branch(e, uns ? 0x87 : neg ? 0x8c : 0x8f, &slow_path(e, op, check)->start);
        }
        lea(e, wide, dst, (int)left, SP, 0, (int32_t)n);
        return dst;
    }
    unsigned right = operand(e, CX, op->b, wide);
    if (check && (dst == left || dst == right || (!uns && dst == AX))) dst = DX;
    lea(e, wide, dst, (int)left, right, 0, 0);
    if (check) {
        if (uns) {
            rex(e, wide, left, dst);
            encode(e, 0x39, operands(left, dst));
        } else {
            copy_register(e, AX, left, wide);
            copy_register(e, CX, right, wide);
            rex(e, wide, dst, AX);
            encode(e, 0x31, operands(dst, AX));
            rex(e, wide, dst, CX);
            encode(e, 0x31, operands(dst, CX));
            rex(e, wide, AX, CX);
            encode(e, 0x85, operands(AX, CX));
        }
        branch(e, uns ? 0x82 : 0x88, &slow_path(e, op, check)->start);
    }
    return dst;
}

static unsigned selected_math(Encoder *e, Instruction *op, Type type) {
    unsigned bits = width(type);
    bool wide = bits == 64;
    unsigned form = op->form;
    Storage out = e->function->storage[op->dst];
    unsigned dst = bits < 32 ? AX : out.reg;
    unsigned left = operand(e, AX, op->a, wide);
    Reason check = bits < 32 ? R_OK : overflow(op);
    if (form == LEA_ADD) dst = lea_sum(e, op, type, left, dst, check);
    else {
        bool shift = form >= SHIFT_FORM;
        if (check) {
            uint64_t factor = shift ? UINT64_C(1) << (form - SHIFT_FORM) : form;
            uint64_t bias = negative_limit(type) / factor;
            unsigned test = bias ? DX : left;
            if (bias) {
                copy_register(e, test, left, wide);
                check_constant(e, test, wide, bias, true);
            }
            check_constant(e, test, wide, maximum(type) / factor + bias, false);
            branch(e, 0x87, &slow_path(e, op, check)->start);
        }
        if (shift) {
            unsigned amount = form - SHIFT_FORM;
            copy_register(e, dst, left, wide);
            rex(e, wide, 4, dst);
            encode(e, amount == 1 ? 0xd1 : 0xc1, operands(4, dst));
            if (amount != 1) byte(e, amount);
        } else {
            bool base = form == 2 || (form & 1);
            unsigned scale = (unsigned)__builtin_ctz(form - base);
            lea(e, wide, dst, base ? (int)left : -1, left, scale, 0);
        }
    }
    if (bits < 32) small_result(e, op, type);
    if (bits == 32 && !unsigned_type(type) && !out.narrow) extend(e, dst, dst);
    return dst;
}

static unsigned math(Encoder *e, Instruction *op, Operator kind) {
    Type type = op->imm & 255;
    if (op->form == BMI2_SHIFT) return bmi2_shift(e, op, type, kind);
    if (op->form && op->form != CONSTANT_DIVISOR) return selected_math(e, op, type);
    if (kind == NOT) {
        load(e, AX, op->a, false);
        encode(e, 0x83, 0xf0, 1);
        return AX;
    }
    if (kind == DIV || kind == MOD || kind == FLOOR_DIV) {
        division(e, op, type, kind);
        return AX;
    }
    if (kind == LEFT || kind == RIGHT) {
        shift(e, op, type, kind);
        return AX;
    }
    Reason check = overflow(op);
    bool uns = unsigned_type(type);
    unsigned bits = width(type);
    bool wide = bits != 32;
    static const unsigned char code[] = {
        [ADD] = 0x01, [SUB] = 0x29, [BIT_AND] = 0x21, [BIT_OR] = 0x09, [BIT_XOR] = 0x31
    };
    Storage *slots = e->function->storage;
    Storage out = slots[op->dst], rhs = slots[op->b];
    int lhs = op->a;
    if (slots[lhs].memory_operand) {
        rhs = slots[lhs];
        lhs = op->b;
    }
    bool multiply_high = kind == MUL && uns && check && bits >= 32;
    unsigned right_reg = rhs.memory_operand ? slots[rhs.address.base].reg : rhs.reg;
    unsigned dst = bits >= 32 && !multiply_high && out.reg != right_reg ? out.reg : AX;
    if (rhs.memory_operand) {
        unsigned pointer = operand(e, CX, rhs.address.base, true);
        load(e, dst, lhs, wide);
        unsigned field = multiply_high ? 4 : dst;
        rex(e, wide, field, pointer);
        if (multiply_high) byte(e, 0xf7);
        else if (kind == MUL) encode(e, 0x0f, 0xaf);
        else if (kind <= BIT_XOR && code[kind]) byte(e, code[kind] + 2);
        else fatal("invalid memory arithmetic operation");
        element_address(e, field, pointer, -1, rhs.address.displacement);
    } else if (kind == MUL && !multiply_high && encodable(rhs, wide)) {
        unsigned left = operand(e, AX, op->a, wide);
        bool small = short_immediate(rhs.immediate, wide);
        rex(e, wide, dst, left);
        encode(e, small ? 0x6b : 0x69, operands(dst, left));
        if (small) byte(e, (unsigned char)rhs.immediate);
        else word(e, (uint32_t)rhs.immediate);
    } else {
        load(e, dst, op->a, wide);
        if (kind == NEG || kind == INVERT) {
            rex(e, wide, 0, dst);
            encode(e, 0xf7, operands(kind == NEG ? 3 : 2, dst));
        } else if (kind == MUL) {
            unsigned right = operand(e, CX, op->b, wide);
            if (multiply_high) {
                rex(e, wide, 4, right);
                encode(e, 0xf7, operands(4, right));
            } else {
                rex(e, wide, dst, right);
                encode(e, 0x0f, 0xaf, operands(dst, right));
            }
        } else if (kind != POS) {
            if (kind > BIT_XOR || !code[kind]) fatal("invalid native integer operation");
            if (encodable(rhs, wide)) binary_immediate(e, dst, code[kind] >> 3, rhs.immediate, wide);
            else {
                unsigned right = operand(e, CX, op->b, wide);
                rex(e, wide, right, dst);
                encode(e, code[kind], operands(right, dst));
            }
        }
    }
    if (check && bits >= 32) branch(e, uns ? 0x82 : 0x80, &slow_path(e, op, check)->start);
    if (bits == 32 && !uns && !out.narrow) extend(e, dst, dst);
    if (bits < 32) small_result(e, op, type);
    return dst;
}

static void comparison(Encoder *e, Instruction *op) {
    static const unsigned char signed_code[] = {0x94, 0x95, 0x9c, 0x9e, 0x9f, 0x9d};
    static const unsigned char unsigned_code[] = {0x94, 0x95, 0x92, 0x96, 0x97, 0x93};
    unsigned index = ((op->imm >> 8) & 255) - EQ;
    if (index >= sizeof(signed_code)) fatal("invalid native comparison");
    Type type = op->imm & 255;
    if (floating(type)) {
        unsigned relation = index + EQ;
        bool reverse = relation == GT || relation == GE;
        bool single = e->scalar && unqualified(type) == F32;
        unsigned predicate = relation == NE ? 4 : relation == EQ ? 0 : relation == GT || relation == LT ? 1 : 2;
        load_real(e, 0, reverse ? op->b : op->a, single);
        unsigned rhs = real_operand(e, 1, reverse ? op->a : op->b, single);
        if (evex_only(e->encoding)) {
            evex_scalar(e, 1, !single, single ? 2 : 3, 0xc2, 1, 0, rhs);
            encode(e, predicate, 0xc5, 0xf8, 0x93, 0xc1);
            return;
        }
        xmm(e, false, single ? 2 : 3, 0xc2, 0, 0, rhs);
        byte(e, predicate);
        xmm(e, false, 1, 0x7e, 0, 0, AX);
        encode(e, 0xf7, 0xd8);
        return;
    }
    unsigned code = unsigned_type(type) ? unsigned_code[index] : signed_code[index];
    bool wide = integer(type) && width(type) == 64;
    unsigned left = operand(e, AX, op->a, wide);
    Storage right = e->function->storage[op->b];
    if (encodable(right, wide)) binary_immediate(e, left, 7, right.immediate, wide);
    else if (!right.reg) stack_operand(e, 0x3b, left, displacement(e, op->b), wide);
    else {
        unsigned reg = operand(e, CX, op->b, wide);
        rex(e, wide, reg, left);
        encode(e, 0x39, operands(reg, left));
    }
    if (op->op == IF_COMPARE) branch(e, code - 0x10, op->target);
    else encode(e, 0x0f, code, 0xc0, 0x0f, 0xb6, 0xc0);
}

static void real_register_to(Encoder *e, Type source, Type target, unsigned dst, bool native) {
    bool single = unqualified(target) == F32;
    if (floating(source)) {
        if (!single) return;
        xmm(e, true, 1, 0x6e, dst, 0, AX);
        xmm(e, false, 3, 0x5a, dst, dst, dst);
    } else {
        unsigned prefix = single ? 2 : 3;
        Label *done = NULL;
        if (unsigned_type(source) && width(source) == 64) {
            Label *small = allocate(sizeof(Label));
            done = allocate(sizeof(Label));
            encode(e, 0x48, 0x85, 0xc0);
            branch(e, 0x89, small);
            encode(e, 0x48, 0x89, 0xc1, 0x48, 0xd1, 0xe8, 0x83, 0xe1, 1, 0x48, 0x09, 0xc8);
            xmm(e, true, prefix, 0x2a, dst, dst, AX);
            xmm(e, false, prefix, 0x58, dst, dst, dst);
            branch(e, 0, done);
            mark(e, small);
        }
        xmm(e, true, prefix, 0x2a, dst, dst, AX);
        if (done) mark(e, done);
    }
    if (single && !native) xmm(e, false, 2, 0x5a, dst, dst, dst);
}

static void real_register(Encoder *e, Type source, Type target) {
    real_register_to(e, source, target, 0, false);
}

static void to_real(Encoder *e, Type source, Type target) {
    if (floating(source) && unqualified(target) != F32) return;
    real_register(e, source, target);
    xmm(e, true, 1, 0x7e, 0, 0, AX);
}

static void float_boundary(Encoder *e, double value) {
    immediate(e, CX, bits_real(value));
    xmm(e, true, 1, 0x6e, 1, 0, CX);
    xmm(e, false, 1, 0x2e, 0, 0, 1);
}

static void from_real(Encoder *e, Type target, Label *failure, bool root) {
    xmm(e, true, 1, 0x6e, 0, 0, AX);
    if (!(target & WRAP) && width(target) < 64) {
        xmm(e, true, 3, 0x2c, AX, 0, 0);
        return;
    }
    bool full = (target & WRAP) || unsigned_type(target);
    float_boundary(e, root ? 0.0 : !(target & WRAP) && full ? -1.0 : -0x1p63);
    branch(e, !root && !(target & WRAP) && full ? 0x86 : 0x82, failure);
    float_boundary(e, 0x1p63);
    if (!full) {
        branch(e, 0x83, failure);
        xmm(e, true, 3, 0x2c, AX, 0, 0);
        return;
    }
    Label *small = allocate(sizeof(Label));
    Label *done = allocate(sizeof(Label));
    branch(e, 0x82, small);
    xmm(e, false, 3, 0x5c, 0, 0, 1);
    xmm(e, false, 1, 0x2e, 0, 0, 1);
    branch(e, 0x83, failure);
    xmm(e, true, 3, 0x2c, AX, 0, 0);
    encode(e, 0x48, 0x0f, 0xba, 0xf8, 63);
    branch(e, 0, done);
    mark(e, small);
    xmm(e, true, 3, 0x2c, AX, 0, 0);
    mark(e, done);
}

static void copy_scalar(Encoder *e, Instruction *op) {
    Storage out = e->function->storage[op->dst];
    if (out.reg) load(e, out.reg, op->a, !out.narrow);
    else store_scalar(e, op->dst, operand(e, AX, op->a, true));
}

static void convert_scalar(Encoder *e, Instruction *op) {
    Type source = op->imm & 255, target = op->imm >> 8;
    load_scalar(e, AX, op->a);
    if (floating(target)) {
        to_real(e, source, target);
        return;
    }
    Label *failure = op->reasons & (1u << P_CAST) ? &slow_path(e, op, P_CAST)->start : NULL;
    if (floating(source)) {
        if (!failure) fatal("missing float conversion check");
        from_real(e, target, failure, false);
    } else if (failure && unsigned_type(source) != unsigned_type(target)) {
        encode(e, 0x48, 0x85, 0xc0);
        branch(e, 0x88, failure);
    }
    if (width(target) == 64) return;
    bool check = failure && !(target & WRAP);
    if (check) copy_register(e, DX, AX, true);
    normalize_ax(e, target);
    if (check) {
        encode(e, 0x48, 0x39, 0xd0);
        branch(e, 0x85, failure);
    }
}

static unsigned direct_array_count(Encoder *e, int slot) {
    const Instruction *origin = e->function->storage[slot].fixed_origin;
    return (unsigned)(origin->imm >> 32);
}

static unsigned direct_array_offset(Encoder *e, int slot) {
    return e->function->storage[slot].fixed_origin->scratch;
}

static bool compact_sequence(Encoder *e, int slot) {
    Storage *v = &e->function->storage[slot];
    return v->list_home || v->slice_home || v->view_list_home || v->header_list_home;
}

static unsigned sequence_header(Encoder *e, int slot) {
    return compact_sequence(e, slot) && !e->function->storage[slot].borrowed_list ? ALLOCATION_HEADER : 0;
}

static unsigned sequence_length_offset(Encoder *e, int slot) {
    return displacement(e, slot) + (compact_sequence(e, slot) ? 8 : 16);
}

static bool short_sequence_length(Encoder *e, int slot) {
    Storage source = e->function->storage[slot];
    return source.slice_home;
}

static void sequence_length(Encoder *e, unsigned reg, int slot) {
    if (e->function->storage[slot].fixed_array) {
        load_constant(e, reg, direct_array_count(e, slot));
        return;
    }
    if (indirect_table_home(e->function, slot)) {
        memory(e, 0x8b, reg, displacement(e, slot));
        rex(e, true, reg, reg);
        byte(e, 0x8b);
        address_bytes(e, reg & 7, reg, 8);
        return;
    }
    uint32_t count = borrowed_fixed_count(e->function->storage[slot]);
    if (count) load_constant(e, reg, count);
    else stack_operand(e, 0x8b, reg, sequence_length_offset(e, slot), !short_sequence_length(e, slot));
}

static void slice_offset(Encoder *e, unsigned pointer, int slot) {
    if (!e->function->storage[slot].slice_home) return;
    unsigned temporary = pointer == AX ? DX : AX;
    stack_operand(e, 0x8b, temporary, displacement(e, slot) + 12, false);
    rex(e, true, temporary, pointer);
    encode(e, 0x01, operands(temporary, pointer));
}

static void text_position(Encoder *e, Instruction *op) {
    text_span_words(e, op->a, DX, AX);
    load_scalar(e, CX, op->b);
    if (op->imm & RELATIVE) encode(e, 0x48, 0x01, 0xc1);
    if (op->reasons & (1u << P_INDEX)) {
        encode(e, 0x48, 0x39, 0xc1);
        branch(e, 0x83, &slow_path(e, op, P_INDEX)->start);
    }
}

static void position(Encoder *e, Instruction *op, unsigned base) {
    int slot = op->op == SET || op->op == ROW_SET || op->op == PAR_STORE ? op->dst : op->a;
    bool relative = op->op == POINTER_VIEW ? (op->imm >> 31) != 0 : (op->imm & RELATIVE) != 0;
    unsigned length = base + (compact_sequence(e, slot) ? 8 : 16);
    load_scalar(e, CX, op->b);
    uint32_t count = e->function->storage[slot].fixed_array ? direct_array_count(e, slot) :
                     borrowed_fixed_count(e->function->storage[slot]);
    if (count) {
        if (relative) binary_immediate(e, CX, 0, count, true);
        if (op->reasons & (1u << P_INDEX)) {
            binary_immediate(e, CX, 7, count, true);
            branch(e, 0x83, &slow_path(e, op, P_INDEX)->start);
        }
        return;
    }
    if (short_sequence_length(e, slot)) {
        if (relative || (op->reasons & (1u << P_INDEX)))
            sequence_length(e, AX, slot);
        if (relative) encode(e, 0x48, 0x01, 0xc1);
        if (op->reasons & (1u << P_INDEX)) {
            encode(e, 0x48, 0x39, 0xc1);
            branch(e, 0x83, &slow_path(e, op, P_INDEX)->start);
        }
        return;
    }
    if (relative) memory(e, 0x03, CX, length);
    if (op->reasons & (1u << P_INDEX)) {
        memory(e, 0x3b, CX, length);
        branch(e, 0x83, &slow_path(e, op, P_INDEX)->start);
    }
}

void machine_set_static_header(Encoder *e, Instruction *op) {
    unsigned base = displacement(e, op->dst);
    position(e, op, base);
    memory(e, 0x8b, DX, base);
    encode(e, 0x48, 0x89);
    element_address(e, AX, DX, 3, ALLOCATION_HEADER);
}

static int indexed_address(Encoder *e, Instruction *op) {
    Type sequence = op->op == POINTER_VIEW ? (Type)(op->imm & 65535u) : instruction_type(op->imm);
    Storage source = e->function->storage[op->a];
    if (source.text_home) {
        text_position(e, op);
        return __builtin_ctz((unsigned)text_width(instruction_type(op->imm)));
    }
    if (source.fixed_array) {
        position(e, op, 0);
        frame_access(e, 0x8d, DX, direct_array_offset(e, op->a));
        return __builtin_ctz(element_bytes(element(sequence)));
    }
    unsigned base = displacement(e, op->a);
    position(e, op, base);
    int scale = 0;
    if (source.packed)
        scale = __builtin_ctz(element_bytes(element(sequence)));
    else {
        if (source.slice_home || source.borrowed_list) fatal("noncontiguous compact read");
        encode(e, 0x48, 0x0f, 0xaf);
        frame_bytes(e, CX, base + 24);
    }
    memory(e, 0x8b, DX, base);
    slice_offset(e, DX, op->a);
    return scale;
}

static void prefetch_data(Encoder *e, Instruction *op) {
    if (!op->b && e->function->storage[op->a].fixed_array) {
        unsigned locality = (op->imm >> 24) & 3;
        unsigned hint = locality ? 4 - locality : 0;
        frame_access(e, 0x8d, DX, direct_array_offset(e, op->a));
        encode(e, 0x0f, 0x18);
        element_address(e, hint, DX, -1, 0);
        return;
    }

    unsigned locality = (op->imm >> 24) & 3;
    unsigned hint = locality ? 4 - locality : 0;
    Label *done = NULL;
    int scale = -1;
    if (op->b) scale = indexed_address(e, op);
    else {
        unsigned base = displacement(e, op->a);
        if (!borrowed_fixed_count(e->function->storage[op->a])) {
            done = allocate(sizeof(Label));
            stack_operand(e, 0x83, 7, sequence_length_offset(e, op->a), !short_sequence_length(e, op->a));
            byte(e, 0);
            branch(e, 0x84, done);
        }
        memory(e, 0x8b, DX, base);
        slice_offset(e, DX, op->a);
    }
    encode(e, 0x0f, 0x18);
    element_address(e, hint, DX, scale, sequence_header(e, op->a));
    if (done) mark(e, done);
}

static void get_view_span(Encoder *e, Instruction *op) {
    unsigned source = displacement(e, op->a), destination = displacement(e, op->dst);
    position(e, op, source);
    memory(e, 0x8b, DX, source);
    _Static_assert(VIEW_LIST_CELL == 16, "packed text view cell");
    encode(e, 0x48, 0xc1, 0xe1, 4);
    encode(e, 0x48, 0x8b);
    unsigned offset = e->function->storage[op->a].view_list_borrowed_source ? ALLOCATION_HEADER : (unsigned)view_list_address_offset(0);
    element_address(e, AX, DX, 0, offset);
    frame_access(e, 0x89, AX, destination);
    encode(e, 0x48, 0x8b);
    element_address(e, AX, DX, 0, offset + sizeof(uintptr_t));
    frame_access(e, 0x89, AX, destination + sizeof(uintptr_t));
}

static void get_nested_header_packet(Encoder *e,Instruction *op) {
    unsigned source=displacement(e,op->a),destination=displacement(e,op->dst);
    position(e,op,source);
    memory(e,0x8b,DX,source);
    encode(e,0x48,0xc1,0xe1,4);
    encode(e,0x48,0x8b);
    element_address(e,AX,DX,0,ALLOCATION_HEADER);
    frame_access(e,0x89,AX,destination);
    encode(e,0x48,0x8b);
    element_address(e,AX,DX,0,ALLOCATION_HEADER+sizeof(uintptr_t));
    frame_access(e,0x89,AX,destination+sizeof(uintptr_t));
}

static void get_nested_span(Encoder *e, Instruction *op) {
    unsigned source = displacement(e, op->a), destination = displacement(e, op->dst);
    position(e, op, source);
    memory(e, 0x8b, DX, source);
    encode(e, 0x48, 0xc1, 0xe1, 4);
    bool borrowed = e->function->storage[op->a].borrowed_list;
    unsigned header = borrowed ? 0 : ALLOCATION_HEADER;
    if (op->nested_extension_plan == NESTED_EXTENSION_CELL) {
        if (!e->function->storage[op->dst].borrowed_list)
            fatal("nested child cell address requires a statically closed loan");
        encode(e, 0x48, 0x8d);
        element_address(e, AX, DX, 0, header);
        frame_access(e, 0x89, AX, destination);
        return;
    }
    encode(e, 0x48, 0x8b);
    element_address(e, AX, DX, 0, header);
    bool take = e->function->storage[op->dst].unique_owner;
    if (take && borrowed) fatal("cannot transfer a native child from a borrowed nested span");
    if (!take) {
        Label *empty = allocate(sizeof(Label));
        encode(e, 0x48, 0x85, 0xc0);
        branch(e, 0x84, empty);
        encode(e, 0x48, 0x83, 0xc0, ALLOCATION_HEADER);
        mark(e, empty);
    }
    frame_access(e, 0x89, AX, destination);
    encode(e, 0x48, 0x8b);
    element_address(e, AX, DX, 0, header + sizeof(uintptr_t));
    frame_access(e, 0x89, AX, destination + sizeof(uintptr_t));
    if (take) {
        encode(e, 0x31, 0xc0);
        encode(e, 0x48, 0x89);
        element_address(e, AX, DX, 0, ALLOCATION_HEADER);
        encode(e, 0x48, 0x89);
        element_address(e, AX, DX, 0, ALLOCATION_HEADER + sizeof(uintptr_t));
    }
}

static unsigned get(Encoder *e, Instruction *op) {
    if (op->op == GET && e->function->storage[op->a].header_list_home) {
        unsigned base = displacement(e, op->a);
        position(e, op, base);
        memory(e, 0x8b, DX, base);
        encode(e, 0x48, 0x8b);
        element_address(e, AX, DX, 3, ALLOCATION_HEADER);
        return AX;
    }
    Type type = unqualified(op->op == ROW_GET ? row_operand(op) :
                            op->op == NODE_LOAD ? (op->imm & 255) : element(instruction_type(op->imm))) & ~WRAP;
    unsigned pointer = DX;
    int scale = -1;
    unsigned offset = op->op == ITER_LOAD ? op->cursor_bytes : 0;
    if (op->op == GET) {
        scale = indexed_address(e, op);
        offset = e->function->storage[op->a].text_home ? 0 : sequence_header(e, op->a);
    }
    else if (op->op == NODE_LOAD) {
        pointer = operand(e, CX, op->a, true);
        offset = (unsigned)(op->imm >> 8);
    }
    else if (op->op == ROW_GET) {
        unsigned base = displacement(e, op->a);
        position(e, op, base);
        Storage source = e->function->storage[op->a];
        if (row_anchor_home(source)) {
            memory(e, 0x03, CX, base); // add logical first row
            memory(e, 0x8b, DX, displacement(e, source.row_borrow->owner));
        } else memory(e, 0x8b, DX, base);
        scale = row_address(e, op, NULL, &offset);
    } else pointer = operand(e, CX, op->b, true);
    Storage out = e->function->storage[op->dst];
    unsigned reg = out.reg;
    if (type == F32) {
        if (use_vex(e)) {
            if (pointer >= 8) encode(e, 0xc4, 0xc1, 0x7a, 0x5a);
            else encode(e, 0xc5, 0xfa, 0x5a);
        } else {
            byte(e, 0xf3);
            rex(e, false, 0, pointer);
            encode(e, 0x0f, 0x5a);
        }
        element_address(e, 0, pointer, scale, offset);
        xmm(e, true, 1, 0x7e, 0, 0, reg);
        return reg;
    }
    bool sign = type == I8 || type == I16 || (type == I32 && !out.narrow);
    rex(e, sign || element_bytes(type) == 8, reg, pointer);
    if (element_bytes(type) < 4)
        encode(e, 0x0f, (sign ? 0xbe : 0xb6) + (element_bytes(type) == 2));
    else byte(e, sign ? 0x63 : 0x8b);
    element_address(e, reg, pointer, scale, offset);
    return reg;
}

static unsigned cursor(Encoder *e, Instruction *op) {
    unsigned reg = e->function->storage[op->dst].reg;
    unsigned stride = element_bytes(element(instruction_type(op->imm)));
    if (e->function->storage[op->a].text_home) {
        unsigned width = (unsigned)text_width(instruction_type(op->imm));
        if (op->op == ITER_NEXT) {
            load_scalar(e, reg, op->b);
            binary_immediate(e, reg, 0, op->cursor_bytes ? op->cursor_bytes : width, true);
        } else {
            text_cursor_words(e, op->a);
            if (op->op == ITER_BEGIN) copy_register(e, reg, DX, true);
            else {
                rex(e, true, reg, DX);
                byte(e, 0x8d);
                element_address(e, reg, DX, __builtin_ctz(width), 0);
            }
        }
        return reg;
    }
    if (e->function->storage[op->a].fixed_array) {
        unsigned offset = direct_array_offset(e, op->a);
        if (op->op == ITER_BEGIN || op->op == ITER_END) {
            if (op->op == ITER_END) offset += direct_array_count(e, op->a) * stride;
            frame_access(e, 0x8d, reg, offset);
        } else {
            load_scalar(e, reg, op->b);
            binary_immediate(e, reg, 0, op->cursor_bytes ? op->cursor_bytes : stride, true);
        }
        return reg;
    }
    unsigned base = displacement(e, op->a);
    Storage source = e->function->storage[op->a];
    bool packed = source.packed;
    if (!packed && (source.slice_home || source.borrowed_list)) fatal("noncontiguous compact cursor");
    if (op->op == ITER_BEGIN) {
        memory(e, 0x8b, reg, base);
        slice_offset(e, reg, op->a);
        if (sequence_header(e, op->a)) binary_immediate(e, reg, 0, ALLOCATION_HEADER, true);
    } else if (op->op == ITER_END) {
        sequence_length(e, reg, op->a);
        if (packed) {
            rex(e, true, reg, reg);
            encode(e, 0x6b, operands(reg, reg), stride);
        } else {
            rex(e, true, reg, e->frame_base);
            encode(e, 0x0f, 0xaf);
            frame_bytes(e, reg, base + 24);
        }
        memory(e, 0x03, reg, base);
        slice_offset(e, reg, op->a);
        if (sequence_header(e, op->a)) binary_immediate(e, reg, 0, ALLOCATION_HEADER, true);
    } else {
        load_scalar(e, reg, op->b);
        if (op->cursor_bytes) binary_immediate(e, reg, 0, op->cursor_bytes, true);
        else if (packed) binary_immediate(e, reg, 0, stride, true);
        else memory(e, 0x03, reg, base + 24);
    }
    return reg;
}

static void write_numeric(Encoder *e, int source, Type type, int scale, unsigned offset, bool stream) {
    unsigned size = element_bytes(type);
    bool single = unqualified(type) == F32;
    unsigned value = operand(e, AX, source, size == 8 || single);
    if (single) {
        xmm(e, true, 1, 0x6e, 0, 0, value);
        xmm(e, false, 3, 0x5a, 0, 0, 0);
        if (!stream) {
            if (use_vex(e)) encode(e, 0xc5, 0xfa, 0x11);
            else encode(e, 0xf3, 0x0f, 0x11);
            element_address(e, 0, DX, scale, offset);
            return;
        }
        xmm(e, false, 1, 0x7e, 0, 0, AX);
        value = AX;
    }
    if (stream) {
        rex(e, size == 8, value, DX);
        encode(e, 0x0f, 0xc3);
        element_address(e, value, DX, scale, offset);
        encode(e, 0x0f, 0xae, 0xf8);
    } else {
        if (size == 2) byte(e, 0x66);
        if (size == 1 && value >= 4 && value < 8) byte(e, 0x40);
        else rex(e, size == 8, value, DX);
        byte(e, size == 1 ? 0x88 : 0x89);
        element_address(e, value, DX, scale, offset);
    }
}

// Mixed scalar rest packs copy contiguous typed spans into the
// caller's own bounded stack storage. The output is a native pointer/count
// span, and the scalar element width is fixed by the callee's type.
static void mixed_stack_arguments(Encoder *e, Instruction *op, Type type, unsigned base) {
    unsigned stride = element_bytes(type), count = stack_count(op->imm);
    unsigned capacity = (unsigned)(op->imm >> 32), scale = __builtin_ctz(stride);
    size_t saved_offset, bytes;
    if (!mixed_rest_pack_bytes(capacity, stride, &saved_offset, &bytes))
        fatal("invalid native mixed rest stack layout");
    unsigned saved = op->scratch + (unsigned)saved_offset;
    memory(e, 0xc7, 0, base + 8);
    word(e, 0);
    Label *overflow = op->reasons & (1u << P_STACK) ? &slow_path(e, op, P_STACK)->start : NULL;
    for (unsigned j = 0; j < count; ++j) {
        int slot = op->a + (int)j;
        if (!(op->spreads & (UINT64_C(1) << j))) {
            memory(e, 0x8b, CX, base + 8);
            if (overflow) {
                binary_immediate(e, CX, 7, capacity, true);
                branch(e, 0x83, overflow);
            }
            memory(e, 0x8b, DX, base);
            write_numeric(e, slot, type, (int)scale, 0, false);
            binary_immediate(e, CX, 0, 1, true);
            memory(e, 0x89, CX, base + 8);
            continue;
        }
        if (!e->function->storage[slot].fixed_array && !e->function->storage[slot].packed)
            fatal("native mixed rest spread is not a contiguous scalar span");
        sequence_length(e, CX, slot);
        if (overflow) {
            load_constant(e, AX, capacity);
            memory(e, 0x2b, AX, base + 8);
            encode(e, 0x48, 0x39, 0xc1); // count <= remaining capacity
            branch(e, 0x87, overflow);
        }
        memory(e, 0x89, DI, saved);
        memory(e, 0x89, SI, saved + 8);
        memory(e, 0x8b, DX, base);
        memory(e, 0x8b, AX, base + 8);
        if (scale) encode(e, 0x48, 0xc1, 0xe0, scale);
        encode(e, 0x48, 0x01, 0xd0); // scratch base + used bytes
        copy_register(e, DI, AX, true);
        memory(e, 0x01, CX, base + 8);
        if (e->function->storage[slot].fixed_array)
            frame_access(e, 0x8d, SI, direct_array_offset(e, slot));
        else {
            memory(e, 0x8b, SI, displacement(e, slot));
            slice_offset(e, SI, slot);
            if (sequence_header(e, slot)) binary_immediate(e, SI, 0, ALLOCATION_HEADER, true);
        }
        if (stride == 2) byte(e, 0x66);
        byte(e, 0xf3);
        if (stride == 8) byte(e, 0x48);
        byte(e, stride == 1 ? 0xa4 : 0xa5);
        memory(e, 0x8b, DI, saved);
        memory(e, 0x8b, SI, saved + 8);
    }
    unsigned length_reg = e->function->storage[op->dst].length_reg;
    if (length_reg) memory(e, 0x8b, length_reg, base + 8);
}

static void stack_arguments(Encoder *e, Instruction *op) {
    Type type = element(instruction_type(op->imm));
    unsigned stride = element_bytes(type), count = stack_count(op->imm);
    unsigned base = displacement(e, op->dst);
    Storage destination = e->function->storage[op->dst];
    if (!count && destination.borrowed_list) {
        memory(e, 0xc7, 0, base);
        word(e, 0);
        memory(e, 0xc7, 0, base + 8);
        word(e, 0);
        if (destination.length_reg) load_constant(e, destination.length_reg, 0);
        return;
    }
    frame_access(e, 0x8d, DX, op->scratch);
    memory(e, 0x89, DX, base);
    if (op->spreads) {
        if (!destination.borrowed_list) fatal("native mixed rest requires a borrowed stack span");
        mixed_stack_arguments(e, op, type, base);
        return;
    }
    if (destination.borrowed_list) {
        memory(e, 0xc7, 0, base + 8);
        word(e, count);
    } else {
        memory(e, 0xc7, 0, base + 8);
        word(e, 0);
        memory(e, 0xc7, 0, base + 16);
        word(e, count);
        memory(e, 0xc7, 0, base + 24);
        word(e, stride);
    }
    for (unsigned j = 0; j < count; ++j)
        write_numeric(e, op->a + (int)j, type, -1, j * stride, false);
    if (destination.borrowed_list && destination.length_reg)
        load_constant(e, destination.length_reg, count);
}

static void cut_link(Encoder *e, unsigned source, unsigned field, unsigned inverse) {
    encode(e, 0x48, 0x8b);
    element_address(e, DX, source, -1, field);
    encode(e, 0x48, 0x85, 0xd2);
    Label *empty = allocate(sizeof(Label));
    branch(e, 0x84, empty);
    encode(e, 0x48, 0xc7);
    element_address(e, 0, DX, -1, inverse);
    word(e, 0);
    mark(e, empty);
}

static void pair_links(Encoder *e, Instruction *op) {
    unsigned left = (unsigned)op->imm, right = (unsigned)(op->imm >> 32);
    load_scalar(e, AX, op->a);
    cut_link(e, AX, left, right);
    if (op->b) {
        load_scalar(e, CX, op->b);
        encode(e, 0x48, 0x85, 0xc9);
        Label *empty = allocate(sizeof(Label));
        branch(e, 0x84, empty);
        cut_link(e, CX, right, left);
        encode(e, 0x48, 0x89);
        element_address(e, AX, CX, -1, right);
        mark(e, empty);
    } else load_constant(e, CX, 0);
    encode(e, 0x48, 0x89);
    element_address(e, CX, AX, -1, left);
}

static void fixed_array(Encoder *e, Instruction *op) {
    Type type = element(instruction_type(op->imm));
    unsigned stride = element_bytes(type), count = (unsigned)(op->imm >> 32);
    unsigned payload = count * stride;
    if (e->function->storage[op->dst].fixed_array) {
        if (e->function->storage[op->dst].fixed_origin != op) return;
        unsigned elements = op->scratch;
        frame_access(e, 0x8d, DX, elements);
        if (array_mode(op->imm) == ARRAY_VALUES) {
            for (unsigned j = 0; j < count; ++j)
                write_numeric(e, op->a + (int)j, type, -1, j * stride, false);
        } else if (payload <= 32) {
            encode(e, 0x31, 0xc0);
            for (unsigned j = 0; j < payload; j += 8) memory(e, 0x89, AX, elements + j);
        } else {
            copy_register(e, AX, DI, true);
            copy_register(e, DI, DX, true);
            copy_register(e, DX, AX, true);
            encode(e, 0x31, 0xc0);
            immediate(e, CX, (payload + 7) / 8);
            encode(e, 0xf3, 0x48, 0xab);
            copy_register(e, DI, DX, true);
        }
        return;
    }
    unsigned header = op->scratch + ALLOCATION_ALIGNMENT - ALLOCATION_HEADER;
    unsigned elements = header + ALLOCATION_HEADER;
    unsigned base = displacement(e, op->dst);
    stack_operand(e, 0x83, 7, header, false);
    byte(e, 0);
    branch(e, 0x85, &slow_path(e, op, P_STACK)->start);
    immediate(e, AX, ((uint64_t)(payload | STACK_ALLOCATION) << 32) | 1);
    memory(e, 0x89, AX, header);
    frame_access(e, 0x8d, AX, header);
    memory(e, 0x89, AX, base + 8);
    frame_access(e, 0x8d, DX, elements);
    memory(e, 0x89, DX, base);
    memory(e, 0xc7, 0, base + 16);
    word(e, count);
    memory(e, 0xc7, 0, base + 24);
    word(e, stride);
    if (array_mode(op->imm) == ARRAY_VALUES) {
        for (unsigned j = 0; j < count; ++j)
            write_numeric(e, op->a + (int)j, type, -1, j * stride, false);
    } else if (payload <= 32) {
        encode(e, 0x31, 0xc0);
        for (unsigned j = 0; j < payload; j += 8) memory(e, 0x89, AX, elements + j);
    } else {
        copy_register(e, AX, DI, true);
        copy_register(e, DI, DX, true);
        copy_register(e, DX, AX, true);
        encode(e, 0x31, 0xc0);
        immediate(e, CX, (payload + 7) / 8);
        encode(e, 0xf3, 0x48, 0xab);
        copy_register(e, DI, DX, true);
    }
}

static void write_element(Encoder *e, Instruction *op) {
    if (e->function->storage[op->dst].fixed_array) {
        Type type = element(instruction_type(op->imm));
        position(e, op, 0);
        frame_access(e, 0x8d, DX, direct_array_offset(e, op->dst));
        write_numeric(e, op->a, type, __builtin_ctz(element_bytes(type)), 0, (op->imm & STREAM_STORE) != 0);
        return;
    }
    unsigned base = displacement(e, op->dst);
    if (op->op == PAR_STORE) {
        Type type = element(instruction_type(op->imm));
        position(e, op, base);
        memory(e, 0x8b, DX, base);
        write_numeric(e, op->a, type, __builtin_ctz(element_bytes(type)), 0, false);
        return;
    }
    if (op->op == SET && e->function->storage[op->dst].unique_owner) {
        Type type = element(instruction_type(op->imm));
        position(e, op, base);
        memory(e, 0x8b, DX, base);
        write_numeric(e, op->a, type, (int)__builtin_ctz(element_bytes(type)), ALLOCATION_HEADER,
                      (op->imm & STREAM_STORE) != 0);
        return;
    }
    if (op->op == ROW_SET && unique_row_home(e->function->storage[op->dst])) {
        position(e, op, base);
        memory(e, 0x8b, DX, base);
        unsigned offset;
        int scale = row_address(e, op, NULL, &offset);
        write_numeric(e, op->a, row_operand(op), scale, offset, false);
        return;
    }
    Cold *c = slow_path(e, op, R_OK);
    if (op->op == ROW_SET) {
        position(e, op, base);
        memory(e, 0x8b, DX, base);
        unsigned offset;
        int scale = row_address(e, op, &c->start, &offset);
        write_numeric(e, op->a, row_operand(op), scale, offset, false);
        mark(e, &c->resume);
        return;
    }
    Type type = element(instruction_type(op->imm));
    unsigned size = element_bytes(type);
    unsigned scale = (unsigned)__builtin_ctz(size);
    Storage list = e->function->storage[op->dst];
    if (op->op == SET) position(e, op, base);
    memory(e, 0x8b, DX, base + (list.list_home || list.slice_home ? 0 : 8));
    encode(e, 0x48, 0x85, 0xd2);
    branch(e, 0x84, &c->start);
    if (!list.unique_owner) {
        encode(e, 0x83, 0x3a, 1);
        branch(e, 0x85, &c->start);
    }
    if (list.slice_home) {
        stack_operand(e, 0x83, 7, base + 12, false);
        byte(e, 0);
        branch(e, 0x85, &c->start);
    }
    if (!list.packed) {
        if (list.slice_home) fatal("mutable static noncontiguous slice");
        frame_access(e, 0x83, 7, base + 24);
        byte(e, (unsigned char)size);
        branch(e, 0x85, &c->start);
        encode(e, 0x48, 0x8d, 0x42, 8);
        memory(e, 0x3b, AX, base);
        branch(e, 0x85, &c->start);
    }
    if (op->op == APPEND) {
        if (list.length_reg) copy_register(e, CX, list.length_reg, true);
        else sequence_length(e, CX, op->dst);
        encode(e, 0x8b, 0x72, 4);
        encode(e, 0x81, 0xe6);
        word(e, ALLOCATION_PAYLOAD);
        if (scale) encode(e, 0xc1, 0xee, scale);
        encode(e, 0x48, 0x39, 0xf1);
        branch(e, 0x83, &c->start);
    }
    write_numeric(e, op->a, type, (int)scale, 8, op->op == SET && (op->imm & STREAM_STORE));
    if (op->op == APPEND && !list.length_reg)
        stack_operand(e, 0xff, 0, sequence_length_offset(e, op->dst), !list.slice_home);
    mark(e, &c->resume);
    if (op->op == APPEND && list.length_reg) {
        binary_immediate(e, list.length_reg, 0, 1, true);
        memory(e, 0x89, list.length_reg, sequence_length_offset(e, op->dst));
    }
}

void scalar_bit_count(Encoder *e, unsigned bits) {
    if (bits <= 32) {
        uint32_t mask = UINT32_MAX >> (32 - bits);
        encode(e, 0x89, 0xc1, 0xd1, 0xe9);
        binary_immediate(e, CX, 4, 0x55555555 & mask, false);
        encode(e, 0x29, 0xc8, 0x89, 0xc1, 0xc1, 0xe9, 2);
        binary_immediate(e, AX, 4, 0x33333333 & mask, false);
        binary_immediate(e, CX, 4, 0x33333333 & mask, false);
        encode(e, 0x01, 0xc8, 0x89, 0xc1, 0xc1, 0xe9, 4, 0x01, 0xc8);
        binary_immediate(e, AX, 4, 0x0f0f0f0f & mask, false);
        if (bits > 8) encode(e, 0x69, 0xc0, 1, 1, 1, 1, 0xc1, 0xe8, 24);
        return;
    }
    encode(e, 0x48, 0x89, 0xc1, 0x48, 0xd1, 0xe9);
    immediate(e, DX, UINT64_C(0x5555555555555555));
    encode(e, 0x48, 0x21, 0xd1, 0x48, 0x29, 0xc8, 0x48, 0x89, 0xc1, 0x48, 0xc1, 0xe9, 2);
    immediate(e, DX, UINT64_C(0x3333333333333333));
    encode(e, 0x48, 0x21, 0xd0, 0x48, 0x21, 0xd1, 0x48, 0x01, 0xc8);
    encode(e, 0x48, 0x89, 0xc1, 0x48, 0xc1, 0xe9, 4, 0x48, 0x01, 0xc8);
    immediate(e, DX, UINT64_C(0x0f0f0f0f0f0f0f0f));
    encode(e, 0x48, 0x21, 0xd0);
    immediate(e, DX, UINT64_C(0x0101010101010101));
    encode(e, 0x48, 0x0f, 0xaf, 0xc2, 0x48, 0xc1, 0xe8, 56);
}

static void count_bits(Encoder *e, Instruction *op, Intrinsic kind, unsigned bits) {
    load(e, AX, op->a, bits == 64);
    if (bits < 32) normalize_ax(e, bits == 8 ? U8 : U16);
    if (kind == SCALAR_BIT_COUNT) {
        scalar_bit_count(e, bits);
    } else if (kind == SCALAR_LEADING_ZEROS || kind == SCALAR_TRAILING_ZEROS) {
        bool leading = kind == SCALAR_LEADING_ZEROS;
        rex(e, bits == 64, CX, AX);
        encode(e, 0x0f, leading ? 0xbd : 0xbc, 0xc8);
        immediate(e, AX, bits - leading);
        if (leading) {
            immediate(e, DX, UINT32_MAX);
            encode(e, 0x0f, 0x44, 0xca, 0x29, 0xc8);
        } else encode(e, 0x0f, 0x45, 0xc1);
    } else {
        if (bits < 32 && kind == TRAILING_ZEROS) binary_immediate(e, AX, 1, 1u << bits, false);
        byte(e, 0xf3);
        rex(e, bits == 64, AX, AX);
        encode(e, 0x0f, kind == BIT_COUNT ? 0xb8 : kind == LEADING_ZEROS ? 0xbd : 0xbc, 0xc0);
        if (bits < 32 && kind == LEADING_ZEROS) binary_immediate(e, AX, 5, 32 - bits, false);
    }
}

static void integer_root(Encoder *e, Instruction *op, Type type, bool logarithm) {
    load_scalar(e, AX, op->a);
    if (floating(type)) {
        from_real(e, U64, &slow_path(e, op, R_ABSENT)->start, true);
        type = U64;
    } else if (op->reasons & ABSENT_MASK) {
        encode(e, 0x48, 0x85, 0xc0);
        unsigned condition = !logarithm ? 0x88 : unsigned_type(type) ? 0x84 : 0x8e;
        branch(e, condition, &slow_path(e, op, R_ABSENT)->start);
    }
    if (logarithm) {
        encode(e, 0x48, 0x0f, 0xbd, 0xc0);
        return;
    }
    bool correct = width(type) == 64;
    if (correct) copy_register(e, SI, AX, true);
    real_register(e, type, F64);
    xmm(e, false, 3, 0x51, 0, 0, 0);
    xmm(e, true, 3, 0x2c, AX, 0, 0);
    if (!correct) return;
    Label *adjust = allocate(sizeof(Label));
    copy_register(e, CX, AX, true);
    encode(e, 0x48, 0xf7, 0xe0, 0x48, 0x29, 0xc6);
    immediate(e, AX, 0);
    encode(e, 0x48, 0x19, 0xd0);
    branch(e, 0x88, adjust);
    encode(e, 0x48, 0x8d, 0x14, 0x09, 0x48, 0x39, 0xf2, 0x48, 0x83, 0xd0, 0);
    mark(e, adjust);
    encode(e, 0x48, 0x01, 0xc8);
}

static void magnitude(Encoder *e, Instruction *op, Type type, bool divisor) {
    load_scalar(e, AX, op->a);
    if (floating(type)) {
        encode(e, 0x48, 0x0f, 0xba, 0xf0, 63);
        return;
    }
    bool sign = !unsigned_type(type);
    bool wide = width(type) == 64;
    if (sign) encode(e, 0x48, 0x99, 0x48, 0x31, 0xd0, 0x48, 0x29, 0xd0);
    if (divisor) {
        load_scalar(e, CX, op->b);
        if (sign) {
            copy_register(e, DX, CX, true);
            encode(e, 0x48, 0xc1, 0xfa, 63, 0x48, 0x31, 0xd1, 0x48, 0x29, 0xd1);
        }
        Label *loop = allocate(sizeof(Label)), *exit = allocate(sizeof(Label));
        encode(e, 0x48, 0x85, 0xc9);
        branch(e, 0x84, exit);
        mark(e, loop);
        encode(e, 0x31, 0xd2);
        if (wide) byte(e, 0x48);
        encode(e, 0xf7, 0xf1);
        copy_register(e, AX, CX, wide);
        copy_register(e, CX, DX, wide);
        encode(e, 0x48, 0x85, 0xc9);
        branch(e, 0x85, loop);
        mark(e, exit);
    }
    if (op->reasons & (1u << P_OVERFLOW)) {
        if (wide) encode(e, 0x48, 0x85, 0xc0);
        else binary_immediate(e, AX, 7, maximum(type), false);
        branch(e, wide ? 0x88 : 0x87, &slow_path(e, op, P_OVERFLOW)->start);
    } else if (sign) normalize_ax(e, type);
}

static void saturate(Encoder *e, Instruction *op, Type type, Operator kind) {
    bool uns = unsigned_type(type);
    bool wide = width(type) == 64;
    bool small = width(type) < 32;
    bool full = wide || small;
    load(e, AX, op->a, full);
    load(e, CX, op->b, full);
    if (!small && !uns) {
        copy_register(e, DX, AX, wide);
        if (kind == MUL) {
            if (wide) byte(e, 0x48);
            encode(e, 0x31, 0xca);
        }
        if (wide) byte(e, 0x48);
        encode(e, 0xc1, 0xfa, width(type) - 1);
        immediate(e, SI, maximum(type));
        if (wide) byte(e, 0x48);
        encode(e, 0x31, 0xf2);
    }
    if (full) byte(e, 0x48);
    if (kind == MUL) {
        if (uns && !small) encode(e, 0xf7, 0xe1);
        else encode(e, 0x0f, 0xaf, 0xc1);
    } else encode(e, kind == ADD ? 0x01 : 0x29, 0xc8);
    if (small) {
        immediate(e, CX, maximum(type));
        immediate(e, DX, -negative_limit(type));
        encode(e, 0x48, 0x39, 0xc8, 0x48, 0x0f, 0x4f, 0xc1);
        encode(e, 0x48, 0x39, 0xd0, 0x48, 0x0f, 0x4c, 0xc2);
    } else {
        if (uns) immediate(e, DX, kind == SUB ? 0 : maximum(type));
        if (wide) byte(e, 0x48);
        encode(e, 0x0f, uns ? 0x42 : 0x40, 0xc2);
        if (!wide && !uns) extend(e, AX, AX);
    }
}

static void intrinsic(Encoder *e, Instruction *op) {
    Type type = op->imm & 255;
    Intrinsic kind = op->imm >> 8;
    if (kind == BIT_COUNT) e->features |= ISA_POPCNT;
    if (kind == LEADING_ZEROS) e->features |= ISA_LZCNT;
    if (kind == TRAILING_ZEROS) e->features |= ISA_TZCNT;
    if (kind == INTEGER_SQRT || kind == INTEGER_LOG2) {
        integer_root(e, op, type, kind == INTEGER_LOG2);
    } else if (kind == ABSOLUTE_VALUE || kind == GREATEST_DIVISOR) {
        magnitude(e, op, type, kind == GREATEST_DIVISOR);
    } else if (kind >= SATURATING_ADD && kind <= SATURATING_MUL) {
        saturate(e, op, type, (Operator)(kind - SATURATING_ADD));
    } else if (kind == SELECT_VALUE) {
        load(e, DX, op->a, false);
        load_scalar(e, CX, op->b);
        load_scalar(e, AX, op->c);
        encode(e, 0x85, 0xd2, 0x48, 0x0f, 0x45, 0xc1);
    } else if (kind == MULTIPLY_HIGH) {
        load_scalar(e, AX, op->a);
        load_scalar(e, CX, op->b);
        if (width(type) == 64) encode(e, 0x48, 0xf7, unsigned_type(type) ? 0xe1 : 0xe9, 0x48, 0x89, 0xd0);
        else encode(e, 0x48, 0x0f, 0xaf, 0xc1, 0x48, 0xc1, unsigned_type(type) ? 0xe8 : 0xf8, width(type));
    } else count_bits(e, op, kind, width(type));
}

static unsigned atomic_width(Type type) {
    return type == BOOL ? 8 : width(type);
}

static void atomic_size(Encoder *e, unsigned bits) {
    if (bits == 16) byte(e, 0x66);
    if (bits == 64) byte(e, 0x48);
}

static void atomic_address(Encoder *e, Instruction *op, unsigned reg) {
    if (op->cell) {
        byte(e, (reg << 3) | 5);
        global_reference(e, op->cell->offset);
    } else if (op->imm & ATOMIC_INDIRECT) byte(e, (reg << 3) | SI);
    else frame_bytes(e, reg, displacement(e, op->c));
}

static void atomic_move(Encoder *e, Instruction *op, unsigned bits, unsigned opcode) {
    atomic_size(e, bits);
    byte(e, opcode + (bits != 8));
    atomic_address(e, op, AX);
}

static void atomic_locked(Encoder *e, Instruction *op, unsigned bits, unsigned opcode, unsigned reg) {
    byte(e, 0xf0);
    atomic_size(e, bits);
    encode(e, 0x0f, opcode + (bits != 8));
    atomic_address(e, op, reg);
}

static void atomic_update(Encoder *e, Instruction *op, unsigned bits, Type type, AtomicAction action) {
    bool fetch = action == ATOM_FETCH_ADD || action == ATOM_FETCH_SUB;
    bool subtract = action == ATOM_SUB || action == ATOM_FETCH_SUB;
    if (type & WRAP) {
        load_scalar(e, AX, op->a);
        if (subtract) {
            if (bits == 64) byte(e, 0x48);
            encode(e, 0xf7, 0xd8);
        }
        if (!fetch) copy_register(e, CX, AX, bits == 64);
        atomic_locked(e, op, bits, 0xc0, AX);
        if (!fetch) {
            if (bits == 64) byte(e, 0x48);
            encode(e, 0x01, 0xc8);
        }
        return;
    }
    load_scalar(e, DX, op->a);
    atomic_move(e, op, bits, 0x8a);
    Label *retry = allocate(sizeof(Label));
    mark(e, retry);
    copy_register(e, CX, AX, bits == 64);
    atomic_size(e, bits);
    encode(e, (subtract ? 0x28 : 0x00) + (bits != 8), 0xd1);
    branch(e, unsigned_type(type) ? 0x82 : 0x80, &slow_path(e, op, P_OVERFLOW)->start);
    atomic_locked(e, op, bits, 0xb0, CX);
    branch(e, 0x85, retry);
    if (!fetch) copy_register(e, AX, CX, bits == 64);
}

static void atomic_code(Encoder *e, Instruction *op) {
    Type type = op->imm & 255;
    unsigned bits = atomic_width(type);
    AtomicAction action = (op->imm >> 8) & 255;
    AtomicOrder order = (op->imm >> 16) & 255;
    if (op->imm & ATOMIC_INDIRECT) load_scalar(e, SI, op->c);
    switch (action) {
    case ATOM_LOAD:
        atomic_move(e, op, bits, 0x8a);
        break;
    case ATOM_STORE:
    case ATOM_SWAP:
        load_scalar(e, AX, op->a);
        atomic_move(e, op, bits, action == ATOM_SWAP || order == SEQUENTIAL ? 0x86 : 0x88);
        if (action == ATOM_STORE) return;
        break;
    case ATOM_CAS:
        load_scalar(e, AX, op->a);
        load_scalar(e, DX, op->b);
        atomic_locked(e, op, bits, 0xb0, DX);
        encode(e, 0x0f, 0x94, 0xc0, 0x0f, 0xb6, 0xc0);
        store_scalar(e, op->dst, AX);
        return;
    case ATOM_ADD: case ATOM_SUB: case ATOM_FETCH_ADD: case ATOM_FETCH_SUB:
        atomic_update(e, op, bits, type, action);
        break;
    }
    normalize_ax(e, type == BOOL ? U8 : type);
    store_scalar(e, op->dst, AX);
}

void initialize_atomics(Encoder *e, Program *p) {
    if (!p->global_bytes) return;
    if (p->testing) {
        encode(e, 0x48, 0x8d, 0x3d);
        global_reference(e, 0);
        load_constant(e, CX, p->global_bytes / 8);
        encode(e, 0x31, 0xc0, 0xf3, 0x48, 0xab);
    }
    for (Module *m = p->modules; m; m = m->next) {
        for (AtomicCell *cell = m->atomics; cell; cell = cell->next) {
            if (!cell->retained || !cell->initial) continue;
            load_constant(e, AX, cell->initial);
            Instruction op = {.cell = cell};
            atomic_move(e, &op, atomic_width(cell->type), 0x88);
        }
    }
}

static void count_bytes(Encoder *e, Instruction *op) {
    unsigned needle = (op->imm >> 8) & 255;
    Storage source = e->function->storage[op->a];
    if (source.text_home == TEXT_HOME_LITERAL) {
        uint64_t count = 0;
        for (size_t j = 0; j < source.literal->imm; ++j) count += (unsigned char)source.literal->text[j] == needle;
        load_constant(e, AX, count);
        return;
    }
    bool whole = source.text_home != TEXT_HOME_VALUE && source.text_home != TEXT_HOME_SPAN && source.text_home != TEXT_HOME_SLICE;
    bool contiguous = whole || source.text_home == TEXT_HOME_SPAN || source.text_home == TEXT_HOME_SLICE;
    unsigned base = whole ? 0 : displacement(e, op->a);
    unsigned features = profile_features(e->profile ? e->profile : e->cpu);
    Label *scalar = allocate(sizeof(Label)), *done = allocate(sizeof(Label));
    if (whole) {
        load_scalar(e, SI, op->a);
        encode(e, 0x31, 0xc0, 0x48, 0x85, 0xf6);
        branch(e, 0x84, done);
        encode(e, 0x8b, 0x0e, 0x48, 0x83, 0xc6, TEXT_PREFIX);
    } else if (source.text_home == TEXT_HOME_SLICE) {
        memory(e, 0x8b, SI, base);
        stack_operand(e, 0x8b, CX, base + 12, false);
        encode(e, 0x48, 0x01, 0xce, 0x48, 0x83, 0xc6, ALLOCATION_HEADER);
        stack_operand(e, 0x8b, CX, base + 8, false);
        encode(e, 0x31, 0xc0);
    } else {
        memory(e, 0x8b, SI, base);
        memory(e, 0x8b, CX, base + (source.text_home == TEXT_HOME_SPAN ? 8 : 16));
        encode(e, 0x31, 0xc0);
    }
    encode(e, 0x85, 0xc9);
    branch(e, 0x84, done);
    if (!op->narrow && (features & CPU_HAS_AVX2)) {
        bool dispatch = e->auto_text && !e->profile;
        bool dirty = e->upper_dirty;
        encode(e, 0x83, 0xf9, WIDE_FIND_BYTES);
        branch(e, 0x82, scalar);
        if (!contiguous) {
            memory(e, 0x83, 7, base + 24);
            byte(e, 1);
            branch(e, 0x85, scalar);
        }
        if (dispatch) {
            if (uses_pin(e->function, PIN_STATE)) {
                memory(e, 0x8b, DX, e->function->frame_bytes - 16);
                encode(e, 0xf6, 0x42, FACILITIES_OFFSET, CPU_HAS_AVX2);
            } else encode(e, 0x41, 0xf6, 0x44, 0x24, FACILITIES_OFFSET, CPU_HAS_AVX2);
            branch(e, 0x84, scalar);
        } else e->features |= ISA_AVX2;
        load_constant(e, DX, needle);
        vex(e, false, false, 1, 1, 0x6e, 0, 0, DX);
        vex(e, true, false, 2, 1, 0x78, 0, 0, 0);
        vex(e, true, false, 1, 1, 0xef, 2, 2, 2);
        vex(e, true, false, 1, 1, 0xef, 3, 3, 3);
        Label *wide = allocate(sizeof(Label));
        mark(e, wide);
        encode(e, 0xc5, 0xfd, 0x74, 0x0e);
        vex(e, true, false, 1, 1, 0xf8, 1, 2, 1);
        vex(e, true, false, 1, 1, 0xf6, 1, 1, 2);
        vex(e, true, false, 1, 1, 0xd4, 3, 3, 1);
        encode(e, 0x48, 0x83, 0xc6, 32, 0x83, 0xe9, 32, 0x83, 0xf9, 32);
        branch(e, 0x83, wide);
        vex(e, true, false, 3, 1, 0x39, 3, 0, 1);
        byte(e, 1);
        vex(e, false, false, 1, 1, 0xd4, 3, 3, 1);
        vex(e, false, false, 1, 1, 0x73, 3, 1, 3);
        byte(e, 8);
        vex(e, false, false, 1, 1, 0xd4, 3, 3, 1);
        vex(e, false, false, 1, 1, 0x7e, 3, 0, AX);
        if (dispatch) {
            if (!dirty && !e->function->preserve_ymm) encode(e, 0xc5, 0xf8, 0x77);
            e->upper_dirty = dirty;
        }
        encode(e, 0x85, 0xc9);
        branch(e, 0x84, done);
    }
    mark(e, scalar);
    encode(e, 0x31, 0xd2, 0x80, 0x3e, needle, 0x0f, 0x94, 0xc2, 0x01, 0xd0);
    if (contiguous) encode(e, 0x48, 0xff, 0xc6);
    else memory(e, 0x03, SI, base + 24);
    encode(e, 0xff, 0xc9);
    branch(e, 0x85, scalar);
    mark(e, done);
}

static void emit_machine_op(Encoder *e, Instruction *op) {
    if (vector_op(op)) {
        vector_code(e, op);
        return;
    }
    Storage out = e->function->storage[op->dst];
    switch (op->op) {
    case ATOMIC_ADDRESS:
        encode(e, 0x48, 0x8d);
        atomic_address(e, op, AX);
        store_scalar(e, op->dst, AX);
        return;
    case ATOMIC_OP: atomic_code(e, op); return;
    case NODE_STORE:
        load_scalar(e, DX, op->a);
        write_numeric(e, op->b, op->imm & 255, -1, (unsigned)(op->imm >> 8), false);
        return;
    case NODE_LINK:
        pair_links(e, op);
        return;
    case POINTER_VIEW: {
        if (!op->native_cell) fatal("non-native projected address in machine emitter");
        int scale;
        unsigned offset;
        if (projected_width(op->imm)) {
            const RowLayout *layout = (const RowLayout *)op->text;
            unsigned slot = (unsigned)op->imm & 65535;
            if (!layout || slot >= layout->slots) fatal("invalid native row cell address");
            RowLeaf leaf = row_leaves(layout)[slot];
            unsigned base = displacement(e, op->a);
            position(e, op, base);
            memory(e, 0x8b, DX, base);
            scale = native_row_home(e->function->storage[op->a]) ?
                unique_row_address(e, layout, leaf.column, base, &offset) :
                row_layout_address(e, layout, leaf.column, NULL, &offset);
            if (op->contract) offset -= layout->columns[leaf.column].offset;
            else offset += op->scratch;
        } else {
            scale = indexed_address(e, op);
            offset = sequence_header(e, op->a);
        }
        encode(e, 0x48, 0x8d);
        element_address(e, AX, DX, scale, offset);
        break;
    }
    case POINTER_GET: {
        if (!op->native_cell || !op->cell_type) fatal("non-native projected read in machine emitter");
        Instruction load = *op;
        load.op = NODE_LOAD;
        load.imm = op->cell_type | ((uint64_t)op->scratch << 8);
        store_scalar(e, op->dst, get(e, &load));
        return;
    }
    case POINTER_SET:
        if (!op->native_cell || !op->cell_type) fatal("non-native projected write in machine emitter");
        load_scalar(e, DX, op->dst);
        write_numeric(e, op->a, op->cell_type, -1, op->scratch, false);
        return;
    case POINTER_EQUAL:
        if (!op->native_cell) fatal("non-native projected comparison in machine emitter");
        load_scalar(e, AX, op->a);
        load_scalar(e, CX, op->b);
        if (op->imm >> 31) {
            unsigned left_slots = (op->imm >> 15) & 32767, right_slots = op->imm & 32767;
            bool indexed = (op->imm & (1u << 30)) != 0;
            unsigned left = indexed ? op->divisor >> 32 : left_slots * SLOT_SIZE;
            unsigned right = indexed ? (uint32_t)op->divisor : right_slots * SLOT_SIZE;
            if (left_slots == 1 && right_slots == 1)
                encode(e, 0x48, 0x39, 0xc8, 0x0f, 0x95, 0xc0);
            else {
                Label *after = allocate(sizeof(Label)), *done = allocate(sizeof(Label));
                encode(e, 0x48, 0x39, 0xc8); // compare a, b
                branch(e, 0x87, after);
                encode(e, 0x48, 0x29, 0xc1); // b-a
                binary_immediate(e, CX, 7, left, true);
                branch(e, 0, done);
                mark(e, after);
                encode(e, 0x48, 0x29, 0xc8); // a-b
                binary_immediate(e, AX, 7, right, true);
                mark(e, done);
                encode(e, 0x0f, 0x93, 0xc0); // setae
            }
        } else encode(e, 0x48, 0x39, 0xc8, 0x0f, op->imm ? 0x95 : 0x94, 0xc0);
        encode(e, 0x0f, 0xb6, 0xc0);
        break;
    case POINTER_ADDRESS:
        frame_access(e, 0x8d, AX, displacement(e, op->a));
        break;
    case POINTER_LOAD: case POINTER_OFFSET:
        load_scalar(e, AX, op->a);
        encode(e, 0x48, op->op == POINTER_LOAD ? 0x8b : 0x8d);
        element_address(e, AX, AX, -1, op->native_cell ? op->scratch : (unsigned)op->imm * SLOT_SIZE);
        break;
    case POINTER_STORE:
        load_scalar(e, AX, op->a);
        load_scalar(e, CX, op->b);
        encode(e, 0x48, 0x89);
        element_address(e, CX, AX, -1, (unsigned)op->imm * SLOT_SIZE);
        return;
    case CONSTANT:
        if (out.reg == IMMEDIATE) return;
        load_constant(e, out.reg, op->imm);
        if (out.reg) return;
        break;
    case COPY:
        if (e->scalar && floating(op->imm)) {
            bool single = unqualified(op->imm) == F32;
            unsigned dst = scalar_real(e, op->dst, single);
            if (dst || scalar_real(e, op->a, single)) {
                load_real(e, dst, op->a, single);
                store_real(e, op->dst, dst, single);
                return;
            }
        }
        copy_scalar(e, op);
        return;
    case MATH:
        if (floating(op->imm & 255)) floating_math(e, op, op->imm & 255, op->imm >> 8);
        else store_scalar(e, op->dst, math(e, op, op->imm >> 8));
        return;
    case INTRINSIC: {
        Intrinsic kind = op->imm >> 8;
        if (kind == SQUARE_ROOT || kind == FUSED_MULTIPLY_ADD) {
            real_intrinsic(e, op, kind);
            return;
        }
        if (kind >= CHECKED_ADD && kind <= CHECKED_MUL) {
            store_scalar(e, op->dst, math(e, op, (Operator)(kind - CHECKED_ADD)));
            return;
        }
        intrinsic(e, op);
        break;
    }
    case COMPARE: comparison(e, op); break;
    case IF_COMPARE:
        if (!tag_arm(op)) comparison(e, op);
        else if (op->imm & TAG_FIRST) jump_table(e, op);
        return;
    case CONVERT: {
        Type source = op->imm & 255, target = op->imm >> 8;
        if (!op->reasons && integer(source) && integer(target) &&
            (unqualified(source) & ~WRAP) == (unqualified(target) & ~WRAP)) {
            copy_scalar(e, op);
            return;
        }
        if (e->scalar && integer(source) && floating(target)) {
            unsigned reg = scalar_real(e, op->dst, unqualified(target) == F32);
            if (reg) {
                load_scalar(e, AX, op->a);
                real_register_to(e, source, target, reg, true);
                return;
            }
        }
        convert_scalar(e, op);
        break;
    }
    case LENGTH:
        if (e->function->storage[op->a].text_home == TEXT_HOME_SPAN)
            memory(e, 0x8b, AX, displacement(e, op->a) + 8);
        else if (e->function->storage[op->a].text_home == TEXT_HOME_SLICE)
            stack_operand(e, 0x8b, AX, displacement(e, op->a) + 8, false);
        else if (e->function->storage[op->a].text_home == TEXT_HOME_LITERAL)
            load_constant(e, AX, e->function->storage[op->a].literal->imm);
        else if (e->function->storage[op->a].text_home) {
            Label *empty = allocate(sizeof(Label));
            load_scalar(e, AX, op->a);
            encode(e, 0x48, 0x85, 0xc0);
            branch(e, 0x84, empty);
            encode(e, 0x48, 0x8b, 0x00);
            mark(e, empty);
        } else sequence_length(e, AX, op->a);
        break;
    case COUNT: count_bytes(e, op); break;
    case CPU_VALUE:
        if (op->imm >= MACHINE_FIELDS) fatal("invalid machine field");
        if (uses_pin(e->function, PIN_STATE)) {
            frame_access(e, 0x8b, AX, e->function->frame_bytes - 16);
            encode(e, 0x48, 0x8b, 0x40, MACHINE_OFFSET);
        } else encode(e, 0x49, 0x8b, 0x44, 0x24, MACHINE_OFFSET);
        encode(e, 0x48, 0x8b, 0x40, op->imm * 8);
        break;
    case GET: case ROW_GET: case ITER_LOAD: case NODE_LOAD:
        if (op->op==GET && native_nested_header_home(e->function->storage[op->a])) {
            get_nested_header_packet(e,op);
            return;
        }
        if (op->op == GET && native_nested_list_home(e->function->storage[op->a])) {
            get_nested_span(e, op);
            return;
        }
        if (op->op == GET && out.text_home == TEXT_HOME_SPAN && e->function->storage[op->a].view_list_home) {
            get_view_span(e, op);
            return;
        }
        if (!out.memory_operand) store_scalar(e, op->dst, get(e, op));
        return;
    case CHECK_INDEX:
        if (op->reasons & (1u << P_INDEX)) {
            if (e->function->storage[op->a].text_home) text_position(e, op);
            else position(e, op, e->function->storage[op->a].fixed_array ? 0 : displacement(e, op->a));
        }
        return;
    case PREFETCH: prefetch_data(e, op); return;
    case ITER_BEGIN: case ITER_END: case ITER_NEXT: store_scalar(e, op->dst, cursor(e, op)); return;
    case APPEND: case SET: case PAR_STORE: case ROW_SET: write_element(e, op); return;
    case STACK_ARGS: stack_arguments(e, op); return;
    case ARRAY_STORAGE: fixed_array(e, op); return;
    case IF_FALSE: case IF_TRUE: {
        unsigned condition = operand(e, AX, op->a, false);
        rex(e, false, condition, condition);
        encode(e, 0x85, operands(condition, condition));
        branch(e, op->op == IF_FALSE ? 0x84 : 0x85, op->target);
        return;
    }
    case FINISH: {
        if (e->function->typed_register_result) {
            load_scalar(e, DX, op->a);
            branch(e, 0, e->leave);
            return;
        }
        bool alternate = uses_pin(e->function, PIN_RESULT);
        if (alternate) {
            frame_access(e, 0x8b, DX, e->function->frame_bytes - 8);
            encode(e, 0x48, 0x85, 0xd2);
        } else encode(e, 0x4d, 0x85, 0xed);
        branch(e, 0x84, e->leave);
        unsigned base = alternate ? DX : 13;
        int count = value_slots(op->imm);
        if (e->function->typed_plain_packet) {
            if (op->a) for (int j = 0; j < count; ++j) {
                unsigned value = operand(e, AX, op->a + j, true);
                rex(e, true, value, base);
                byte(e, 0x89);
                element_address(e, value, base, -1, (unsigned)j * sizeof(uint64_t));
            }
        } else if (!op->split_result && count > 4) {
            frame_access(e, 0x8d, SI, displacement(e, op->a));
            load_constant(e, CX, 0);
            Label *loop = allocate(sizeof(Label));
            mark(e, loop);
            encode(e, 0x48, 0x8b);
            element_address(e, AX, SI, 0, 0);
            rex(e, true, AX, base);
            byte(e, 0x89);
            element_address(e, AX, base, 0, 0);
            binary_immediate(e, CX, 0, SLOT_SIZE, false);
            binary_immediate(e, CX, 7, (unsigned)count * SLOT_SIZE, false);
            branch(e, 0x85, loop);
        } else for (int j = 0; j < count; ++j) {
            unsigned value = operand(e, AX, op->a + j, true);
            rex(e, true, value, base);
            byte(e, 0x89);
            element_address(e, value, base, -1, (unsigned)j * SLOT_SIZE);
        }
        branch(e, 0, e->leave);
        return;
    }
    default: fatal("invalid native operation");
    }
    store_scalar(e, op->dst, AX);
}

void machine_op(Encoder *e, Instruction *op) {
    if (!op->inactive) {
        emit_machine_op(e, op);
        return;
    }
    unsigned features = e->features;
    bool upper_dirty = e->upper_dirty;
    emit_machine_op(e, op);
    e->features = features;
    e->upper_dirty = upper_dirty;
}
