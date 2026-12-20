#include "check.h"
#include "context.h"

const char *operator_name(unsigned code) {
    static const char *const names[] = {
        [ADD] = "add", [SUB] = "sub", [MUL] = "mul", [DIV] = "div", [FLOOR_DIV] = "floordiv",
        [MOD] = "mod", [LEFT] = "shl", [RIGHT] = "shr", [BIT_AND] = "and", [BIT_OR] = "or",
        [BIT_XOR] = "xor", [EQ] = "eq", [NE] = "ne", [LT] = "lt", [LE] = "le", [GT] = "gt",
        [GE] = "ge", [NEG] = "neg", [INVERT] = "invert", [CONTAINS] = "contains",
        [ITEM_GET] = "getitem", [ITEM_SET] = "setitem", [UPDATE_BASE + ADD] = "iadd",
        [UPDATE_BASE + SUB] = "isub", [UPDATE_BASE + MUL] = "imul", [UPDATE_BASE + DIV] = "idiv",
        [UPDATE_BASE + MOD] = "imod", [UPDATE_BASE + LEFT] = "ishl", [UPDATE_BASE + RIGHT] = "ishr",
        [UPDATE_BASE + BIT_AND] = "iand", [UPDATE_BASE + BIT_OR] = "ior", [UPDATE_BASE + BIT_XOR] = "ixor"
    };
    return code < sizeof(names) / sizeof(*names) ? names[code] : NULL;
}

static void member_name(Function *f, unsigned code, char *name, bool hidden) {
    Member *m = f->member = allocate(sizeof(Member));
    m->code = code;
    m->ordinal = 1;
    m->source = f->name;
    Token *token = allocate(sizeof(Token));
    *token = *f->name;
    token->kind = NAME;
    token->text = name;
    token->length = (uint32_t)strlen(name);
    token->file_local = hidden || private_name(m->source);
    f->name = token;
    if (updates_receiver(f)) {
        if (explicit_result(f) && f->result != VOID) error(token, "a mutating member cannot return a value");
        if (f->receiver && f->receiver->destroyers) error(token, "linear receivers cannot be replaced");
    } else if (f->result == VOID) error(token, "a getter or operator must return a value");
    if (f->rest || f->keywords) error(token, "a property or operator cannot have rest parameters");
    for (int j = 0; j < f->count; ++j)
        if (f->params[j].value) error(f->params[j].name, "a property or operator cannot have default arguments");
}

const char *member_suffix(Function *f) {
    if (!f->member) return "";
    if (is_constructor(f)) return ":constructor";
    if (f->member->code == PROPERTY_GET) return ":getter";
    if (f->member->code == PROPERTY_SET) return ":setter";
    return format(":operator:%u", f->member->ordinal);
}

void property_declaration(Function *f, bool setter, bool hidden) {
    int count = f->count - (f->receiver != NULL);
    if (f->scheme && f->scheme->result && setter) error(f->name, "a setter cannot declare a generic result");
    if (count != setter)
        error(f->name, setter ? "setter requires one value parameter" : "getter takes no parameters");
    char *name = format("%s_%s", setter ? "set" : "get", f->name->text);
    member_name(f, setter ? PROPERTY_SET : PROPERTY_GET, name, hidden);
    if (f->receiver) {
        f->member->next_property = f->receiver->properties;
        f->receiver->properties = f;
    }
}

