#include "native_encoding.h"
#include "native_target.h"
#include "native_ops.h"

static const unsigned char floating_ops[] = {[ADD] = 0x58, [SUB] = 0x5c, [MUL] = 0x59, [DIV] = 0x5e};
static const unsigned char integer_ops[] = {
    [ADD] = 0xfe, [SUB] = 0xfa, [BIT_AND] = 0xdb, [BIT_OR] = 0xeb, [BIT_XOR] = 0xef
};

static void sse(Encoder *e, unsigned prefix, unsigned opcode, unsigned dst, unsigned src) {
    unsigned pp = prefix == 0x66 ? 1 : prefix == 0xf3 ? 2 : prefix == 0xf2 ? 3 : 0;
    if (evex_only(e->encoding) && !e->vl && (opcode == 0xfe || (!pp && opcode == 0x58))) {
        evex_opcode(e, 0, false, 1, false, pp, opcode, dst, dst, src, 0);
        byte(e, operands(dst, src));
        return;
    }
    unsigned lhs = dst;
    switch (opcode) {
    case 0x28: case 0x50: case 0x51: case 0x6e: case 0x70: case 0x7e: lhs = 0; break;
    case 0x72: case 0x73: lhs = src; break;
    }
    xmm(e, false, pp, opcode, dst, lhs, src);
}

static bool zmm(Encoder *e) {
    if (capped_vector(e->encoding)) return false;
    return e->profile ? (profile_features(e->profile) & CPU_HAS_AVX512F) != 0 : e->cpu >= 4;
}

static void evex(Encoder *e, unsigned map, bool w, unsigned prefix, unsigned opcode,
                 unsigned dst, unsigned a, unsigned b, unsigned mask) {
    evex_opcode(e, e->vl, false, map, w, prefix, opcode, dst, a, b, mask);
}

static void zreg(Encoder *e, unsigned map, bool w, unsigned prefix, unsigned opcode,
                 unsigned dst, unsigned a, unsigned b) {
    evex(e, map, w, prefix, opcode, dst, a, b, 0);
    byte(e, (unsigned char)operands(dst, b));
}

static void extract(Encoder *e, unsigned dst, unsigned src, unsigned part) {
    zreg(e, 3, false, 1, 0x19, src, 0, dst);
    byte(e, (unsigned char)part);
}

static void insert(Encoder *e, unsigned dst, unsigned src, unsigned part) {
    zreg(e, 3, false, 1, 0x18, dst, dst, src);
    byte(e, (unsigned char)part);
}

static void arithmetic(Encoder *e, bool wide, unsigned prefix, unsigned opcode, unsigned dst, unsigned src) {
    if (wide) vex(e, true, false, 1, prefix == 0x66, opcode, dst, dst, src);
    else sse(e, prefix, opcode, dst, src);
}

static void shuffle(Encoder *e, unsigned dst, unsigned src, unsigned order) {
    sse(e, 0x66, 0x70, dst, src);
    byte(e, order);
}

static int half_lanes(Type type) {
    return vector_scalar(type) == F64 ? 2 : 4;
}

static int halves(Type type) {
    return (int)((vector_bytes(type) + 15) / 16);
}

static void read_lane(Encoder *e, unsigned dst, int slot, Type lane) {
    if (floating(lane)) {
        load_real(e, dst, slot, lane == F32);
        return;
    }
    load_scalar(e, AX, slot);
    if (lane == BOOL) encode(e, 0xf7, 0xd8);
    sse(e, 0x66, 0x6e, dst, AX);
}

static void write_lane(Encoder *e, unsigned src, int slot, Type lane, int index) {
    if (index) {
        shuffle(e, 6, src, lane == F64 ? 0x4e : (unsigned)index);
        src = 6;
    }
    if (floating(lane)) {
        store_real(e, slot, src, lane == F32);
        return;
    }
    sse(e, 0x66, 0x7e, src, AX);
    if (lane == BOOL) encode(e, 0xf7, 0xd8);
    else encode(e, 0x48, 0x63, 0xc0);
    store_scalar(e, slot, AX);
}

