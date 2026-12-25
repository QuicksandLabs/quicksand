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
    const unsigned char *header=reason_name_header(code);
    size_t length;
    __builtin_memcpy(&length,header,sizeof(length));
    assert(length==actual);
    for (size_t i=0;i<=actual;++i)
        assert(header[sizeof(length)+i]==(unsigned char)name[i]);
    return 0;
}
