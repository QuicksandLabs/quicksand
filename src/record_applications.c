#include "check.h"
#include <string.h>

typedef struct Applications {
    Program *program;
    Scheme *scheme;
    Function *signature;
    Record **table;
    unsigned count, capacity;
    bool ready, validating;
} Applications;

void declare_model(Program *program, Record *model) {
    Applications *family = allocate(sizeof(*family));
    program->has_models = true;
    family->program = program;
    RecordApplication *a = model->application = allocate(sizeof(*a));
    a->model = model;
    a->family = family;
    a->open = true;
}

void define_model(Record *model, Scheme *scheme) {
    Applications *family = model->application->family;
    if (family->scheme) error(model->name, "duplicate generic declaration");
    family->scheme = scheme;
}

Scheme *model_scheme(Record *model) {
    return model->application->family->scheme;
}

Function *record_signature(Record *model) {
    Applications *family = model->application->family;
    if (family->signature) return family->signature;
    Function *f = family->signature = allocate(sizeof(*f));
    Scheme *scheme = f->scheme = family->scheme;
    f->module = model->module;
    f->name = model->name;
    f->count = model->count;
    f->params = allocate((size_t)f->count * sizeof(Param));
    scheme->parameters = allocate((size_t)f->count * sizeof(TypePattern));
    for (int j = 0; j < f->count; ++j) {
        Field field = model->fields[j];
        TypePattern *param = scheme->parameters + j;
        f->params[j] = (Param){.name = field.name, .shape = field.shape};
        if ((field.type & TYPE_VARIABLE) && !pointer_type(field.type)) param->variable = field.type;
        else if (open_type(field.type)) param->application = field.type;
        else f->params[j].type = field.type;
    }
    return f;
}

Scheme *method_scheme(Record *model) {
    Scheme *source = model_scheme(model);
    Scheme *copy = allocate(sizeof(*copy));
    copy->count = source->count;
    copy->dependent = true;
    size_t bytes = copy->count * sizeof(Formal);
    copy->formals = allocate(bytes);
    memcpy(copy->formals, source->formals, bytes);
    for (unsigned j = 0; j < copy->count; ++j) copy->formals[j].anchor = 0;
    return copy;
}

static Record **position(Applications *family, const Type *types, unsigned count) {
    unsigned key = count;
    for (unsigned j = 0; j < count; ++j) key = (key ^ types[j]) * 16777619u;
    unsigned mask = family->capacity - 1;
    unsigned index = (key ^ (key >> 16)) & mask;
    while (family->table[index]) {
        RecordApplication *item = family->table[index]->application;
        if (count == item->count && !memcmp(types, item->arguments, count * sizeof(Type))) break;
        index = (index + 1) & mask;
    }
    return family->table + index;
}

static void grow(Applications *family) {
    unsigned old = family->capacity;
    Record **table = family->table;
    family->capacity = old ? old * 2 : 8;
    family->table = allocate(family->capacity * sizeof(Record *));
    for (unsigned j = 0; j < old; ++j) {
        if (!table[j]) continue;
        RecordApplication *item = table[j]->application;
        *position(family, item->arguments, item->count) = table[j];
    }
}

static void check_count(Token *site, Record *model, unsigned count) {
    Scheme *scheme = model_scheme(model);
    if (scheme && count != scheme->count)
        error(site, "%s expects %u type arguments, got %u", model->name->text, scheme->count, count);
}

