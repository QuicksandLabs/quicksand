#include "check.h"
#include "text_repeat_layout.h"
#include "quantity.h"
#include "number_text.h"
#include "unicode.h"

typedef struct TextChain {
    Node *left;
    Token *operator;
    Ref *values;
    size_t count, capacity;
} TextChain;

static void add_part(TextChain *chain, Ref value) {
    if (chain->count == chain->capacity) {
        size_t n = chain->capacity ? chain->capacity * 2 : 8;
        Ref *next = allocate(n * sizeof(Ref));
        if (chain->count) memcpy(next, chain->values, chain->count * sizeof(Ref));
        chain->values = next;
        chain->capacity = n;
    }
    chain->values[chain->count++] = value;
}

static char *fold_buffer(Check *s, Token *t, size_t n) {
    if (n > MAX_SOURCE) error(t, "constant string exceeds size limit");
    constant_work(s, t, n + 2);
    return allocate(n + 2);
}

char *encoded_literal(Check *s, Token *t, Type type, uint64_t *length) {
    if (!wide_string(type)) return t->text;
    const unsigned char *input = (const unsigned char *)t->text;
    size_t count = to_utf16(NULL,input,t->length);
    if (count == SIZE_MAX) error(t, "literal is not valid utf16");
    char *data = fold_buffer(s, t, count * 2);
    *length = to_utf16((unsigned char *)data,input,t->length);
    return data;
}

static void allocation(Check *s, Token *t) {
    if (s->contract && s->contract != P_ASSERT) error(t, "contract cannot allocate a string");
}

Ref transcode(Check *s, Token *t, Ref v, Type type) {
    type |= v.type & TAINT;
    if (type == v.type) return v;
    if (wide_string(type) && wide_string(v.type)) return convert(s, t, v, type, false);
    bool wide = wide_string(type);
    bool ascii = unqualified(type) == ASCII;
    if (v.known && !s->unevaluated) {
        const unsigned char *p = (const unsigned char *)v.text->text;
        size_t n = v.text->imm;
        constant_work(s, t, n * text_width(v.type));
        size_t length = wide ? to_utf16(NULL,p,n) : from_utf16(NULL, p, n, ascii);
        if (length != SIZE_MAX) {
            char *data = fold_buffer(s, t, length * text_width(type));
            if (wide) to_utf16((unsigned char *)data,p,n);
            else from_utf16((unsigned char *)data, p, n, ascii);
            return text_value(s, t, type, data, length);
        }
    }
    allocation(s, t);
    int dst = slots(s, t, 1);
    Instruction *op = emit(s, t, TRANSCODE, dst, v.slot, 0, type);
    op->reasons = 1u << E_MEMORY;
    if (ascii || unqualified(v.type) == STR) op->reasons |= 1u << E_ENCODING;
    fallible(s, op, ERROR);
    Ref result = reference(dst, type);
    result.access = TEXT_GROW;
    return result;
}

static int arguments(Check *s, Token *t, Ref *parts, int count) {
    int base = slots(s, t, count);
    for (int i = 0; i < count; ++i)
        emit(s, t, COPY, base + i, parts[i].slot, 0, parts[i].type);
    return base;
}

static Ref concatenate(Check *s, Token *t, Ref *parts, int count, Type type, bool grow) {
    size_t width = text_width(type);
    size_t total = 0;
    bool known = !s->unevaluated;
    for (int j = 0; j < count && known; ++j) {
        known = parts[j].known;
        if (known) total += parts[j].text->imm;
    }
    if (known) {
        char *data = fold_buffer(s, t, total * width);
        size_t offset = 0;
        for (int j = 0; j < count; ++j) {
            Instruction *part = parts[j].text;
            if (part->imm) memcpy(data + offset, part->text, part->imm * width);
            offset += part->imm * width;
        }
        return text_value(s, t, type, data, total);
    }
    allocation(s, t);
    int dst = grow ? parts[0].slot : slots(s, t, 1);
    int base = arguments(s, t, parts + grow, count - grow);
    unsigned info = (unsigned)(count - grow) | (grow ? GROW_TEXT : 0);
    if (width == 2) info |= WIDE_TEXT;
    if (grow) emit(s, t, MUTATE_BINDING, dst, 0, 0, 0);
    fallible(s, emit(s, t, TEXT_JOIN, dst, base, grow ? dst : 0, info), ERROR);
    return reference(dst, type);
}