static void read_half(Encoder *e, Type type, unsigned dst, int slot, int part) {
    Storage loc = e->function->storage[slot];
    if (loc.vector_reg) {
        unsigned reg = loc.vector_reg + (e->cpu >= 3 ? part / 2 : part);
        if (part && vector_bytes(type) == 64 && zmm(e)) {
            extract(e, dst, loc.vector_reg, (unsigned)part);
        } else if ((part & 1) && e->cpu >= 3) {
            e->features |= ISA_AVX;
            vex(e, true, false, 3, 1, 0x19, reg, 0, dst);
            byte(e, 1);
        } else sse(e, 0, 0x28, dst, reg);
        return;
    }
    if (loc.vector) {
        bool pair = vector_bytes(type) == 8;
        vector_frame(e, false, pair ? 2 : 0, pair ? 0x7e : 0x10, dst, loc.offset + 16 * part);
        return;
    }
    Type lane = vector_scalar(type);
    int width = half_lanes(type), count = vector_lanes(type);
    for (int j = 0; j < width; ++j) {
        int i = part * width + j;
        if (i < count) read_lane(e, 3 + j, slot + i, lane);
        else sse(e, 0x66, 0xef, 3 + j, 3 + j);
    }
    if (lane != F64) {
        sse(e, 0x66, 0x62, 3, 4);
        sse(e, 0x66, 0x62, 5, 6);
    }
    sse(e, 0x66, 0x6c, 3, lane == F64 ? 4 : 5);
    sse(e, 0, 0x28, dst, 3);
}

static void write_half(Encoder *e, Type type, unsigned src, int slot, int part) {
    Storage loc = e->function->storage[slot];
    if (loc.vector_reg) {
        unsigned reg = loc.vector_reg + (e->cpu >= 3 ? part / 2 : part);
        bool upper = vector_bytes(type) >= 32 && use_vex(e);
        if ((part || upper) && vector_bytes(type) == 64 && zmm(e)) {
            insert(e, loc.vector_reg, src, (unsigned)part);
        } else if (((part & 1) || upper) && e->cpu >= 3) {
            e->features |= ISA_AVX;
            vex(e, true, false, 3, 1, 0x18, reg, reg, src);
            byte(e, part & 1);
        } else sse(e, 0, 0x28, reg, src);
        return;
    }
    if (loc.vector) {
        bool pair = vector_bytes(type) == 8;
        vector_frame(e, false, pair ? 1 : 0, pair ? 0xd6 : 0x11, src, loc.offset + 16 * part);
        return;
    }
    int width = half_lanes(type), count = vector_lanes(type);
    for (int j = 0; j < width && part * width + j < count; ++j)
        write_lane(e, src, slot + part * width + j, vector_scalar(type), j);
}

static void read_vector(Encoder *e, Type type, unsigned dst, int slot, int part, bool wide) {
    Storage loc = e->function->storage[slot];
    if (wide && loc.vector_reg) {
        vex(e, true, false, 1, 0, 0x28, dst, 0, loc.vector_reg + part / 2);
        return;
    }
    if (wide && loc.vector) {
        vector_frame(e, true, 0, 0x10, dst, loc.offset + 16 * part);
        return;
    }
    read_half(e, type, dst, slot, part);
    if (wide) {
        read_half(e, type, 7, slot, part + 1);
        vex(e, true, false, 3, 1, 0x18, dst, dst, 7);
        byte(e, 1);
    }
}

static void write_vector(Encoder *e, Type type, unsigned src, int slot, int part, bool wide) {
    Storage loc = e->function->storage[slot];
    if (wide && loc.vector_reg) {
        vex(e, true, false, 1, 0, 0x28, loc.vector_reg + part / 2, 0, src);
        return;
    }
    if (wide && loc.vector) {
        vector_frame(e, true, 0, 0x11, src, loc.offset + 16 * part);
        return;
    }
    write_half(e, type, src, slot, part);
    if (wide) {
        vex(e, true, false, 3, 1, 0x19, src, 0, 7);
        byte(e, 1);
        write_half(e, type, 7, slot, part + 1);
    }
}

static void splat(Encoder *e, Type type, int slot, bool wide) {
    Type lane = vector_scalar(type);
    read_lane(e, 0, slot, lane);
    if (lane == F64) sse(e, 0x66, 0x14, 0, 0);
    else shuffle(e, 0, 0, 0);
    if (wide) {
        vex(e, true, false, 3, 1, 0x18, 0, 0, 0);
        byte(e, 1);
    }
}

