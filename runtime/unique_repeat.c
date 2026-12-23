#include "native_repeat_impl.h"

int rt_unique_repeat_native(State *s, unsigned char **dst, const unsigned char *text,
                            size_t units, uint64_t times, unsigned info) {
    return repeat_selected(s, dst, text, units, times, info, true);
}

