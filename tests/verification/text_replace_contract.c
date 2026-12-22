#ifdef __FRAMAC__
/*@ assigns \nothing; */
extern int __builtin_clzll(unsigned long long);
#endif
#include "text_replace_layout.h"
#include <assert.h>

typedef struct {
    size_t source, needle, replacement, matches, expected;
    bool accepted;
} Case;

int main(void) {
    const Case cases[] = {
        {12, 2, 3, 4, 16, true},
        {0, 1, 4, 0, 0, true},
        {10, 2, 0, 5, 0, true},
        {10, 2, 2, 5, 10, true},
        {MAX_LENGTH, 1, 0, MAX_LENGTH, 0, true},
        {MAX_LENGTH, 1, 1, MAX_LENGTH, MAX_LENGTH, true},
        {0, 0, 1, 0, 0, false},
        {11, 4, 1, 3, 0, false},
        {MAX_LENGTH, 1, 2, MAX_LENGTH, 0, false},
        {MAX_LENGTH, MAX_LENGTH, MAX_LENGTH, MAX_LENGTH, 0, false},
        {SIZE_MAX, 1, 1, 0, 0, false},
        {1, SIZE_MAX, 0, 0, 0, false},
        {1, 1, SIZE_MAX, 0, 0, false},
        {1, 1, 1, SIZE_MAX, 0, false},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        Case item = cases[i];
        size_t output = 0x5a;
        bool result = checked_replaced_length(item.source, item.needle, item.replacement, item.matches, &output);
        /*@ assert result == item.accepted; */
        assert(result == item.accepted);
        /*@ assert output == (result ? item.expected : 0x5a); */
        assert(output == (result ? item.expected : 0x5a));
    }
    return 0;
}
