#include "risc_decode.h"
#include "risc_float.h"
#include <inttypes.h>
#include <stdarg.h>

typedef struct {
    uint32_t word, previous, next;
    int64_t at;
    RInstruction *instruction;
    char *text;
    size_t bytes;
} Decoder;

static bool show(Decoder *d, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static bool show(Decoder *d, const char *fmt, ...) {
    if (!d->text) return true;
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(d->text, d->bytes, fmt, args);
    va_end(args);
    return n >= 0 && (size_t)n < d->bytes;
}

static int64_t extend(uint32_t value, unsigned bits) {
    uint32_t sign = 1u << (bits - 1);
    return (int64_t)(value ^ sign) - sign;
}

static uint64_t branch(Decoder *d, int64_t delta) {
    d->instruction->branch = true;
    d->instruction->target = d->at + delta;
    return (uint64_t)d->instruction->target;
}

static const char *a64(unsigned index) {
    static const char *const name[] = {
        "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11",
        "x12", "x13", "x14", "x15", "x16", "x17", "x18", "x19", "x20", "x21",
        "x22", "x23", "x24", "x25", "x26", "x27", "x28", "x29", "x30", "xzr"
    };
    return name[index];
}

static const char *a64sp(unsigned index) {
    return index == 31 ? "sp" : a64(index);
}

static const char *a64w(unsigned index) {
    static const char *const name[] = {
        "w0", "w1", "w2", "w3", "w4", "w5", "w6", "w7", "w8", "w9", "w10", "w11",
        "w12", "w13", "w14", "w15", "w16", "w17", "w18", "w19", "w20", "w21",
        "w22", "w23", "w24", "w25", "w26", "w27", "w28", "w29", "w30", "wzr"
    };
    return name[index];
}

static const char *const conditions[] = {
    "eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le"
};

static const char *rv(unsigned index);

static const char *real_operand(bool arm64, char type, unsigned value, char temp[4]) {
    static const char *const floats[] = {
        "ft0", "ft1", "ft2", "ft3", "ft4", "ft5", "ft6", "ft7", "fs0", "fs1", "fa0", "fa1",
        "fa2", "fa3", "fa4", "fa5", "fa6", "fa7", "fs2", "fs3", "fs4", "fs5", "fs6", "fs7",
        "fs8", "fs9", "fs10", "fs11", "ft8", "ft9", "ft10", "ft11"
    };
    if (type == 'x') return arm64 ? a64(value) : rv(value);
    if (type == 'w') return arm64 ? a64w(value) : rv(value);
    if (!arm64) return floats[value];
    snprintf(temp, 4, "%c%u", type, value & 31);
    return temp;
}

static bool real_operation(Decoder *d, bool arm64) {
    uint32_t word = d->word;
    unsigned reg[] = {
        (word >> (arm64 ? 0 : 7)) & 31, (word >> (arm64 ? 5 : 15)) & 31,
        (word >> (arm64 ? 16 : 20)) & 31, (word >> (arm64 ? 10 : 27)) & 31
    };
    for (unsigned op = 0; op < RF_COUNT; ++op) {
        const RFForm *form = real_instructions + op;
        uint32_t code = arm64 ? form->arm : form->rv;
        if (!code) continue;
        size_t n = strlen(form->operands);
        bool duplicate = !arm64 && r_repeated_fp_source((RFOperation)op);
        uint32_t fields = arm64 ? 0x3ff : 0xf8f80;
        if (n >= 3 || duplicate) fields |= arm64 ? 0x1f0000 : 0x1f00000;
        if (n == 4) fields |= arm64 ? 0x7c00 : 0xf8000000;
        if ((word & ~fields) != code) continue;
        if ((duplicate && reg[1] != reg[2]) || (op == RF_COMPARE && reg[0])) return false;
        if (!d->text) return true;
        const char *name = arm64 ? form->arm_name : form->rv_name;
        const char *rounding = !arm64 && form->rounding ? form->rounding : NULL;
        char names[4][4];
        const char *arg[4] = {0};
        for (size_t k = op == RF_COMPARE; k < n; ++k)
            arg[k] = real_operand(arm64, form->operands[k], reg[k], names[k]);
        if (op == RF_COMPARE) return show(d, "%s %s, %s", name, arg[1], arg[2]);
        return show(d, "%s %s, %s%s%s%s%s%s%s", name, arg[0], arg[1],
                    arg[2] ? ", " : "", arg[2] ? arg[2] : "", arg[3] ? ", " : "", arg[3] ? arg[3] : "",
                    rounding ? ", " : "", rounding ? rounding : "");
    }
    return false;
}

static bool arm(Decoder *d) {
    uint32_t ins = d->word;
    unsigned dst = ins & 31, x = (ins >> 5) & 31, y = (ins >> 16) & 31;
    if (ins == 0xd4000001) return show(d, "svc #0");
    if (ins == 0xd65f03c0) return show(d, "ret");
    if (ins == 0xd503201f) return show(d, "nop");
    if ((ins & 0x1e000000) == 0x1e000000) return real_operation(d, true);
    if ((ins & 0x3ffffc00) == 0x08dffc00 || (ins & 0x3ffffc00) == 0x089ffc00) {
        static const char *const suffix[] = {"b", "h", "", ""};
        unsigned scale = ins >> 30;
        return show(d, "%s%s %s, [%s]", ins & 0x400000 ? "ldar" : "stlr", suffix[scale],
                    scale == 3 ? a64(dst) : a64w(dst), a64sp(x));
    }
    if ((ins & 0x3ffffc00) == 0x085ffc00) {
        static const char *const suffix[] = {"b", "h", "", ""};
        unsigned scale = ins >> 30;
        return show(d, "ldaxr%s %s, [%s]", suffix[scale], scale == 3 ? a64(dst) : a64w(dst), a64sp(x));
    }
    if ((ins & 0x3fe0fc00) == 0x0800fc00) {
        static const char *const suffix[] = {"b", "h", "", ""};
        unsigned scale = ins >> 30;
        return show(d, "stlxr%s %s, %s, [%s]", suffix[scale], a64w(y), scale == 3 ? a64(dst) : a64w(dst), a64sp(x));
    }
    if ((ins & 0xffffffe0) == 0x4f000400) return show(d, "movi v%u.4s, #0", dst);
    if ((ins & 0xffe0fc00) == 0x6e208c00) return show(d, "cmeq v%u.16b, v%u.16b, v%u.16b", dst, x, y);
    if ((ins & 0xffe08000) == 0x9b008000)
        return show(d, "msub %s, %s, %s, %s", a64(dst), a64(x), a64(y), a64((ins >> 10) & 31));
    switch (ins & 0xfffffc00) {
    case 0x4e010c00: return show(d, "dup v%u.16b, %s", dst, a64w(x));
    case 0x3cc10400: return show(d, "ldr q%u, [%s], #16", dst, a64sp(x));
    case 0x4e202800: return show(d, "saddlp v%u.8h, v%u.16b", dst, x);
    case 0x4e606800: return show(d, "sadalp v%u.4s, v%u.8h", dst, x);
    case 0x4eb1b800: return show(d, "addv s%u, v%u.4s", dst, x);
    case 0x4e042c00: return show(d, "smov %s, v%u.s[0]", a64(dst), x);
    case 0xdac01000: return show(d, "clz %s, %s", a64(dst), a64(x));
    case 0xdac00000: return show(d, "rbit %s, %s", a64(dst), a64(x));
    case 0x0e205800: return show(d, "cnt v%u.8b, v%u.8b", dst, x);
    case 0x0e31b800: return show(d, "addv b%u, v%u.8b", dst, x);
    case 0x0e013c00: return show(d, "umov %s, v%u.b[0]", a64w(dst), x);
    }
    if ((ins & 0x7c000000) == 0x14000000)
        return show(d, "%s 0x%" PRIx64, ins >> 31 ? "bl" : "b", branch(d, extend(ins & 0x03ffffff, 26) * 4));
    if ((ins & 0xfe000000) == 0xb4000000)
        return show(d, "%s %s, 0x%" PRIx64, ins & 0x01000000 ? "cbnz" : "cbz", a64(dst),
                    branch(d, extend((ins >> 5) & 0x7ffff, 19) * 4));
    if ((ins & 0xff000010) == 0x54000000 && dst < 14)
        return show(d, "b.%s 0x%" PRIx64, conditions[dst], branch(d, extend((ins >> 5) & 0x7ffff, 19) * 4));
    if ((ins & 0x9f000000) == 0x90000000) {
        if (dst == 31 || (d->next & 0xffc003ff) != (0x91000000 | (dst << 5) | dst)) return false;
        unsigned bits = ((ins >> 3) & 0x1ffffc) | ((ins >> 29) & 3);
        int64_t page = (d->at & ~INT64_C(4095)) + extend(bits, 21) * 4096;
        d->instruction->address = true;
        d->instruction->target = page + ((d->next >> 10) & 4095);
        return show(d, "adrp %s, 0x%" PRIx64, a64(dst), (uint64_t)page);
    }
    if ((ins & 0xbf800000) == 0x91000000)
        return show(d, "%s %s, %s, #%u%s", ins & 0x40000000 ? "sub" : "add",
                    a64sp(dst), a64sp(x), (ins >> 10) & 4095, ins & 0x400000 ? ", lsl #12" : "");
    if ((ins & 0x3f800000) == 0x39000000) {
        static const char *const suffix[] = {"b", "h", "", ""};
        unsigned scale = ins >> 30, offset = ((ins >> 10) & 4095) << scale;
        return show(d, "%s%s %s, [%s, #%u]", ins & 0x400000 ? "ldr" : "str", suffix[scale],
                    scale == 3 ? a64(dst) : a64w(dst), a64sp(x), offset);
    }
    uint32_t wide = ins & 0xff800000;
    if (wide == 0xd2800000 || wide == 0xf2800000 || wide == 0x92800000) {
        const char *name = wide == 0xd2800000 ? "movz" : wide == 0xf2800000 ? "movk" : "movn";
        unsigned shift = (ins >> 21 & 3) * 16, value = (ins >> 5) & 65535;
        if (shift) return show(d, "%s %s, #0x%x, lsl #%u", name, a64(dst), value, shift);
        return show(d, "%s %s, #0x%x", name, a64(dst), value);
    }
    if ((ins & 0xffff0fe0) == 0x9a9f07e0 && ((ins >> 12) & 15) < 14)
        return show(d, "cset %s, %s", a64(dst), conditions[((ins >> 12) & 15) ^ 1]);
    if ((ins & 0xbfc00000) == 0x93400000) {
        unsigned right = (ins >> 16) & 63, last = (ins >> 10) & 63;
        bool uns = ins & 0x40000000;
        if (last == 63)
            return show(d, "%s %s, %s, #%u", uns ? "lsr" : "asr", a64(dst), a64(x), right);
        if (uns && last + 1 == right)
            return show(d, "lsl %s, %s, #%u", a64(dst), a64(x), 64 - right);
        if (last >= right)
            return show(d, "%s %s, %s, #%u, #%u", uns ? "ubfx" : "sbfx", a64(dst), a64(x), right, last - right + 1);
        return false;
    }
    uint32_t op = ins & 0xffe0fc00;
    if (op == 0xaa000000 && x == 31) return show(d, "mov %s, %s", a64(dst), a64(y));
    if (op == 0xeb000000 && dst == 31) return show(d, "cmp %s, %s", a64(x), a64(y));
    if (op == 0x8b206000 || op == 0xcb206000)
        return show(d, "%s %s, %s, %s, uxtx", op == 0x8b206000 ? "add" : "sub", a64sp(dst), a64sp(x), a64(y));
    static const struct { uint32_t op; const char *name; } names[] = {
        {0x8b000000, "add"}, {0xcb000000, "sub"}, {0xab000000, "adds"}, {0xeb000000, "subs"},
        {0x9b007c00, "mul"}, {0x8a000000, "and"}, {0xaa000000, "orr"}, {0xca000000, "eor"},
        {0x9ac02000, "lsl"}, {0x9ac02800, "asr"}, {0x9ac02400, "lsr"}, {0x9b407c00, "smulh"},
        {0x9bc07c00, "umulh"}, {0x9ac00c00, "sdiv"}, {0x9ac00800, "udiv"}
    };
    for (unsigned i = 0; i < sizeof(names) / sizeof(*names); ++i)
        if (names[i].op == op) return show(d, "%s %s, %s, %s", names[i].name, a64(dst), a64(x), a64(y));
    return false;
}

static const char *rv(unsigned index) {
    static const char *const name[] = {
        "zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2", "s0", "s1", "a0", "a1",
        "a2", "a3", "a4", "a5", "a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7",
        "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"
    };
    return name[index];
}

static bool riscv(Decoder *d) {
    uint32_t ins = d->word;
    unsigned op = ins & 127, dst = (ins >> 7) & 31, kind = (ins >> 12) & 7;
    unsigned x = (ins >> 15) & 31, y = (ins >> 20) & 31;
    int64_t imm = extend(ins >> 20, 12);
    if (ins == 0x73) return show(d, "ecall");
    if (ins == 0x8067) return show(d, "ret");
    if (ins == 0x13) return show(d, "nop");
    if (ins == 0x0330000f) return show(d, "fence rw, rw");
    if (ins == 0x0230000f) return show(d, "fence r, rw");
    if (ins == 0x0310000f) return show(d, "fence rw, w");
    if (op == 0x2f && (kind == 2 || kind == 3)) {
        const char *size = kind == 2 ? "w" : "d";
        if ((ins >> 25) == 0x0b && !y) return show(d, "lr.%s.aqrl %s, (%s)", size, rv(dst), rv(x));
        if ((ins >> 25) == 0x0d) return show(d, "sc.%s.rl %s, %s, (%s)", size, rv(dst), rv(y), rv(x));
    }
    if (op == 0x53 || op == 0x43) return real_operation(d, false);
    if (op == 0x63) {
        static const char *const names[] = {"beq", "bne", NULL, NULL, "blt", "bge", "bltu", "bgeu"};
        if (!names[kind]) return false;
        unsigned bits = (ins >> 31) << 12 | (ins >> 7 & 1) << 11 | (ins >> 25 & 63) << 5 | (ins >> 8 & 15) << 1;
        return show(d, "%s %s, %s, 0x%" PRIx64, names[kind], rv(x), rv(y), branch(d, extend(bits, 13)));
    }
    if (op == 0x6f && dst <= 1) {
        unsigned bits = (ins >> 31) << 20 | (ins & 0xff000) | (ins >> 20 & 1) << 11 | (ins >> 21 & 1023) << 1;
        return show(d, "%s 0x%" PRIx64, dst ? "jal ra," : "j", branch(d, extend(bits, 21)));
    }
    if (op == 0x17 && dst) {
        if ((d->next & 0xfffff) == ((dst << 15) | (dst << 7) | 0x13)) {
            d->instruction->address = true;
            d->instruction->target = d->at + extend(ins & 0xfffff000, 32) + extend(d->next >> 20, 12);
        } else if (dst != 31 || (d->next & 0xfff7f) != 0xf8067) return false;
        return show(d, "auipc %s, 0x%x", rv(dst), ins >> 12);
    }
    if (op == 0x67 && !kind && dst <= 1 && x == 31 && (d->previous & 4095) == 0xf97) {
        branch(d, extend(d->previous & 0xfffff000, 32) + imm - 4);
        return show(d, "jalr %s, %" PRId64 "(t6)", rv(dst), imm);
    }
    if (op == 0x37) return show(d, "lui %s, 0x%x", rv(dst), ins >> 12);
    if (op == 3 && kind >= 3 && kind <= 6) {
        static const char *const names[] = {"ld", "lbu", "lhu", "lwu"};
        return show(d, "%s %s, %" PRId64 "(%s)", names[kind - 3], rv(dst), imm, rv(x));
    }
    if (op == 0x23 && kind <= 3) {
        static const char *const names[] = {"sb", "sh", "sw", "sd"};
        int64_t offset = extend(((ins >> 25) << 5) | dst, 12);
        return show(d, "%s %s, %" PRId64 "(%s)", names[kind], rv(y), offset, rv(x));
    }
    if (op == 0x1b && !kind) return show(d, "addiw %s, %s, %" PRId64, rv(dst), rv(x), imm);
    if (op == 0x13) {
        static const char *const names[] = {"addi", NULL, "slti", "sltiu", "xori", NULL, "ori", "andi"};
        if (names[kind]) return show(d, "%s %s, %s, %" PRId64, names[kind], rv(dst), rv(x), imm);
        if ((ins >> 26) && (kind != 5 || (ins >> 26) != 16)) return false;
        const char *name = kind == 1 ? "slli" : ins >> 26 ? "srai" : "srli";
        return show(d, "%s %s, %s, %u", name, rv(dst), rv(x), (ins >> 20) & 63);
    }
    if (op == 0x33) {
        static const char *const base[] = {"add", "sll", "slt", "sltu", "xor", "srl", "or", "and"};
        static const char *const mul[] = {"mul", "mulh", "mulhsu", "mulhu", "div", "divu", "rem", "remu"};
        unsigned form = ins >> 25;
        const char *name = !form ? base[kind] : form == 1 ? mul[kind] :
                           form != 32 ? NULL : kind == 0 ? "sub" : kind == 5 ? "sra" : NULL;
        if (name) return show(d, "%s %s, %s, %s", name, rv(dst), rv(x), rv(y));
    }
    return false;
}

bool risc_decode(Architecture arch, const unsigned char *image, size_t start, size_t end, size_t at,
                 RInstruction *instruction, char *text, size_t bytes) {
    if (at < start || at > end || end - at < 4 || at % 4 || at > INT32_MAX) return false;
    Decoder d = {.at = (int64_t)at, .instruction = instruction, .text = text, .bytes = bytes};
    *instruction = (RInstruction){0};
    memcpy(&d.word, image + at, 4);
    if (at - start >= 4) memcpy(&d.previous, image + at - 4, 4);
    if (end - at >= 8) memcpy(&d.next, image + at + 4, 4);
    return arch == ARCH_AARCH64 ? arm(&d) : arch == ARCH_RISCV64 && riscv(&d);
}
