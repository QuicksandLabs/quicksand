#include "check.h"

static Ref before(Check *s, Token *site, Ref a, Ref b) {
    Record *r = record(a.type);
    if (!r || !r->tuple) return compare(s, site, LT, a, b);
    Label *done = label();
    int result = slots(s, site, 1);
    Type type = BOOL;
    for (int j = 0; j < r->count; ++j) {
        Ref left = field_ref(a, r->fields[j]), right = field_ref(b, r->fields[j]);
        Label *next = NULL;
        if (j + 1 < r->count) {
            next = label();
            Ref same = compare(s, site, EQ, left, right);
            type |= same.type & TAINT;
            jump(s, site, IF_TRUE, same.slot, next);
        }
        Ref less = before(s, site, left, right);
        type |= less.type & TAINT;
        emit(s, site, COPY, result, less.slot, 0, BOOL);
        if (next) {
            jump(s, site, JUMP, 0, done);
            bind_label(s, next);
        }
    }
    bind_label(s, done);
    return reference(result, type);
}

static Ref sort_key(Check *s, Token *site, Node *key, Ref item) {
    Variable *scope = s->vars;
    Token *name = allocate(sizeof(Token));
    *name = *site;
    name->kind = NAME;
    name->text = "sort item";
    name->length = 9;
    declare(s, name, item, true);
    Node *read = allocate(sizeof(Node)), *argument = allocate(sizeof(Node)), *call = allocate(sizeof(Node));
    *read = (Node){.kind = IDENT, .token = name};
    *argument = (Node){.kind = ARGUMENT, .token = site, .a = read};
    *call = (Node){.kind = CALL, .token = key->token, .a = key, .b = argument};
    Ref result = value(s, call, UNKNOWN);
    leave(s, scope);
    return result;
}

static Ref ordered(Check *s, Token *site, Ref a, Ref b) {
    Node *key = s->sort_key;
    if (key) {
        a = sort_key(s, site, key, a);
        b = sort_key(s, site, key, b);
    }
    return s->sort_reverse ? before(s, site, b, a) : before(s, site, a, b);
}

static void test(Check *s, Token *site, int a, Operator op, int b, Label *target) {
    emit(s, site, IF_COMPARE, 0, a, b, I64 | (op << 8))->target = target;
}

static int order_buffer(Check *s, Token *site, Record *r, int source, bool initialize) {
    int dst = slots(s, site, 1);
    if (r) {
        fallible(s, row_instruction(s, site, r, ROW_ORDER, dst, source, 0, initialize), ERROR);
        return dst;
    }
    int length = slots(s, site, 1);
    emit(s, site, LENGTH, length, source, 0, 0);
    fallible(s, emit(s, site, NEW_LIST, dst, 0, 0, LIST | I32), ERROR);
    int index = constant(s, site, I64, 0).slot, one = constant(s, site, I64, 1).slot;
    Label *done = label(), *loop = label();
    test(s, site, index, GE, length, done);
    bind_label(s, loop);
    Ref item = initialize ? convert(s, site, reference(index, I64), I32, true) : constant(s, site, I32, 0);
    fallible(s, emit(s, site, APPEND, dst, item.slot, 0, LIST | I32), ERROR);
    emit(s, site, MATH, index, index, one, I64 | (ADD << 8));
    test(s, site, index, LT, length, loop);
    bind_label(s, done);
    return dst;
}

static Ref read_position(Check *s, Token *site, Ref list, int order, int index) {
    int at = slots(s, site, 1);
    emit(s, site, GET, at, order, index, LIST | I32);
    if (row_record(list.type)) return row_get(s, site, list, at, 0, false);
    int dst = slots(s, site, 1);
    emit(s, site, GET, dst, list.slot, at, list_info(list.type));
    return reference(dst, element(list.type));
}

