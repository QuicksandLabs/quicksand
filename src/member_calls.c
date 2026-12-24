#include "check.h"

typedef struct {
    Module *module;
    Token *site;
    Ref *args;
    int count;
    unsigned code;
    Function *best;
    bool verify, tied, hidden;
    int hint;
    Type suggested;
} Candidates;

static bool fits_operands(Function *f, Ref *args, int count) {
    if (f->count != count) return false;
    for (int j = 0; j < count; ++j) {
        Type target = member_parameter(f, args[0].type, j);
        if (!target || !args[j].type) continue;
        if (!j && f->receiver) target |= args[j].type & TAINT;
        if (!type_concrete_subtype(args[j].type, target)) return false;
    }
    return true;
}

static bool more_specific(Function *a, Function *b, Type receiver) {
    bool strict = false;
    for (int j = 0; j < a->count; ++j) {
        Type x = member_parameter(a, receiver, j), y = member_parameter(b, receiver, j);
        if (x == y) continue;
        if (!x || (y && !type_concrete_subtype(x, y))) return false;
        strict = true;
    }
    return strict;
}

static void consider(Candidates *set, Function *entry) {
    if (!entry || !operator_function(entry) || entry->member->code != set->code) return;
    for (Function *f = entry; f; f = f->member->overload) {
        if (f == set->best || !fits_operands(f, set->args, set->count)) continue;
        if (f->module != set->module && private_name(f->name)) {
            set->hidden = true;
            continue;
        }
        if (set->hint) {
            Type t = member_parameter(f, set->args[0].type, set->hint - 1);
            if (t && !integer(t) && !floating(t) && !string(t)) continue;
            if (set->best && t != set->suggested) set->tied = true;
            set->suggested = t;
            set->best = f;
            continue;
        }
        if (set->verify) {
            if (!more_specific(set->best, f, set->args[0].type))
                error(set->site, "ambiguous operator '%s' for these operand types", set->site->text);
        } else if (!set->best || more_specific(f, set->best, set->args[0].type)) set->best = f;
        else if (!more_specific(set->best, f, set->args[0].type)) set->tied = true;
    }
}

static Record *operand_record(Type type) {
    Record *r = record(type);
    return r && r->module && !r->tag_type && !r->view_of && !r->capability ? r : NULL;
}

static void candidates(Candidates *set, Token *name) {
    Module *seen[MAX_FILES];
    int count = 0;
    for (int j = 0; j < set->count; ++j) {
        for (Record *r = operand_record(set->args[j].type); r; r = r->base) {
            if (!j) consider(set, declared_method(r, name));
            if (set->code >= ITEM_GET) continue;
            int k = 0;
            while (k < count && seen[k] != r->module) ++k;
            if (k == count) {
                seen[count++] = r->module;
                consider(set, resolve(r->module, name));
            }
        }
    }
}

static Function *select_operation(Module *module, Token *site, unsigned code, Ref *args, int count) {
    const char *text = operator_name(code);
    if (!text) return NULL;
    Token name = {.text = (char *)text, .length = (uint32_t)strlen(text), .kind = NAME};
    Candidates set = {.module = module, .site = site, .code = code, .args = args, .count = count};
    candidates(&set, &name);
    if (set.tied) {
        set.verify = true;
        candidates(&set, &name);
    }
    if (!set.best && set.hidden) error(site, "private operator '%s'", text);
    return set.best;
}

static Type argument_hint(Check *s, unsigned code, Ref *args, int count, int index) {
    const char *text = operator_name(code);
    if (!text) return UNKNOWN;
    Token name = {.text = (char *)text, .length = (uint32_t)strlen(text), .kind = NAME};
    Candidates set = {.module = s->module, .code = code, .args = args, .count = count, .hint = index + 1};
    candidates(&set, &name);
    if (set.tied) return UNKNOWN;
    Type hint = set.suggested;
    return integer(hint) || floating(hint) || string(hint) ? hint : UNKNOWN;
}

Type operation_hint(Check *s, unsigned code, Type peer, bool left) {
    if (!operand_record(peer)) return UNKNOWN;
    int position = left != (code == CONTAINS);
    Ref args[2] = {0};
    args[position].type = peer;
    Type hint = argument_hint(s, code, args, 2, 1 - position);
    if (hint) return hint;
    if (code == GT || code == LE) return operation_hint(s, LT, peer, !left);
    if (code == GE) return operation_hint(s, LT, peer, left);
    if (code == NE) return operation_hint(s, EQ, peer, left);
    return UNKNOWN;
}

