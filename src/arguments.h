#ifndef QS_ARGUMENTS_H
#define QS_ARGUMENTS_H

#include "check.h"

typedef struct {
    Node *next, *arg, *expression, *item;
    Token *name;
    Record *tuple;
    int index;
    Ref aggregate, value;
    bool named, list;
} Arguments;

typedef struct {
    Ref value;
    Token *name, *site;
    int origin;
    bool spread, list;
    Node *pending;
} Extra;

typedef struct {
    Extra *items;
    int count, capacity;
    Type type;
    uint16_t *origins;
    struct StackUse *stack;
    bool pending;
} Extras;

typedef struct StackUse {
    Instruction *pack, *call;
    Label *target;
    unsigned handled;
    struct StackUse *next;
} StackUse;

static inline bool empty_table(Node *expr) {
    return expr->kind == TABLE_LITERAL && !expr->a && !expr->type;
}

bool next_argument(Check *s, Arguments *args, const Param *rest);
int parameter_index(Function *f, Token *name, Token *site, int start, int position);
void collect_extra(Check *s, Function *f, Arguments *args, Extras *extra, int index, Type *bindings);
void literal_arguments(Check *s, Function *f, Node **pending, Extras *rest, Type *bindings, Ref *args, Type *types);
Ref finish_arguments(Check *s, Function *f, Token *site, Extras *extra, int index, Type *bindings);

#endif
