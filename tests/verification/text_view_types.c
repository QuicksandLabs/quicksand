#include "types.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);

int main(void) {
    static const Type encodings[] = {ASCII, UTF8, STR, UTF16};
    unsigned choice = nondet_unsigned() & 3;
    Type whole = encodings[choice] | (nondet_unsigned() & TAINT);
    Type view = immutable_text_type(whole);
    assert(text_view_type(view));
    assert(whole_text_type(view) == whole);
    assert(immutable_text_type(view) == view);
    assert(text_width(view) == text_width(whole));
    assert(element(view) == element(whole));
    assert(physical_text_leaf(view) == whole);
    Type layer = nondet_unsigned() & LIST_LEVELS;
    Type list = LIST | layer | view;
    assert(physical_text_leaf(list) == (LIST | layer | whole));
    assert(physical_text_leaf(physical_text_leaf(list)) == physical_text_leaf(list));
    return 0;
}
