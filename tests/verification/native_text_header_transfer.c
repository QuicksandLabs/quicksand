#include "text_header_transfer.h"
#include <assert.h>
#include <stdbool.h>

extern unsigned nondet_unsigned(void);

int main(void) {
    unsigned char source_header, existing_header;
    unsigned char *source = nondet_unsigned() & 1 ? &source_header : NULL;
    unsigned char *before = source;
    unsigned char *stored = &existing_header;
    unsigned char *released = NULL;
    bool duplicate = nondet_unsigned() & 1;
    bool capacity_ok = nondet_unsigned() & 1;
    if (duplicate) {
        released = take_text_header(&source);
        assert(source == NULL && stored == &existing_header && released == before);
    } else if (capacity_ok) {
        stored = take_text_header(&source);
        assert(source == NULL && stored == before && released == NULL);
    } else {
        assert(source == before && stored == &existing_header && released == NULL);
    }
    if (before) assert((source == before) + (stored == before) + (released == before) == 1);

    // Replacing the item and popping it into a previous result are
    // the same checked move between two distinct ownership locations.
    source = nondet_unsigned() & 1 ? &source_header : NULL;
    before = source;
    stored = nondet_unsigned() & 1 ? &existing_header : NULL;
    unsigned char *old = stored;
    released = NULL;
    if (capacity_ok) {
        released = exchange_text_header(&stored, &source);
        assert(source == NULL && stored == before && released == old);
    } else {
        assert(source == before && stored == old && released == NULL);
    }
    if (before) assert((source == before) + (stored == before) + (released == before) == 1);
    if (old) assert((source == old) + (stored == old) + (released == old) == 1);
}