static void multiply_words(Encoder *e) {
    if (e->cpu >= 3) {
        e->features |= ISA_AVX;
        vex(e, false, false, 2, 1, 0x40, 0, 0, 1);
        return;
    }
    shuffle(e, 2, 0, 0xf5);
    shuffle(e, 3, 1, 0xf5);
    sse(e, 0x66, 0xf4, 0, 1);
    sse(e, 0x66, 0xf4, 2, 3);
    shuffle(e, 0, 0, 0x88);
    shuffle(e, 2, 2, 0x88);
    sse(e, 0x66, 0x62, 0, 2);
}

static unsigned vector_math(Encoder *e, Type lane, Operator op, bool wide) {
    if (op == INVERT || op == NOT || (op == NEG && floating(lane))) {
        arithmetic(e, wide, 0x66, 0x76, 2, 2);
        if (op == NEG) {
            unsigned shift = lane == F64 ? 0x73 : 0x72;
            if (wide) vex(e, true, false, 1, 1, shift, 6, 2, 2);
            else sse(e, 0x66, shift, 6, 2);
            byte(e, lane == F64 ? 63 : 31);
        }
        arithmetic(e, wide, 0x66, 0xef, 0, 2);
    } else if (op == NEG) {
        sse(e, 0x66, 0xef, 1, 1);
        sse(e, 0x66, 0xfa, 1, 0);
        return 1;
    } else if (floating(lane)) {
        if (op > DIV) fatal("invalid floating vector operation");
        arithmetic(e, wide, lane == F64 ? 0x66 : 0, floating_ops[op], 0, 1);
    } else if (op == MUL) multiply_words(e);
    else {
        if (op > BIT_XOR || !integer_ops[op]) fatal("invalid integer vector operation");
        arithmetic(e, wide, 0x66, integer_ops[op], 0, 1);
    }
    return 0;
}

static unsigned vector_compare(Encoder *e, Type lane, Operator op, bool wide) {
    if (floating(lane)) {
        unsigned reverse = op == GT || op == GE;
        arithmetic(e, wide, lane == F64 ? 0x66 : 0, 0xc2, reverse, !reverse);
        byte(e, op == NE ? 4 : op == EQ ? 0 : op == GT || op == LT ? 1 : 2);
        return reverse;
    }
    unsigned reverse = op == LT || op == GE;
    arithmetic(e, wide, 0x66, op == EQ || op == NE ? 0x76 : 0x66, reverse, !reverse);
    if (op == NE || op == GE || op == LE) {
        arithmetic(e, wide, 0x66, 0x76, 2, 2);
        arithmetic(e, wide, 0x66, 0xef, reverse, 2);
    }
    return reverse;
}

static void compare_doubles(Encoder *e, Instruction *op, Type type) {
    int parts = halves(type);
    for (int part = 0; part < parts; ++part) {
        read_half(e, type, 0, op->a, part);
        read_half(e, type, 1, op->b, part);
        unsigned result = vector_compare(e, F64, op->imm >> 8, false);
        if (!(part & 1)) sse(e, 0, 0x28, 2, result);
        else {
            sse(e, 0, 0xc6, 2, result);
            byte(e, 0x88);
        }
        if (parts == 1) shuffle(e, 2, 2, 0x88);
        if (parts == 1 || (part & 1)) write_half(e, vector_mask(type), 2, op->dst, part / 2);
    }
}

static void reduce_half(Encoder *e, Type lane, unsigned reg, int count) {
    if (count == 1) return;
    if (lane == F64) {
        shuffle(e, 1, reg, 0x4e);
        sse(e, 0xf2, 0x58, reg, 1);
        return;
    }
    if (count == 3) shuffle(e, 2, reg, 0xaa);
    shuffle(e, 1, reg, 0xb1);
    if (lane == F32) sse(e, 0, 0x58, reg, 1);
    else sse(e, 0x66, 0xfe, reg, 1);
    if (count == 2) return;
    if (count == 4) shuffle(e, 2, reg, 0xaa);
    if (lane == F32) sse(e, 0xf3, 0x58, reg, 2);
    else sse(e, 0x66, 0xfe, reg, 2);
}

