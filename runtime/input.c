#include "runtime.h"

static Reason refill(State *s) {
    if (!s->input) return E_READ;
    long n;
    do n = linux_call(0, 0, (long)(uintptr_t)s->input, INPUT_BYTES, 0, 0, 0);
    while (n == -4);
    if (n < 0) return E_READ;
    s->begin = 0;
    s->end = (unsigned)n;
    return n ? R_OK : R_ABSENT;
}

static Reason append_line(State *s, Value *line, bool carriage, const unsigned char *p, size_t n, unsigned max) {
    if (!n && !carriage) return R_OK;
    size_t start = (size_t)line->length;
    size_t needed = start + carriage + n;
    if (needed > max) return E_LONG;
    if (!reserve_text(s, line, needed, max)) return E_MEMORY;
    if (carriage) data(*line)[start++] = '\r';
    move_bytes(data(*line) + start, p, n);
    line->length = (int64_t)needed;
    return R_OK;
}

int rt_input(State *s, Value *dst, Value *unused, Value *other, unsigned max) {
    (void)unused;
    (void)other;
    if (s->request) return failure(s, s->request->revoked ? E_REVOKED : E_DENIED);
    State *input = s;
#ifdef QS_THREADS
    input = heap_root(s);
    stream_lock(&input->input_lock);
#endif
    Value line = bytes("", 0);
    Reason problem;
    bool carriage = false;
    for (;;) {
        if (input->begin == input->end) {
            problem = refill(input);
            if (problem == E_READ) {
                input->discard_input |= carriage || line.length != 0;
                break;
            }
            if (problem == R_ABSENT) {
                input->discard_input = false;
                if (carriage || line.length) problem = append_line(s, &line, carriage, NULL, 0, max);
                break;
            }
        }
        const unsigned char *p = input->input + input->begin;
        size_t available = input->end - input->begin;
        size_t span = find_byte_baseline(p, available, '\n');
        bool complete = span < available;
        input->begin += (unsigned)span + complete;
        if (input->discard_input) {
            input->discard_input = !complete;
            continue;
        }
        bool trailing = span && p[span - 1] == '\r';
        problem = append_line(s, &line, carriage && span, p, span - trailing, max);
        if (problem != R_OK) {
            input->discard_input = !complete;
            break;
        }
        if (complete) break;
        carriage = trailing;
    }
#ifdef QS_THREADS
    stream_unlock(&input->input_lock);
#endif
    if (problem != R_OK) {
        release(line);
        return failure(s, problem);
    }
    if (line.owner) terminate_text(line);
    replace(dst, line);
    return OK;
}

int rt_parse_int(State *s, Value *dst, Value *text, Value *unused, unsigned type) {
    (void)unused;
    if (!text->length) return failure(s, E_INTEGER);
    unsigned char first = unit(*text, 0);
    bool minus = first == '-';
    int64_t i = minus || first == '+';
    if (i == text->length || (minus && unsigned_type(type))) return failure(s, E_INTEGER);
    uint64_t max = minus ? negative_limit(type) : maximum(type);
    uint64_t result = 0;
    for (; i < text->length; ++i) {
        unsigned digit = (unsigned)unit(*text, i) - '0';
        if (digit > 9 || result > (max - digit) / 10) return failure(s, E_INTEGER);
        result = result * 10 + digit;
    }
    replace(dst, number(minus ? -result : result));
    return OK;
}
