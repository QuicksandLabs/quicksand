#ifndef QS_MEMBERS_H
#define QS_MEMBERS_H

#include "generic.h"

enum { ITEM_GET = CONTAINS + 1, ITEM_SET, PROPERTY_GET, PROPERTY_SET, CONSTRUCTOR, UPDATE_BASE };

typedef struct Member {
    Token *source;
    Function *overload, *next_property;
    unsigned code, ordinal;
} Member;

static inline bool accessor(Function *f) {
    return f->member && (f->member->code == PROPERTY_GET || f->member->code == PROPERTY_SET);
}

static inline bool is_constructor(Function *f) {
    return f->member && f->member->code == CONSTRUCTOR;
}

static inline bool instance_method(Function *f) {
    return f->receiver && !is_constructor(f);
}

static inline Record *named_result(Function *f) {
    Type result = !f->result && f->scheme ? f->scheme->result : f->result;
    if (result < 256 || (result & LIST)) return NULL;
    Record *r = record(result);
    return r && r->tuple && r->count && r->fields[0].name ? r : NULL;
}

static inline Record *output_fields(Instance *i) {
    return named_result(i->function) ? record(i->result) : NULL;
}

static inline bool operator_function(Function *f) {
    return f->member && !accessor(f) && !is_constructor(f);
}

static inline bool updates_receiver(Function *f) {
    if (!f->member) return false;
    unsigned code = f->member->code;
    return code == ITEM_SET || code == PROPERTY_SET || code == CONSTRUCTOR || code >= UPDATE_BASE;
}

void constructor_declaration(Function *f);
uint64_t field_mask(int count);
void property_declaration(Function *f, bool setter, bool hidden);
void operator_declaration(Function *f, unsigned code, bool hidden);
void add_overload(Function *first, Function *f);
Type member_parameter(Function *f, Type receiver, int index);
void validate_properties(Record *r);
Function *find_property_declaration(Record *r, Token *name, unsigned code);
const char *operator_name(unsigned code);
const char *member_suffix(Function *f);

#endif