static void zframe(Encoder *e, unsigned reg, unsigned offset, bool store) {
    evex(e, 1, false, 0, store ? 0x11 : 0x10, reg, 0, e->frame_base, 0);
    unsigned bytes = 16u << e->vl;
    if (!(offset & (bytes - 1)) && offset <= bytes * 127) address_bytes(e, e->frame_base, reg, offset / bytes);
    else {
        byte(e, (unsigned char)frame_operand(e, reg));
        frame_offset(e, offset);
    }
}

static unsigned packed_source(Encoder *e, Type type, int slot, unsigned tmp, int part, bool full) {
    Storage loc = e->function->storage[slot];
    if (loc.vector_reg) return loc.vector_reg + part;
    if (full) zframe(e, tmp, loc.offset, false);
    else read_vector(e, type, tmp, slot, part * 2, true);
    return tmp;
}

static unsigned zread(Encoder *e, Type type, int slot, unsigned tmp, int part);

static void packed_mask(Encoder *e, Instruction *op, Type type, unsigned lanes) {
    bool full = lanes == 16 && zmm(e);
    if (full || evex_only(e->encoding)) {
        bool split = lanes == 16 && !full;
        if (split) {
            unsigned high = zread(e, type, op->a, 0, 1);
            zreg(e, 2, false, 1, 0x27, 1, high, high);
            encode(e, 0xc5, 0xf8, 0x93, 0xd1, 0xc1, 0xe2, 8);
        }
        unsigned src = zread(e, type, op->a, 0, 0);
        zreg(e, 2, false, 1, 0x27, 1, src, src);
        encode(e, 0xc5, 0xf8, 0x93, 0xc1);
        if (split) encode(e, 0x09, 0xd0);
        return;
    }
    e->features |= ISA_AVX;
    unsigned src = packed_source(e, type, op->a, 0, 0, false);
    vex(e, true, false, 1, 0, 0x50, AX, 0, src);
    if (lanes == 16) {
        src = packed_source(e, type, op->a, 0, 1, false);
        vex(e, true, false, 1, 0, 0x50, CX, 0, src);
        encode(e, 0xc1, 0xe1, 8, 0x09, 0xc8);
    }
}

static void reduce_mask(Encoder *e, Instruction *op, Type type) {
    unsigned lanes = (unsigned)vector_lanes(type);
    unsigned mask = (1u << lanes) - 1;
    unsigned kind = op->imm >> 8;
    if (evex_only(e->encoding) || (!op->narrow && e->cpu >= 3 && lanes >= 8))
        packed_mask(e, op, type, lanes);
    else {
        read_half(e, type, 0, op->a, 0);
        sse(e, 0, 0x50, lanes > 4 ? DX : AX, 0);
        for (int part = 1; part < halves(type); ++part) {
            read_half(e, type, 0, op->a, part);
            sse(e, 0, 0x50, CX, 0);
            encode(e, 0xc1, 0xe1, 4 * part, 0x09, 0xca);
        }
        if (lanes > 4) encode(e, 0x89, 0xd0);
    }
    if (lanes < 4) encode(e, 0x83, 0xe0, mask);
    else if (kind == VECTOR_ANY) encode(e, 0x85, 0xc0);
    if (kind == VECTOR_ALL || kind == VECTOR_ANY) {
        if (kind == VECTOR_ALL) {
            byte(e, 0x3d);
            word(e, mask);
        }
        encode(e, 0x0f, kind == VECTOR_ALL ? 0x94 : 0x95, 0xc0, 0x0f, 0xb6, 0xc0);
    } else if (profile_features(e->profile ? e->profile : e->cpu) & CPU_HAS_POPCNT) {
        e->features |= ISA_POPCNT;
        encode(e, 0xf3, 0x0f, 0xb8, 0xc0);
    } else scalar_bit_count(e, lanes <= 8 ? 8 : 16);
    store_scalar(e, op->dst, AX);
}

