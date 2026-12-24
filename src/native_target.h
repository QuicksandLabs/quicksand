#ifndef QS_NATIVE_TARGET_H
#define QS_NATIVE_TARGET_H

#include "compiler.h"
#include "cpu.h"

enum {
    PROFILE_DEFAULT = 1, PROFILE_V2, PROFILE_V3, PROFILE_V4,
    PROFILE_POPCNT, PROFILE_LZCNT, PROFILE_TZCNT, PROFILE_FMA,
    PROFILE_AVX, PROFILE_AVX2, PROFILE_AVX512F, PROFILE_AVX512VBMI2,
    PROFILE_BMI2, PROFILE_SSE42, PROFILE_MOVBE, PROFILE_F16C,
    PROFILE_AVX512BW, PROFILE_AVX512DQ, PROFILE_AVX512CD, PROFILE_AVX512VL,
    PROFILE_COUNT, PROFILE_GUARDED = 128
};

static inline unsigned profile_id(unsigned profile) {
    return profile & ~PROFILE_GUARDED;
}

static inline unsigned target_bytes(unsigned level) {
    return level >= 4 ? 64 : level >= 3 ? 32 : 16;
}

unsigned profile_name(Token *token);
const char *profile_text(unsigned profile);
unsigned profile_features(unsigned profile);
unsigned profile_filter(unsigned profile);
unsigned profile_level(unsigned profile);

static inline unsigned table_group(unsigned level, unsigned profile, bool narrow, bool capped) {
    if (profile && profile_id(profile) == PROFILE_DEFAULT) return 8;
    if (narrow) return 16;
    unsigned features = profile_features(profile ? profile : level);
    if ((features & CPU_HAS_AVX512BW) && !capped) return 64;
    return features & CPU_HAS_AVX2 ? 32 : 16;
}
typedef struct {
    unsigned count;
    uint8_t modes[PROFILE_COUNT];
} CpuChoices;

CpuChoices cpu_choices(Check *s, Node *list);
unsigned target_profile(Check *s);
unsigned lowering_profile(Check *s);
void narrow_cpu(Check *s);
void prepare_variants(Program *p);
void variant_hints(Program *p, unsigned facilities);

#endif
