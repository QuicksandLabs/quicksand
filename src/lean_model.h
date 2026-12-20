#ifndef QS_LEAN_MODEL_H
#define QS_LEAN_MODEL_H

#include "proof.h"
#include "lean.h"

typedef struct {
    Instance *instance;
    Obligation *ghost;
    char *name;
    unsigned index;
} LeanRoutine;

typedef struct {
    Program *program;
    Buffer code, statements;
    unsigned count, roots, predicates, sites, goals, certificates;
    unsigned *ids;
    LeanRoutine *routines;
    LeanCondition *conditions, *last_condition;
} LeanModel;

void lean_write(Buffer *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void lean_string(Buffer *b, const char *text);
const char *lean_shape(Type type, Token *site);
void lean_definition(LeanModel *model, LeanRoutine *routine);
int lean_conform(LeanModel *m);
int lean_vacuity(LeanModel *m);

#endif
