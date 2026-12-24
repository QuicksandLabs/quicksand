#ifndef QS_NATIVE_OWNED_TEXT_TABLE_API_H
#define QS_NATIVE_OWNED_TEXT_TABLE_API_H
#include "native_text_table_api.h"
uint64_t native_owned_text_table_hash(Swiss *, Type, uint64_t);
TableHit rt_native_owned_text_probe8(Swiss *, Type, uint64_t, uint64_t);
TableHit rt_native_owned_text_probe16(Swiss *, Type, uint64_t, uint64_t);
TableHit rt_native_owned_text_probe32(Swiss *, Type, uint64_t, uint64_t);
TableHit rt_native_owned_text_probe64(Swiss *, Type, uint64_t, uint64_t);
NativeTableResult rt_get_native_owned_text_table(State *, const PackedList *, uint64_t, uint64_t, NativeProbe);
uint64_t rt_equal_native_owned_text_table(const PackedList *, const PackedList *, Type, Type, unsigned, NativeProbe);
void rt_drop_native_owned_text_table(PackedList *, Type);
void rt_move_native_owned_text_table(PackedList *, PackedList *, Type);
int rt_new_native_owned_text_table(State *, PackedList *, unsigned char **, uint64_t, Type, unsigned);
int rt_put_native_owned_text_table(State *, PackedList *, unsigned char **, uint64_t, Type, NativeProbe);
NativeTableResult rt_remove_native_owned_text_table(State *, PackedList *, uint64_t, uint64_t, NativeProbe);
int rt_clone_native_owned_text_table(State *, PackedList *, const PackedList *, Type);
#endif