static Ref apply_operation(Check *s, Token *site, Function *f, Ref *args) {
    Node syntax = {.token = site};
    Ref self = f->receiver ? args[0] : (Ref){0};
    for (int j = f->receiver != NULL; j < f->count; ++j) {
        if (linear(args[j].type)) error(site, "an operator cannot consume a linear argument here");
        Record *r = record(list_leaf(f->params[j].type));
        if (r && r->view_of) error(site, "an operator cannot erase a dynamic argument");
    }
    return invoke_values(s, &syntax, f, self, args + (f->receiver != NULL));
}

Ref named_operation(Check *s, Node *n, Ref receiver, Function *f) {
    Ref args[MAX_ARGS] = {0};
    int count = 0;
    if (receiver.type) args[count++] = receiver;
    int total = count;
    for (Node *arg = n->b; arg; arg = arg->next) {
        if (total == MAX_ARGS) error(arg->token, "too many operator arguments");
        ++total;
    }
    for (Node *arg = n->b; arg; arg = arg->next) {
        if (arg->name || arg->mode) error(arg->token, "operator overloads take positional arguments");
        Type hint = UNKNOWN;
        if (literal(arg->a)) {
            if (receiver.type) hint = argument_hint(s, f->member->code, args, total, count);
            else if (!f->member->overload && f->count == total) hint = f->params[count].type;
        }
        Ref v = value(s, arg->a, hint);
        if (arg->next && (v.type & LIST)) v = snapshot(s, arg->token, v, false);
        args[count++] = v;
    }
    if (receiver.type) {
        Function *method = select_operation(s->module, n->token, f->member->code, args, count);
        if (!method) error(n->token, "no matching overload for '%s'", f->name->text);
        return apply_operation(s, n->token, method, args);
    }
    Candidates set = {.module = s->module, .site = n->token, .code = f->member->code, .args = args, .count = count};
    consider(&set, f);
    if (set.tied) {
        set.verify = true;
        consider(&set, f);
    }
    if (!set.best) error(n->token, "no matching overload for '%s'", f->name->text);
    return apply_operation(s, n->token, set.best, args);
}

static Function *choose_user_operation(Module *module, Token *t, unsigned code, Ref a, Ref b,
                                       Ref *args, bool *negate) {
    args[0] = a;
    args[1] = b;
    int count = b.type ? 2 : 1;
    if (code == CONTAINS) {
        args[0] = b;
        args[1] = a;
    }
    Function *f = select_operation(module, t, code, args, count);
    *negate = code == CONTAINS && is(t, "not");
    if (!f && (code == NE || code == GT || code == LE || code == GE)) {
        if (code == GT || code == LE) {
            args[0] = b;
            args[1] = a;
        }
        *negate = code != GT;
        f = select_operation(module, t, code == NE ? EQ : LT, args, count);
    }
    return f;
}

Function *typed_operator_candidate(Module *module, Token *site, Operator op, Type left, Type right,
                                   Type *arguments) {
    bool negate;
    Ref args[2];
    Function *f = choose_user_operation(module, site, op, reference(0, left), reference(0, right), args, &negate);
    arguments[0] = args[0].type;
    arguments[1] = args[1].type;
    return f;
}

Function *typed_index_candidate(Module *module, Token *site, Type receiver, const Type *indices,
                                Node *const *literals, unsigned count, bool write, Type *arguments) {
    if (count <= (unsigned)write || count >= MAX_ARGS || !operand_record(receiver)) return NULL;
    Ref args[MAX_ARGS] = {reference(0, receiver)};
    Check lookup = {.module = module};
    for (unsigned j = 0; j < count; ++j) {
        Type actual = indices[j];
        if (literals[j]) {
            if ((!write || j + 1 < count) && literals[j]->kind == UNARY)
                error(literals[j]->token, "negative literal in an operator index");
            Type hint = argument_hint(&lookup, write ? ITEM_SET : ITEM_GET, args, (int)count + 1, (int)j + 1);
            actual = parse_literal(literals[j], hint, UNKNOWN).type;
        }
        if (!actual) return NULL;
        if ((!write || j + 1 < count) && linear(actual)) error(site, "a linear value cannot be an index");
        args[j + 1] = reference(0, actual);
    }
    Function *f = select_operation(module, site, write ? ITEM_SET : ITEM_GET, args, (int)count + 1);
    for (unsigned j = 0; j <= count; ++j) arguments[j] = args[j].type;
    return f;
}

Type declared_operator_result(Module *module, Token *site, Operator op, Type left, Type right) {
    Type arguments[2];
    Function *f = typed_operator_candidate(module, site, op, left, right, arguments);
    if (!f || f->scheme || f->result_names || f->targets || f->implicit || f->owner) return UNKNOWN;
    Type result = f->result;
    if (!(integer(result) || floating(result) || string(result) || unqualified(result) == BOOL))
        return UNKNOWN;
    if (op >= EQ && op <= GE) {
        if (unqualified(result) != BOOL) return UNKNOWN;
        result |= (left | right) & TAINT;
    }
    return result;
}

