#include "check.h"
#include "arguments.h"

static Type hint_type(Check *s, Node *n, Token *counter, Type index);

static bool accepted_hint(TypeBindings bindings, Type pattern, Type type) {
    if (!type || type == NEVER || list_depth(type) < list_depth(pattern)) return false;
    for (unsigned j = 0; j < bindings.scheme->count; ++j) {
        Type found = pattern_argument(pattern, type, j);
        if (!found) continue;
        if (bindings.args[j] && bindings.args[j] != found) return false;
        bindings.args[j] = found;
    }
    return true;
}

static bool complete_hint(TypeBindings bindings) {
    for (unsigned j = 0; j < bindings.scheme->count; ++j)
        if (!bindings.args[j]) return false;
    return true;
}

static bool argument_hints(Check *s, TypeBindings bindings, Function *f, Node *args, Token *counter, Type index) {
    int first = instance_method(f) ? 1 : 0;
    int pos = first;
    for (Node *arg = args; arg; arg = arg->next) {
        if (arg->a->kind == SPREAD) return false;
        int slot = pos++;
        if (arg->name) {
            slot = first;
            while (slot < f->count && !is(arg->name, f->params[slot].name->text)) ++slot;
        }
        if (slot >= f->count || f->params[slot].rest) return false;
        uint32_t shape = f->params[slot].shape;
        if (shape & SHAPE_VARIABLE) {
            Node *expr = arg->a;
            uint32_t units = 0;
            if (expr->kind == ARRAY) {
                for (Node *item = expr->a; item; item = item->next) ++units;
            } else if (expr->kind == IDENT) {
                Variable *v = lookup(s, expr->token, false);
                if (v) units = v->ref.shape;
            } else if (expr->kind == LITERAL && expr->token->kind == STRING) units = expr->token->length;
            if (!units) return false;
            Type *value = bindings.args + (shape & ~SHAPE_VARIABLE);
            if (*value && *value != (units | SIZE_ARGUMENT)) return false;
            *value = units | SIZE_ARGUMENT;
        }
        TypePattern param = f->scheme->parameters[slot];
        Type pattern = param.variable ? param.variable : param.application;
        if (!pattern || (arg->a->kind == ARRAY && !arg->a->a) || empty_table(arg->a)) continue;
        Type type = hint_type(s, arg->a, counter, index);
        if (!accepted_hint(bindings, pattern, type)) return false;
    }
    return true;
}

static bool root_name(Node *expr, Token *name) {
    return expr->kind == IDENT && is(expr->token, name->text);
}

static bool model_uses(Check *s, Record *model, TypeBindings bindings, Token *name, Node *start, Token *counter, Type index) {
    for (Node *n = start; n; n = n->next) {
        if (n->kind == RETURN || n->kind == BREAK || n->kind == CONTINUE) break;
        if (n->kind == ASSIGN && root_name(n->a, name)) break;
        if (n->kind == EACH && !counter && n->d->kind == BLOCK && !is(n->name, name->text)) {
            Type source = hint_type(s, n->b, NULL, 0);
            Type item = n->b->kind == RANGE ? hint_type(s, n->b->a, NULL, 0) :
                        sequence(source) ? element(source) : table_type(source) ? table_key(source) : UNKNOWN;
            if (model_uses(s, model, bindings, name, n->d->a, n->name, item)) return true;
        }
        Node *call = n->kind == EVAL ? n->a : n->kind == ASSIGN ? n->b : NULL;
        if (call && call->kind == METHOD && call->b && root_name(call->a, name)) {
            Function *method = find_method(model, call->name);
            if (!method || operator_function(method)) continue;
            if (!argument_hints(s, bindings, method, call->b, counter, index)) return false;
        } else {
            bool append = call && call->kind == METHOD && is(call->name, "append") && call->b && !call->b->next;
            Node *field = append ? call->a : n->kind == ASSIGN ? n->a : NULL;
            if (!field || field->kind != FIELD || !root_name(field->a, name)) continue;
            int at = lookup_field(model, field->name);
            if (at < 0 || !open_type(model->fields[at].type)) continue;
            Type type = hint_type(s, append ? call->b->a : n->b, counter, index);
            if (append && type) type = list_type(call->token, type);
            if (!accepted_hint(bindings, model->fields[at].type, type)) return false;
        }
        if (complete_hint(bindings)) return true;
    }
    return false;
}

static Type model_hint(Check *s, Node *n, Record *model, Token *counter, Type index, Node *binding) {
    Function *f = model->constructor ? model->constructor : record_signature(model);
    Scheme *scheme = f->scheme;
    if (binding) {
        bool lacks_type = false;
        for (unsigned j = 0; j < scheme->count; ++j) lacks_type |= scheme->formals[j].anchor < 0;
        for (Node *arg = n->b; arg && !lacks_type; arg = arg->next)
            lacks_type = (arg->a->kind == ARRAY && !arg->a->a) || empty_table(arg->a);
        if (!lacks_type) return UNKNOWN;
    }
    TypeBindings bindings = {scheme, allocate(scheme->count * sizeof(Type))};
    if (!argument_hints(s, bindings, f, n->b, counter, index)) return UNKNOWN;
    if (!complete_hint(bindings)) {
        if (!binding || !model_uses(s, model, bindings, binding->a->token, binding->next, NULL, UNKNOWN)) return UNKNOWN;
    } else if (binding) return UNKNOWN;
    return apply_type(n->token, model, bindings.args, scheme->count);
}

