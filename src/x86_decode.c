#include "x86.h"
#include <string.h>

typedef struct {
    const unsigned char *data;
    unsigned pos, end;
    unsigned size, ext_r, ext_b, ext_x, prefix, segment;
    unsigned first, vector;
    bool wide, invalid;
    X86 *out;
} Decoder;

typedef struct {
    unsigned reg, rm, group;
    bool memory, short_offset;
    int64_t displacement;
} Mod;

enum { PREFIX_NONE, PREFIX_66, PREFIX_F3, PREFIX_F2 };

static uint64_t read_bits(Decoder *d, unsigned bytes) {
    if (bytes > d->end - d->pos) {
        d->invalid = true;
        return 0;
    }
    uint64_t result = 0;
    memcpy(&result, d->data + d->pos, bytes);
    d->pos += bytes;
    return result;
}

static int64_t signed_field(Decoder *d, unsigned bytes) {
    uint64_t value = read_bits(d, bytes);
    uint64_t sign = UINT64_C(1) << (bytes * 8 - 1);
    return (int64_t)((value ^ sign) - sign);
}

static unsigned next(Decoder *d) {
    return (unsigned)read_bits(d, 1);
}

static Mod address(Decoder *d) {
    unsigned raw = next(d), mod = raw >> 6, reg = raw >> 3 & 7, rm = raw & 7;
    Mod m = {.reg = reg | d->ext_r, .rm = rm | d->ext_b, .group = reg, .memory = mod != 3,
             .short_offset = mod == 1};
    if (!m.memory) return m;
    X86 *out = d->out;
    out->base = (int)m.rm;
    if (rm == 4) {
        unsigned sib = next(d);
        out->scale = 1u << (sib >> 6);
        unsigned index = (sib >> 3 & 7) | d->ext_x;
        if (index != 4) out->index = (int)index;
        unsigned base = sib & 7;
        out->base = (int)(base | d->ext_b);
        if (base == 5 && !mod) out->base = -1;
    } else if (rm == 5 && !mod) {
        out->rip = true;
        out->base = -1;
    }
    if (mod == 1) m.displacement = signed_field(d, 1);
    if (mod == 2 || out->base < 0) m.displacement = signed_field(d, 4);
    return m;
}

static X86Operand reg(unsigned number, unsigned width) {
    return (X86Operand){X86_REGISTER, width, number};
}

static X86Operand vector(unsigned number, unsigned width) {
    return (X86Operand){X86_VECTOR, width, number};
}

static X86Operand mask(unsigned number, unsigned width) {
    return (X86Operand){X86_MASK, width, number};
}

static X86Operand immediate(Decoder *d, unsigned width) {
    return (X86Operand){X86_IMMEDIATE, width, (int64_t)read_bits(d, width / 8)};
}

static X86Operand operand(Mod m, unsigned width) {
    return m.memory ? (X86Operand){X86_MEMORY, width, m.displacement} : reg(m.rm, width);
}

static X86Operand packed(Mod m, unsigned width, unsigned memory) {
    return m.memory ? operand(m, memory) : vector(m.rm, width);
}

static bool simple(Decoder *d, const char *name) {
    d->out->name = name;
    return name != NULL && !d->invalid;
}

static bool add(Decoder *d, X86Operand arg) {
    X86 *out = d->out;
    if (out->count == 4) return false;
    out->operands[out->count++] = arg;
    return true;
}

static bool unary(Decoder *d, const char *name, X86Operand a) {
    return simple(d, name) && add(d, a);
}

static bool binary(Decoder *d, const char *name, X86Operand a, X86Operand b) {
    return unary(d, name, a) && add(d, b);
}

static bool pair(Decoder *d, const char *name, Mod m, unsigned size, bool to_reg) {
    X86Operand left = reg(m.reg, size), right = operand(m, size);
    return to_reg ? binary(d, name, left, right) : binary(d, name, right, left);
}

static const char *const conditions[][16] = {
    {"jo", "jno", "jb", "jae", "je", "jne", "jbe", "ja", "js", "jns", "jp", "jnp", "jl", "jge", "jle", "jg"},
    {"cmovo", "cmovno", "cmovb", "cmovae", "cmove", "cmovne", "cmovbe", "cmova",
     "cmovs", "cmovns", "cmovp", "cmovnp", "cmovl", "cmovge", "cmovle", "cmovg"},
    {"seto", "setno", "setb", "setae", "sete", "setne", "setbe", "seta",
     "sets", "setns", "setp", "setnp", "setl", "setge", "setle", "setg"}
};