static Ref contains_method(Check *s, Token *t, Ref item, Ref collection) {
    Record *r = record(collection.type);
    if (!r || r->view_of || r->capability || r->callable) return (Ref){0};
    Token name = *t;
    name.text = "contains";
    name.length = 8;
    Function *f = find_method(r, &name);
    if (!f || operator_function(f) || updates_receiver(f) || f->count != 2 || (f->module != s->module && private_name(f->name)))
        return (Ref){0};
    Node syntax = {.token = t};
    Ref result = invoke_values(s, &syntax, f, collection, &item);
    if (result.type == NEVER) return result;
    if (unqualified(result.type) != BOOL) error(t, "a contains method used by 'in' must return bool");
    result.type |= (item.type | collection.type) & TAINT;
    return is(t, "not") ? math_op(s, t, NOT, result, (Ref){0}) : result;
}

Ref user_operation(Check *s, Token *t, unsigned code, Ref a, Ref b) {
    Ref args[2];
    bool negate;
    Function *f = choose_user_operation(s->module, t, code, a, b, args, &negate);
    if (!f && code == CONTAINS) {
        Ref found = contains_method(s, t, a, b);
        if (found.type) return found;
    }
    if (!f) {
        if (code == EQ || code == NE || code >= UPDATE_BASE) return (Ref){0};
        if (code == LT && (is(t, "sort") || is(t, "sorted")))
            error(t, "sorting %s requires a total order with operator <", type_string(a.type));
        if (!b.type) error(t, "operator '%s' is not defined for %s", t->text, type_string(a.type));
        error(t, "operator '%s' is not defined for %s and %s", t->text, type_string(a.type), type_string(b.type));
    }
    Ref result = apply_operation(s, t, f, args);
    if (result.type == NEVER) return result;
    if (code >= UPDATE_BASE && a.type != result.type) {
        Record *base = record(result.type);
        if (!base || !derives(record(a.type), base)) error(t, "invalid compound receiver");
        Ref full = snapshot(s, t, a, false);
        if (base->count) emit(s, t, COPY, full.slot, result.slot, 0, result.type);
        if (record(full.type)->constrained) check_object(s, t, full, NULL);
        return full;
    }
    if (code == CONTAINS || (code >= EQ && code <= GE)) {
        if (unqualified(result.type) != BOOL) error(t, "comparison operator must return bool");
        result.type |= (a.type | b.type) & TAINT;
    }
    return negate ? math_op(s, t, NOT, result, (Ref){0}) : result;
}

Function *find_property_declaration(Record *r, Token *name, unsigned code) {
    if (!r || !name) return NULL;
    if (r->interface) {
        for (TypeMember *m = r->interface->members; m; m = m->next) {
            Function *f = m->signature;
            if (accessor(f) && f->member->code == code && is(name, f->member->source->text))
                return f;
        }
        return NULL;
    }
    for (Record *base = r; base; base = base->base) {
        for (Function *f = base->properties; f; f = f->member->next_property)
            if (f->member->code == code && is(name, f->member->source->text)) return f;
    }
    return NULL;
}

static Function *property(Record *r, Token *name, unsigned code) {
    Function *f = find_property_declaration(r, name, code);
    return f && r->interface ? interface_method(r, f->name) : f;
}

static void visible(Check *s, Token *site, Function *f) {
    if (private_name(f->name) && f->module != s->module)
        error(site, "private property '%s'", site->text);
}

Ref read_member(Check *s, Node *n) {
    Token *name = n->name;
    Node *source = n->a;
    Ref projection = read_row_member(s, n);
    if (projection.type) return projection;
    if (s->contract == P_INVARIANT && source->kind == IDENT && is(source->token, "this")) {
        Variable *self = lookup(s, source->token, false);
        Variable *field = lookup(s, name, false);
        if (self && field && field->owner == self) return lookup(s, name, true)->ref;
    }
    if (s->receiver && !s->receiver->immutable && source->kind == IDENT &&
        lookup(s, source->token, false) == s->receiver) {
        Ref self = s->receiver->ref;
        Record *owner = record(self.type);
        if (!property(owner, name, PROPERTY_GET) && !property(owner, name, PROPERTY_SET)) {
            Ref field = field_value(s, self, name);
            read_field(s, name, field);
            return field;
        }
    }
    if (s->program->has_views) {
        Variable *list = source->kind == INDEX ? named_view_list(s, source->a) : NULL;
        Variable *v = source->kind == IDENT ? lookup(s, source->token, false) : NULL;
        Ref dynamic = list ? read_view(s, source, list) : dynamic_receiver(s, v);
        if (dynamic.type) {
            Record *base = record(dynamic.type)->view_of;
            Function *f = property(base, name, PROPERTY_GET);
            if (f && !private_name(f->name)) {
                if (!list) lookup(s, source->token, true);
                return invoke_values(s, n, f, dynamic, NULL);
            }
            if (list || dynamic.type == v->ref.type)
                error(name, "dynamic borrow cannot escape, no public getter for '%s'", name->text);
        }
    }
    Ref base = value(s, source, UNKNOWN);
    Record *r = record(base.type);
    Function *getter = property(r, name, PROPERTY_GET);
    if (getter) {
        visible(s, name, getter);
        return invoke_values(s, n, getter, base, NULL);
    }
    if (property(r, name, PROPERTY_SET)) error(name, "write-only property '%s'", name->text);
    return field_value(s, base, name);
}

