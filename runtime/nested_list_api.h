#ifndef QS_NESTED_LIST_API_H
#define QS_NESTED_LIST_API_H

#include "runtime.h"

int rt_new_nested_list(State *, PackedList *, unsigned);
int rt_push_nested_list(State *, PackedList *, PackedList *);
int rt_clone_nested_list(State *, PackedList *, const PackedList *, Type);
int rt_clone_nested_span(State *, PackedList *, const BorrowedSpan *, Type);
int rt_snapshot_nested_list(State *, PackedList *, const PackedList *, const int64_t *, unsigned);
int rt_snapshot_nested_span(State *, PackedList *, const BorrowedSpan *, const int64_t *, unsigned);
int rt_borrow_nested_list(State *, BorrowedSpan *, const PackedList *, const int64_t *, unsigned);
int rt_borrow_nested_span(State *, BorrowedSpan *, const BorrowedSpan *, const int64_t *, unsigned);
int rt_set_nested_scalar(State *, PackedList *, const uint64_t *, uint64_t);
int rt_stream_nested_scalar(State *, PackedList *, const uint64_t *, uint64_t);
int rt_push_nested_scalar(State *, PackedList *, const uint64_t *, uint64_t);
int rt_extend_nested_scalar_self(State *, PackedList *, uint64_t, uint64_t);
int rt_extend_nested_scalar_span(State *, PackedList *, const unsigned char *, size_t, uint64_t, uint64_t);
int rt_set_nested_list(State *, PackedList *, PackedList *, uint64_t, unsigned);
int rt_insert_nested_list(State *, PackedList *, PackedList *, uint64_t, unsigned);
int rt_pop_nested_list(State *, PackedList *, PackedList *);
int rt_remove_nested_list(State *, PackedList *, PackedList *, uint64_t, unsigned);
int rt_reverse_nested_list(State *, PackedList *);
void rt_drop_nested_list(PackedList *);
void rt_move_nested_list(PackedList *, PackedList *);
void rt_release_nested_list_frame(const void *, size_t);

#endif
