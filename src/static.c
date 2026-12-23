#include "native_output.h"
#include "decimal_integer.h"
#include "heap_layout.h"
#include "numeric.h"
#include "number_text.h"
#include "unicode.h"

typedef struct {
    enum { UNSET_VALUE, NUMBER_VALUE, TEXT_VALUE, WIDE_VALUE } kind;
    const unsigned char *text;
    uint64_t value;
} StaticValue;

static bool known_text(StaticValue a, StaticValue b, Type type) {
    return (byte_string(type) && a.kind == TEXT_VALUE && b.kind == TEXT_VALUE) ||
           (wide_string(type) && a.kind == WIDE_VALUE && b.kind == WIDE_VALUE);
}

static bool compare_text(StaticValue a, StaticValue b, Type type, size_t *budget, int *order) {
    size_t common = a.value < b.value ? a.value : b.value;
    size_t width = text_width(type);
    if (common > *budget / width) return false;
    *budget -= common * width;
    *order = (a.value > b.value) - (a.value < b.value);
    for (size_t i = 0; i < common; ++i) {
        unsigned x = width == 1 ? a.text[i] : read_unit16(a.text + i * width);
        unsigned y = width == 1 ? b.text[i] : read_unit16(b.text + i * width);
        if (x != y) {
            *order = x < y ? -1 : 1;
            break;
        }
    }
    return true;
}

static bool evaluate(Instruction *op, StaticValue *slots, size_t *budget) {
    StaticValue a = slots[op->a], b = slots[op->b];
    Type type = instruction_type(op->imm);
    Operator operation = (Operator)(op->imm >> 8);
    uint64_t bits;
    switch (op->op) {
    case LENGTH:
        if (a.kind != TEXT_VALUE && a.kind != WIDE_VALUE) return false;
        bits = a.value;
        break;
    case PARSE_INT:
        if (op->b || a.kind != TEXT_VALUE || a.value > *budget ||
            !parse_decimal_integer(a.text, a.value, 1, type, &bits)) return false;
        *budget -= a.value;
        break;
    case MATH:
        if (a.kind != NUMBER_VALUE || (b.kind != NUMBER_VALUE && (operation < NEG || operation > POS)))
            return false;
        if (calculate(type, operation, a.value, b.value, &bits) != VALID) return false;
        break;
    case CONVERT:
        if (a.kind != NUMBER_VALUE || convert_bits(type, (Type)(op->imm >> 8), a.value, &bits) != VALID)
            return false;
        break;
    case COMPARE: {
        if (operation < EQ || operation > GE) return false;
        int order;
        if (known_text(a, b, type)) {
            if (!compare_text(a, b, type, budget, &order)) return false;
        } else {
            if (a.kind != NUMBER_VALUE || b.kind != NUMBER_VALUE) return false;
            order = compare_numbers(type, a.value, b.value);
        }
        bits = relation(operation, order);
        break;
    }
    case STRING_OP: {
        Type text_type = op->imm >> 8;
        if ((type != STARTS && type != ENDS) || !known_text(a, b, text_type)) return false;
        bits = false;
        if (b.value > a.value) break;
        if (type == ENDS && b.value) a.text += (a.value - b.value) * text_width(text_type);
        a.value = b.value;
        int order;
        if (!compare_text(a, b, text_type, budget, &order)) return false;
        bits = order == 0;
        break;
    }
    default: return false;
    }
    slots[op->dst] = (StaticValue){NUMBER_VALUE, NULL, bits};
    return true;
}

static bool render_constant(Buffer *b, StaticValue item, Type type, size_t *budget) {
    if (wide_string(type) && item.kind == WIDE_VALUE) {
        if (item.value > *budget / 3) return false;
        size_t before = b->size;
        for (size_t j = 0; j < item.value;) {
            uint32_t scalar;
            size_t n = decode_utf16(item.text + j * 2, item.value - j, &scalar);
            if (!n) return false;
            unsigned char bytes[4];
            append(b, bytes, encode_utf8(bytes, scalar));
            j += n;
        }
        *budget -= b->size - before;
        return true;
    }
    if (byte_string(type) && item.kind == TEXT_VALUE) {
        if (item.value > *budget) return false;
        append(b, item.text, item.value);
        *budget -= item.value;
        return true;
    }
    if (item.kind != NUMBER_VALUE || *budget < 48) return false;
    if (unqualified(type) == BOOL) {
        *budget -= item.value ? 4 : 5;
        append(b, item.value ? "true" : "false", item.value ? 4 : 5);
        return true;
    }
    char digits[48];
    size_t n;
    if (floating(type)) n = real_text(digits, real_bits(item.value), unqualified(type) == F32);
    else if (integer(type)) {
        bool sign = negative(type, item.value);
        n = decimal(digits, sign ? -item.value : item.value, sign);
    } else return false;
    *budget -= n;
    append(b, digits, n);
    return true;
}

static bool interpolate(Instruction *op, StaticValue *slots, size_t *budget) {
    unsigned blocks = (unsigned)(op->imm >> 16);
    if (!blocks) return false;
    size_t capacity = (size_t)blocks * 16 - TEXT_PREFIX - 1;
    Buffer text = {0};
    for (unsigned j = 0; j < (op->imm & TEXT_PARTS); ++j) {
        Type type = (unsigned char)op->text[j];
        if (!render_constant(&text, slots[op->a + j], type, budget) || text.size > capacity) return false;
    }
    slots[op->dst] = (StaticValue){TEXT_VALUE, text.data, text.size};
    return true;
}

bool static_output(Program *p, Output **head, unsigned *status) {
    if (p->testing || !p->main) return false;
    Instance *i = p->main;
    if (typed_outcome_body(i)) return false;
    Function *f = i->function;
    if (f->stack || f->recursion || i->needs_cleanup || frame_size(i) > MAX_STACK) return false;
    for (Instance *other = p->instances; other; other = other->next)
        if (other != i && other->retained) return false;
    StaticValue *slots = allocate(sizeof(*slots) * (size_t)i->slots);
    Output *last = NULL;
    size_t budget = (64u << 10) + p->root->source.length * 8;
    if (budget > (64u << 20)) budget = 64u << 20;
    *status = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->target || op->pins || op->encoding || op->form || op->direction) return false;
        switch (op->op) {
        case CONSTANT: slots[op->dst] = (StaticValue){NUMBER_VALUE, NULL, op->imm}; break;
        case TEXT: case TEXT16:
            slots[op->dst] = (StaticValue){op->op == TEXT ? TEXT_VALUE : WIDE_VALUE,
                                           (const unsigned char *)op->text, op->imm};
            break;
        case TEXT_FORMAT:
            if (!interpolate(op, slots, &budget)) return false;
            break;
        case LENGTH: case MATH: case COMPARE: case CONVERT: case PARSE_INT: case STRING_OP:
            if (!evaluate(op, slots, &budget)) return false;
            break;
        case COPY: slots[op->dst] = slots[op->a]; break;
        case DROP: slots[op->dst] = (StaticValue){0}; break;
        case PRINT: {
            if (!last || last->token != op->token) {
                Output *out = allocate(sizeof(Output));
                out->token = op->token;
                if (last) last->next = out;
                else *head = out;
                last = out;
            }
            if (!render_constant(&last->bytes, slots[op->a], op->imm, &budget)) return false;
            break;
        }
        case FINISH:
            if (!f->implicit && i->result == I32) {
                if (slots[op->a].kind != NUMBER_VALUE) return false;
                *status = slots[op->a].value & 255;
            }
            return !op->next;
        default: return false;
        }
    }
    return false;
}
