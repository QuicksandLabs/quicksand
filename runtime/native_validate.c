#include "runtime.h"

/* All language byte strings and views are contiguous. Validation checks
   only their typed span; the compiler publishes the result on success. */
static int validate_span(State *s, const unsigned char *data, size_t length, Type type, AsciiSpan span) {
    for (size_t at = 0; at < length;) {
        if (data[at] < 128) {
            at += span(data + at, length - at);
            if (at == length) break;
        }
        size_t width = scalar_width(data + at, length - at);
        if (!width || (unqualified(type) == ASCII && width > 1)) return failure(s, E_ENCODING);
        at += width;
    }
    return OK;
}

int rt_validate_span(State *s, const unsigned char *data, size_t length, Type type) {
    return validate_span(s, data, length, type, ascii_span);
}

int rt_validate_span_target(State *s, const unsigned char *data, size_t length, Type type) {
    return validate_span(s, data, length, type, ascii_span_target);
}

int rt_validate_span_auto(State *s, const unsigned char *data, size_t length, Type type) {
    return validate_span(s, data, length, type, select_ascii(s));
}
