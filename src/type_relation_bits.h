#ifndef QS_TYPE_RELATION_BITS_H
#define QS_TYPE_RELATION_BITS_H

#include <stdbool.h>
#include <stdint.h>

enum { TYPE_RELATION_TERMS = 512, TYPE_RELATION_WORDS = TYPE_RELATION_TERMS / 64 };

/* The solver admits only existing term IDs. Each row is the outgoing
   constraint set of one lower term, not a runtime program representation. */
/*@ requires upper < TYPE_RELATION_TERMS;
    requires \valid_read(seen + (0 .. TYPE_RELATION_WORDS - 1));
    assigns \nothing;
*/
static inline bool type_relation_seen(const uint64_t *seen, unsigned upper) {
    return (seen[upper / 64] & (UINT64_C(1) << (upper % 64))) != 0;
}

/*@ requires upper < TYPE_RELATION_TERMS;
    requires \valid(seen + (0 .. TYPE_RELATION_WORDS - 1));
    assigns seen[upper / 64];
*/
static inline void type_relation_mark(uint64_t *seen, unsigned upper) {
    seen[upper / 64] |= UINT64_C(1) << (upper % 64);
}

#endif