static Type hint_type(Check *s, Node *n, Token *counter, Type index) {
    if (!n) return UNKNOWN;
    if (literal(n)) return parse_literal(n, UNKNOWN, UNKNOWN).type;
    if (n->kind == CAST) return concrete_type(s, n->token, n->type);
    if (counter && n->kind == IDENT && is(n->token, counter->text)) return index;
    if (n->kind == CALL && n->a->kind == IDENT) {
        Type type = n->a->type ? concrete_type(s, n->a->token, n->a->type) : type_name(n->a->token->text);
        if (type) return type;
        Record *r = find_record(s->module, n->a->token);
        if (generic_record(r)) return model_hint(s, n, r, counter, index, NULL);
        if (r) return r->type;
    }
    if (n->kind == INDEX) {
        Type type = stored_type(s, n->a);
        if (row_record(type)) return element(type);
    }
    if (n->kind == TUPLE) {
        Field *fields = allocate(MAX_ARGS * sizeof(*fields));
        int count = 0;
        for (Node *arg = n->a; arg; arg = arg->next) {
            Type type = hint_type(s, arg->a, counter, index);
            if (!type || type == NEVER || count == MAX_ARGS) return UNKNOWN;
            fields[count++] = (Field){.type = type, .name = arg->name};
        }
        if (count) return tuple_type(n->token, fields, count);
    }
    if (n->kind == ARRAY && n->a) {
        Type item = hint_type(s, n->a, counter, index);
        if (item) return list_type(n->token, item);
    }
    if (n->kind == TABLE_LITERAL) {
        if (n->type) return concrete_type(s, n->token, n->type);
        if (!n->a) return UNKNOWN;
        Type key = hint_type(s, n->a->a, counter, index);
        Type item = hint_type(s, n->a->b, counter, index);
        if (key && (item || !n->a->b)) return checked_table(n->token, key, item, n->mode >= BUILD_FLAT_DICT);
    }
    return stored_type(s, n);
}

static Type infer_use(Check *s, Node *start, Node *init, Token *name, Token *counter, Type item) {
    bool map = init->mode == BUILD_DICT || init->mode == BUILD_FLAT_DICT;
    for (Node *n = start; n; n = n->next) {
        if (n->kind == EACH && !counter && n->d->kind == BLOCK) {
            Type source = hint_type(s, n->b, NULL, 0);
            Type type = n->b->kind == RANGE ? hint_type(s, n->b->a, NULL, 0) :
                        sequence(source) ? element(source) : table_type(source) ? table_key(source) : UNKNOWN;
            Type result = infer_use(s, n->d->a, init, name, n->name, type);
            if (result) return result;
        }
        bool flat = init->mode >= BUILD_FLAT_DICT;
        if (n->kind == ASSIGN && n->a->kind == IDENT && is(n->a->token, name->text)) return UNKNOWN;
        if (n->kind == ASSIGN && n->a->kind == INDEX && n->a->a->kind == IDENT &&
            is(n->a->a->token, name->text) && init->kind == TABLE_LITERAL && map) {
            Type key = hint_type(s, n->a->b, counter, item);
            Type value_type = hint_type(s, n->b, counter, item);
            if (key && value_type) return checked_table(init->token, key, value_type, flat);
        }
        if (n->kind != EVAL || n->a->kind != METHOD) continue;
        Node *call = n->a;
        if (call->a->kind != IDENT || !is(call->a->token, name->text) || !call->b) continue;
        Type input = hint_type(s, call->b->a, counter, item);
        if (!input) continue;
        if (init->kind == ARRAY) {
            if (is(call->name, "append")) return list_type(init->token, input);
            if (is(call->name, "extend") && (input & LIST)) return input;
        } else if (is(call->name, "add") && !map)
            return checked_table(init->token, input, UNKNOWN, flat);
        else if (is(call->name, "update") && table_type(input)) return input;
    }
    return UNKNOWN;
}

Type collection_hint(Check *s, Node *assignment) {
    Node *init = assignment->b;
    if (s->program->has_models && init->kind == CALL && init->a->kind == IDENT && !init->a->type) {
        Record *model = find_record(s->module, init->a->token);
        if (generic_record(model)) return model_hint(s, init, model, NULL, UNKNOWN, assignment);
    }
    if ((init->kind != ARRAY && init->kind != TABLE_LITERAL) || init->a || init->type) return UNKNOWN;
    return infer_use(s, assignment->next, init, assignment->a->token, NULL, UNKNOWN);
}
