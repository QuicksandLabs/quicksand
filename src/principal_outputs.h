#ifndef QS_PRINCIPAL_OUTPUTS_H
#define QS_PRINCIPAL_OUTPUTS_H

#include <stdbool.h>
#include <stdint.h>

static inline uint64_t named_output_bit(unsigned index) {
    return index < 64 ? UINT64_C(1) << index : 0;
}

static inline uint64_t named_output_mask(unsigned count) {
    return count >= 64 ? UINT64_MAX : named_output_bit(count) - 1;
}

static inline uint64_t named_output_missing(uint64_t assigned, uint64_t all) {
    return all & ~assigned;
}

static inline uint64_t named_output_outcome(uint64_t before, uint64_t target, bool success, bool panic) {
    return panic ? before & ~target : success ? before | target : before;
}

static inline uint64_t named_output_join(uint64_t yes, uint64_t no, bool yes_complete, bool no_complete) {
    return yes_complete ? no : no_complete ? yes : yes & no;
}

#endif