static void complete(Record *r) {
    RecordApplication *a = r->application;
    if (a->active || r->defined) return;
    Record *model = a->model;
    Applications *family = a->family;
    Token *site = a->site;
    Scheme *scheme = family->scheme;
    check_count(site, model, a->count);
    for (unsigned j = 0; j < a->count; ++j) {
        Type type = a->arguments[j];
        Formal *formal = scheme->formals + j;
        if (open_type(type)) continue;
        if ((type & SIZE_ARGUMENT) && (formal->bound || formal->by_type))
            error(site, "generic '%s' requires a type, got a size", formal->name->text);
        if (!(type & SIZE_ARGUMENT) && formal->dimension)
            error(site, "generic '%s' requires a size, got a type", formal->name->text);
    }
    if (a->open) return;
    if (++family->program->record_depth > MAX_DEPTH) error(site, "recursive generic record expansion");
    a->active = true;
    r->plain = model->plain;
    r->dataclass = model->dataclass;
    r->row_layout = model->row_layout;
    r->reorder = model->reorder;
    r->tag_type = model->tag_type;
    r->packed = model->packed;
    r->fixed_tag = model->fixed_tag;
    r->constructor = model->constructor;
    r->properties = model->properties;
    r->implements = model->implements;
    r->invariants = model->invariants;
    r->self = model->self;
    r->constrained = model->constrained;
    r->method_count = model->method_count;
    r->count = model->count;
    r->fields = allocate((size_t)r->count * sizeof(Field));
    TypeBindings bindings = {scheme, a->arguments};
    for (int j = 0; j < r->count; ++j) {
        Field field = model->fields[j];
        if (model->tag_type) field.type = apply_type(site, record(field.type), a->arguments, a->count);
        else field.type = instantiate_type(field.name, field.type, bindings);
        if (field.shape & SHAPE_VARIABLE) {
            Type size = a->arguments[field.shape & ~SHAPE_VARIABLE];
            if (!(size & SIZE_ARGUMENT)) error(site, "a fixed array requires a size argument");
            field.shape = size & ~SIZE_ARGUMENT;
        }
        if (!field.type) error(field.name, "cannot infer a generic field type");
        if (field.shape && !string(field.type)) {
            Type elem = element(field.type);
            if (!integer(elem) && !floating(elem) && unqualified(elem) != BOOL)
                error(site, "fixed array field '%s' requires a scalar element", field.name->text);
        }
        r->fields[j] = field;
    }
    r->defined = true;
    a->active = false;
    --family->program->record_depth;
}

static void validate(Record *r) {
    RecordApplication *a = r->application;
    if (!r->defined || a->checked) return;
    a->checked = true;
    Program *program = a->family->program;
    Scheme *scheme = a->family->scheme;
    Check check = {.program = program, .module = r->module, .call_depth = -1};
    for (unsigned j = 0; j < a->count; ++j)
        if (!(a->arguments[j] & SIZE_ARGUMENT))
            require_type(&check, scheme->formals[j].bound, a->arguments[j], a->site);
    if (r->implements) check_implementation(program, r);
}

static void anchor_fields(Record *r) {
    Scheme *scheme = model_scheme(r);
    for (int j = 0; j < r->count; ++j)
        anchor_pattern(scheme, r->fields[j].name, r->fields[j].type, j);
}

static void prepare_union(Record *r) {
    Scheme *scheme = model_scheme(r);
    for (int j = 0; j < r->count; ++j) {
        Record *variant = record(r->fields[j].type);
        anchor_fields(variant);
        Scheme *signature = model_scheme(variant);
        for (unsigned k = 0; k < scheme->count; ++k) {
            Formal *formal = scheme->formals + k;
            formal->by_type |= signature->formals[k].by_type;
            formal->dimension |= signature->formals[k].dimension;
            if (formal->by_type && formal->dimension)
                error(variant->name, "a generic type cannot also be a size");
        }
        variant->application->family->ready = true;
    }
}

void prepare_models(Program *program) {
    for (Module *m = program->modules; m; m = m->next) {
        for (Record *r = m->records; r; r = r->next) {
            if (!generic_record(r)) continue;
            if (!r->defined || !model_scheme(r)) error(r->name, "incomplete generic record declaration");
            if (r->tag_type) prepare_union(r);
            else anchor_fields(r);
            r->application->family->ready = true;
        }
    }
    unsigned count;
    Record *const *types = record_types(&count);
    for (unsigned j = 0; j < count; ++j)
        if (types[j]->application && !generic_record(types[j])) complete(types[j]);
    types = record_types(&count);
    for (unsigned j = 0; j < count; ++j)
        if (generic_record(types[j])) types[j]->application->family->validating = true;
    for (unsigned j = 0; j < count; ++j)
        if (types[j]->application && !types[j]->application->open) {
            value_slots(types[j]->type);
            validate(types[j]);
        }
}