static bool relative(Decoder *d, const char *name, unsigned bytes) {
    X86Operand target = {X86_RELATIVE, bytes * 8, signed_field(d, bytes)};
    return unary(d, name, target);
}

static unsigned immediate_width(unsigned size) {
    return size == 64 ? 32 : size;
}

static X86Operand constant(Decoder *d, unsigned width, unsigned size) {
    if (width >= size) return immediate(d, width);
    return (X86Operand){X86_IMMEDIATE, width, signed_field(d, width / 8)};
}

static bool primary(Decoder *d, unsigned opcode) {
    static const char *const alu[] = {"add", "or", "adc", "sbb", "and", "sub", "xor", "cmp"};
    static const char *const shift[] = {"rol", "ror", "rcl", "rcr", "shl", "shr", NULL, "sar"};
    static const char *const arithmetic[] = {"test", NULL, "not", "neg", "mul", "imul", "div", "idiv"};
    unsigned size = d->size, width = opcode & 1 ? size : 8;
    unsigned index = (opcode & 7) | d->ext_b;
    if (opcode < 64 && (opcode & 7) <= 5) {
        const char *name = alu[opcode >> 3];
        if (opcode & 4) return binary(d, name, reg(0, width), constant(d, immediate_width(width), width));
        return pair(d, name, address(d), width, opcode & 2);
    }
    if (opcode >= 0x50 && opcode <= 0x5f)
        return unary(d, opcode & 8 ? "pop" : "push", reg(index, size == 16 ? 16 : 64));
    if (opcode >= 0x70 && opcode <= 0x7f) return relative(d, conditions[0][opcode & 15], 1);
    if (opcode >= 0xb0 && opcode <= 0xbf) {
        width = opcode & 8 ? size : 8;
        return binary(d, width == 64 ? "movabs" : "mov", reg(index, width), immediate(d, width));
    }
    if (opcode >= 0x90 && opcode <= 0x97) {
        if (!index) return simple(d, d->prefix == PREFIX_F3 ? "pause" : "nop");
        return binary(d, "xchg", reg(index, size), reg(0, size));
    }
    Mod m;
    switch (opcode) {
    case 0x63:
        m = address(d);
        return binary(d, "movsxd", reg(m.reg, size), operand(m, 32));
    case 0x68: case 0x6a:
        return unary(d, "push", constant(d, opcode == 0x6a ? 8 : immediate_width(size), size == 16 ? 16 : 64));
    case 0x69: case 0x6b:
        return pair(d, "imul", address(d), size, true) &&
               add(d, constant(d, opcode == 0x6b ? 8 : immediate_width(size), size));
    case 0x80: case 0x81: case 0x83:
        m = address(d);
        return binary(d, alu[m.group], operand(m, width), constant(d, opcode == 0x83 ? 8 : immediate_width(width), width));
    case 0x84: case 0x85: return pair(d, "test", address(d), width, false);
    case 0x86: case 0x87: return pair(d, "xchg", address(d), width, false);
    case 0x88: case 0x89: case 0x8a: case 0x8b: return pair(d, "mov", address(d), width, opcode & 2);
    case 0x8d:
        m = address(d);
        return m.memory && binary(d, "lea", reg(m.reg, size), operand(m, 0));
    case 0x8f:
        m = address(d);
        return !m.group && unary(d, "pop", operand(m, size == 16 ? 16 : 64));
    case 0x98: return simple(d, size == 64 ? "cdqe" : size == 16 ? "cbw" : "cwde");
    case 0x99: return simple(d, size == 64 ? "cqo" : size == 16 ? "cwd" : "cdq");
    case 0x9c: return simple(d, "pushfq");
    case 0x9d: return simple(d, "popfq");
    case 0xa4: case 0xa5: case 0xaa: case 0xab: {
        static const char *const move[] = {"movsb", "movsw", "movsd", "movsq"};
        static const char *const set[] = {"stosb", "stosw", "stosd", "stosq"};
        d->out->repeat = d->prefix == PREFIX_F3;
        unsigned which = width == 8 ? 0 : width == 16 ? 1 : width == 32 ? 2 : 3;
        return simple(d, opcode >= 0xaa ? set[which] : move[which]);
    }
    case 0xa8: case 0xa9: return binary(d, "test", reg(0, width), constant(d, immediate_width(width), width));
    case 0xc0: case 0xc1: case 0xd0: case 0xd1: case 0xd2: case 0xd3:
        m = address(d);
        if (!unary(d, shift[m.group], operand(m, width))) return false;
        if (opcode < 0xd0) return add(d, immediate(d, 8));
        return add(d, opcode & 2 ? reg(1, 8) : (X86Operand){X86_IMMEDIATE, 8, 1});
    case 0xc2: return unary(d, "ret", immediate(d, 16));
    case 0xc3: return simple(d, "ret");
    case 0xc6: case 0xc7:
        m = address(d);
        return !m.group && binary(d, "mov", operand(m, width), constant(d, immediate_width(width), width));
    case 0xc9: return simple(d, "leave");
    case 0xcc: return simple(d, "int3");
    case 0xe3: return relative(d, d->out->address_width == 64 ? "jrcxz" : "jecxz", 1);
    case 0xe8: return relative(d, "call", 4);
    case 0xe9: case 0xeb: return relative(d, "jmp", opcode == 0xeb ? 1 : 4);
    case 0xf4: return simple(d, "hlt");
    case 0xf6: case 0xf7:
        m = address(d);
        return unary(d, arithmetic[m.group], operand(m, width)) &&
               (m.group || add(d, constant(d, immediate_width(width), width)));
    case 0xfc: return simple(d, "cld");
    case 0xfd: return simple(d, "std");
    case 0xfe: case 0xff:
        m = address(d);
        if (m.group <= 1) return unary(d, m.group ? "dec" : "inc", operand(m, width));
        if (opcode == 0xfe) return false;
        if (m.group == 6) return unary(d, "push", operand(m, size == 16 ? 16 : 64));
        if (m.group != 2 && m.group != 4) return false;
        d->out->notrack = d->segment == 0x3e;
        return unary(d, m.group == 2 ? "call" : "jmp", operand(m, 64));
    default: return false;
    }
}

