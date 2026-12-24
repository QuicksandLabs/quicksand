#include "risc.h"
#include "risc_float.h"
#include "numeric.h"

void r_bind(Risc *e, Label *label) {
    if (!label || label->bound) fatal("invalid instruction label");
    label->position = e->code.size;
    label->bound = true;
}

static void patch(Risc *e, RPatch p) {
    static const uint8_t widths[][2] = {
        [RP_ADDRESS] = {2, 2}, [RP_CALL] = {2, 1}, [RP_JUMP] = {2, 1}, [RP_TEST] = {3, 2}
    };
    static const uint32_t space[3] = {0};
    p.at = e->code.size;
    p.original = p.width = widths[p.kind][e->arm];
    append(&e->patches, &p, sizeof(p));
    append(&e->code, space, p.width * 4);
}

void r_branch(Risc *e, RCondition condition, RRegister lhs, RRegister rhs, Label *target) {
    unsigned a = r_physical(e, lhs), b = r_physical(e, rhs);
    if (e->arm && !(rhs == RR_ZERO && condition <= RC_NE)) {
        r_word(e, 0xeb00001f | (b << 16) | (a << 5));
        a = b = 0;
    }
    patch(e, (RPatch){.target = target, .kind = RP_TEST, .condition = condition, .a = a, .b = b});
}

void r_jump(Risc *e, Label *target) {
    patch(e, (RPatch){.target = target, .kind = RP_JUMP});
}

void r_call(Risc *e, Label *target) {
    patch(e, (RPatch){.target = target, .kind = RP_CALL});
}

void r_address(Risc *e, RRegister dst, size_t data) {
    patch(e, (RPatch){.data = data, .kind = RP_ADDRESS, .a = r_physical(e, dst)});
}

void r_global(Risc *e, RRegister dst, size_t offset) {
    patch(e, (RPatch){.data = offset, .kind = RP_ADDRESS, .a = r_physical(e, dst), .b = 1});
}

static void arm_constant(Risc *e, unsigned dst, uint64_t value) {
    if (!value || value == UINT64_MAX) {
        r_word(e, (value ? 0x92800000 : 0xd2800000) | dst);
        return;
    }
    int advantage = 0;
    for (unsigned n = 0; n < 64; n += 16) {
        uint16_t chunk = (uint16_t)(value >> n);
        advantage += (chunk == UINT16_MAX) - (chunk == 0);
    }
    bool invert = advantage > 0;
    uint16_t fill = invert ? UINT16_MAX : 0;
    bool first = true;
    for (unsigned n = 0; n < 64; n += 16) {
        uint16_t chunk = (uint16_t)(value >> n);
        if (chunk == fill && !(first && n == 48)) continue;
        uint32_t code = !first ? 0xf2800000 : invert ? 0x92800000 : 0xd2800000;
        if (first && invert) chunk = (uint16_t)~chunk;
        r_word(e, code | (n << 17) | ((uint32_t)chunk << 5) | dst);
        first = false;
    }
}

static void rv_constant(Risc *e, unsigned dst, uint64_t value) {
    int64_t n = signed_bits(value);
    uint32_t low = (uint32_t)value & 4095u;
    if (n >= -2048 && n <= 2047) {
        r_word(e, (low << 20) | (dst << 7) | 0x13);
        return;
    }
    uint32_t reg = (dst << 15) | (dst << 7);
    if (n >= INT32_MIN && n <= INT32_MAX) {
        uint32_t upper = ((uint32_t)value + 2048u) & ~4095u;
        r_word(e, upper | (dst << 7) | 0x37);
        if (low) r_word(e, (low << 20) | reg | 0x1b);
        return;
    }
    uint64_t upper = (value + 2048) >> 12;
    if (!upper) fatal("invalid high constant bits");
    unsigned zeros = (unsigned)__builtin_ctzll(upper);
    rv_constant(e, dst, upper >> zeros);
    r_word(e, ((12 + zeros) << 20) | reg | 0x1013);
    if (low) r_word(e, (low << 20) | reg | 0x13);
}

