#include "text_replace_layout.h"
#include <assert.h>

extern uint32_t nondet_uint(void);

int main(void) {
    uint32_t source = nondet_uint(), needle = nondet_uint(), replacement = nondet_uint(), matches = nondet_uint();
    size_t out = 0x5a;
    bool result = checked_replaced_length(source, needle, replacement, matches, &out);
    uint64_t consumed = (uint64_t)matches * needle;
    bool admissible = source <= MAX_LENGTH && needle > 0 && needle <= MAX_LENGTH &&
                      replacement <= MAX_LENGTH && consumed <= source;
    if (admissible) {
        uint64_t reference = (uint64_t)source - consumed + (uint64_t)matches * replacement;
        assert(result == (reference <= MAX_LENGTH));
        if (result) assert(out == reference);
        else assert(out == 0x5a);
    } else assert(!result && out == 0x5a);
    return 0;
}