static bool vector_pair(Decoder *d, const char *name, Mod m, unsigned mem, bool merge, bool store) {
    unsigned width = d->vector;
    X86Operand dest = vector(m.reg, width), src = packed(m, width, mem);
    if (!unary(d, name, store ? src : dest)) return false;
    if (merge && d->out->vex && !add(d, vector(d->first, width))) return false;
    return add(d, store ? dest : src);
}

static bool extended_vector(Decoder *d, unsigned map, unsigned code) {
    static const char *const expand[] = {"pmovzxbw", "pmovzxbd", "pmovzxbq", "pmovzxwd", "pmovzxwq", "pmovzxdq"};
    static const unsigned factors[] = {2, 4, 8, 2, 4, 2};
    Mod m = address(d);
    unsigned width = d->vector;
    if (map == 2 && code == 0xf7 && d->out->vex && width == 128 && d->prefix) {
        const char *name = d->prefix == PREFIX_66 ? "shlx" : d->prefix == PREFIX_F3 ? "sarx" : "shrx";
        unsigned bits = d->wide ? 64 : 32;
        d->out->vex = false;
        return binary(d, name, reg(m.reg, bits), operand(m, bits)) && add(d, reg(d->first, bits));
    }
    if (d->prefix != PREFIX_66) return false;
    if (map == 2) {
        if (code >= 0x30 && code < 0x36) {
            unsigned which = code - 0x30;
            unsigned bytes = width / factors[which];
            return binary(d, expand[which], vector(m.reg, width), packed(m, 128, bytes));
        }
        if (code == 0x40) return vector_pair(d, "pmulld", m, width, true, false);
        if (!d->out->vex) return false;
        switch (code) {
        case 0x58: return binary(d, "pbroadcastd", vector(m.reg, width), packed(m, 128, 32));
        case 0x59: return binary(d, "pbroadcastq", vector(m.reg, width), packed(m, 128, 64));
        case 0x78: return binary(d, "pbroadcastb", vector(m.reg, width), packed(m, 128, 8));
        case 0x79: return binary(d, "pbroadcastw", vector(m.reg, width), packed(m, 128, 16));
        case 0xa8: return vector_pair(d, d->wide ? "fmadd213pd" : "fmadd213ps", m, width, true, false);
        case 0xa9: return vector_pair(d, d->wide ? "fmadd213sd" : "fmadd213ss", m, d->wide ? 64 : 32, true, false);
        default: return false;
        }
    }
    if (map != 3 || width != 256) return false;
    if (code == 0x18 || code == 0x38) {
        if (!binary(d, code == 0x18 ? "insertf128" : "inserti128", vector(m.reg, width), vector(d->first, width)) ||
            !add(d, packed(m, 128, 128))) return false;
    } else if (code == 0x19 || code == 0x39) {
        if (!binary(d, code == 0x19 ? "extractf128" : "extracti128", packed(m, 128, 128), vector(m.reg, width)))
            return false;
    } else return false;
    return add(d, immediate(d, 8));
}

