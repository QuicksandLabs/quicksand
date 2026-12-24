#ifndef QS_NATIVE_OWNED_TEXT_ITEM_TABLE_API_H
#define QS_NATIVE_OWNED_TEXT_ITEM_TABLE_API_H
#include "native_text_item_table_api.h"
void rt_drop_native_owned_item_table(PackedList *, Type);
void rt_move_native_owned_item_table(PackedList *, PackedList *, Type);
int rt_put_native_owned_item_table(State *, PackedList *, uint64_t, unsigned char **, Type, NativeProbe);
int rt_replace_native_owned_item_table(State *, PackedList *, unsigned char **, uint64_t, Type);
int rt_remove_native_owned_item_table(State *, PackedList *, uint64_t, uint64_t, NativeProbe, unsigned char **);
int rt_clone_native_owned_item_table(State *, PackedList *, const PackedList *, Type);
#endif