static void packed_sum(Encoder *e, Instruction *op, Type type, Type lane) {
    bool pd = lane == F64;
    bool full = vector_bytes(type) == 64 && zmm(e);
    bool extended = full || evex_only(e->encoding);
    unsigned scalar = pd ? 3 : 2;
    int parts = !full && vector_bytes(type) == 64 ? 2 : 1;
    e->features |= ISA_AVX;
    for (int part = 0; part < parts; ++part) {
        unsigned dst = part * 2;
        unsigned src = evex_only(e->encoding) ? zread(e, type, op->a, dst, part) :
                       packed_source(e, type, op->a, dst, part, full);
        for (unsigned step = 0; step < (pd ? 1u : 2u); ++step) {
            if (extended) zreg(e, 1, pd, pd, 0xc6, 1, src, src);
            else vex(e, true, false, 1, pd, 0xc6, 1, src, src);
            byte(e, pd ? (full ? 0x55 : 5) : step ? 0x4e : 0xb1);
            if (extended) zreg(e, 1, pd, pd, 0x58, dst, src, 1);
            else vex(e, true, false, 1, pd, 0x58, dst, src, 1);
            src = dst;
        }
        if (full) {
            zreg(e, 3, false, 1, 0x23, 1, dst, dst);
            byte(e, 0xb1);
            zreg(e, 1, pd, pd, 0x58, dst, dst, 1);
            extract(e, 1, dst, 2);
        } else if (extended) extract(e, 1, dst, 1);
        else {
            vex(e, true, false, 3, 1, 0x19, dst, 0, 1);
            byte(e, 1);
        }
        xmm(e, false, scalar, 0x58, dst, dst, 1);
    }
    if (parts == 2) xmm(e, false, scalar, 0x58, 0, 0, 2);
    store_real(e, op->dst, 0, !pd);
}

static void reduce(Encoder *e, Instruction *op, Type type) {
    Type lane = vector_scalar(type);
    if (lane == BOOL) {
        reduce_mask(e, op, type);
        return;
    }
    int width = half_lanes(type), count = vector_lanes(type);
    if ((!op->narrow || evex_only(e->encoding)) && e->cpu >= 3 && count >= 2 * width) {
        packed_sum(e, op, type, lane);
        return;
    }
    for (int part = 0; part < halves(type); ++part) {
        unsigned reg = part == 0 ? 0 : part == 3 ? 3 : 7;
        int remaining = count - part * width;
        read_half(e, type, reg, op->a, part);
        reduce_half(e, lane, reg, remaining < width ? remaining : width);
        unsigned prefix = lane == F64 ? 0xf2 : 0xf3;
        if (part == 3) sse(e, prefix, 0x58, 7, 3);
        if (part & 1) sse(e, prefix, 0x58, 0, 7);
    }
    write_lane(e, 0, op->dst, lane, 0);
}

static bool resident_vectors(Encoder *e, Instruction *op, Type type, bool wide, int parts) {
    if (op->op != COPY && op->op != VECTOR_MATH) return false;
    if (parts > 1 && !wide && e->cpu >= 3) return false;
    Storage *slots = e->function->storage;
    unsigned dest = slots[op->dst].vector_reg;
    unsigned a = slots[op->a].vector_reg;
    unsigned b = slots[op->b].vector_reg;
    if (!dest || !a) return false;
    bool copy = op->op == COPY;
    if (copy && dest == a) return true;
    if (!copy && (!b || (!wide && dest == b && dest != a))) return false;
    Type lane = vector_scalar(type);
    unsigned code = 0x28;
    unsigned prefix = 0;
    if (!copy) {
        Operator kind = op->imm >> 8;
        if (floating(lane)) {
            if (kind > DIV) return false;
            code = floating_ops[kind];
            if (lane == F64) prefix = 0x66;
        } else {
            if (kind > BIT_XOR || !integer_ops[kind]) return false;
            code = integer_ops[kind];
            prefix = 0x66;
        }
    }
    for (int j = 0; j < parts; ++j) {
        if (wide) vex(e, true, false, 1, prefix == 0x66, code, dest + j, copy ? 0 : a + j, (copy ? a : b) + j);
        else {
            if (dest != a) sse(e, 0, 0x28, dest + j, a + j);
            if (!copy) sse(e, prefix, code, dest + j, b + j);
        }
    }
    return true;
}

static void zmove(Encoder *e, unsigned dst, unsigned src) {
    if (dst != src) zreg(e, 1, false, 0, 0x28, dst, 0, src);
}

static unsigned zread(Encoder *e, Type type, int slot, unsigned tmp, int part) {
    Storage loc = e->function->storage[slot];
    if (loc.vector_reg) return loc.vector_reg + part;
    if (loc.vector && vector_bytes(type) >= 16) zframe(e, tmp, loc.offset + 32 * part, false);
    else {
        read_half(e, type, tmp, slot, part * 2);
        for (int lane = 1; lane < (1 << e->vl); ++lane) {
            read_half(e, type, 7, slot, part * 2 + lane);
            insert(e, tmp, 7, (unsigned)lane);
        }
    }
    return tmp;
}