static bool packed_shift(Decoder *d, unsigned code, Mod m) {
    static const char *const shifts[][8] = {
        {[2] = "psrlw", [4] = "psraw", [6] = "psllw"},
        {[2] = "psrld", [4] = "psrad", [6] = "pslld"},
        {[2] = "psrlq", [3] = "psrldq", [6] = "psllq", [7] = "pslldq"}
    };
    if (m.memory || !simple(d, shifts[code - 0x71][m.group])) return false;
    if (d->out->vex && !add(d, vector(d->first, d->vector))) return false;
    return add(d, vector(m.rm, d->vector)) && add(d, immediate(d, 8));
}

static bool simd_operands(Decoder *d, unsigned code, Mod m) {
    static const char *const packed_ops[256] = {
        [0x60] = "punpcklbw", "punpcklwd", "punpckldq", "packsswb", "pcmpgtb", "pcmpgtw", "pcmpgtd",
        "packuswb", "punpckhbw", "punpckhwd", "punpckhdq", "packssdw", "punpcklqdq", "punpckhqdq",
        [0x74] = "pcmpeqb", "pcmpeqw", "pcmpeqd",
        [0xd1] = "psrlw", "psrld", "psrlq", "paddq", "pmullw",
        [0xd8] = "psubusb", "psubusw", "pminub", "pand", "paddusb", "paddusw", "pmaxub", "pandn",
        "pavgb", "psraw", "psrad", "pavgw", "pmulhuw", "pmulhw",
        [0xe8] = "psubsb", "psubsw", "pminsw", "por", "paddsb", "paddsw", "pmaxsw", "pxor",
        [0xf1] = "psllw", "pslld", "psllq", "pmuludq", "pmaddwd", "psadbw",
        [0xf8] = "psubb", "psubw", "psubd", "psubq", "paddb", "paddw", "paddd"
    };
    static const char *const floating[][4] = {
        {"sqrtps", "sqrtpd", "sqrtss", "sqrtsd"}, {"rsqrtps", NULL, "rsqrtss", NULL},
        {"rcpps", NULL, "rcpss", NULL}, {"andps", "andpd"}, {"andnps", "andnpd"}, {"orps", "orpd"},
        {"xorps", "xorpd"}, {"addps", "addpd", "addss", "addsd"}, {"mulps", "mulpd", "mulss", "mulsd"},
        {"cvtps2pd", "cvtpd2ps", "cvtss2sd", "cvtsd2ss"}, {"cvtdq2ps", "cvtps2dq", "cvttps2dq", NULL},
        {"subps", "subpd", "subss", "subsd"}, {"minps", "minpd", "minss", "minsd"},
        {"divps", "divpd", "divss", "divsd"}, {"maxps", "maxpd", "maxss", "maxsd"}
    };
    static const char *const cmp[] = {"cmpps", "cmppd", "cmpss", "cmpsd"};
    static const char *const move[] = {"movups", "movupd", "movss", "movsd"};
    static const char *const shuffle[] = {NULL, "pshufd", "pshufhw", "pshuflw"};
    unsigned p = d->prefix, width = d->vector, size = d->wide ? 64 : 32;
    bool single = p == PREFIX_F3, scalar = p >= PREFIX_F3, pd = p == PREFIX_66;
    unsigned mem = scalar ? single ? 32 : 64 : width;
    if (pd && packed_ops[code]) return vector_pair(d, packed_ops[code], m, width, true, false);
    if (code >= 0x51 && code <= 0x5f) {
        if (code == 0x5a && !scalar) {
            unsigned src = pd ? width : 128, dest = pd ? 128 : width;
            return binary(d, floating[9][p], vector(m.reg, dest), packed(m, src, pd ? width : width / 2));
        }
        return vector_pair(d, floating[code - 0x51][p], m, mem, (scalar || code >= 0x54) && code != 0x5b, false);
    }
    switch (code) {
    case 0x10: case 0x11:
        return vector_pair(d, move[p], m, mem, scalar && !m.memory, code == 0x11);
    case 0x12: case 0x16:
        if (scalar) return false;
        if (m.memory) return vector_pair(d, code == 0x12 ? pd ? "movlpd" : "movlps" : pd ? "movhpd" : "movhps",
                                         m, 64, true, false);
        return !pd && vector_pair(d, code == 0x12 ? "movhlps" : "movlhps", m, 64, true, false);
    case 0x13: case 0x17:
        if (scalar || !m.memory) return false;
        return vector_pair(d, code == 0x13 ? pd ? "movlpd" : "movlps" : pd ? "movhpd" : "movhps", m, 64, true, true);
    case 0x14: case 0x15:
        return !scalar && vector_pair(d, code == 0x14 ? pd ? "unpcklpd" : "unpcklps" : pd ? "unpckhpd" : "unpckhps",
                                       m, width, true, false);
    case 0x28: case 0x29: return !scalar && vector_pair(d, pd ? "movapd" : "movaps", m, width, false, code == 0x29);
    case 0x2a:
        return scalar && unary(d, single ? "cvtsi2ss" : "cvtsi2sd", vector(m.reg, 128)) &&
               (!d->out->vex || add(d, vector(d->first, 128))) && add(d, operand(m, size));
    case 0x2c: case 0x2d:
        return scalar && binary(d, code == 0x2c ? single ? "cvttss2si" : "cvttsd2si" : single ? "cvtss2si" : "cvtsd2si",
                                reg(m.reg, size), packed(m, 128, mem));
    case 0x2e: case 0x2f:
        return !scalar && vector_pair(d, code == 0x2e ? pd ? "ucomisd" : "ucomiss" : pd ? "comisd" : "comiss",
                                       m, pd ? 64 : 32, false, false);
    case 0x50: case 0xd7:
        return !m.memory && binary(d, code == 0xd7 ? "pmovmskb" : pd ? "movmskpd" : "movmskps",
                                   reg(m.reg, 32), vector(m.rm, width));
    case 0x6e: return pd && binary(d, d->wide ? "movq" : "movd", vector(m.reg, 128), operand(m, size));
    case 0x6f: case 0x7f:
        return (pd || single) && vector_pair(d, pd ? "movdqa" : "movdqu", m, width, false, code == 0x7f);
    case 0x70: return vector_pair(d, shuffle[p], m, width, false, false) && add(d, immediate(d, 8));
    case 0x71: case 0x72: case 0x73: return pd && packed_shift(d, code, m);
    case 0x7e:
        if (single) return vector_pair(d, "movq", m, 64, false, false);
        return pd && binary(d, d->wide ? "movq" : "movd", operand(m, size), vector(m.reg, 128));
    case 0xc2: return vector_pair(d, cmp[p], m, mem, true, false) && add(d, immediate(d, 8));
    case 0xc5:
        return pd && width == 128 && !d->first && !m.memory && !d->out->lock &&
               binary(d, "pextrw", reg(m.reg, 32), vector(m.rm, 128)) && add(d, immediate(d, 8));
    case 0xc6: return !scalar && vector_pair(d, pd ? "shufpd" : "shufps", m, width, true, false) && add(d, immediate(d, 8));
    case 0xd6: return pd && vector_pair(d, "movq", m, 64, false, true);
    default: return false;
    }
}

