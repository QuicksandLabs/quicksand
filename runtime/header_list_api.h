#ifndef QS_HEADER_LIST_API_H
#define QS_HEADER_LIST_API_H

#include "runtime.h"

int rt_new_header_list(State *s, PackedList *dst, unsigned capacity);
int rt_clone_header_list(State *s, PackedList *dst, const PackedList *src, unsigned width);
int rt_snapshot_static_headers(State *, PackedList *, const PackedList *, const int64_t *, unsigned);
int rt_snapshot_owned_headers(State *, PackedList *, const PackedList *, const int64_t *, unsigned, unsigned);
int rt_push_header_list(State *s, PackedList *dst, unsigned char **source);
int rt_new_static_header_list(State *s, PackedList *dst, unsigned capacity);
int rt_push_static_header_list(State *s, PackedList *dst, unsigned char *source);
int rt_set_header_list(State *, PackedList *, unsigned char **, uint64_t, unsigned);
int rt_insert_header_list(State *, PackedList *, unsigned char **, uint64_t, unsigned);
int rt_insert_static_header_list(State *, PackedList *, unsigned char *, uint64_t, unsigned);
int rt_remove_header_list(State *, PackedList *, unsigned char **, uint64_t, unsigned);
int rt_remove_static_header_list(State *, PackedList *, unsigned char **, uint64_t, unsigned);
int rt_pop_header_list(State *, PackedList *, unsigned char **);
int rt_pop_static_header_list(State *, PackedList *, unsigned char **);
int rt_sort_header_list(State *, PackedList *);
int rt_sort_header_list16(State *, PackedList *);
ScalarNumber rt_find_header_list_span(State *, const PackedList *, const unsigned char *, size_t);
ScalarNumber rt_find_header_list_span16(State *, const PackedList *, const unsigned char *, size_t);
uint64_t rt_count_header_list_span(State *, const PackedList *, const unsigned char *, size_t);
uint64_t rt_count_header_list_span16(State *, const PackedList *, const unsigned char *, size_t);
uint64_t rt_contains_header_list_span(State *, const PackedList *, const unsigned char *, size_t, unsigned);
uint64_t rt_contains_header_list_span16(State *, const PackedList *, const unsigned char *, size_t, unsigned);
int rt_format_unique_header_list(State *,unsigned char **,const PackedList *);
int rt_format_unique_header_list16(State *,unsigned char **,const PackedList *);
int rt_print_header_list(State *s, const PackedList *list);
int rt_print_header_list16(State *s, const PackedList *list);
void rt_drop_header_list(PackedList *list);
void rt_move_header_list(PackedList *dst, PackedList *src);
void rt_release_header_list_frame(const void *slots, size_t count);
int rt_join_header_list(State *s, unsigned char **dst, const PackedList *list, const unsigned char *separator, size_t length);
int rt_join_header_list16(State *s, unsigned char **dst, const PackedList *list, const unsigned char *separator, size_t length);
int rt_join_unique_header_list(State *s, unsigned char **dst, const PackedList *list, const unsigned char *separator, size_t length);
int rt_join_unique_header_list16(State *s, unsigned char **dst, const PackedList *list, const unsigned char *separator, size_t length);

#endif
