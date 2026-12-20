#ifndef QS_LEAN_H
#define QS_LEAN_H

#include "compiler.h"

typedef struct LeanCondition {
    Token *site;
    Instruction *passed, *failed;
    Reason reason;
    unsigned id;
    bool unreachable;
    const char *name;
    struct LeanCondition *next;
} LeanCondition;

typedef struct Conformance {
    const char *selector;
    Instance *target, *runner;
    unsigned count;
    uint64_t *inputs;
} Conformance;

bool lean_matches(Function *f, const char *selector);
void prepare_conformance(Program *program);
int lean_export(Program *program, const char *mode, const char *selector);

#endif