Ref text_addition(Check *s, Node *n, Type expected) {
    TextChain *prev = s->chain, local = {0};
    bool nested = prev && prev->left == n;
    TextChain *chain = nested ? prev : &local;
    Node *saved = chain->left;
    Token *parent = chain->operator;
    chain->left = n->a;
    chain->operator = n->token;
    s->chain = chain;
    Ref result = arithmetic(s, n->token, ADD, n->a, n->b, expected);
    chain->left = saved;
    chain->operator = parent;
    s->chain = prev;
    if (nested || !chain->count) return result;
    return concatenate(s, n->token, chain->values, (int)chain->count, whole_text_type(result.type), s->growing == n);
}

Ref materialize_text(Check *s, Token *t, Ref a) {
    TextChain *chain = s->chain;
    if (!chain || chain->operator != t || !chain->count) return a;
    Ref result = concatenate(s, t, chain->values, (int)chain->count, a.type, false);
    chain->count = 0;
    return result;
}

Ref temporary_value(Check *s, Node *n, Type expected) {
    Node *outer = s->temporary;
    s->temporary = n;
    Ref result = value(s, n, expected);
    s->temporary = outer;
    return result;
}

static Ref aggregate_text(Check *s, Token *t, Ref v);

static Ref part_text(Check *s, Token *t, Ref v) {
    if (string(v.type)) {
        if (wide_string(v.type)) unsupported(t, "converting an aggregate with utf16 text to a string");
        return v;
    }
    return format_value(s, t, v);
}

static Ref literal_part(Check *s, Token *t, const char *text) {
    return text_value(s, t, STR, (char *)text, strlen(text));
}

static Ref aggregate_text(Check *s, Token *t, Ref v) {
    Type taint = v.type & TAINT;
    Record *r = record(unqualified(v.type));
    if (r->callable) error(t, "cannot format a function value");
    if (r->capability) error(t, "cannot format an opaque capability");
    if (r->view_of) error(t, "cannot format a dynamic view");
    if (r->tag_type) {
        int dst = slots(s, t, 1);
        Label *done = label();
        for (int j = 0; j < r->count; ++j) {
            if (r->module != s->module && (private_name(r->name) || private_name(r->fields[j].name)))
                error(t, "cannot format a private variant");
            Label *next = label();
            if (j + 1 < r->count) jump(s, t, IF_FALSE, variant_test(s, t, v, j).slot, next);
            Ref text = part_text(s, t, variant_payload(s, t, v, j));
            emit(s, t, COPY, dst, text.slot, 0, STR);
            jump(s, t, JUMP, 0, done);
            bind_label(s, next);
        }
        bind_label(s, done);
        return reference(dst, STR | taint);
    }
    int count = 4 * r->count + 4, at = 0;
    Ref *parts = allocate((size_t)count * sizeof(Ref));
    if (!r->tuple) parts[at++] = text_value(s, t, STR, r->name->text, r->name->length);
    parts[at++] = literal_part(s, t, "(");
    for (int j = 0; j < r->count; ++j) {
        Field f = r->fields[j];
        if (j) parts[at++] = literal_part(s, t, ", ");
        if (f.name && !vector_type(v.type)) {
            if (!r->tuple && f.scope != s->module && private_name(f.name)) error(t, "cannot format a private field");
            parts[at++] = text_value(s, t, STR, f.name->text, f.name->length);
            parts[at++] = literal_part(s, t, "=");
        }
        parts[at++] = part_text(s, t, reference(v.slot + f.offset, f.type | taint));
    }
    if (r->tuple && r->count == 1) parts[at++] = literal_part(s, t, ",");
    parts[at++] = literal_part(s, t, ")");
    return concatenate(s, t, parts, at, STR | taint, false);
}

static Token *text_token(Token *site, TokenKind kind, const char *text) {
    Token *token = allocate(sizeof(Token));
    *token = *site;
    token->kind = kind;
    token->text = (char *)text;
    token->length = (uint32_t)strlen(text);
    return token;
}