static bool simd(Decoder *d, unsigned code) {
    if (code == 0x77 && d->out->vex) return simple(d, d->vector == 256 ? "zeroall" : "zeroupper");
    return simd_operands(d, code, address(d));
}

static bool secondary(Decoder *d, unsigned code) {
    static const char *const bit[] = {"bt", "bts", "btr", "btc"};
    static const char *const hint[] = {"prefetchnta", "prefetcht0", "prefetcht1", "prefetcht2"};
    unsigned size = d->size;
    bool f3 = d->prefix == PREFIX_F3;
    if (code >= 0x40 && code <= 0x4f) return pair(d, conditions[1][code & 15], address(d), size, true);
    if (code >= 0x80 && code <= 0x8f) return relative(d, conditions[0][code & 15], 4);
    if (code >= 0x90 && code <= 0x9f) return unary(d, conditions[2][code & 15], operand(address(d), 8));
    if (code >= 0xc8 && code <= 0xcf) return unary(d, "bswap", reg((code & 7) | d->ext_b, size));
    Mod m;
    switch (code) {
    case 0x01: return next(d) == 0xd0 && simple(d, "xgetbv");
    case 0x05: return simple(d, "syscall");
    case 0x0b: return simple(d, "ud2");
    case 0x18:
        m = address(d);
        return m.memory && m.group < 4 && unary(d, hint[m.group], operand(m, 8));
    case 0x1e: return f3 && next(d) == 0xfa && simple(d, "endbr64");
    case 0x1f:
        m = address(d);
        return m.group == 0 && unary(d, "nop", operand(m, size));
    case 0x31: return simple(d, "rdtsc");
    case 0xa2: return simple(d, "cpuid");
    case 0xa3: case 0xab: case 0xb3: case 0xbb: return pair(d, bit[code >> 3 & 3], address(d), size, false);
    case 0xa4: case 0xa5: case 0xac: case 0xad:
        return pair(d, code & 8 ? "shrd" : "shld", address(d), size, false) &&
               add(d, code & 1 ? reg(1, 8) : immediate(d, 8));
    case 0xae:
        m = address(d);
        if (m.memory) {
            if (m.group != 2 && m.group != 3) return false;
            return unary(d, m.group == 2 ? "ldmxcsr" : "stmxcsr", operand(m, 32));
        }
        if (m.rm) return false;
        switch (m.group) {
        case 5: return simple(d, "lfence");
        case 6: return simple(d, "mfence");
        case 7: return simple(d, "sfence");
        default: return false;
        }
    case 0xaf: return pair(d, "imul", address(d), size, true);
    case 0xb0: case 0xb1: return pair(d, "cmpxchg", address(d), code & 1 ? size : 8, false);
    case 0xb6: case 0xb7: case 0xbe: case 0xbf:
        m = address(d);
        return binary(d, code & 8 ? "movsx" : "movzx", reg(m.reg, size), operand(m, code & 1 ? 16 : 8));
    case 0xb8: return f3 && pair(d, "popcnt", address(d), size, true);
    case 0xba:
        m = address(d);
        return m.group >= 4 && binary(d, bit[m.group - 4], operand(m, size), immediate(d, 8));
    case 0xbc: return pair(d, f3 ? "tzcnt" : "bsf", address(d), size, true);
    case 0xbd: return pair(d, f3 ? "lzcnt" : "bsr", address(d), size, true);
    case 0xc0: case 0xc1: return pair(d, "xadd", address(d), code & 1 ? size : 8, false);
    case 0xc3:
        m = address(d);
        return m.memory && !d->out->lock && !d->prefix && size != 16 && pair(d, "movnti", m, size, false);
    default: return simd(d, code);
    }
}

