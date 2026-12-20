#ifndef QS_CPU_H
#define QS_CPU_H

#include <cpuid.h>

enum {
    CPU_V2 = (1u << 0) | (1u << 9) | (1u << 13) | (1u << 19) | (1u << 20) | (1u << 23),
    CPU_V3 = (1u << 12) | (1u << 22) | (1u << 26) | (1u << 27) | (1u << 28) | (1u << 29),
    CPU_EXTENDED = (1u << 3) | (1u << 5) | (1u << 8)
};

enum {
    CPU_HAS_POPCNT = 1, CPU_HAS_LZCNT = 2, CPU_HAS_TZCNT = 4, CPU_HAS_FMA = 8,
    CPU_HAS_AVX2 = 16, CPU_HAS_AVX = 32, CPU_HAS_V2 = 64, CPU_HAS_V3 = 128, CPU_HAS_V4 = 256,
    CPU_HAS_AVX512F = 512, CPU_HAS_AVX512VBMI2 = 1024, CPU_HAS_BMI2 = 2048,
    CPU_HAS_SSE42 = 4096, CPU_HAS_MOVBE = 8192, CPU_HAS_F16C = 16384,
    CPU_HAS_AVX512BW = 32768, CPU_HAS_AVX512DQ = 65536, CPU_HAS_AVX512CD = 131072,
    CPU_HAS_AVX512VL = 262144
};

static inline unsigned cpu_facilities(void) {
    unsigned a, b, c, d;
    if (!__get_cpuid(1, &a, &b, &c, &d)) return 0;
    unsigned basic = c, mask = 0;
    if (basic & bit_POPCNT) mask |= CPU_HAS_POPCNT;
    if (basic & bit_SSE4_2) mask |= CPU_HAS_SSE42;
    if (basic & bit_MOVBE) mask |= CPU_HAS_MOVBE;
    if (__get_cpuid(0x80000001, &a, &b, &c, &d)) {
        if (c & bit_LZCNT) mask |= CPU_HAS_LZCNT;
        if ((c & bit_LAHF_LM) && (basic & CPU_V2) == CPU_V2) mask |= CPU_HAS_V2;
    }
    unsigned enabled = 0;
    unsigned avx = bit_XSAVE | bit_OSXSAVE | bit_AVX;
    if ((basic & avx) == avx) {
        __asm__ volatile("xgetbv" : "=a"(enabled), "=d"(d) : "c"(0));
        if ((enabled & 6) == 6) {
            mask |= CPU_HAS_AVX;
            if (basic & bit_FMA) mask |= CPU_HAS_FMA;
            if (basic & bit_F16C) mask |= CPU_HAS_F16C;
        }
    }
    if (!__get_cpuid_count(7, 0, &a, &b, &c, &d)) return mask;
    if (b & bit_BMI) mask |= CPU_HAS_TZCNT;
    if (b & bit_BMI2) mask |= CPU_HAS_BMI2;
    if (!(mask & CPU_HAS_AVX)) return mask;
    if (b & bit_AVX2) mask |= CPU_HAS_AVX2;
    if ((mask & CPU_HAS_V2) && (mask & CPU_HAS_LZCNT) &&
        (basic & CPU_V3) == CPU_V3 && (b & CPU_EXTENDED) == CPU_EXTENDED) mask |= CPU_HAS_V3;
    if ((enabled & 0xe6) != 0xe6 || !(b & bit_AVX512F)) return mask;
    mask |= CPU_HAS_AVX512F;
    if (b & bit_AVX512BW) mask |= CPU_HAS_AVX512BW;
    if (b & bit_AVX512CD) mask |= CPU_HAS_AVX512CD;
    if (b & bit_AVX512DQ) mask |= CPU_HAS_AVX512DQ;
    if (b & bit_AVX512VL) mask |= CPU_HAS_AVX512VL;
    if (c & bit_AVX512VBMI2) mask |= CPU_HAS_AVX512VBMI2;
    unsigned v4 = bit_AVX512BW | bit_AVX512CD | bit_AVX512DQ | bit_AVX512VL;
    if ((mask & CPU_HAS_V3) && (b & v4) == v4) mask |= CPU_HAS_V4;
    return mask;
}

static inline unsigned facility_level(unsigned mask) {
    return mask & CPU_HAS_V4 ? 4 : mask & CPU_HAS_V3 ? 3 : mask & CPU_HAS_V2 ? 2 : 1;
}

static inline unsigned cpu_level(void) {
    return facility_level(cpu_facilities());
}

#endif