Type apply_type(Token *site, Record *model, const Type *types, unsigned count) {
    check_count(site, model, count);
    Applications *family = model->application->family;
    bool open = false;
    unsigned height = 1;
    for (unsigned j = 0; j < count; ++j) {
        Type t = types[j];
        if (t & SIZE_ARGUMENT) {
            if (t == SIZE_ARGUMENT) error(site, "a fixed size requires a positive constant integer");
            continue;
        }
        if (t == VOID || t == NEVER || !t) error(site, "a generic argument must be a value type");
        if (!(t & TYPE_VARIABLE) && record(list_leaf(t)) && record(list_leaf(t))->view_capture)
            unsupported(site, "storing a lambda that captures a function value or dynamic view");
        if (!(t & TYPE_VARIABLE) && !table_type(t)) {
            Record *child = record(list_leaf(t));
            if (child && child->application && height <= child->application->height)
                height = child->application->height + 1;
        }
        if (height > MAX_DEPTH) error(site, "nested type application too deep");
        if (open_type(t)) open = true;
        else {
            Record *item = record(t);
            if (item && (item->view_of || item->capability || item->destroyers || item->worker))
                error(site, "cannot use a borrowed, linear or opaque generic argument");
        }
    }
    if (family->count * 2 >= family->capacity) grow(family);
    Record **slot = position(family, types, count);
    Record *r = *slot;
    if (!r) {
        r = *slot = new_record(NULL, model->name);
        r->module = model->module;
        ++family->count;
        RecordApplication *a = r->application = allocate(sizeof(*a) + count * sizeof(Type));
        a->model = model;
        a->family = family;
        a->site = site;
        a->open = open;
        a->variant = model->application->variant;
        a->count = count;
        a->height = height;
        memcpy(a->arguments, types, count * sizeof(Type));
    }
    if (family->ready && !open) {
        complete(r);
        if (family->validating) validate(r);
    }
    return r->type;
}

Type receiver_pattern(Record *model) {
    Type types[MAX_ARGS];
    Scheme *scheme = model_scheme(model);
    for (unsigned j = 0; j < scheme->count; ++j) types[j] = variable_type(j);
    return apply_type(model->name, model, types, scheme->count);
}

static Function *callable_shape(const Record *r) {
    TypeRule *rule = r ? callable_view_rule(r->type) : NULL;
    return rule ? rule->members->signature : NULL;
}

static unsigned arity(const Record *r) {
    Function *f = callable_shape(r);
    if (f) return (unsigned)f->count + 1;
    return r->tuple ? (unsigned)r->count : r->application->count;
}

static Type argument(const Record *r, unsigned j) {
    Function *f = callable_shape(r);
    if (f) return (int)j < f->count ? f->params[j].type : f->result;
    return r->tuple ? r->fields[j].type : r->application->arguments[j];
}

static bool matches(const Record *pattern, const Record *actual) {
    if (!actual) return false;
    Function *shape = callable_shape(pattern);
    if (shape) {
        Function *other = callable_shape(actual);
        if (!other || other->count != shape->count || other->outcomes != shape->outcomes ||
            other->reason_mask != shape->reason_mask || other->result_access != shape->result_access ||
            memcmp(other->reason_order, shape->reason_order, sizeof(other->reason_order)))
            return false;
        for (int j = 0; j < shape->count; ++j)
            if (other->params[j].text_access != shape->params[j].text_access) return false;
        return true;
    }
    if (!pattern->tuple)
        return actual->application && actual->application->model == pattern->application->model &&
               arity(actual) == arity(pattern);
    if (!actual->tuple || actual->count != pattern->count) return false;
    for (int j = 0; j < pattern->count; ++j) {
        Token *want = pattern->fields[j].name;
        Token *got = actual->fields[j].name;
        if (want && (!got || !is(got, want->text))) return false;
    }
    return true;
}

static void anchor(Scheme *scheme, Token *site, Type type, int slot, bool argument_position) {
    if (!open_type(type)) return;
    if (pointer_type(type)) {
        anchor(scheme, site, pointee(type), slot, false);
        return;
    }
    if (open_table(type)) {
        anchor_pattern(scheme, site, key_pattern(type), slot);
        anchor_pattern(scheme, site, item_pattern(type), slot);
        return;
    }
    if (type & TYPE_VARIABLE) {
        unsigned id = variable_index(type);
        if (!scheme || id >= scheme->count) error(site, "unbound generic type");
        Formal *formal = scheme->formals + id;
        if (!argument_position || (type & LIST)) {
            if (formal->dimension) error(site, "a generic size cannot also be a type");
            formal->by_type = true;
        } else scheme->dependent = true;
        if (formal->anchor < 0) formal->anchor = slot;
        else formal->shared = true;
        return;
    }
    Record *r = record(list_leaf(type));
    for (unsigned j = 0; j < arity(r); ++j) anchor(scheme, site, argument(r, j), slot, !r->tuple);
}

void anchor_pattern(Scheme *scheme, Token *site, Type type, int slot) {
    anchor(scheme, site, type, slot, false);
}