static void extension_bits(Decoder *d, unsigned bits) {
    d->ext_r = (bits & 4) << 1;
    d->ext_x = (bits & 2) << 2;
    d->ext_b = (bits & 1) << 3;
}

static bool mask_transfer(Decoder *d, unsigned code) {
    if (d->first || d->vector != 128) return false;
    d->out->vex = false;
    Mod m = address(d);
    if (!d->wide)
        return code == 0x93 && d->prefix == PREFIX_NONE && !m.memory && m.rm < 8 &&
               binary(d, "kmovw", reg(m.reg, 32), mask(m.rm, 16));
    if (code == 0x92 || code == 0x93) {
        if (m.memory || d->prefix != PREFIX_F2) return false;
        if (code == 0x92) return m.reg < 8 && binary(d, "kmovq", mask(m.reg, 64), reg(m.rm, 64));
        return m.rm < 8 && binary(d, "kmovq", reg(m.reg, 64), mask(m.rm, 64));
    }
    if (m.reg >= 8 || (!m.memory && m.rm >= 8) || d->prefix != PREFIX_NONE) return false;
    X86Operand a = mask(m.reg, 64), b = m.memory ? operand(m, 64) : mask(m.rm, 64);
    if (code == 0x90) return binary(d, "kmovq", a, b);
    if (code == 0x91) return m.memory && binary(d, "kmovq", b, a);
    return !m.memory && binary(d, code == 0x98 ? "kortestq" : "ktestq", a, b);
}

