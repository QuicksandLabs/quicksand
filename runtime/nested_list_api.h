#ifndef QS_NESTED_LIST_API_H
#define QS_NESTED_LIST_API_H

#include "runtime.h"

int rt_new_nested_list(State *, PackedList *, unsigned);
int rt_push_nested_list(State *, PackedList *, PackedList *);
void rt_drop_nested_list(PackedList *);
void rt_move_nested_list(PackedList *, PackedList *);
void rt_release_nested_list_frame(const void *, size_t);

#endif
