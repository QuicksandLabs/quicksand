#include "runtime.h"
#include "unicode.h"

enum { DISPLAY_BYTES = 64 * 1024 - 17, DISPLAY_ITEMS = 100 };

typedef struct {
    unsigned bytes, items;
    size_t used;
    unsigned char buffer[768];
} Display;

static bool flush_display(Display *out) {
    if (out->used && !write_all(1, bytes(out->buffer, (int64_t)out->used))) return false;
    out->used = 0;
    return true;
}

static bool put(Display *out, const void *text, size_t length) {
    if (length > DISPLAY_BYTES - out->bytes) {
        out->bytes = DISPLAY_BYTES + 1;
        return false;
    }
    if (out->used + length > sizeof(out->buffer) && !flush_display(out)) return false;
    move_bytes(out->buffer + out->used, text, length);
    out->used += length;
    out->bytes += (unsigned)length;
    return true;
}

static bool escaped(Display *out, uint32_t value) {
    switch (value) {
        case '<': return put(out, "&lt;", 4);
        case '>': return put(out, "&gt;", 4);
        case '&': return put(out, "&amp;", 5);
        case '"': return put(out, "&quot;", 6);
        case '\'': return put(out, "&#39;", 5);
        case '\n': return put(out, "\\n", 2);
        case '\t': return put(out, "\\t", 2);
        case '\r': return put(out, "\\r", 2);
        default: break;
    }
    if (value < 32 || (value >= 127 && value <= 159) || value == 0x61c ||
        (value >= 0x200b && value <= 0x200f) || (value >= 0x2028 && value <= 0x202e) ||
        (value >= 0x2066 && value <= 0x2069)) {
        static const char hex[] = "0123456789abcdef";
        unsigned char seq[] = {'\\', 'u', hex[(value >> 12) & 15], hex[(value >> 8) & 15],
                               hex[(value >> 4) & 15], hex[value & 15]};
        return put(out, seq, sizeof(seq));
    }
    unsigned char text[4];
    size_t length = encode_utf8(text, value);
    return put(out, text, length);
}

static bool display_text(Display *out, Value v, bool wide) {
    size_t width = wide ? 2 : 1;
    for (int64_t j = 0; j < v.length;) {
        size_t left = (size_t)(v.length - j);
        const unsigned char *p = data(v) + j * v.stride;
        unsigned char buffer[4];
        if (v.stride != (int64_t)width) {
            if (left > sizeof(buffer) / width) left = sizeof(buffer) / width;
            for (size_t i = 0; i < left; ++i)
                move_bytes(buffer + i * width, p + (int64_t)i * v.stride, width);
            p = buffer;
        }
        uint32_t u;
        size_t n = wide ? decode_utf16(p, left, &u) : decode_utf8(p, left, &u);
        if (!escaped(out, n ? u : 0xfffd)) return false;
        j += n ? (int64_t)n : 1;
    }
    return true;
}

static bool display_value(Display *out, Value v, Type t) {
    t = unqualified(t);
    if (string(t)) return display_text(out, v, wide_string(t));
    if (t == BOOL) return v.bits ? put(out, "true", 4) : put(out, "false", 5);
    if (t & LIST) {
        if (!put(out, "[", 1)) return false;
        Type item_type = element(t);
        for (int64_t i = 0; i < v.length; ++i) {
            if (out->items == DISPLAY_ITEMS) {
                out->bytes = DISPLAY_BYTES + 1;
                return false;
            }
            ++out->items;
            if (i && !put(out, ", ", 2)) return false;
            if (!display_value(out, list_value(v, i, item_type), item_type)) return false;
        }
        return put(out, "]", 1);
    }
    char text[48];
    size_t length;
    if (floating(t)) length = real_text(text, real_bits(v.bits), t == F32);
    else {
        bool sign = negative(t, v.bits);
        length = decimal(text, sign ? -v.bits : v.bits, sign);
    }
    return put(out, text, length);
}

int rt_display(State *s, Value *dst, Value *value, Value *prior, Type type) {
    if (type == VOID) return write_all(1, literal("\n")) ? OK : failure(s, E_WRITE);
    Display out;
    out.bytes = (unsigned)prior->bits;
    out.items = (unsigned)(prior->bits >> 32);
    out.used = 0;
    if (out.bytes > DISPLAY_BYTES) return OK;
    bool complete = display_value(&out, *value, type);
    if ((!complete && out.bytes <= DISPLAY_BYTES) || !flush_display(&out)) return failure(s, E_WRITE);
    if (!complete && !write_all(1, literal(" … [truncated]"))) return failure(s, E_WRITE);
    dst->bits = out.bytes | ((uint64_t)out.items << 32);
    return OK;
}
