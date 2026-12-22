#ifdef __FRAMAC__
/*@ assigns \nothing; */
extern int __builtin_clzll(unsigned long long);
#endif
#include "text_repeat_layout.h"
#include <assert.h>

typedef struct {
    size_t units;
    uint64_t times;
    size_t expected;
    bool accepted;
} Case;

int main(void) {
    const Case cases[] = {
        {0, UINT64_MAX, 0, true}, {1, MAX_LENGTH, MAX_LENGTH, true},
        {MAX_LENGTH, 1, MAX_LENGTH, true}, {MAX_LENGTH, 2, 0, false},
        {(size_t)MAX_LENGTH + 1, 0, 0, false}, {SIZE_MAX, 1, 0, false},
        {1, UINT64_MAX, 0, false}, {3, 0, 0, true}, {3, 2, 6, true},
        {MAX_LENGTH / 3, 3, (MAX_LENGTH / 3) * 3, true},
        {(MAX_LENGTH / 3) + 1, 3, 0, false},
    };
    for (unsigned j = 0; j < sizeof(cases) / sizeof(*cases); ++j) {
        Case item = cases[j];
        size_t length = 0x5a;
        bool ok = checked_repeated_length(item.units, item.times, &length);
        /*@ assert ok == item.accepted; */
        assert(ok == item.accepted);
        /*@ assert length == (ok ? item.expected : 0x5a); */
        assert(length == (ok ? item.expected : 0x5a));
    }
    assert(repeat_copy_amount(1, 2) == 1);
    assert(repeat_copy_amount(7, 20) == 7);
    assert(repeat_copy_amount(19, 20) == 1);
    assert(repeat_copy_amount(MAX_LENGTH - 1, MAX_LENGTH) == 1);
    return 0;
}
