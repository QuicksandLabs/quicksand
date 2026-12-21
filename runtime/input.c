#include "runtime.h"
#include "decimal_integer.h"
#include "scalar_input.h"

static Reason refill_input(unsigned char *data, unsigned *begin, unsigned *end) {
    if (!data) return E_READ;
    long n;
    do n = linux_call(0, 0, (long)(uintptr_t)data, INPUT_BYTES, 0, 0, 0);
    while (n == -4);
    if (n < 0) return E_READ;
    *begin = 0;
    *end = (unsigned)n;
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
            problem = refill_input(input->input, &input->begin, &input->end);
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
    uint64_t bits;
    if (!parse_decimal_integer(data(*text), text->length, text->stride, type, &bits))
        return failure(s, E_INTEGER);
    replace(dst, number(bits));
    return OK;
}

typedef struct {
    uint64_t value, limit;
    unsigned length;
    bool negative, digits, invalid;
} InputInteger;

static void integer_byte(InputInteger *n, Type type, unsigned byte) {
    bool first = n->length++ == 0;
    if (first && (byte == '+' || byte == '-')) {
        n->negative = byte == '-';
        n->invalid = n->negative && unsigned_type(type);
        if (n->negative) n->limit = negative_limit(type);
    } else if (!n->invalid) {
        if (decimal_digit(&n->value, n->limit, byte)) n->digits = true;
        else n->invalid = true;
    }
}

static Reason read_integer(unsigned char *data, unsigned *begin, unsigned *end, bool *discard,
                           Type type, unsigned max, uint64_t *bits) {
    InputInteger n = {.limit = maximum(type)};
    bool carriage = false;
    for (;;) {
        if (*begin == *end) {
            Reason problem = refill_input(data, begin, end);
            if (problem == E_READ) {
                *discard |= carriage || n.length != 0;
                return problem;
            }
            if (problem == R_ABSENT) {
                *discard = false;
                if (carriage && n.length == max) return E_LONG;
                if (carriage) integer_byte(&n, type, '\r');
                if (!n.length) return R_ABSENT;
                break;
            }
        }
        unsigned byte = data[(*begin)++];
        if (*discard) {
            *discard = byte != '\n';
            continue;
        }
        if (byte == '\n') break;
        if (carriage && n.length < max) {
            integer_byte(&n, type, '\r');
            carriage = false;
        }
        if (carriage || (byte != '\r' && n.length == max)) {
            *discard = true;
            return E_LONG;
        }
        carriage = byte == '\r';
        if (!carriage) integer_byte(&n, type, byte);
    }
    if (n.invalid || !n.digits) return E_INTEGER;
    *bits = n.negative ? -n.value : n.value;
    return R_OK;
}

ScalarNumber rt_scalar_read_integer(ScalarInput *input, Type type, unsigned max) {
    ScalarNumber number = {0};
    number.reason = read_integer(input->data, &input->begin, &input->end, &input->discard,
                                 type, max, &number.bits);
    return number;
}

int rt_input_int(State *s, Value *dst, Value *unused, Value *other, unsigned info) {
    (void)unused;
    (void)other;
    if (s->request) return failure(s, s->request->revoked ? E_REVOKED : E_DENIED);
    State *input = s;
#ifdef QS_THREADS
    input = heap_root(s);
    stream_lock(&input->input_lock);
#endif
    uint64_t bits;
    Reason problem = read_integer(input->input, &input->begin, &input->end, &input->discard_input,
                                  info & 255, info >> 8, &bits);
#ifdef QS_THREADS
    stream_unlock(&input->input_lock);
#endif
    if (problem != R_OK) return failure(s, problem);
    replace(dst, number(bits));
    return OK;
}
