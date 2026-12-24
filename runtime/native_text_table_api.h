#ifndef QS_NATIVE_TEXT_TABLE_API_H
#define QS_NATIVE_TEXT_TABLE_API_H
#include "native_swiss.h"
uint64_t native_text_table_hash(Swiss *, Type, uint64_t);
TableHit rt_native_text_probe8(Swiss *, Type, uint64_t, uint64_t);
TableHit rt_native_text_probe16(Swiss *, Type, uint64_t, uint64_t);
TableHit rt_native_text_probe32(Swiss *, Type, uint64_t, uint64_t);
TableHit rt_native_text_probe64(Swiss *, Type, uint64_t, uint64_t);
int rt_put_static_text_table(State *, PackedList *, uint64_t, uint64_t, Type, NativeProbe);
NativeTableResult rt_get_static_text_table(State *, const PackedList *, uint64_t, uint64_t, NativeProbe);
NativeTableResult rt_remove_static_text_table(State *, PackedList *, uint64_t, uint64_t, NativeProbe);
NativeTableResult rt_read_static_text_table(State *, const PackedList *, uint64_t, uint64_t);
int rt_collect_static_text_keys(State *, PackedList *, const PackedList *, Type, unsigned);
int rt_clone_static_text_table(State *, PackedList *, const PackedList *, Type);
int rt_update_static_text_table(State *, PackedList *, const PackedList *, Type, NativeProbe);
int rt_combine_static_text_table(State *, PackedList *, const PackedList *, const PackedList *, uint64_t, NativeProbe);
uint64_t rt_equal_static_text_table(const PackedList *, const PackedList *, Type, Type, unsigned, NativeProbe);
#endif