int row_order(Check *s, Token *site, Type type, int source) {
    Record *r = row_record(type);
    Ref list = reference(source, type);
    int order = order_buffer(s, site, r, source, true);
    int scratch = order_buffer(s, site, r, source, false);
    int length = slots(s, site, 1);
    emit(s, site, LENGTH, length, source, 0, 0);
    int one = constant(s, site, I64, 1).slot;
    int run = constant(s, site, I64, 1).slot;
    Label *done = label(), *pass = label(), *pair = label(), *merge = label();
    Label *bounded = label(), *take_left = label(), *take_right = label(), *store = label();
    test(s, site, run, GE, length, done);
    bind_label(s, pass);
    int target = constant(s, site, I64, 0).slot;
    bind_label(s, pair);
    int left = slots(s, site, 1), right = slots(s, site, 1);
    int middle = slots(s, site, 1), end = slots(s, site, 1);
    emit(s, site, COPY, left, target, 0, I64);
    emit(s, site, MATH, middle, target, run, I64 | (ADD << 8));
    emit(s, site, COPY, right, middle, 0, I64);
    emit(s, site, MATH, end, middle, run, I64 | (ADD << 8));
    test(s, site, end, LE, length, bounded);
    emit(s, site, COPY, end, length, 0, I64);
    bind_label(s, bounded);
    bind_label(s, merge);
    test(s, site, left, GE, middle, take_right);
    test(s, site, right, GE, end, take_left);
    Ref a = read_position(s, site, list, order, right);
    Ref b = read_position(s, site, list, order, left);
    Ref less = ordered(s, site, a, b);
    jump(s, site, IF_TRUE, less.slot, take_right);
    int index = slots(s, site, 1);
    bind_label(s, take_left);
    emit(s, site, GET, index, order, left, LIST | I32);
    emit(s, site, MATH, left, left, one, I64 | (ADD << 8));
    jump(s, site, JUMP, 0, store);
    bind_label(s, take_right);
    emit(s, site, GET, index, order, right, LIST | I32);
    emit(s, site, MATH, right, right, one, I64 | (ADD << 8));
    bind_label(s, store);
    fallible(s, emit(s, site, SET, scratch, index, target, LIST | I32), ERROR);
    emit(s, site, MATH, target, target, one, I64 | (ADD << 8));
    test(s, site, target, LT, end, merge);
    test(s, site, target, LT, length, pair);
    int temp = slots(s, site, 1);
    emit(s, site, COPY, temp, order, 0, LIST | I32);
    emit(s, site, COPY, order, scratch, 0, LIST | I32);
    emit(s, site, COPY, scratch, temp, 0, LIST | I32);
    emit(s, site, MATH, run, run, run, I64 | (ADD << 8));
    test(s, site, run, LT, length, pass);
    bind_label(s, done);
    return order;
}

Ref sorted_copy(Check *s, Token *site, Ref list) {
    int order = row_order(s, site, list.type, list.slot);
    int length = slots(s, site, 1);
    emit(s, site, LENGTH, length, list.slot, 0, 0);
    Ref result = reference(slots(s, site, 1), list.type & ~(Type)TAINT);
    fallible(s, emit(s, site, NEW_LIST, result.slot, 0, 0, list_info(result.type)), ERROR);
    int index = constant(s, site, I64, 0).slot, one = constant(s, site, I64, 1).slot;
    Label *done = label(), *loop = label();
    test(s, site, index, GE, length, done);
    bind_label(s, loop);
    Ref item = read_position(s, site, list, order, index);
    fallible(s, emit(s, site, APPEND, result.slot, item.slot, 0, list_info(result.type)), ERROR);
    emit(s, site, MATH, index, index, one, I64 | (ADD << 8));
    test(s, site, index, LT, length, loop);
    bind_label(s, done);
    result.type = list.type;
    return result;
}

static Ref list_item(Check *s, Token *site, Ref list, int index) {
    if (row_record(list.type)) return row_get(s, site, list, index, 0, false);
    int dst = slots(s, site, 1);
    emit(s, site, GET, dst, list.slot, index, list_info(list.type));
    return reference(dst, element(list.type));
}

Ref list_extreme(Check *s, Token *site, Ref list, bool maximum, Node *key) {
    int length = slots(s, site, 1);
    emit(s, site, LENGTH, length, list.slot, 0, 0);
    Label *empty = label(), *found = label(), *loop = label(), *keep = label(), *done = label();
    int best = constant(s, site, I64, 0).slot, index = constant(s, site, I64, 1).slot;
    int one = constant(s, site, I64, 1).slot;
    jump(s, site, IF_FALSE, length, empty);
    test(s, site, index, GE, length, found);
    bind_label(s, loop);
    Ref item = list_item(s, site, list, index), current = list_item(s, site, list, best);
    if (key) {
        item = sort_key(s, site, key, item);
        current = sort_key(s, site, key, current);
    }
    Ref better = maximum ? before(s, site, current, item) : before(s, site, item, current);
    jump(s, site, IF_FALSE, better.slot, keep);
    emit(s, site, COPY, best, index, 0, I64);
    bind_label(s, keep);
    emit(s, site, MATH, index, index, one, I64 | (ADD << 8));
    test(s, site, index, LT, length, loop);
    jump(s, site, JUMP, 0, found);
    bind_label(s, empty);
    fallible(s, emit(s, site, FAIL, 0, 0, 0, NONE), NONE);
    bind_label(s, found);
    Ref result = list_item(s, site, list, best);
    bind_label(s, done);
    result.type |= list.type & TAINT;
    return result;
}