static bool evex(Decoder *d) {
    unsigned first = next(d), second = next(d), third = next(d), code = next(d);
    if (d->out->rex || d->prefix || d->out->lock || (first & 0x1c) != 0x10 ||
        !(second & 4) || (third & 0x18) != 8 || (third & 0x60) == 0x60) return false;
    unsigned map = first & 3;
    d->out->vex = true;
    d->out->mask = third & 7;
    d->out->zero = third & 128;
    if (d->out->zero && !d->out->mask) return false;
    if (d->out->mask && (map != 3 || code != 0x25)) return false;
    extension_bits(d, ~first >> 5);
    d->first = (~second >> 3) & 15;
    d->prefix = second & 3;
    d->wide = second & 128;
    unsigned width = 128u << (third >> 5 & 3);
    d->vector = width;
    Mod m = address(d);
    if (!m.memory && !(first & 0x40)) return false;
    if (map == 2 && d->prefix == PREFIX_66 && !d->first && !d->wide) {
        if (code == 0x7a) return !m.memory && binary(d, "pbroadcastb", vector(m.reg, width), reg(m.rm, 32));
        if (code == 0x78) return binary(d, "pbroadcastb", vector(m.reg, width), packed(m, 128, 8));
    }
    if (m.short_offset) m.displacement *= width / 8;
    if (map == 1 && (code == 0x10 || code == 0x11 || code == 0x28)) {
        if (d->first || d->prefix || d->wide) return false;
        return vector_pair(d, code == 0x28 ? "movaps" : "movups", m, width, false, code == 0x11);
    }
    if (map == 2 && code == 0x29 && d->prefix == PREFIX_F3 && !d->first && !d->wide)
        return !m.memory && m.reg < 8 && binary(d, "pmovb2m", mask(m.reg, width / 8), vector(m.rm, width));
    if (map == 1 && (code == 0x6f || code == 0x7f) && !d->first && d->prefix != PREFIX_NONE) {
        const char *name = d->prefix == PREFIX_66 ? d->wide ? "movdqa64" : "movdqa32" :
                           d->prefix == PREFIX_F2 ? d->wide ? "movdqu16" : "movdqu8" :
                           d->wide ? "movdqu64" : "movdqu32";
        return vector_pair(d, name, m, width, false, code == 0x7f);
    }
    bool equal = map == 1 && code == 0x74;
    if ((equal || (map == 3 && (code == 0x3e || code == 0x3f))) && d->prefix == PREFIX_66 && !d->wide) {
        const char *name = equal ? "pcmpeqb" : code == 0x3e ? "pcmpub" : "pcmpb";
        return m.reg < 8 && binary(d, name, mask(m.reg, width / 8), vector(d->first, width)) &&
               add(d, packed(m, width, width)) && (equal || add(d, immediate(d, 8)));
    }
    if (m.memory) return false;
    if (map == 1 && width == 128 && d->prefix >= PREFIX_F3) {
        if (code == 0x2a || (code == 0x2c && !d->first)) return simd_operands(d, code, m);
        if (d->wide != (d->prefix == PREFIX_F2)) return false;
        if (code == 0xc2)
            return m.reg < 8 && binary(d, d->wide ? "cmpsd" : "cmpss", mask(m.reg, 1), vector(d->first, 128)) &&
                   add(d, vector(m.rm, 128)) && add(d, immediate(d, 8));
        return (code == 0x51 || code == 0x58 || code == 0x59 || code == 0x5a || code == 0x5c || code == 0x5e) &&
               simd_operands(d, code, m);
    }
    if (map == 1 && d->prefix == (d->wide ? PREFIX_66 : PREFIX_NONE)) {
        const char *op = NULL;
        switch (code) {
        case 0x2e: return !d->first && width == 128 && simd_operands(d, code, m);
        case 0x51:
            if (d->first) return false;
            op = d->wide ? "sqrtpd" : "sqrtps";
            break;
        case 0x58: op = d->wide ? "addpd" : "addps"; break;
        case 0x59: op = d->wide ? "mulpd" : "mulps"; break;
        case 0x5c: op = d->wide ? "subpd" : "subps"; break;
        case 0x5e: op = d->wide ? "divpd" : "divps"; break;
        case 0xc2:
            return m.reg < 8 && binary(d, d->wide ? "cmppd" : "cmpps", mask(m.reg, width / (d->wide ? 64 : 32)),
                                        vector(d->first, width)) && add(d, vector(m.rm, width)) && add(d, immediate(d, 8));
        case 0xc6:
            return vector_pair(d, d->wide ? "shufpd" : "shufps", m, width, true, false) && add(d, immediate(d, 8));
        default: break;
        }
        if (op) return vector_pair(d, op, m, width, code != 0x51, false);
    }
    if (d->prefix != PREFIX_66) return false;
    if (map == 1) {
        if (code == (d->wide ? 0x73 : 0x72) && m.reg == 6) return packed_shift(d, code, m);
        if (d->wide) return false;
        if (code == 0xdb) return vector_pair(d, "pandd", m, width, true, false);
        if (code == 0xeb) return vector_pair(d, "pord", m, width, true, false);
        if (code == 0xef) return vector_pair(d, "pxord", m, width, true, false);
        if (code == 0xfa) return vector_pair(d, "psubd", m, width, true, false);
        if (code == 0xfe) return vector_pair(d, "paddd", m, width, true, false);
    } else if (map == 2) {
        if (code == 0xa8) return vector_pair(d, d->wide ? "fmadd213pd" : "fmadd213ps", m, width, true, false);
        if (code == 0xa9 && width == 128)
            return vector_pair(d, d->wide ? "fmadd213sd" : "fmadd213ss", m, width, true, false);
        if (code == 0x40 && !d->wide) return vector_pair(d, "pmulld", m, width, true, false);
        if (code == 0x27 && !d->wide)
            return m.reg < 8 && binary(d, "ptestmd", mask(m.reg, width / 32), vector(d->first, width)) &&
                   add(d, vector(m.rm, width));
        if (d->first) return false;
        if (code == (d->wide ? 0x19 : 0x18) && (!d->wide || width > 128))
            return binary(d, d->wide ? "broadcastsd" : "broadcastss", vector(m.reg, width), vector(m.rm, 128));
        if (code == 0x25 && !d->wide)
            return binary(d, "pmovsxdq", vector(m.reg, width), vector(m.rm, width == 512 ? 256 : 128));
    } else if (map == 3 && !d->wide) {
        if (code == 0x1f)
            return m.reg < 8 && binary(d, "pcmpd", mask(m.reg, width / 32), vector(d->first, width)) &&
                   add(d, vector(m.rm, width)) && add(d, immediate(d, 8));
        if (code == 0x25) return vector_pair(d, "pternlogd", m, width, true, false) && add(d, immediate(d, 8));
        if (width == 128) return false;
        if (code == 0x23) return vector_pair(d, "shuff32x4", m, width, true, false) && add(d, immediate(d, 8));
        if (code == 0x18)
            return binary(d, "insertf32x4", vector(m.reg, width), vector(d->first, width)) &&
                   add(d, vector(m.rm, 128)) && add(d, immediate(d, 8));
        if (code == 0x19 && !d->first)
            return binary(d, "extractf32x4", vector(m.rm, 128), vector(m.reg, width)) && add(d, immediate(d, 8));
    }
    return false;
}

