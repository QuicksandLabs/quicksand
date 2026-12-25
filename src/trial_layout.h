#ifndef QS_TRIAL_LAYOUT_H
#define QS_TRIAL_LAYOUT_H

#include "numeric.h"

enum {
    TRIAL_VERSION = 3,
    TRIAL_TRACE = 1 << 18,
    TRIAL_OUTPUT = 1 << 20,
    TRIAL_DRAWS = 65536,
    TRIAL_EVENTS = 8192,
    TRIAL_NOTES = 65536,
    TRIAL_MESSAGE = 4096,
    TRIAL_PROBES = 1 << 19,
    TRIAL_CASES = 10000000,
    TRIAL_SIZE = 1 << 20,
    TRIAL_PATTERN_DEPTH = 128
};

typedef enum {
    DRAW_VALUE, DRAW_CHOICE, DRAW_SEQUENCE, DRAW_LENGTH, DRAW_ELEMENT, DRAW_PATTERN, DRAW_RULE,
    TRIAL_REJECT, TRIAL_EVENT, TRIAL_NOTE, TRIAL_PIN,
    DRAW_RANDOM, DRAW_FAULT, DRAW_SCHEDULE, SIM_NOW, SIM_MONOTONIC, SIM_SLEEP, SIM_STEP, SIM_OUTPUT
} TrialAction;

typedef enum {
    OBS_CONTROL, OBS_EVENT, OBS_SCHEDULE, OBS_CLOCK, OBS_RANDOM, OBS_FAULT,
    OBS_PROPERTY, OBS_OUTPUT, OBS_LIFECYCLE, OBS_OUTCOME, OBS_COUNT
} TrialDimension;

enum {
    DRAW_LOW = 1, DRAW_HIGH = 2, DRAW_EXCLUSIVE_LOW = 4, DRAW_EXCLUSIVE_HIGH = 8
};

enum {
    TRIAL_READY, TRIAL_SKIP, TRIAL_RESULT
};

enum {
    TRIAL_GENERATE, TRIAL_REPLAY, TRIAL_SHRINK, TRIAL_CONFIRM, TRIAL_PINNED, TRIAL_MUTATE, TRIAL_PASS, TRIAL_FAIL
};

enum {
    TRIAL_DECLINED = 1, TRIAL_EXHAUSTED = 2, TRIAL_DIVERGED = 4,
    TRIAL_IMPOSSIBLE = 8, TRIAL_TRUNCATED = 16, TRIAL_MORE = 32
};

typedef struct {
    uint32_t version, index, slot, events, probes, offset, flags, site_count;
    int32_t input, output;
    uint32_t tracing, diagnostic_stride;
    uint64_t layout;
} TrialHeader;

typedef struct {
    uint64_t seed;
    uint32_t command, count, size, ordinal;
} TrialRequest;

typedef struct {
    uint64_t low, high, value;
    uint32_t site;
    union {
        uint32_t flags, pinned_elements;
    };
} TrialDraw;

typedef struct {
    uint32_t site, type, flags, count, parent, length_only;
    unsigned char alphabet[128];
} TrialSequence;

static inline bool trial_choice(TrialAction action) {
    return action == DRAW_VALUE || action == DRAW_CHOICE || action == DRAW_SEQUENCE || action == DRAW_PATTERN ||
           action == DRAW_RANDOM || action == DRAW_FAULT || action == DRAW_SCHEDULE;
}

enum { RULE_EMPTY, RULE_GLYPH, RULE_SEQUENCE, RULE_SPLIT, RULE_REPEAT };

typedef struct {
    uint32_t kind, left, right, minimum, low, high;
} TrialRule;

typedef struct {
    uint32_t offset, limit;
} TrialRange;

typedef struct {
    uint32_t type, rules, ranges;
} TrialPattern;

static inline size_t trial_pattern_bytes(TrialPattern pattern) {
    return sizeof(pattern) + pattern.rules * sizeof(TrialRule) + pattern.ranges * sizeof(TrialRange);
}

static inline TrialRule trial_rule(const unsigned char *source, unsigned index) {
    TrialRule rule;
    __builtin_memcpy(&rule, source + sizeof(TrialPattern) + index * sizeof(rule), sizeof(rule));
    return rule;
}

static inline uint32_t trial_glyph(const unsigned char *source, TrialRule rule, uint32_t choice) {
    TrialPattern pattern;
    __builtin_memcpy(&pattern, source, sizeof(pattern));
    const unsigned char *ranges = source + sizeof(pattern) + pattern.rules * sizeof(TrialRule);
    uint32_t low = rule.left, high = rule.right;
    TrialRange range;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        __builtin_memcpy(&range, ranges + middle * sizeof(range), sizeof(range));
        if (choice < range.limit) high = middle;
        else low = middle + 1;
    }
    __builtin_memcpy(&range, ranges + low * sizeof(range), sizeof(range));
    return choice + range.offset;
}

typedef struct {
    uint32_t version, index, message, status, problem, line, flags, site;
    uint32_t draws, notes, reason, events, divergence, observations, tasks;
    uint32_t secondary, secondary_problem, secondary_line, secondary_length;
    /* Nominal native failure identities, independent of physical
     * destruction alternatives and printed payload values. */
    uint32_t outcome, secondary_outcome;
} TrialResult;

static inline uint64_t trial_order(Type t, uint64_t bits) {
    return integer(t) && !unsigned_type(t) ? bits ^ (UINT64_C(1) << 63) : bits;
}

static inline uint64_t trial_mix(uint64_t x) {
    x ^= x >> 30;
    x *= UINT64_C(0xbf58476d1ce4e5b9);
    x ^= x >> 27;
    x *= UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

static inline unsigned trial_edge(unsigned ordinal, unsigned column, bool nested, uint64_t random) {
    return ordinal < 8 && !nested ? (ordinal + column * 3) % 8 : (unsigned)(trial_mix(random) >> 60);
}

static inline uint64_t trial_sample_integer(Type type, uint64_t lo, uint64_t hi, unsigned ordinal,
                                     unsigned column, bool nested, unsigned edge, uint64_t random) {
    uint64_t span = hi - lo + 1;
    if (!nested && span && span <= 64 && ordinal < span) return lo + (ordinal + column) % span;
    if (nested && edge > 2) edge = 7;
    uint64_t zero = trial_order(type, 0);
    if (zero < lo) zero = lo;
    if (zero > hi) zero = hi;
    switch (edge) {
    case 0: return zero;
    case 1: return lo;
    case 2: return hi;
    case 3: return zero < hi ? zero + 1 : zero;
    case 4: return zero > lo ? zero - 1 : zero;
    case 5: return lo < hi ? lo + 1 : lo;
    case 6: return hi > lo ? hi - 1 : hi;
    default: return span ? lo + (uint64_t)(((__uint128_t)random * span) >> 64) : random;
    }
}

#endif
