#ifndef QS_TABLE_RESULT_MODE_H
#define QS_TABLE_RESULT_MODE_H

#include <stdbool.h>

/* Compiler-only ABI selection. Frame/heap pointers never carry this mode. */
enum { TABLE_RESULT_NONE, TABLE_RESULT_SCALAR, TABLE_RESULT_STATIC_TEXT,
       TABLE_RESULT_OWNED_TEXT, TABLE_RESULT_PENDING };

static inline unsigned table_result_mode_join(unsigned previous, unsigned next) {
    if (next != TABLE_RESULT_STATIC_TEXT && next != TABLE_RESULT_OWNED_TEXT)
        return TABLE_RESULT_PENDING;
    return previous == TABLE_RESULT_NONE || previous == next ? next : TABLE_RESULT_PENDING;
}

static inline bool table_result_mode_accepts(unsigned mode, bool text, bool owns_text) {
    if (!text) return mode == TABLE_RESULT_SCALAR && !owns_text;
    return owns_text ? mode == TABLE_RESULT_OWNED_TEXT : mode == TABLE_RESULT_STATIC_TEXT;
}

#endif
