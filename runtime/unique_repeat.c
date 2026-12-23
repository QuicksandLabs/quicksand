#include "native_repeat_impl.h"

int rt_unique_repeat_native(State *s, unsigned char **dst, const unsigned char *text,
                            size_t units, uint64_t times, unsigned info) {
    return repeat_selected(s, dst, text, units, times, info, true);
}

/* A statically consumed source is destroyed on success and unchanged on
 * failure. The unit-count path transfers the allocation instead of retaining
 * it; no dynamic reference count or ownership tag is consulted. */
int rt_move_repeat_native(State *s, unsigned char **dst, unsigned char **src,
                          uint64_t times, unsigned info) {
    size_t units = whole_text_length(*src);
    if (times == 1 && units) {
        rt_move_unique_whole_text(dst, src);
        return OK;
    }
    int result = rt_unique_repeat_native(s, dst, whole_text_chars(*src),
                                         units, times, info);
    if (result == OK) rt_drop_unique_whole_text(src);
    return result;
}