static void zwrite(Encoder *e, Type type, int slot, unsigned src, int part) {
    Storage loc = e->function->storage[slot];
    if (loc.vector_reg) zmove(e, loc.vector_reg + part, src);
    else if (loc.vector && vector_bytes(type) >= 16) zframe(e, src, loc.offset + 32 * part, true);
    else {
        write_half(e, type, src, slot, part * 2);
        for (int lane = 1; lane < (1 << e->vl); ++lane) {
            extract(e, 7, src, (unsigned)lane);
            write_half(e, type, 7, slot, part * 2 + lane);
        }
    }
}

static void ternary(Encoder *e, unsigned dst, unsigned a, unsigned b, unsigned table, unsigned mask) {
    evex(e, 3, false, 1, 0x25, dst, a, b, mask);
    encode(e, operands(dst, b), table);
}

static void zmath(Encoder *e, Type lane, Operator op, unsigned dst, unsigned a, unsigned b) {
    bool pd = lane == F64;
    if (op == NEG && integer(lane)) {
        zreg(e, 1, false, 1, 0xef, 2, 2, 2);
        zreg(e, 1, false, 1, 0xfa, dst, 2, a);
    } else if (op == NEG) {
        ternary(e, 2, 2, 2, 0xff, 0);
        zreg(e, 1, pd, 1, pd ? 0x73 : 0x72, 6, 2, 2);
        byte(e, pd ? 63 : 31);
        zreg(e, 1, false, 1, 0xef, dst, a, 2);
    } else if (op == INVERT || op == NOT) ternary(e, dst, a, a, 0x55, 0);
    else if (integer(lane) && op == MUL) zreg(e, 2, false, 1, 0x40, dst, a, b);
    else if (lane == BOOL || integer(lane)) {
        if (op > BIT_XOR || !integer_ops[op]) fatal("invalid integer vector operation");
        zreg(e, 1, false, 1, integer_ops[op], dst, a, b);
    } else {
        if (op > DIV) fatal("invalid floating vector operation");
        zreg(e, 1, pd, pd, floating_ops[op], dst, a, b);
    }
}

static void zvector(Encoder *e, Instruction *op, Type type, Type lane, int part) {
    bool pd = lane == F64;
    unsigned dst = e->function->storage[op->dst].vector_reg;
    if (dst) dst += part;
    Operator kind = op->imm >> 8;
    if (op->op == VECTOR_SPLAT) {
        read_lane(e, 0, op->a, lane);
        if (pd && !e->vl) {
            zreg(e, 1, true, 1, 0xc6, dst, 0, 0);
            byte(e, 0);
        } else zreg(e, 2, pd, 1, pd ? 0x19 : 0x18, dst, 0, 0);
        zwrite(e, type, op->dst, dst, part);
        return;
    }
    unsigned a;
    if (op->op == VECTOR_SELECT && pd) {
        bool wide = e->vl == 2;
        if (wide) e->features |= ISA_AVX;
        read_vector(e, vector_mask(type), 0, op->a, part, wide);
        zreg(e, 2, false, 1, 0x25, 0, 0, 0);
        a = 0;
    } else a = zread(e, op->op == VECTOR_SELECT ? vector_mask(type) : type, op->a, 0, part);
    unsigned b = op->b ? zread(e, type, op->b, 1, part) : 0;
    unsigned c = op->c ? zread(e, type, op->c, 2, part) : 0;
    switch (op->op) {
    case COPY: case VECTOR_BUILD: dst = a; break;
    case VECTOR_MATH: zmath(e, lane, kind, dst, a, b); break;
    case VECTOR_SQRT: zreg(e, 1, pd, pd, 0x51, dst, 0, a); break;
    case VECTOR_COMPARE:
        if (lane == BOOL) {
            ternary(e, dst, a, b, kind == EQ ? 0x99 : 0x66, 0);
            break;
        }
        bool reverse = kind == GT || kind == GE;
        if (integer(lane)) zreg(e, 3, false, 1, 0x1f, 1, reverse ? b : a, reverse ? a : b);
        else zreg(e, 1, pd, pd, 0xc2, 1, reverse ? b : a, reverse ? a : b);
        byte(e, kind == NE ? 4 : kind == EQ ? 0 : kind == GT || kind == LT ? 1 : 2);
        type = vector_mask(type);
        if (pd) dst = 0;
        ternary(e, dst, dst, dst, 0xff, 0x81);
        if (pd) {
            bool wide = e->vl == 2;
            if (wide) e->features |= ISA_AVX;
            write_vector(e, type, 0, op->dst, part, wide);
            return;
        }
        break;
    case VECTOR_SELECT: case VECTOR_FMA:
        if (a != dst && (dst == b || dst == c)) dst = 0;
        zmove(e, dst, a);
        if (op->op == VECTOR_SELECT) ternary(e, dst, b, c, 0xca, 0);
        else zreg(e, 2, pd, 1, 0xa8, dst, b, c);
        break;
    default: fatal("invalid wide vector instruction");
    }
    zwrite(e, type, op->dst, dst, part);
}