static Ref record_list_text(Check *s, Token *t, Ref v) {
    Variable *scope = s->vars;
    unsigned depth = 0;
    for (Variable *at = s->vars; at; at = at->next)
        if (at->name->text[0] == 't' && !strncmp(at->name->text, "text source", 11)) ++depth;
    Token *source = text_token(t, NAME, format("text source %u", depth));
    Token *item = text_token(t, NAME, format("text item %u", depth));
    declare(s, source, v, true);
    Node *nodes = allocate(9 * sizeof(Node));
    Node *callee = nodes, *read = nodes + 1, *argument = nodes + 2, *call = nodes + 3, *list = nodes + 4;
    Node *comprehension = nodes + 5, *separator = nodes + 6, *joiner = nodes + 7, *join = nodes + 8;
    *callee = (Node){.kind = IDENT, .token = text_token(t, NAME, "str")};
    *read = (Node){.kind = IDENT, .token = item};
    *argument = (Node){.kind = ARGUMENT, .token = item, .a = read};
    *call = (Node){.kind = CALL, .token = t, .a = callee, .b = argument};
    *list = (Node){.kind = IDENT, .token = source};
    *comprehension = (Node){.kind = COMPREHENSION, .token = t, .mode = BUILD_LIST, .a = call, .b = list, .name = item};
    *separator = (Node){.kind = LITERAL, .token = text_token(t, STRING, ", ")};
    *joiner = (Node){.kind = ARGUMENT, .token = t, .a = separator};
    *join = (Node){.kind = METHOD, .token = t, .a = comprehension, .name = text_token(t, NAME, "join"), .b = joiner};
    Ref joined = value(s, join, UNKNOWN);
    leave(s, scope);
    Ref parts[3] = {literal_part(s, t, "["), joined, literal_part(s, t, "]")};
    return concatenate(s, t, parts, 3, STR | (v.type & TAINT), false);
}

static bool record_leaf_list(Type type) {
    return (type & LIST) && (record(list_leaf(type)) != NULL) && !callable_view_rule(list_leaf(type));
}

Ref format_value(Check *s, Token *t, Ref v) {
    v = refined_value(v);
    if (quantity(v.type)) return quantity_format(s, t, v);
    if (pointer_type(v.type)) error(t, "cannot format a safe pointer, dereference it first");
    Type type = unqualified(v.type), taint = v.type & TAINT;
    if (record_leaf_list(type)) return record_list_text(s, t, v);
    if (record(type) || vector_type(type)) return aggregate_text(s, t, v);
    if (v.known) {
        if (type == BOOL) return text_value(s, t, ASCII | taint, v.bits ? "true" : "false", v.bits ? 4 : 5);
        char *data = allocate(48);
        size_t n;
        if (floating(type)) n = real_text(data, real_bits(v.bits), type == F32);
        else {
            bool sign = negative(type, v.bits);
            n = decimal(data, sign ? -v.bits : v.bits, sign);
        }
        return text_value(s, t, ASCII | taint, data, n);
    }
    int dst = slots(s, t, 1);
    fallible(s, emit(s, t, FORMAT, dst, v.slot, 0, v.type), ERROR);
    if (table_type(type)) return reference(dst, STR | table_taint(v.type));
    return reference(dst, (type & LIST ? STR : ASCII) | taint);
}

Ref interpolate(Check *s, Node *n) {
    TextChain parts = {0};
    Type type = UNKNOWN, taint = 0;
    bool known = true, bounded = true, conservative = false;
    size_t capacity = sizeof(size_t) + 1;
    for (Node *part = n->a; part; part = part->next) {
        FormatSliceRequest request={.node=part};
        FormatSliceRequest *outer=s->format_slice;
        if (part->kind==SLICE) s->format_slice=&request;
        Ref v = temporary_value(s, part, UNKNOWN);
        s->format_slice=outer;
        if (pointer_type(v.type)) error(part->token, "cannot interpolate a safe pointer, dereference it first");
        v = refined_value(v);
        Quantity *q = quantity(v.type);
        if (q) v = quantity_scalar(v);
        if (record_leaf_list(unqualified(v.type))) v = format_value(s, part->token, v);
        if (record(v.type) || vector_type(v.type)) v = format_value(s, part->token, v);
        if ((v.known && !string(v.type)) || unqualified(v.type) == (LIST | UTF16) || list_depth(v.type) > 1 || table_type(v.type))
            v = format_value(s, part->token, v);
        Type output = string(v.type) ? whole_text_type(v.type) : (v.type & LIST ? STR : ASCII) | (v.type & TAINT);
        taint |= output & TAINT;
        if (v.known && !v.text->imm) continue;
        if (type && wide_string(type) != wide_string(output))
            error(part->token, "mixing utf16 and byte strings requires an explicit conversion");
        type = type_concrete_join(type, output, part->token);
        if (v.known) {
            capacity += v.text->imm;
        } else {
            known = false;
            if (string(v.type) && v.shape) capacity += (size_t)v.shape * text_width(v.type);
            else if ((v.type & LIST) && v.shape && formatted_width(element(v.type)))
                capacity += (size_t)v.shape * (formatted_width(element(v.type)) + 2);
            else if ((v.type&LIST) && request.upper_plus_one && formatted_width(element(v.type))) {
                size_t count=request.upper_plus_one-1;
                size_t bytes=count?count*(formatted_width(element(v.type))+2):2;
                if (bytes>MAX_STACK || capacity>MAX_STACK-bytes) bounded=false;
                else {capacity+=bytes; conservative=true;}
            } else if (string(v.type) || (v.type & LIST)) bounded = false;
            else capacity += formatted_width(v.type);
        }
        add_part(&parts, v);
        if (q) {
            const char *symbol = unit_name(q->unit);
            size_t bytes = strlen(symbol);
            add_part(&parts, text_value(s, part->token, ASCII, (char *)symbol, bytes));
            capacity += bytes;
        }
    }
    if (!type) return text_value(s, n->token, ASCII | taint, "", 0);
    type |= taint;
    if (known || wide_string(type)) return concatenate(s, n->token, parts.values, (int)parts.count, type, false);
    bool fixed = bounded && s->temporary == n;
    if (fixed && conservative && capacity>MAX_STACK) {
        // An upper bound need not fit on stack; do not turn a previously
        // dynamic interpolation into a compile-time stack rejection.
        fixed=false;
        bounded=false;
    }
    if (fixed && capacity > MAX_STACK) error(n->token, "fixed interpolation exceeds the stack limit");
    int count = (int)parts.count;
    int base = arguments(s, n->token, parts.values, count);
    char *types = allocate(parts.count);
    for (int j = 0; j < count; ++j) types[j] = (char)physical_text_leaf(parts.values[j].type);
    int dst = slots(s, n->token, 1);
    size_t blocks = fixed ? (capacity + 15) / 16 : 0;
    Instruction *op = emit(s, n->token, TEXT_FORMAT, dst, base, 0, parts.count | (blocks << 16));
    op->text = types;
    if (!fixed) {
        if (!s->handler) {
            if (!bounded) op->scratch = UINT32_MAX;
            else if (capacity <= MAX_STACK) op->scratch = (unsigned)((capacity + 15) / 16);
        }
        fallible(s, op, ERROR);
    }
    return reference(dst, type);
}

