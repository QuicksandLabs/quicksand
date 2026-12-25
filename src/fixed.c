#include "arguments.h"
#include "context.h"

uint32_t fixed_length(Check *s, Node *bound) {
    Ref length = comptime_value(s, bound, UNKNOWN);
    if (!integer(length.type) || (length.type & TAINT) || !length.bits || length.bits > MAX_LENGTH)
        error(bound->token, "a fixed size requires a positive constant integer");
    return (uint32_t)length.bits;
}

size_t fixed_bytes(Type type, uint32_t shape, bool alignment) {
    if (!string(type)) {
        Type item = element(type);
        return alignment ? layout_size(item, true) : shape * layout_size(item, false);
    }
    if (alignment) return _Alignof(size_t);
    size_t bytes = TEXT_PREFIX + ((size_t)shape + 1) * text_width(type);
    return (bytes + sizeof(size_t) - 1) & ~(sizeof(size_t) - 1);
}

Ref fixed_storage(Check *s, Token *site, Ref src, Type type, uint32_t shape, uint8_t policy, unsigned mode) {
    Record *row = row_record(type);
    if (policy && !row) error(site, "a layout annotation requires a list of records or tuples");
    char *layout = row ? row_layout_data(s, site, row, policy) : NULL;
    size_t payload = array_payload((const RowLayout *)layout, type, shape);
    if (payload > MAX_HEAP) error(site, "fixed collection exceeds the maximum object size");
    if (src.shape && mode == ARRAY_COPY && shape != src.shape)
        error(site, "fixed array requires %u elements, got %u", shape, src.shape);
    if (src.known && string(src.type) && src.text->imm > shape)
        error(site, "string has more than %u code units", shape);
    Ref result = reference(slots(s, site, 1), type);
    result.shape = shape;
    uint64_t info = array_info(type, shape, mode, row);
    Instruction *op = emit(s, site, ARRAY_STORAGE, result.slot, src.slot, 0, info);
    op->contract = row;
    op->pack_layout = layout;
    if (src.slot && mode != ARRAY_VALUES && !src.known && (!src.shape || src.shape > shape)) {
        op->reasons = 1u << P_INDEX;
        fallible(s, op, PANIC);
    }
    Instance *fn = s->instance;
    StackUse *use = allocate(sizeof(*use));
    *use = (StackUse){op, NULL, s->handler, s->handled, fn->stack_args};
    fn->stack_args = use;
    fn->arrays = true;
    if (s->loop) fn->repeated_arrays = true;
    if (s->program->contexts) context_binding(s, ALLOC_SLOT);
    return result;
}

Ref fixed_value(Check *s, Node *n, Type type, uint32_t shape, uint8_t policy) {
    bool empty = n->kind == ARRAY && n->mode == ARRAY_ZERO;
    if (string(type)) {
        Ref source = empty ? text_value(s, n->token, type, "", 0) : temporary_value(s, n, type);
        return fixed_storage(s, n->token, source, type, shape, policy, ARRAY_TEXT);
    }
    if (!(type & LIST)) error(n->token, "a fixed size requires an array or string");
    if (empty || (n->kind == LITERAL && n->token->kind == NUMBER && !strcmp(n->token->text, "0"))) {
        Type item = element(type);
        if (!integer(item) && !floating(item) && unqualified(item) != BOOL)
            error(n->token, "a fixed array of this type needs an explicit initializer");
        return fixed_storage(s, n->token, (Ref){0}, type, shape, policy, ARRAY_ZERO);
    }
    if (n->kind == ARRAY) return literal_list(s, n, type, shape, policy);
    // For a small fixed payload the collection lowering can store the
    // selected scalar elements directly in their final array. Do not
    // create a temporary view or heap list merely to copy it again.
    Type item=element(type);
    FixedSliceRequest request={.node=n,.type=type,.shape=shape,.policy=policy};
    FixedSliceRequest *outer=s->fixed_slice;
    if (n->kind==SLICE && (integer(item) || floating(item) || unqualified(item)==BOOL) &&
        (uint64_t)shape*element_bytes(item)<=32) s->fixed_slice=&request;
    Ref source = temporary_value(s, n, UNKNOWN);
    s->fixed_slice=outer;
    if (request.handled) return source;
    if (byte_string(source.type) && unqualified(element(type)) == U8) {
        if ((source.type & TAINT) && !(type & TAINT)) error(n->token, "cannot remove taint from a byte string");
        return fixed_storage(s, n->token, source, type, shape, policy, ARRAY_CHARS);
    }
    source = convert(s, n->token, source, type, false);
    return fixed_storage(s, n->token, source, type, shape, policy, ARRAY_COPY);
}

Ref fixed_copy(Check *s, Token *site, Ref source, uint32_t shape) {
    unsigned mode = string(source.type) ? ARRAY_TEXT : ARRAY_COPY;
    return fixed_storage(s, site, source, source.type, shape, ROW_DEFAULT, mode);
}

Ref parameter_value(Check *s, Node *n, Type expected, uint32_t shape) {
    if (!shape || string(expected)) return value(s, n, expected);
    if (n->kind == ARRAY) {
        if (shape & SHAPE_VARIABLE) {
            shape = 0;
            for (Node *item = n->a; item; item = item->next) ++shape;
            if (!shape) error(n->token, "generic size requires a nonempty literal");
        }
        return literal_list(s, n, expected, shape, ROW_DEFAULT);
    }
    if (n->kind == LITERAL && n->token->kind == STRING && (expected & LIST) && unqualified(element(expected)) == U8) {
        if (shape & SHAPE_VARIABLE) {
            shape = n->token->length;
            if (!shape) error(n->token, "generic size requires a nonempty literal");
        }
        return fixed_value(s, n, expected, shape, ROW_DEFAULT);
    }
    return value(s, n, expected);
}

void require_shape(Check *s, Token *site, Param param, Ref *v, Type *bindings) {
    bool text = string(v->type);
    uint32_t actual = v->shape;
    if (!actual && text && v->known) actual = (uint32_t)v->text->imm;
    uint32_t shape = param.shape;
    if (shape & SHAPE_VARIABLE) {
        uint32_t *dimension = bindings + (shape & ~SHAPE_VARIABLE);
        if (!actual) error(site, "generic size requires a fixed array or string");
        if (*dimension && *dimension != (actual | SIZE_ARGUMENT))
            error(site, "parameter '%s' requires the same size, got %u and %u",
                  param.name->text, *dimension & ~SIZE_ARGUMENT, actual);
        *dimension = actual | SIZE_ARGUMENT;
        shape = actual;
    }
    if (actual && !text && actual != shape)
        error(site, "parameter '%s' requires %u elements, got %u", param.name->text, shape, actual);
    if (text && v->known && v->text->imm > shape)
        error(site, "parameter '%s' accepts at most %u code units", param.name->text, shape);
    if ((!actual || actual > shape) && !(text && v->known)) {
        Label *fits = label();
        Ref length = reference(slots(s, site, 1), I64);
        emit(s, site, LENGTH, length.slot, v->slot, 0, 0);
        Ref bound = constant(s, site, I64, shape);
        Ref valid = compare(s, site, text ? LE : EQ, length, bound);
        jump(s, site, IF_TRUE, valid.slot, fits);
        Instruction *fail = emit(s, site, FAIL, 0, 0, 0, 0);
        fail->reasons = 1u << P_INDEX;
        fallible(s, fail, PANIC);
        bind_label(s, fits);
    }
    v->shape = shape;
}