Type pattern_argument(Type pattern, Type actual, unsigned id) {
    if (pattern & SIZE_ARGUMENT) return UNKNOWN;
    if (pointer_type(pattern))
        return pointer_type(actual) ? pattern_argument(pointee(pattern), pointee(actual), id) : UNKNOWN;
    if (actual & SIZE_ARGUMENT)
        return (pattern & TYPE_VARIABLE) && !(pattern & LIST) && variable_index(pattern) == id ? actual : UNKNOWN;
    if (open_table(pattern)) {
        if (!table_type(actual)) return UNKNOWN;
        Type key = pattern_argument(key_pattern(pattern), table_key(actual), id);
        if (key) return key;
        return pattern_argument(item_pattern(pattern), table_item(actual), id);
    }
    if (list_depth(pattern) > list_depth(actual)) return UNKNOWN;
    actual = match_parameter(pattern, actual);
    if (pattern & TYPE_VARIABLE) return variable_index(pattern) == id ? actual : UNKNOWN;
    if (!open_type(pattern)) return UNKNOWN;
    Record *r = record(list_leaf(pattern));
    Record *match = record(actual);
    if (!matches(r, match)) return UNKNOWN;
    for (unsigned j = 0; j < arity(r); ++j) {
        Type found = pattern_argument(argument(r, j), argument(match, j), id);
        if (found) return found;
    }
    return UNKNOWN;
}

static Type instantiate(Token *site, Type pattern, TypeBindings bindings, bool argument_position) {
    if (!open_type(pattern)) return pattern;
    if (pointer_type(pattern)) {
        Type target = instantiate_type(site, pointee(pattern), bindings);
        return target ? checked_pointer(site, target, pattern) : UNKNOWN;
    }
    if (open_table(pattern)) {
        Type key = instantiate_type(site, key_pattern(pattern), bindings);
        Type item = item_pattern(pattern);
        Type value = instantiate_type(site, item, bindings);
        if (!key || (item && !value)) return UNKNOWN;
        return checked_table(site, key, value, pattern & FLAT_TABLE);
    }
    Type concrete;
    if (pattern & TYPE_VARIABLE) {
        unsigned id = variable_index(pattern);
        if (!bindings.scheme || id >= bindings.scheme->count) error(site, "unbound generic type");
        concrete = bindings.args ? bindings.args[id] : UNKNOWN;
        if ((bindings.scheme->formals[id].dimension || (concrete & SIZE_ARGUMENT)) &&
            (!argument_position || (pattern & LIST)))
            error(site, "a generic size cannot be used as a type");
        if (!concrete) return UNKNOWN;
    } else {
        Record *r = record(list_leaf(pattern));
        unsigned count = arity(r);
        Type *types = allocate(count * sizeof(Type));
        for (unsigned j = 0; j < count; ++j) {
            types[j] = instantiate(site, argument(r, j), bindings, !r->tuple);
            if (!types[j]) return UNKNOWN;
        }
        if (callable_shape(r)) concrete = callable_instance(site, callable_view_rule(r->type), types);
        else if (r->tuple) {
            Field *fields = allocate(count * sizeof(Field));
            for (unsigned j = 0; j < count; ++j)
                fields[j] = (Field){.name = r->fields[j].name, .type = types[j]};
            concrete = tuple_type(site, fields, r->count);
        } else concrete = apply_type(site, r->application->model, types, count);
    }
    if (callable_view_rule(concrete) && list_depth(pattern) == 1) return LIST | concrete;
    for (unsigned j = 0; j < list_depth(pattern); ++j) concrete = list_type(site, concrete);
    return concrete;
}

Type instantiate_type(Token *site, Type pattern, TypeBindings bindings) {
    return instantiate(site, pattern, bindings, false);
}

