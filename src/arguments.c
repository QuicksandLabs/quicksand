#include "arguments.h"
#include "context.h"
#include "principal_spread.h"
#include <string.h>

bool next_argument(Check *s, Arguments *args, const Param *rest) {
    args->value = (Ref){0};
    args->list = false;
    if (args->item) {
        args->expression = args->item;
        args->item = args->item->next;
        return true;
    }
    while (!args->tuple) {
        Node *arg = args->next;
        if (!arg) return false;
        args->next = arg->next;
        args->arg = arg;
        args->expression = arg->a;
        args->name = arg->name;
        if (arg->a->kind != SPREAD) break;
        args->expression = arg->a->a;
        Type expected = UNKNOWN;
        if (rest && args->expression->kind == ARRAY) {
            expected = rest->type;
            int count = 0;
            for (Node *item = args->expression->a; item && count <= MAX_ARGS; item = item->next) ++count;
            if (!count) continue;
            if (count <= MAX_ARGS) {
                args->expression = args->expression->a;
                args->item = args->expression->next;
                break;
            }
        }
        Ref value_ref = value(s, args->expression, expected);
        if (table_type(value_ref.type))
            error(arg->token, "dictionary and set keys cannot spread into arguments");
        if (value_ref.type & LIST) {
            args->list = true;
            args->value = value_ref;
            break;
        }
        Record *tuple = record(value_ref.type);
        if (!tuple || !tuple->tuple) error(arg->token, "a spread requires a tuple, list or slice");
        if (!tuple->count) continue;
        args->aggregate = value_ref;
        args->tuple = tuple;
        args->index = 0;
    }
    if (args->tuple) {
        Field field = args->tuple->fields[args->index++];
        args->value = field_ref(args->aggregate, field);
        if (pointer_type(field.type)) args->value = pointer_value(s, args->value);
        args->name = field.name;
        if (args->index == args->tuple->count) args->tuple = NULL;
    }
    if (args->name) args->named = true;
    else if (args->named) error(args->arg->token, "positional argument after named argument");
    return true;
}

int parameter_index(Function *f, Token *name, Token *site, int start, int position) {
    int visible = f->count - f->captures;
    if (!name) {
        if (f->rest && position >= f->rest - 1) return f->rest - 1;
        if (position >= visible || f->params[position].rest == KEYWORD_REST)
            error(site, "too many arguments to '%s'", f->name->text);
        return position;
    }
    for (int j = start; j < visible; ++j)
        if (!f->params[j].rest && is(name, f->params[j].name->text)) return j;
    if (f->keywords) return f->keywords - 1;
    error(site, "unknown argument '%s'", name->text);
}

static Extra *extra_slot(Extras *extra, Token *site, Token *name) {
    for (int i = 0; name && i < extra->count; ++i) {
        Extra *item = extra->items + i;
        if (!is(name, item->name->text)) continue;
        if (rest_slot_action((unsigned)i, (unsigned)extra->count, MAX_ARGS, item->spread) == REST_DUPLICATE)
            error(site, "parameter '%s' supplied twice", name->text);
        return item;
    }
    if (rest_slot_action((unsigned)extra->count, (unsigned)extra->count, MAX_ARGS, false) != REST_APPEND)
        error(site, "too many arguments after spreading");
    if (extra->count == extra->capacity) {
        extra->capacity = extra->capacity ? 2 * extra->capacity : 4;
        Extra *items = allocate((size_t)extra->capacity * sizeof(*items));
        if (extra->count) memcpy(items, extra->items, (size_t)extra->count * sizeof(*items));
        extra->items = items;
    }
    return extra->items + extra->count++;
}

static void rest_type(Check *s, Function *f, Extras *extra, int index, Type *bindings, Token *site, Type type) {
    if (f->scheme) check_argument(s, f, index, type, bindings, site);
    if (extra->type && extra->type != type) error(site, "inconsistent rest argument type");
    extra->type = type;
}

