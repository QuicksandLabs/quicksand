#include "../../runtime/runtime.h"
#include <assert.h>

#ifndef VIEW_OWNERSHIP_STEPS
#define VIEW_OWNERSHIP_STEPS 6
#endif

extern unsigned nondet_unsigned(void);

int main(void) {
    Allocation source = {.references = 1}, array = {0};
    unsigned aliases = 0, escaped = 0;
    bool external = true;
    for (unsigned j = 0; j < VIEW_OWNERSHIP_STEPS; ++j) {
        switch (nondet_unsigned() % 8) {
        case 0:
            if (!aliases && reference_count(&source)) {
                array.references = 1;
                retain_reference(&source);
                aliases = 1;
            }
            break;
        case 1:
            if (aliases) {
                retain_reference(&array);
                ++aliases;
            }
            break;
        case 2:
            if (aliases) {
                bool last = drop_reference(&array);
                --aliases;
                assert(last == !aliases);
                if (last) drop_reference(&source);
            }
            break;
        case 3:
            if (aliases) {
                retain_reference(&source);
                ++escaped;
            }
            break;
        case 4:
            if (escaped) {
                drop_reference(&source);
                --escaped;
            }
            break;
        case 5:
            if (external) {
                drop_reference(&source);
                external = false;
            }
            break;
        case 6:
            if (aliases == 1) {
                assert(drop_reference(&array));
                array.references = 1;
            }
            break;
        case 7:
            if (aliases) assert(reference_count(&source) > 0);
            break;
        }
        assert(reference_count(&array) == aliases);
        assert(reference_count(&source) == (unsigned)external + (aliases != 0) + escaped);
    }
    return 0;
}