void bind_pattern(Check *s, Token *site, TypeBindings bindings, Type pattern, Type actual) {
    if (pointer_type(pattern)) {
        if (!pointer_type(actual) || (actual & ~pattern & CONST_POINTER))
            error(site, "expected %s, got %s", pattern_name(bindings.scheme, pattern), type_string(actual));
        bind_pattern(s, site, bindings, pointee(pattern), pointee(actual));
        return;
    }
    if ((pattern | actual) & SIZE_ARGUMENT) {
        if (pattern == actual) return;
        if ((pattern & (SIZE_ARGUMENT | TYPE_VARIABLE | LIST)) != TYPE_VARIABLE || !(actual & SIZE_ARGUMENT))
            error(site, "expected %s, got %s", pattern_name(bindings.scheme, pattern), type_string(actual));
        unsigned id = variable_index(pattern);
        if (!bindings.scheme || id >= bindings.scheme->count || !bindings.args) error(site, "unbound generic size");
        Formal *formal = bindings.scheme->formals + id;
        if (formal->by_type || formal->bound) error(site, "a generic type cannot also be a size");
        Type previous = bindings.args[id];
        if (previous && previous != actual)
            error(site, "generic '%s' requires the same size, got %s and %s",
                  formal->name->text, type_string(previous), type_string(actual));
        bindings.args[id] = actual;
        return;
    }
    if (open_table(pattern)) {
        Type item = item_pattern(pattern);
        if (!table_type(actual) || ((pattern ^ actual) & FLAT_TABLE) || !!item != !!table_item(actual))
            error(site, "expected %s, got %s", pattern_name(bindings.scheme, pattern), type_string(actual));
        bind_pattern(s, site, bindings, key_pattern(pattern), table_key(actual));
        if (item) bind_pattern(s, site, bindings, item, table_item(actual));
        return;
    }
    if (!open_type(pattern)) {
        if (pattern != actual)
            error(site, "expected type argument %s, got %s", type_string(pattern), type_string(actual));
        return;
    }
    if (list_depth(pattern) > list_depth(actual))
        error(site, "expected %s, got %s", pattern_name(bindings.scheme, pattern), type_string(actual));
    Type type = match_parameter(pattern, actual);
    if (pattern & TYPE_VARIABLE) {
        unsigned id = variable_index(pattern);
        if (!bindings.scheme || id >= bindings.scheme->count || !bindings.args) error(site, "unbound generic type");
        Formal *formal = bindings.scheme->formals + id;
        if (formal->dimension) error(site, "a generic size cannot be used as a type");
        if (bindings.args[id] && bindings.args[id] != type)
            error(site, "generic '%s' requires the same type for every argument, got %s and %s",
                  formal->name->text, type_string(bindings.args[id]), type_string(type));
        require_type(s, formal->bound, type, site);
        bindings.args[id] = type;
        return;
    }
    Record *r = record(list_leaf(pattern));
    Record *other = record(type);
    if (callable_shape(r) && other && other->callable && list_depth(pattern) == 0) return;
    if (!matches(r, other) || (type & TAINT))
        error(site, "expected %s, got %s", pattern_name(bindings.scheme, pattern), type_string(actual));
    for (unsigned j = 0; j < arity(r); ++j)
        bind_pattern(s, site, bindings, argument(r, j), argument(other, j));
}

static void spell(Buffer *b, Scheme *scheme, Type type) {
    if (pointer_type(type)) {
        if (type & RESTRICT_POINTER) append(b, "restrict ", 9);
        if (type & CONST_POINTER) append(b, "const ", 6);
        spell(b, scheme, pointee(type));
        append(b, " *", 2);
        return;
    }
    if (type & SIZE_ARGUMENT) {
        const char *name = format("%u", type & ~SIZE_ARGUMENT);
        append(b, name, strlen(name));
        return;
    }
    if (open_table(type)) {
        Type item = item_pattern(type);
        const char *name = type & FLAT_TABLE ? (item ? "FlatDict(" : "FlatSet(") : (item ? "dict(" : "set(");
        append(b, name, strlen(name));
        spell(b, scheme, key_pattern(type));
        if (item) {
            append(b, ", ", 2);
            spell(b, scheme, item);
        }
        append(b, ")", 1);
        return;
    }
    if (type & TAINT) {
        append(b, "tainted ", 8);
        type = unqualified(type);
    }
    if (type & LIST) {
        append(b, "list(", 5);
        spell(b, scheme, element(type));
        append(b, ")", 1);
        return;
    }
    if (type & TYPE_VARIABLE) {
        unsigned id = variable_index(type);
        const char *name = scheme && id < scheme->count ? scheme->formals[id].name->text : "?";
        append(b, name, strlen(name));
        return;
    }
    Record *r = record(type);
    if (!r || (!r->tuple && !r->application) || generic_record(r)) {
        const char *name = type_string(type);
        append(b, name, strlen(name));
        return;
    }
    if (!r->tuple) append(b, r->name->text, r->name->length);
    append(b, "(", 1);
    for (unsigned j = 0; j < arity(r); ++j) {
        if (j) append(b, ", ", 2);
        spell(b, scheme, argument(r, j));
        if (r->tuple && r->fields[j].name) {
            Token *field = r->fields[j].name;
            append(b, " ", 1);
            append(b, field->text, field->length);
        }
        if (b->size > MAX_SOURCE) error(r->name, "generic type name exceeds the source limit");
    }
    append(b, ")", 1);
}

const char *pattern_name(Scheme *scheme, Type type) {
    Buffer result = {0};
    spell(&result, scheme, type);
    append(&result, "", 1);
    return (const char *)result.data;
}
