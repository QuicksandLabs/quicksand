#include "table_result_mode.h"
#include <assert.h>

int main(void) {
    for (unsigned a = TABLE_RESULT_STATIC_TEXT; a <= TABLE_RESULT_OWNED_TEXT; ++a) {
        for (unsigned b = TABLE_RESULT_STATIC_TEXT; b <= TABLE_RESULT_OWNED_TEXT; ++b) {
            for (unsigned c = TABLE_RESULT_STATIC_TEXT; c <= TABLE_RESULT_OWNED_TEXT; ++c) {
                unsigned mode = table_result_mode_join(TABLE_RESULT_NONE, a);
                mode = table_result_mode_join(mode, b);
                mode = table_result_mode_join(mode, c);
                if (a == b && b == c) assert(mode == a);
                else assert(mode == TABLE_RESULT_PENDING);
                if (table_result_mode_accepts(mode, true, false))
                    assert(a == TABLE_RESULT_STATIC_TEXT && b == a && c == a);
                if (table_result_mode_accepts(mode, true, true))
                    assert(a == TABLE_RESULT_OWNED_TEXT && b == a && c == a);
            }
        }
    }
    for (unsigned mode = TABLE_RESULT_NONE; mode <= TABLE_RESULT_PENDING; ++mode) {
        assert(table_result_mode_accepts(mode, false, false) == (mode == TABLE_RESULT_SCALAR));
        assert(!table_result_mode_accepts(mode, false, true));
        assert(table_result_mode_accepts(mode, true, false) == (mode == TABLE_RESULT_STATIC_TEXT));
        assert(table_result_mode_accepts(mode, true, true) == (mode == TABLE_RESULT_OWNED_TEXT));
        assert(table_result_mode_join(mode, TABLE_RESULT_PENDING) == TABLE_RESULT_PENDING);
    }
}
