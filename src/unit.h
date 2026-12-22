#ifndef QS_UNIT_H
#define QS_UNIT_H

#include "compiler.h"

typedef struct Unit Unit;

typedef struct Quantity {
    struct Quantity *next;
    Unit *unit;
    Type scalar, type;
} Quantity;

typedef struct {
    uint64_t numerator, denominator;
} UnitRatio;

static inline Quantity *quantity(Type type) {
    if (type < 256) return NULL;
    Record *r = record(type);
    return r ? r->quantity : NULL;
}

static inline Type unit_storage(Type type) {
    Quantity *q = quantity(type);
    return q ? q->scalar | (type & TAINT) : type;
}

void collect_unit(Module *module, Token *name);
Token *resolve_unit(Program *p, Module *module, Token *name);
Token *unit_declaration(Module *module, Token *name);
Token *quantity_after(Token *start, Token *end);
Type quantity_annotation(Program *p, Module *module, Token *name, Type scalar, Token **at, Token *end);
Type quantity_literal(Program *p, Module *module, Token **at, Token *end);
Type unit_type(Token *site, Unit *unit, Type scalar);
Type duration_type(Program *p, Token *site);
Type instant_type(Program *p, Token *site);
Type byte_size_type(Program *p, Token *site);
Unit *unit_target(Program *p, Module *module, Node *target);
bool unit_target_candidate(Module *module, Node *target, unsigned depth);
Unit *unit_product(Token *site, Unit *left, Unit *right, bool divide);
Unit *unit_displacement(Unit *unit);
const char *unit_name(Unit *unit);
bool unit_point(Unit *unit);
bool unit_dimensionless(Unit *unit, UnitRatio *scale);
bool unit_compatible(Unit *left, Unit *right);
UnitRatio unit_ratio(Token *site, Unit *from, Unit *to);
Unit *unit_finer(Token *site, Unit *left, Unit *right);

#endif
