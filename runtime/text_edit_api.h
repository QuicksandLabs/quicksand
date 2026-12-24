#ifndef QS_TEXT_EDIT_API_H
#define QS_TEXT_EDIT_API_H

#include "runtime.h"

int rt_set_whole_text(State *, unsigned char **, uint64_t, uint64_t, unsigned);
int rt_set_whole_ascii(State *, unsigned char **, uint64_t, uint64_t, unsigned);
int rt_set_whole_utf8(State *, unsigned char **, uint64_t, uint64_t, unsigned);
int rt_set_whole_text16(State *, unsigned char **, uint64_t, uint64_t, unsigned);
int rt_set_unique_whole_text(State *, unsigned char *, uint64_t, uint64_t, unsigned);
int rt_set_unique_whole_ascii(State *, unsigned char *, uint64_t, uint64_t, unsigned);
int rt_set_unique_whole_utf8(State *, unsigned char *, uint64_t, uint64_t, unsigned);
int rt_set_unique_whole_text16(State *, unsigned char *, uint64_t, uint64_t, unsigned);

#endif