void r_load(Risc *e, RRegister dst, uint64_t value) {
    unsigned reg = r_physical(e, dst);
    if (e->arm) arm_constant(e, reg, value);
    else rv_constant(e, reg, value);
}

void r_move(Risc *e, RRegister dst, RRegister src) {
    unsigned a = r_physical(e, dst), b = r_physical(e, src);
    if (a == b) return;
    if (!e->arm) r_word(e, 0x13 | (a << 7) | (b << 15));
    else if (dst == RR_SP || src == RR_SP) r_word(e, 0x91000000 | a | (b << 5));
    else r_word(e, 0xaa0003e0 | a | (b << 16));
}

void r_binary(Risc *e, unsigned op, RRegister dst, RRegister a, RRegister b) {
    static const struct { uint32_t arm, rv; } codes[] = {
        [ADD] = {0x8b000000, 0x00000033}, [SUB] = {0xcb000000, 0x40000033},
        [MUL] = {0x9b007c00, 0x02000033}, [BIT_AND] = {0x8a000000, 0x00007033},
        [BIT_OR] = {0xaa000000, 0x00006033}, [BIT_XOR] = {0xca000000, 0x00004033},
        [LEFT] = {0x9ac02000, 0x00001033}, [RIGHT] = {0x9ac02800, 0x40005033},
        [R_LSR] = {0x9ac02400, 0x00005033}, [R_SMULH] = {0x9b407c00, 0x02001033},
        [R_UMULH] = {0x9bc07c00, 0x02003033}, [R_SDIV] = {0x9ac00c00, 0x02004033},
        [R_UDIV] = {0x9ac00800, 0x02005033}, [R_SREM] = {0, 0x02006033},
        [R_UREM] = {0, 0x02007033}
    };
    if (op >= sizeof(codes) / sizeof(*codes)) fatal("invalid binary operation");
    unsigned d = r_physical(e, dst), x = r_physical(e, a), y = r_physical(e, b);
    uint32_t code = e->arm ? codes[op].arm : codes[op].rv;
    if (!code) fatal("unsupported binary instruction");
    if (e->arm) {
        if (a == RR_SP || dst == RR_SP) {
            if ((op != ADD && op != SUB) || a == RR_ZERO || dst == RR_ZERO)
                fatal("invalid AArch64 stack adjustment");
            code |= 0x00206000;
        }
        r_word(e, code | d | (x << 5) | (y << 16));
    } else r_word(e, code | (d << 7) | (x << 15) | (y << 20));
}

void r_checked(Risc *e, Operator op, RRegister dst, RRegister a, RRegister b, bool uns, Label *failure) {
    unsigned d = r_physical(e, dst), x = r_physical(e, a), y = r_physical(e, b);
    if (!e->arm || (op != ADD && op != SUB)) fatal("invalid AArch64 checked operation");
    r_word(e, (op == ADD ? 0xab000000 : 0xeb000000) | d | (x << 5) | (y << 16));
    RCondition condition = !uns ? RC_OVERFLOW : op == ADD ? RC_AT_LEAST : RC_BELOW;
    patch(e, (RPatch){.target = failure, .kind = RP_TEST, .condition = condition});
}

void r_step(Risc *e, RRegister dst, RRegister src, int delta) {
    if (!delta) {
        r_move(e, dst, src);
        return;
    }
    unsigned d = r_physical(e, dst), x = r_physical(e, src);
    unsigned n = delta < 0 ? -(unsigned)delta : (unsigned)delta;
    if (e->arm && src != RR_ZERO && (n < 4096 || (!(n & 4095) && n < 1u << 24))) {
        uint32_t bits = n < 4096 ? n << 10 : (n >> 2) | (1u << 22);
        r_word(e, (delta < 0 ? 0xd1000000 : 0x91000000) | bits | d | (x << 5));
    } else if (!e->arm && delta >= -2048 && delta < 2048)
        r_word(e, 0x13 | ((uint32_t)delta << 20) | (x << 15) | (d << 7));
    else {
        if (src == RR_IP) fatal("invalid large displacement");
        r_load(e, RR_IP, n);
        r_binary(e, delta < 0 ? SUB : ADD, dst, src, RR_IP);
    }
}

