#ifndef QS_NATIVE_ENCODING_H
#define QS_NATIVE_ENCODING_H

#include "amd64.h"
#include "native_ops.h"

static inline unsigned operands(unsigned reg, unsigned base) {
    return 0xc0 | ((reg & 7) << 3) | (base & 7);
}

static inline void legacy_simd(Encoder *e, bool w, unsigned prefix, unsigned opcode, unsigned dst, unsigned src) {
    static const unsigned char prefixes[] = {0, 0x66, 0xf3, 0xf2};
    if (prefix) byte(e, prefixes[prefix]);
    unsigned extension = (w << 3) | ((dst >> 3) << 2) | (src >> 3);
    if (extension) byte(e, 0x40 | extension);
    encode(e, 0x0f, opcode);
}

static inline void vex(Encoder *e, bool wide, bool w, unsigned map, unsigned prefix, unsigned opcode,
                       unsigned dst, unsigned a, unsigned b) {
    if (wide) e->upper_dirty = true;
    unsigned ext = 0xe0 ^ ((dst >> 3) << 7) ^ ((b >> 3) << 5);
    unsigned v = (w << 7) | ((15 - a) << 3) | (wide << 2) | prefix;
    if (map == 1 && !w && b < 8) encode(e, 0xc5, (ext & 0x80) | v, opcode, operands(dst, b));
    else encode(e, 0xc4, ext | map, v, opcode, operands(dst, b));
}

static inline void evex_opcode(Encoder *e, unsigned length, bool scalar, unsigned map, bool w,
                               unsigned prefix, unsigned opcode, unsigned dst, unsigned a,
                               unsigned b, unsigned mask) {
    e->features |= ISA_AVX512F;
    if (!scalar && length != 2) e->features |= ISA_AVX512VL;
    if (length) e->upper_dirty = true;
    unsigned ext = 0xf0 ^ ((dst >> 3) << 7) ^ ((b >> 3) << 5);
    unsigned v = (w << 7) | ((15 - a) << 3) | 4 | prefix;
    encode(e, 0x62, ext | map, v, (length << 5) | 8 | mask, opcode);
}

static inline void evex_scalar(Encoder *e, unsigned map, bool w, unsigned prefix, unsigned opcode,
                               unsigned dst, unsigned a, unsigned b) {
    evex_opcode(e, 0, true, map, w, prefix, opcode, dst, a, b, 0);
    byte(e, operands(dst, b));
}

static inline bool use_vex(Encoder *e) {
    if (e->upper_dirty) return true;
    if (!vex_only(e->encoding) && !evex_only(e->encoding)) return false;
    e->features |= ISA_AVX;
    return true;
}

static inline void xmm(Encoder *e, bool w, unsigned prefix, unsigned opcode,
                       unsigned dst, unsigned a, unsigned b) {
    if (evex_only(e->encoding)) {
        bool real = prefix == 2 || prefix == 3;
        if (real && (opcode == 0x51 || opcode == 0x58 || opcode == 0x59 ||
                     opcode == 0x5a || opcode == 0x5c || opcode == 0x5e)) {
            evex_scalar(e, 1, prefix == 3, prefix, opcode, dst, a, b);
            return;
        }
        if (real && (opcode == 0x2a || opcode == 0x2c)) {
            evex_scalar(e, 1, w, prefix, opcode, dst, a, b);
            return;
        }
        if (opcode == 0x2e) {
            evex_scalar(e, 1, prefix == 1, prefix, opcode, dst, a, b);
            return;
        }
    }
    bool use = use_vex(e);
    if (short_code(e->encoding) && e->cpu >= 3) {
        unsigned legacy = 3 + !!prefix + (w || dst >= 8 || b >= 8);
        unsigned modern = 4 + (w || b >= 8);
        if (modern != legacy) use = modern < legacy;
        if (use) e->features |= ISA_AVX;
    }
    if (use) {
        vex(e, false, w, 1, prefix, opcode, dst, a, b);
        return;
    }
    legacy_simd(e, w, prefix, opcode, dst, b);
    byte(e, operands(dst, b));
}

static inline void vector_frame(Encoder *e, bool wide, unsigned prefix, unsigned opcode,
                                unsigned reg, unsigned offset) {
    if (wide || use_vex(e)) {
        unsigned first = opcode == 0x5a ? reg : 0;
        unsigned v = (reg < 8 ? 0x80 : 0) | ((15 - first) << 3) | (wide << 2) | prefix;
        encode(e, 0xc5, v, opcode);
        if (wide) e->upper_dirty = true;
    } else legacy_simd(e, false, prefix, opcode, reg, e->frame_base);
    frame_bytes(e, reg, offset);
}

void load_real(Encoder *e, unsigned dst, int slot, bool single);
void store_real(Encoder *e, int slot, unsigned src, bool single);

#endif
