#include "native_repeat_impl.h"

int rt_repeat_native(State *s, unsigned char **dst, const unsigned char *text,
                     size_t units, uint64_t times, unsigned info) {
    return repeat_selected(s, dst, text, units, times, info, false);
}

int rt_repeat_owned_native(State *s, unsigned char **dst, const unsigned char *text,
                           size_t units, uint64_t times, unsigned info) {
    if (times != 1 || !units) return rt_repeat_native(s, dst, text, units, times, info);
    unsigned char *header = (unsigned char *)(uintptr_t)(text - TEXT_PREFIX);
    retain_reference(whole_text_owner(header));
    release_whole_text(*dst);
    *dst = header;
    return OK;
}
