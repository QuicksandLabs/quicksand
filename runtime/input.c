#include "runtime.h"
#include "decimal_integer.h"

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

static Reason append_line(State *s, unsigned char **line, bool carriage, const unsigned char *p,
                          size_t n, unsigned max) {
    if (!n && !carriage) return R_OK;
    size_t start = whole_text_length(*line);
    size_t needed = start + carriage + n;
    if (needed > max) return E_LONG;
    if (!reserve_unique_whole_text(s, line, needed, max)) return E_MEMORY;
    unsigned char *out = whole_text_chars(*line);
    if (carriage) out[start++] = '\r';
    move_bytes(out + start, p, n);
    __builtin_memcpy(*line, &needed, TEXT_PREFIX);
    out[needed] = 0;
    return R_OK;
}

static Reason read_whole_line(State *s, unsigned char **result, unsigned max) {
    if (s->request) return s->request->revoked ? E_REVOKED : E_DENIED;
    State *input = s;
#ifdef QS_THREADS
    input = heap_root(s);
    stream_lock(&input->input_lock);
#endif
    unsigned char *line = NULL;
    Reason problem;
    bool carriage = false;
    for (;;) {
        if (input->begin == input->end) {
            problem = refill_input(input->input, &input->begin, &input->end);
            if (problem == E_READ) {
                input->discard_input |= carriage || whole_text_length(line) != 0;
                break;
            }
            if (problem == R_ABSENT) {
                input->discard_input = false;
                if (carriage || whole_text_length(line)) problem = append_line(s, &line, carriage, NULL, 0, max);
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
    if (problem != R_OK) release_unique_whole_text(line);
    else *result = line;
    return problem;
}

int rt_input_whole(State *s, unsigned char **dst, unsigned max) {
    unsigned char *line = NULL;
    Reason problem = read_whole_line(s, &line, max);
    if (problem != R_OK) return failure(s, problem);
    if (line) whole_text_owner(line)->references = 1;
    release_whole_text(*dst);
    *dst = line;
    return OK;
}

int rt_unique_input_whole(State *s, unsigned char **dst, unsigned max) {
    unsigned char *line = NULL;
    Reason problem = read_whole_line(s, &line, max);
    if (problem != R_OK) return failure(s, problem);
    release_unique_whole_text(*dst);
    *dst = line;
    return OK;
}

int rt_input(State *s, Value *dst, Value *unused, Value *other, unsigned max) {
    (void)unused;
    (void)other;
    unsigned char *line = NULL;
    Reason problem = read_whole_line(s, &line, max);
    if (problem != R_OK) return failure(s, problem);
    if (line) whole_text_owner(line)->references = 1;
    Value value = line ? (Value){.bits = (uintptr_t)whole_text_chars(line), .owner = whole_text_owner(line),
                                .length = (int64_t)whole_text_length(line), .stride = 1} : bytes("", 0);
    replace(dst, value);
    return OK;
}

ScalarNumber rt_parse_int(State *s, const unsigned char *text, int64_t length, int64_t stride, Type type) {
    ScalarNumber result = {0};
    if (!parse_decimal_integer(text, length, stride, type, &result.bits)) {
        result.reason = E_INTEGER;
        failure(s, result.reason);
    }
    return result;
}

ScalarNumber rt_parse_whole_int(State *s, unsigned char *header, Type type) {
    return rt_parse_int(s, whole_text_chars(header), (int64_t)whole_text_length(header), 1, type);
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

ScalarNumber rt_input_int(State *s, unsigned info) {
    ScalarNumber result = {0};
    if (s->request) {
        result.reason = s->request->revoked ? E_REVOKED : E_DENIED;
        failure(s, result.reason);
        return result;
    }
    State *input = s;
#ifdef QS_THREADS
    input = heap_root(s);
    stream_lock(&input->input_lock);
#endif
    result.reason = read_integer(input->input, &input->begin, &input->end, &input->discard_input,
                                 info & 255, info >> 8, &result.bits);
#ifdef QS_THREADS
    stream_unlock(&input->input_lock);
#endif
    if (result.reason != R_OK) failure(s, result.reason);
    return result;
}