Ref text_sum(Check *s, Token *t, Ref a, Ref b, Type type) {
    type = whole_text_type(type);
    if (s->chain && s->chain->operator == t) {
        if (!s->chain->count) add_part(s->chain, a);
        add_part(s->chain, b);
        return reference(a.slot, type);
    }
    if (wide_string(type) || (a.known && b.known && !s->unevaluated)) {
        return concatenate(s, t, (Ref[]){a, b}, 2, type, false);
    }
    allocation(s, t);
    int dst = slots(s, t, 1);
    fallible(s, emit(s, t, CONCAT, dst, a.slot, b.slot, 0), ERROR);
    return reference(dst, type);
}

Ref text_product(Check *s, Token *t, Ref a, Ref b, bool grow) {
    Ref text = string(a.type) ? a : b;
    Ref count = string(a.type) ? b : a;
    if (!integer(count.type)) error(t, "string repetition requires an integer count");
    Type type = whole_text_type(text.type) | (count.type & TAINT);
    if (grow && type != text.type) error(t, "tainted count cannot grow an untainted string");
    if (count.known && !s->unevaluated) {
        if (!count.bits || negative(count.type, count.bits)) {
            if (!grow) return text_value(s, t, type, "", 0);
            unsigned info = count.type | (wide_string(type) ? WIDE_TEXT : 0) | REPEAT_NONUNIT;
            emit(s, t, TEXT_REPEAT, text.slot, text.slot, count.slot, info);
            return reference(text.slot, type);
        }
        if (count.bits == 1) {
            if (grow) return reference(text.slot, type);
            int dst = slots(s, t, 1);
            emit(s, t, COPY, dst, text.slot, 0, type);
            Ref result = reference(dst, type);
            inherit_text_view_origins(&result, text);
            return result;
        }
    }
    if (text.known && count.known && !s->unevaluated) {
        size_t width = text_width(type);
        size_t size = text.text->imm * width;
        if (!size || !count.bits || negative(count.type, count.bits)) return text_value(s, t, type, "", 0);
        if (count.bits <= MAX_SOURCE / size) {
            size_t length = size * count.bits;
            char *data = fold_buffer(s, t, length);
            memcpy(data, text.text->text, size);
            while (size < length) {
                size_t n = length - size < size ? length - size : size;
                memcpy(data + size, data, n);
                size += n;
            }
            return text_value(s, t, type, data, length / width);
        }
    }
    allocation(s, t);
    int dst = grow ? text.slot : slots(s, t, 1);
    unsigned info = count.type | (wide_string(type) ? WIDE_TEXT : 0);
    if (count.known && count.bits != 1 && !s->unevaluated) info |= REPEAT_NONUNIT;
    fallible(s, emit(s, t, TEXT_REPEAT, dst, text.slot, count.slot, info), ERROR);
    return reference(dst, type);
}

