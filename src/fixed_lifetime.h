#ifndef QS_FIXED_LIFETIME_H
#define QS_FIXED_LIFETIME_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    int first, last;
} FixedEntries;

typedef struct {
    int definition, first, last;
    bool repeated_definition;
} FixedLifetime;

static inline FixedEntries fixed_entries_join(FixedEntries a, FixedEntries b) {
    return (FixedEntries){
        !a.first || (b.first && b.first < a.first) ? b.first : a.first,
        a.last > b.last ? a.last : b.last
    };
}

static inline void fixed_lifetime_define(FixedLifetime *life, int position) {
    if (life->definition) life->repeated_definition = true;
    else life->definition = position;
}

static inline void fixed_lifetime_use(FixedLifetime *life, int position) {
    if (!life->first) life->first = position;
    life->last = position;
}

static inline FixedEntries fixed_entries_between(const FixedEntries *tree, size_t base,
                                                 int first, int last) {
    FixedEntries result = {0};
    size_t a = base + (size_t)first, b = base + (size_t)last + 1;
    while (a < b) {
        if (a & 1) result = fixed_entries_join(result, tree[a++]);
        if (b & 1) result = fixed_entries_join(result, tree[--b]);
        a /= 2;
        b /= 2;
    }
    return result;
}

static inline bool fixed_lifetime_admits(FixedLifetime life, FixedEntries entries) {
    return life.definition > 0 && !life.repeated_definition &&
           (!life.first || life.first > life.definition) &&
           (!entries.first || entries.first > life.definition) && entries.last <= life.last;
}

#endif
