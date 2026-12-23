#ifndef QS_NATIVE_TEXT_ITEM_TABLE_API_H
#define QS_NATIVE_TEXT_ITEM_TABLE_API_H
#include "native_swiss.h"
int rt_put_static_item_table(State *, PackedList *, uint64_t, uint64_t, Type, NativeProbe);
NativeTableResult rt_get_static_item_table(State *, const PackedList *, uint64_t, uint64_t, NativeProbe);
NativeTableResult rt_remove_static_item_table(State *, PackedList *, uint64_t, uint64_t, NativeProbe);
NativeTableResult rt_read_static_item_table(State *, const PackedList *, uint64_t, uint64_t);
int rt_replace_static_item_table(State *, PackedList *, uint64_t, uint64_t, Type);
int rt_collect_static_text_items(State *, PackedList *, const PackedList *, Type, unsigned);
int rt_clone_static_item_table(State *, PackedList *, const PackedList *, Type);
int rt_update_static_item_table(State *, PackedList *, const PackedList *, Type, NativeProbe);
uint64_t rt_equal_static_item_table(const PackedList *, const PackedList *, Type, Type, unsigned, NativeProbe);
#endif