static bool instruction(Decoder *d) {
    unsigned code;
    for (;;) {
        code = next(d);
        if (d->invalid) return false;
        if (code == 0x66) {
            d->size = 16;
            if (!d->prefix) d->prefix = PREFIX_66;
        } else if (code == 0xf3) d->prefix = PREFIX_F3;
        else if (code == 0xf2) d->prefix = PREFIX_F2;
        else if (code == 0x67) d->out->address_width = 32;
        else if (code == 0x2e || code == 0x3e || code == 0x64 || code == 0x65) {
            d->segment = code;
            d->out->segment = code >= 0x64 ? (unsigned char)code : 0;
        }
        else if (code == 0xf0) d->out->lock = true;
        else break;
    }
    if (code >= 0x40 && code <= 0x4f) {
        d->out->rex = true;
        extension_bits(d, code);
        d->wide = code & 8;
        if (d->wide) d->size = 64;
        code = next(d);
    }
    if (code == 0x62) return evex(d);
    if (code == 0xc5 || code == 0xc4) {
        if (d->out->rex || d->prefix || d->out->lock) return false;
        d->out->vex = true;
        unsigned first = next(d), second = first, map = 1;
        if (code == 0xc4) {
            extension_bits(d, ~first >> 5);
            map = first & 31;
            second = next(d);
            d->wide = second & 128;
        } else d->ext_r = (~first & 128) >> 4;
        d->prefix = second & 3;
        d->first = (~second >> 3) & 15;
        d->vector = second & 4 ? 256 : 128;
        code = next(d);
        if (map == 1 && ((code >= 0x90 && code <= 0x93) || code == 0x98 || code == 0x99))
            return mask_transfer(d, code);
        return map == 1 ? simd(d, code) : extended_vector(d, map, code);
    }
    if (code != 0x0f) return primary(d, code);
    code = next(d);
    if (code == 0x38 || code == 0x3a) return extended_vector(d, code == 0x38 ? 2 : 3, next(d));
    return secondary(d, code);
}

bool x86_decode(const unsigned char *data, size_t size, X86 *out) {
    *out = (X86){.base = -1, .index = -1, .address_width = 64};
    Decoder d = {.data = data, .end = size < 15 ? (unsigned)size : 15, .size = 32, .vector = 128, .out = out};
    if (!instruction(&d) || d.invalid) return false;
    out->length = d.pos;
    return true;
}