void vector_code(Encoder *e, Instruction *op) {
    Type type = op->imm & 255;
    Type lane = vector_scalar(type);
    unsigned bytes = vector_bytes(type);
    e->vl = bytes == 64 && zmm(e) ? 2 : bytes >= 32 ? 1 : 0;
    if (op->op == COPY) {
        unsigned reg = e->function->storage[op->a].vector_reg;
        if (reg && reg == e->function->storage[op->dst].vector_reg) return;
    }
    if (op->op == VECTOR_REDUCE) {
        reduce(e, op, type);
        return;
    }
    if (e->vl == 2 || evex_only(e->encoding)) {
        zvector(e, op, type, lane, 0);
        if (bytes == 64 && e->vl == 1) zvector(e, op, type, lane, 1);
        return;
    }
    if (op->op == VECTOR_COMPARE && lane == F64) {
        compare_doubles(e, op, type);
        return;
    }
    bool select = op->op == VECTOR_SELECT;
    bool wide = e->cpu >= 3 && vector_bytes(type) >= 32 && !(select && lane == F64);
    bool integer = wide_integer(op, lane);
    if (wide && integer && e->profile && !(profile_features(e->profile) & CPU_HAS_AVX2)) wide = false;
    if (wide) {
        e->upper_dirty = true;
        e->features |= integer ? ISA_AVX2 : ISA_AVX;
    }
    int parts = halves(type);
    if (resident_vectors(e, op, type, wide, wide ? parts / 2 : parts)) return;
    for (int part = 0; part < parts; part += wide ? 2 : 1) {
        Type output = type;
        unsigned result = 0;
        if (op->op == VECTOR_SPLAT) splat(e, type, op->a, wide);
        else if (select && lane == F64) {
            read_half(e, vector_mask(type), 0, op->a, part / 2);
            sse(e, 0x66, part & 1 ? 0x6a : 0x62, 0, 0);
        } else read_vector(e, select ? vector_mask(type) : type, 0, op->a, part, wide);
        if (op->b) read_vector(e, type, 1, op->b, part, wide);
        if (op->c) read_vector(e, type, 2, op->c, part, wide);
        switch (op->op) {
        case COPY: case VECTOR_BUILD: case VECTOR_SPLAT: break;
        case VECTOR_MATH: result = vector_math(e, lane, op->imm >> 8, wide); break;
        case VECTOR_COMPARE:
            output = vector_mask(type);
            result = vector_compare(e, lane, op->imm >> 8, wide);
            break;
        case VECTOR_SELECT:
            arithmetic(e, wide, 0, 0x54, 1, 0);
            arithmetic(e, wide, 0, 0x55, 0, 2);
            arithmetic(e, wide, 0, 0x56, 0, 1);
            break;
        case VECTOR_SQRT:
            if (wide) vex(e, true, false, 1, lane == F64, 0x51, 0, 0, 0);
            else sse(e, lane == F64 ? 0x66 : 0, 0x51, 0, 0);
            break;
        case VECTOR_FMA:
            e->features |= ISA_FMA;
            vex(e, wide, lane == F64, 2, 1, 0xa8, 0, 1, 2);
            break;
        default: fatal("invalid vector instruction");
        }
        write_vector(e, output, result, op->dst, part, wide);
    }
}