static void add_text_origin(Ref *result, uint16_t owner, unsigned epoch) {
    if (!owner) return;
    if (!result->text_owner) {
        result->text_owner = owner;
        result->text_epoch = epoch;
        return;
    }
    if (result->text_owner == owner) {
        if (result->text_epoch > epoch) result->text_epoch = epoch;
        return;
    }
    for (TextViewOrigin *at = result->text_origins; at; at = at->next)
        if (at->owner == owner && at->epoch <= epoch) return;
    TextViewOrigin *origin = allocate(sizeof(*origin));
    *origin = (TextViewOrigin){result->text_origins, owner, epoch};
    result->text_origins = origin;
}

void inherit_text_view_origins(Ref *result, Ref source) {
    if (!source.text_view && !source.contains_views) return;
    if (!result->text_view) result->contains_views = true;
    result->text_local_borrow |= source.text_local_borrow;
    add_text_origin(result, source.text_owner, source.text_epoch);
    for (TextViewOrigin *at = source.text_origins; at; at = at->next)
        add_text_origin(result, at->owner, at->epoch);
}

Ref immutable_text_view(Check *s, Ref result, Ref source) {
    if (!string(result.type)) return result;
    result.type = immutable_text_type(result.type);
    result.text_view = true;
    result.access = TEXT_READ;
    if (source.text_view) inherit_text_view_origins(&result, source);
    else {
        result.text_local_borrow = !source.text_persistent;
        add_text_origin(&result, (uint16_t)source.slot, s->write_clock);
        add_text_origin(&result, source.text_owner, s->write_clock);
    }
    return result;
}

void require_text_access(Check *s, Token *at, Ref text, unsigned access) {
    if (s->unevaluated) return;
    if (text.text_view && access) error(at, "string views are immutable; use copy(view)");
    if (text.access >= TEXT_FORWARD) {
        uint8_t *need = s->instance->text_access + (text.access - TEXT_FORWARD);
        if (*need < access) *need = (uint8_t)access;
    } else if (text.access < access) {
        error(at, "operation requires a %s string", access == TEXT_GROW ? "growable" : "mutable");
    }
}

bool text_update(Check *s, Node *n, Variable *var) {
    if (!n->b) return false;
    Node *op = n->kind == UPDATE ? n : n->b;
    if (op != n) {
        if (op->kind != BINARY || (!is(op->token, "+") && !is(op->token, "*"))) return false;
        Node *first = op->a;
        if (op->mode == ADD)
            while (first->kind == BINARY && is(first->token, "+")) first = first->a;
        if (first->kind != IDENT || !is(first->token, var->name->text)) return false;
        if (first != op->a) {
            require_text_access(s, n->token, var->ref, TEXT_GROW);
            Node *outer = s->growing;
            s->growing = op;
            Ref value_ref = value(s, op, var->ref.type);
            s->growing = outer;
            if (value_ref.slot != var->ref.slot)
                emit(s, n->token, COPY, var->ref.slot, value_ref.slot, 0, value_ref.type);
            emit(s, n->a->token, WRITE_BINDING, var->ref.slot, 0, 0, 0);
            return true;
        }
    }
    if (op->mode != ADD && op->mode != MUL) return false;
    require_text_access(s, n->token, var->ref, TEXT_GROW);
    Ref base = op == n ? var->ref : value(s, op->a, UNKNOWN);
    Ref suffix;
    if (op->mode != ADD) suffix = value(s, op->b, UNKNOWN);
    else if (op->b->kind == CONDITIONAL) suffix = value(s, op->b, base.type);
    else suffix = text_operand(s, op->b, base.type);
    if (record(suffix.type)) {
        Ref v = math_op(s, op->token, op->mode, base, suffix);
        if (v.type == NEVER) error(op->token, "compound assignment has no success value");
        v = convert(s, op->token, v, base.type, false);
        emit(s, op->token, COPY, base.slot, v.slot, 0, base.type);
    } else if (op->mode == MUL) {
        emit(s, op->token, MUTATE_BINDING, base.slot, 0, 0, 0);
        text_product(s, op->token, base, suffix, true);
    } else {
        suffix = convert(s, op->token, suffix, base.type, false);
        unsigned info = wide_string(base.type) ? WIDE_TEXT : 0;
        emit(s, op->token, MUTATE_BINDING, base.slot, 0, 0, 0);
        fallible(s, emit(s, op->token, TEXT_EXTEND, base.slot, base.slot, suffix.slot, info), ERROR);
    }
    emit(s, n->a->token, WRITE_BINDING, base.slot, 0, 0, 0);
    return true;
}
