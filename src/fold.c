#include "check.h"
#include "search.h"

Ref constant_absent(Check *s, Token *t, Type type) {
    if (s->comptime_budget) constant_failure(s, t, R_ABSENT);
    int dst = slots(s, t, 1);
    fallible(s, emit(s, t, FAIL, dst, 0, 0, NONE), NONE);
    return reference(dst, type);
}

void constant_work(Check *s, Token *t, size_t bytes) {
    Instance *i = s->usage;
    if (bytes > (256u << 20) - i->fold_work) error(t, "constant evaluation byte budget exhausted");
    i->fold_work += bytes;
}

static size_t scan_byte(const unsigned char *start, size_t n, unsigned char byte) {
    const unsigned char *at = memchr(start, byte, n);
    return at ? (size_t)(at - start) : n;
}

Ref constant_search(Check *s, Token *t, Ref haystack, Ref needle, Opcode op) {
    Type type = (op == SUBSTRING ? BOOL : I32) | ((haystack.type | needle.type) & TAINT);
    size_t n = haystack.text->imm, m = needle.text->imm;
    if (!m) {
        size_t result = op == COUNT ? n + 1 : op == SUBSTRING && !is(t, "not");
        return constant(s, t, type, result);
    }
    int64_t width = (int64_t)text_width(haystack.type);
    constant_work(s, t, (n + m) * (size_t)width);
    TextSpan input = {(const unsigned char *)haystack.text->text, (int64_t)n, width};
    TextSpan query = {(const unsigned char *)needle.text->text, (int64_t)m, width};
    Pattern pattern = prepare_pattern(query, scan_byte, width == 2);
    int64_t start = 0;
    size_t count = 0;
    while ((start = find_span(&pattern, input, start, pattern.wide)) >= 0) {
        ++count;
        if (op == FIND) return constant(s, t, type, start);
        if (op == SUBSTRING) break;
        start += (int64_t)m;
    }
    if (op == FIND) return constant_absent(s, t, type);
    if (op == SUBSTRING) count = (count != 0) != is(t, "not");
    return constant(s, t, type, count);
}