void operator_declaration(Function *f, unsigned code, bool hidden) {
    if (code == SUB && f->count == 1) code = NEG;
    const char *name = operator_name(code);
    if (!name) error(f->name, "operator '%s' cannot be overloaded", f->name->text);
    if (code == ITEM_GET || code == ITEM_SET) {
        if (!f->receiver) error(f->name, "an indexing operator must be a method");
        if (f->count < 2 + (code == ITEM_SET)) error(f->name, "indexing operator requires an index");
    } else if (f->count != ((code == NEG || code == INVERT) ? 1 : 2))
        error(f->name, "invalid operand count for operator '%s'", f->name->text);
    if (!f->receiver) {
        if (code >= UPDATE_BASE) error(f->name, "a compound operator must be a method");
        bool local = false;
        for (int j = 0; j < f->count; ++j) {
            Record *r = record(f->params[j].type);
            if (r && r->module == f->module && !r->tag_type) local = true;
        }
        if (!local) error(f->name, "a free operator needs a record operand declared in this file");
    }
    if ((code == CONTAINS || (code >= EQ && code <= GE)) && f->result && unqualified(f->result) != BOOL)
        error(f->name, "comparison operator must return bool");
    if (f->scheme) {
        if (!generic_record(f->receiver) || f->scheme->dimensions)
            unsupported(f->name, "explicit generic constraints on operators");
        for (int j = 0; j < f->count; ++j)
            if (f->scheme->parameters[j].rule) unsupported(f->name, "operator parameter constraints");
    }
    member_name(f, code, (char *)name, hidden);
}

static Type parameter_pattern(Function *f, int index) {
    if (f->params[index].type || !f->scheme) return f->params[index].type;
    TypePattern pattern = f->scheme->parameters[index];
    return pattern.variable ? pattern.variable : pattern.application;
}

Type member_parameter(Function *f, Type receiver, int index) {
    Type declared = f->params[index].type;
    if (declared || !generic_record(f->receiver)) return declared;
    Record *r = record(receiver);
    if (!r || record_model(r) != f->receiver || r->application->open) return UNKNOWN;
    if (!index) return receiver;
    return instantiate_type(f->name, parameter_pattern(f, index),
                            (TypeBindings){f->scheme, r->application->arguments});
}

void add_overload(Function *first, Function *f) {
    if (!operator_function(f) || !operator_function(first) || f->member->code != first->member->code)
        error(f->name, "duplicate declaration '%s'", f->name->text);
    for (Function *other = first; other; other = other->member->overload) {
        ++f->member->ordinal;
        if (other->count != f->count) continue;
        int j = 0;
        while (j < f->count && parameter_pattern(other, j) == parameter_pattern(f, j)) ++j;
        if (j == f->count) error(f->name, "duplicate operator overload '%s'", f->name->text);
    }
    f->member->overload = first->member->overload;
    first->member->overload = f;
}

void validate_properties(Record *r) {
    for (Record *at = r; at; at = at->base) {
        if (at->invariants) r->constrained = true;
        for (Function *f = at->properties; f; f = f->member->next_property) {
            Token *property = f->member->source;
            for (int j = 0; j < r->count; ++j)
                if (is(r->fields[j].name, property->text)) error(property, "property conflicts with a field");
        }
    }
}

void bind_fields(Check *s, Function *f) {
    Record *r = f->receiver;
    if (!r || !r->count) return;
    Variable *self = is_constructor(f) ? s->receiver : lookup(s, f->params[0].name, false);
    if (self && generic_record(r) && record_model(record(self->ref.type)) == r) r = record(self->ref.type);
    if (!self || record(self->ref.type) != r) return;
    bind_receiver_fields(s, r, self, NULL);
}

void bind_receiver_fields(Check *s, Record *r, Variable *self, const Ref *values) {
    for (int j = 0; j < r->count; ++j) {
        Field field = r->fields[j];
        if (private_name(field.name) && field.scope != s->module) continue;
        if (lookup(s, field.name, false)) continue;
        Variable *v = allocate(sizeof(Variable));
        v->name = field.name;
        v->owner = self;
        v->ref = field_ref(self->ref, field);
        if (values && values[j].known) {
            int slot = v->ref.slot;
            v->ref = values[j];
            v->ref.slot = slot;
        }
        v->immutable = self->immutable;
        v->parameter = true;
        v->next = s->vars;
        s->vars = v;
    }
}

void finish_receiver(Check *s, Token *t) {
    Function *f = s->instance->function;
    Variable *self = s->receiver;
    observe_receiver(s, t);
    if (s->guards) check_escape(s, t, self->ref.type, self->ref.slot);
    check_postconditions(s, is_constructor(f) ? self->ref : reference(0, VOID));
    emit(s, t, FINISH, 0, self->ref.slot, 0, self->ref.type);
}
