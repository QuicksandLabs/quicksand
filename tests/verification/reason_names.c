#include "types.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);

int main(void) {
    Reason code=(Reason)nondet_unsigned();
    const char *name=reason_name(code);
    const unsigned char *header=reason_name_header(code);
    size_t length;
    __builtin_memcpy(&length,header,sizeof(length));
    size_t actual=0;
    while (name[actual]) {
        assert(actual<24);
        assert(header[sizeof(length)+actual]==(unsigned char)name[actual]);
        ++actual;
    }
    assert(reason_name_length(code)==actual);
    assert(length==actual && !header[sizeof(length)+actual]);
    return 0;
}