void r_shift(Risc *e, unsigned op, RRegister dst, RRegister src, unsigned n) {
    if (n >= 64 || (op != LEFT && op != RIGHT && op != R_LSR)) fatal("invalid constant shift");
    unsigned d = r_physical(e, dst), x = r_physical(e, src);
    if (e->arm) {
        unsigned right = op == LEFT ? -n & 63 : n, last = op == LEFT ? 63 - n : 63;
        uint32_t code = op == RIGHT ? 0x93400000 : 0xd3400000;
        r_word(e, code | (right << 16) | (last << 10) | (x << 5) | d);
    } else {
        uint32_t code = op == LEFT ? 0x1013 : op == RIGHT ? 0x40005013 : 0x5013;
        r_word(e, code | (n << 20) | (x << 15) | (d << 7));
    }
}

void r_extend(Risc *e, RRegister dst, RRegister src, unsigned bits, bool uns) {
    if (bits == 64) {
        r_move(e, dst, src);
        return;
    }
    if (!bits || bits > 64) fatal("invalid integer width");
    unsigned d = r_physical(e, dst), x = r_physical(e, src);
    if (e->arm)
        r_word(e, (uns ? 0xd3400000 : 0x93400000) | ((bits - 1) << 10) | (x << 5) | d);
    else if (bits == 32 && !uns) r_word(e, 0x1b | (x << 15) | (d << 7));
    else if (bits <= 11 && uns)
        r_word(e, 0x7013 | (((1u << bits) - 1) << 20) | (x << 15) | (d << 7));
    else {
        r_shift(e, LEFT, dst, src, 64 - bits);
        r_shift(e, uns ? R_LSR : RIGHT, dst, dst, 64 - bits);
    }
}

void r_field(Risc *e, RRegister dst, RRegister src, unsigned offset, unsigned bits, bool uns) {
    if (!bits || offset > 63 || bits > 64 - offset) fatal("invalid integer field");
    if (offset + bits == 64) {
        if (offset) r_shift(e, uns ? R_LSR : RIGHT, dst, src, offset);
        else r_move(e, dst, src);
    } else if (!offset) r_extend(e, dst, src, bits, uns);
    else if (e->arm)
        r_word(e, (uns ? 0xd3400000 : 0x93400000) | (offset << 16) | ((offset + bits - 1) << 10) |
                  (r_physical(e, src) << 5) | r_physical(e, dst));
    else {
        r_shift(e, LEFT, dst, src, 64 - offset - bits);
        r_shift(e, uns ? R_LSR : RIGHT, dst, dst, 64 - bits);
    }
}

void r_set(Risc *e, RCondition condition, RRegister dst, RRegister a, RRegister b) {
    unsigned d = r_physical(e, dst), x = r_physical(e, a), y = r_physical(e, b);
    if (condition > RC_GE) fatal("invalid boolean comparison");
    if (e->arm) {
        r_word(e, 0xeb00001f | (x << 5) | (y << 16));
        r_word(e, 0x9a9f07e0 | ((r_arm_condition(condition) ^ 1) << 12) | d);
        return;
    }
    if (condition <= RC_NE) {
        if (b != RR_ZERO) {
            r_binary(e, BIT_XOR, dst, a, b);
            x = d;
        }
        if (condition == RC_EQ) r_word(e, 0x00103013 | (x << 15) | (d << 7));
        else r_word(e, 0x3033 | (x << 20) | (d << 7));
        return;
    }
    r_word(e, (condition >= RC_LT ? 0x2033 : 0x3033) | (x << 15) | (y << 20) | (d << 7));
    if (condition & 1) r_word(e, 0x00104013 | (d << 15) | (d << 7));
}

