#include "types.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);

int main(void) {
    Reason code=(Reason)nondet_unsigned();
    const char *name=reason_name(code);
    size_t actual=0;
    while (name[actual]) {
        assert(actual<24);
        ++actual;
    }
    assert(reason_name_length(code)==actual);
    return 0;
}