void collect_extra(Check *s, Function *f, Arguments *args, Extras *extra, int index, Type *bindings) {
    Token *site = args->arg->token;
    Node *expr = args->expression;
    bool typed = f->params[index].rest == TYPED_REST;
    Type list = typed ? argument_context(f, index, bindings, expr) : UNKNOWN;
    Type expected = list && !args->list ? element(list) : list;
    if (typed && !list && !args->value.type && f->scheme && f->scheme->parameters[index].variable &&
        ((literal(expr) && !is(expr->token, "none")) || (expr->kind == ARRAY && !expr->a))) {
        Extra *item = extra_slot(extra, site, NULL);
        *item = (Extra){.site = site, .pending = expr};
        extra->pending = true;
        return;
    }
    Ref input;
    if (args->value.type) {
        if (list && !args->list) exact_row(site, expected, args->value.type);
        input = convert(s, site, args->value, expected, false);
    } else if (list && row_record(list)) input = row_value(s, expr, expected);
    else input = value(s, expr, expected);
    Record *r = record(input.type);
    if (r && (r->capability || r->destroyers || r->view_of))
        error(site, "a rest parameter cannot capture a borrowed or linear value");
    if (typed) rest_type(s, f, extra, index, bindings, site, args->list ? input.type : list_type(site, input.type));
    bool track = named_result(f) || (instance_method(f) && !f->member);
    int origin = track && large_value(input.type) ? input.slot : 0;
    if (r || (owned_type(input.type) && (args->value.type || (!literal(expr) && expr->kind != ARRAY))))
        input = snapshot(s, site, input, false);
    Extra *item = extra_slot(extra, site, args->name);
    *item = (Extra){input, args->name, site, origin, args->value.type != UNKNOWN, args->list, NULL};
}

static Node *delayed(Node **pending, Extras *rest, int fixed, int index) {
    if (index >= fixed) return rest->items[index - fixed].pending;
    return pending && pending[index] ? pending[index]->a : NULL;
}

void literal_arguments(Check *s, Function *f, Node **pending, Extras *rest, Type *bindings, Ref *args, Type *types) {
    Type hints[MAX_ARGS] = {0};
    int count = f->count + (rest->pending ? rest->count : 0);
    for (int i = 0; i < count; ++i) {
        Node *expr = delayed(pending, rest, f->count, i);
        if (!expr) continue;
        int j = i < f->count ? i : f->rest - 1;
        if (expr->kind == UNARY) expr = expr->a;
        if (expr->token->kind == REAL) hints[variable_index(f->scheme->parameters[j].variable)] = F64;
    }
    for (int i = 0; i < count; ++i) {
        Node *expr = delayed(pending, rest, f->count, i);
        if (!expr || expr->kind == ARRAY || expr->kind == TABLE_LITERAL) continue;
        int j = i < f->count ? i : f->rest - 1;
        Type variable = f->scheme->parameters[j].variable;
        if (i >= f->count) variable = element(variable);
        if (variable & LIST) error(expr->token, "parameter '%s' requires a list", f->params[j].name->text);
        if (argument_context(f, j, bindings, expr)) continue;
        unsigned index = variable_index(variable);
        if (hints[index] == F64) continue;
        Literal value_ref = parse_literal(expr, UNKNOWN, UNKNOWN);
        hints[index] = type_concrete_join(hints[index], value_ref.type, expr->token);
    }
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < count; ++i) {
            Node *expr = delayed(pending, rest, f->count, i);
            if (!expr || (expr->kind == ARRAY || expr->kind == TABLE_LITERAL) != pass) continue;
            int j = i < f->count ? i : f->rest - 1;
            Type expected = argument_context(f, j, bindings, expr);
            if (!expected) expected = argument_context(f, j, hints, expr);
            if (i >= f->count) {
                Extra *item = rest->items + i - f->count;
                item->value = value(s, expr, expected ? element(expected) : UNKNOWN);
                rest_type(s, f, rest, j, bindings, item->site, list_type(item->site, item->value.type));
            } else {
                Ref v = value(s, expr, expected);
                check_argument(s, f, j, v.type, bindings, pending[j]->token);
                args[j] = v;
                types[j] = v.type;
            }
        }
    }
}

