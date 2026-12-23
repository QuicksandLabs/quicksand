#include "native_text_table_api.h"

/* A dynamic query may use a null header for an empty string. Static
 * stored keys and literal query keys are nonnull; keep their probe free
 * of any null-header branch. */
static const struct { size_t length; uint16_t end; } empty_key = {0};

NativeTableResult rt_get_static_text_table_nullable(State *s, const PackedList *v, uint64_t key,
                                                     uint64_t info, NativeProbe probe) {
    return rt_get_static_text_table(s, v, key ? key : (uintptr_t)&empty_key, info, probe);
}
NativeTableResult rt_remove_static_text_table_nullable(State *s, PackedList *v, uint64_t key,
                                                        uint64_t info, NativeProbe probe) {
    return rt_remove_static_text_table(s, v, key ? key : (uintptr_t)&empty_key, info, probe);
}