void commit_receiver(Check *s, Token *site, Variable *root, Ref target, Ref result) {
    Record *receiver = record(result.type);
    if (!receiver || !derives(record(target.type), receiver)) error(site, "invalid receiver update");
    while (root->owner) root = root->owner;
    emit(s, site, MUTATE_BINDING, root->ref.slot, 0, 0, 0);
    if (receiver->count) emit(s, site, COPY, target.slot, result.slot, 0, result.type);
    if (target.type != result.type && record(target.type)->constrained)
        check_object(s, site, target, NULL);
}

bool write_member(Check *s, Node *n, Variable *root, Ref target) {
    Node *place = n->a;
    Record *r = record(target.type);
    Function *setter = property(r, place->name, PROPERTY_SET);
    Function *getter = property(r, place->name, PROPERTY_GET);
    if (!setter) {
        if (getter) error(place->name, "read-only property '%s'", place->name->text);
        return false;
    }
    visible(s, place->name, setter);
    if (root == s->receiver && root->ref.slot == target.slot && root->ref.type == target.type)
        observe_receiver(s, place->name);
    Ref input;
    if (n->kind == UPDATE) {
        if (!getter) error(place->name, "write-only property '%s'", place->name->text);
        visible(s, place->name, getter);
        Ref old = invoke_values(s, place, getter, target, NULL);
        if (old.type == NEVER) error(place->name, "property has no success value");
        input = assign_operand(s, n, old);
    } else input = value(s, n->b, member_parameter(setter, target.type, 1));
    if (linear(input.type)) error(place->name, "a property cannot consume a linear argument");
    Ref result = invoke_values(s, place, setter, target, &input);
    commit_receiver(s, place->name, root, target, result);
    return true;
}

static int indices(Check *s, Node *n, Ref base, Ref *args, bool write, bool update) {
    args[0] = base;
    int total = 1 + write;
    for (Node *index = n->b; index; index = index->next) {
        if (total == MAX_ARGS) error(index->token, "too many indices");
        ++total;
    }
    int count = 1;
    for (Node *index = n->b; index; index = index->next) {
        if (index->kind == UNARY && literal(index)) error(index->token, "negative literal in an operator index");
        Type hint = UNKNOWN;
        if (literal(index)) {
            if (update) hint = argument_hint(s, ITEM_GET, args, total - 1, count);
            if (!hint) hint = argument_hint(s, write ? ITEM_SET : ITEM_GET, args, total, count);
        }
        Ref v = value(s, index, hint);
        if (linear(v.type)) error(index->token, "a linear value cannot be an index");
        if ((index->next || write) && (v.type & LIST)) v = snapshot(s, index->token, v, false);
        args[count++] = v;
    }
    return count;
}

static Ref get_item(Check *s, Node *n, Ref *args, int count) {
    Function *f = select_operation(s->module, n->token, ITEM_GET, args, count);
    if (!f) error(n->token, "no matching get operator [] on %s", type_string(args[0].type));
    return apply_operation(s, n->token, f, args);
}

Ref read_indices(Check *s, Node *n, Ref receiver) {
    Ref args[MAX_ARGS] = {0};
    int count = indices(s, n, receiver, args, false, false);
    return get_item(s, n, args, count);
}

void write_indices(Check *s, Node *n, Variable *root, Ref base) {
    Node *place = n->a;
    Ref args[MAX_ARGS] = {0};
    int count = indices(s, place, base, args, true, n->kind == UPDATE);
    if (n->kind == UPDATE) {
        Ref old = get_item(s, place, args, count);
        if (old.type == NEVER) error(place->token, "index has no success value");
        args[count] = assign_operand(s, n, old);
    } else {
        Type hint = literal(n->b) ? argument_hint(s, ITEM_SET, args, count + 1, count) : UNKNOWN;
        args[count] = value(s, n->b, hint);
    }
    Function *f = select_operation(s->module, place->token, ITEM_SET, args, count + 1);
    if (!f) error(place->token, "no matching set operator [] on %s", type_string(base.type));
    Ref result = apply_operation(s, place->token, f, args);
    commit_receiver(s, place->token, root, base, result);
}