static Ref tuple_arguments(Check *s, Token *site, Extras *extra) {
    Field *fields = allocate((size_t)extra->count * sizeof(*fields));
    for (int j = 0; j < extra->count; ++j) {
        Extra item = extra->items[j];
        fields[j] = (Field){.name = item.name, .type = item.value.type};
    }
    Type type = tuple_type(site, fields, extra->count);
    int size = value_slots(type);
    int dst = slots(s, site, size);
    if (!extra->count) emit(s, site, CONSTANT, dst, 0, 0, 0);
    Field *layout = record(type)->fields;
    for (int j = 0; j < extra->count; ++j) {
        Extra item = extra->items[j];
        int offset = layout[j].offset;
        emit(s, item.site, COPY, dst + offset, item.value.slot, 0, item.value.type);
        if (!item.origin) continue;
        if (!extra->origins) extra->origins = allocate((size_t)size * sizeof(uint16_t));
        for (int k = 0; k < value_slots(item.value.type); ++k) extra->origins[offset + k] = item.origin + k;
    }
    return reference(dst, type);
}

Ref finish_arguments(Check *s, Function *f, Token *site, Extras *extra, int index, Type *bindings) {
    if (f->params[index].rest != TYPED_REST) return tuple_arguments(s, site, extra);
    if (!extra->type) {
        Node empty = {.kind = ARRAY, .token = site};
        extra->type = argument_context(f, index, bindings, &empty);
        if (!extra->type) error(site, "cannot infer the element type of an empty argument list");
        if (f->scheme) check_argument(s, f, index, extra->type, bindings, site);
    }
    if (extra->count == 1 && extra->items[0].list) {
        if (extra->items[0].origin) {
            extra->origins = allocate(sizeof(uint16_t));
            *extra->origins = extra->items[0].origin;
        }
        return extra->items[0].value;
    }
    int dst = slots(s, site, 1);
    if (!extra->count) {
        if (row_record(extra->type)) {
            Instruction *make = emit(s, site, NEW_LIST, dst, 0, 0, 0);
            row_creation(s, make, row_record(extra->type), 0, 0);
        } else emit(s, site, NEW_LIST, dst, 0, 0, extra->type);
        return reference(dst, extra->type);
    }
    Record *row = row_record(extra->type);
    int size = 0;
    for (int j = 0; j < extra->count; ++j) size += value_slots(extra->items[j].value.type);
    int base = slots(s, site, size), at = base;
    uint64_t spreads = 0;
    for (int j = 0; j < extra->count; ++j) {
        Extra item = extra->items[j];
        if (item.list) spreads |= UINT64_C(1) << j;
        emit(s, item.site, COPY, at, item.value.slot, 0, item.value.type);
        at += value_slots(item.value.type);
    }
    uint64_t capacity = spreads ? UINT32_MAX : (unsigned)extra->count;
    Type storage = row ? extra->type & 255 : extra->type;
    uint64_t info = (capacity << 32) | ((unsigned)extra->count << 8) | storage;
    Instruction *op = emit(s, site, STACK_ARGS, dst, base, 0, info);
    op->spreads = spreads;
    if (row) {
        op->contract = row;
        op->pack_layout = row_layout_data(s, site, row, ROW_DEFAULT);
    }
    extra->stack = allocate(sizeof(StackUse));
    *extra->stack = (StackUse){op, NULL, s->handler, s->handled, s->instance->stack_args};
    s->instance->stack_args = extra->stack;
    if (s->program->contexts) context_binding(s, ALLOC_SLOT);
    return reference(dst, extra->type);
}
