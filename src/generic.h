#ifndef QS_GENERIC_H
#define QS_GENERIC_H

#include "compiler.h"

enum { TABLE_KEY_VARIABLE = 1 << 3, TABLE_ITEM_VARIABLE = 1 << 4 };

#define SHAPE_VARIABLE UINT32_C(0x80000000)
#define SIZE_ARGUMENT UINT32_C(0x80000000)

typedef enum {
    TYPE_LIST, STRUCTURAL, EXPLICIT_INTERFACE, SEALED_INTERFACE, CALLABLE
} RuleKind;

typedef struct TypeMember {
    Function *signature, *slot;
    bool method;
    struct TypeMember *next;
} TypeMember;

typedef struct TypeRule {
    Module *module;
    Token *name, *end;
    RuleKind kind;
    bool resolving, open, pointers, distinct;
    Program *program;
    Type *types;
    unsigned count;
    TypeMember *members;
    struct Matches *matches;
    struct InterfaceViews *views;
    struct TypeRule *next_view;
} TypeRule;

typedef struct {
    Token *name;
    TypeRule *bound;
    int anchor;
    bool shared, dimension, by_type, callable;
} Formal;

typedef struct {
    Type variable, application;
    TypeRule *rule;
} TypePattern;

typedef struct Scheme {
    TypePattern *parameters;
    Formal *formals;
    unsigned count;
    Type result;
    bool dimensions, dependent;
} Scheme;

typedef struct {
    Scheme *scheme;
    Type *args;
} TypeBindings;

typedef struct RecordApplication {
    Record *model;
    struct Applications *family;
    Token *site;
    unsigned count, height;
    bool open, active, checked, variant;
    Type arguments[];
} RecordApplication;

static inline bool generic_record(const Record *r) {
    return r && r->application && r->application->model == r;
}

static inline Record *record_model(Record *r) {
    return r && r->application ? r->application->model : r;
}

static inline bool open_table(Type t) {
    return table_type(t) && (t & (TABLE_KEY_VARIABLE | TABLE_ITEM_VARIABLE));
}

static inline bool open_type(Type t) {
    if (t & SIZE_ARGUMENT) return false;
    if (pointer_type(t)) t = pointee(t);
    if ((t & TYPE_VARIABLE) || open_table(t)) return true;
    if (t < 256 || table_type(t)) return false;
    Record *r = record(list_leaf(t));
    return r && (r->open_tuple || (r->application && r->application->open) ||
                 (r->view_of && r->view_of->interface && r->view_of->interface->open));
}

static inline Type variable_type(unsigned index) {
    return TYPE_VARIABLE | (index << 8);
}

static inline unsigned variable_index(Type type) {
    return (type & (POINTER_TYPE - 1)) >> 8;
}

static inline Type key_pattern(Type t) {
    return (t & TABLE_KEY_VARIABLE) ? variable_type((t >> 8) & 63) : table_key(t);
}

static inline Type item_pattern(Type t) {
    if (!(t & TABLE_ITEM_VARIABLE)) return table_item(t);
    Type value = (t >> 16) & 255;
    return variable_type(value & 63) | (value & LIST) | (t & LIST_LEVELS);
}

static inline Type match_parameter(Type variable, Type actual) {
    for (unsigned i = 0; i < list_depth(variable); ++i) actual = element(actual);
    return actual;
}

static inline bool explicit_result(Function *f) {
    return f->result || (f->scheme && f->scheme->result);
}

static inline uint32_t parameter_shape(Instance *i, int index) {
    uint32_t shape = i->function->params[index].shape;
    return shape & SHAPE_VARIABLE ? i->sizes[shape & ~SHAPE_VARIABLE] : shape;
}

static inline int dimension_index(TypeBindings bindings, Token *t) {
    if (!bindings.scheme || (!bindings.scheme->dimensions && !bindings.scheme->dependent)) return -1;
    for (unsigned j = 0; j < bindings.scheme->count; ++j) {
        Formal *formal = bindings.scheme->formals + j;
        if ((formal->dimension || (bindings.args && (bindings.args[j] & SIZE_ARGUMENT))) &&
            is(t, formal->name->text)) return (int)j;
    }
    return -1;
}

TypeRule *find_type_rule(Module *module, Token *name);
TypeRule *use_type_rule(Module *module, Token *name);
TypeRule *declare_type_rule(Module *module, Token *name, RuleKind kind, Token *start, Token *end);
void import_type_rule(Module *module, Import *item, TypeRule *rule);
void hash_type_rules(Hash *hash, Module *module);
void implements_rule(Record *r, Token *site, TypeRule *rule);
void check_implementations(Program *p);
void check_implementation(Program *p, Record *r);
void validate_interfaces(Program *p);
bool type_list_accepts(const TypeRule *rule, Type type);
void require_type(Check *s, TypeRule *rule, Type type, Token *site);
bool callable_waits(Function *f, int index, Type actual, Type *bindings);
Function *callable_bound(Function *f, int index);
void check_interface_method(Program *p, TypeRule *rule, Token *site, Function *signature, Instance *method);
Type interface_view(TypeRule *rule);
Type callable_view(Program *program, TypeRule *rule);
Type callable_instance(Token *site, TypeRule *rule, Type *types);
TypeRule *callable_view_rule(Type type);
Function *callable_slot(Record *base);
Function *interface_method(Record *base, Token *name);
void add_receiver(Check *s, TypeRule *rule, Record *r, Token *site);
uint64_t view_arguments(const Function *method, const Type *types);
Instance *interface_call(Check *s, Record *base, Function *method, Type *types, Dispatch **table);
void complete_dispatch(Program *p);
Type *type_arguments(Instance *i);
Type generic_result(Instance *i);
Type concrete_type(Check *s, Token *t, Type type);
Type bound_type(Check *s, Token *name);
Type argument_context(Function *f, int index, Type *bindings, Node *expr);
void check_argument(Check *s, Function *f, int index, Type actual, Type *bindings, Token *site);
void declare_model(Program *program, Record *model);
void define_model(Record *model, Scheme *scheme);
void prepare_models(Program *program);
Scheme *model_scheme(Record *model);
Function *record_signature(Record *model);
Scheme *method_scheme(Record *model);
Type apply_type(Token *site, Record *model, const Type *types, unsigned count);
Type receiver_pattern(Record *model);
void anchor_pattern(Scheme *scheme, Token *site, Type type, int slot);
Type pattern_argument(Type pattern, Type actual, unsigned id);
Type instantiate_type(Token *site, Type pattern, TypeBindings bindings);
void bind_pattern(Check *s, Token *site, TypeBindings bindings, Type pattern, Type actual);
const char *pattern_name(Scheme *scheme, Type type);

#endif