void r_memory(Risc *e, bool load, unsigned bytes, RRegister value, RRegister base, unsigned offset) {
    if (!bytes || bytes > 8 || (bytes & (bytes - 1)) || (offset & (bytes - 1)) || offset > INT32_MAX)
        fatal("invalid memory operand");
    if (offset >= (e->arm ? bytes * 4096u : 2048u)) {
        if (value == RR_IP || base == RR_IP) fatal("invalid offset register");
        r_step(e, RR_IP, base, (int)offset);
        base = RR_IP;
        offset = 0;
    }
    unsigned d = r_physical(e, value), x = r_physical(e, base);
    unsigned scale = (unsigned)__builtin_ctz(bytes);
    if (e->arm)
        r_word(e, 0x39000000 | (scale << 30) | ((unsigned)load << 22) | ((offset >> scale) << 10) | (x << 5) | d);
    else if (load)
        r_word(e, 3 | ((scale < 3 ? 4 + scale : 3) << 12) | (offset << 20) | (x << 15) | (d << 7));
    else
        r_word(e, 0x23 | (scale << 12) | ((offset & 31) << 7) | ((offset >> 5) << 25) | (x << 15) | (d << 20));
}

void r_neon(Risc *e, RNeon op, unsigned dst, unsigned x, unsigned y) {
    static const uint32_t codes[] = {
        [RN_DUP_BYTES] = 0x4e010c00, [RN_ZERO_WORDS] = 0x4f000400,
        [RN_LOAD_BYTES] = 0x3cc10400, [RN_EQ_BYTES] = 0x6e208c00,
        [RN_SUM_BYTES] = 0x4e202800, [RN_ACCUMULATE] = 0x4e606800,
        [RN_SUM_WORDS] = 0x4eb1b800, [RN_EXTRACT] = 0x4e042c00,
        [RN_COUNT_BITS] = 0x0e205800,
        [RN_SUM_LOWER] = 0x0e31b800, [RN_FIRST_BYTE] = 0x0e013c00
    };
    if (!e->arm || (unsigned)op >= sizeof(codes) / sizeof(*codes) || (dst | x | y) >= 32 ||
        (op != RN_EQ_BYTES && y) || (op == RN_ZERO_WORDS && x))
        fatal("invalid NEON instruction");
    r_word(e, codes[op] | dst | (x << 5) | (y << 16));
}

void r_arm_clz(Risc *e, RRegister dst, RRegister src, bool reverse) {
    if (!e->arm) fatal("invalid leading zero instruction");
    unsigned d = r_physical(e, dst), x = r_physical(e, src);
    if (reverse) {
        r_word(e, 0xdac00000 | d | (x << 5));
        x = d;
    }
    r_word(e, 0xdac01000 | d | (x << 5));
}

void r_float_compare(Risc *e, Operator kind, RRegister dst, unsigned x, unsigned y) {
    unsigned reg = r_physical(e, dst);
    if (kind < EQ || kind > GE) fatal("invalid floating-point comparison");
    if (e->arm) {
        static const uint8_t conditions[] = {0, 1, 4, 9, 12, 10};
        r_float(e, RF_COMPARE, 0, x, y, 0);
        r_word(e, 0x9a9f07e0 | ((conditions[kind - EQ] ^ 1) << 12) | reg);
    } else {
        RFOperation op = kind <= NE ? RF_EQ : (kind == LT || kind == GT) ? RF_LT : RF_LE;
        bool reverse = kind == GT || kind == GE;
        r_float(e, op, reg, reverse ? y : x, reverse ? x : y, 0);
        if (kind == NE) r_set(e, RC_EQ, dst, dst, RR_ZERO);
    }
}

void r_msub(Risc *e, RRegister dst, RRegister x, RRegister y, RRegister z) {
    if (!e->arm) fatal("invalid multiply-subtract instruction");
    r_word(e, 0x9b008000 | r_physical(e, dst) | (r_physical(e, x) << 5) |
              (r_physical(e, y) << 16) | (r_physical(e, z) << 10));
}

void r_syscall(Risc *e, unsigned number) {
    r_load(e, RR_SERVICE, number);
    r_word(e, e->arm ? 0xd4000001 : 0x00000073);
}

void r_return(Risc *e) {
    r_word(e, e->arm ? 0xd65f03c0 : 0x00008067);
}
