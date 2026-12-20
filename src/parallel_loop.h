#ifndef QS_PARALLEL_LOOP_H
#define QS_PARALLEL_LOOP_H

#include "compiler.h"
#include "parallel.h"

typedef struct ParallelLoop {
    Node node;
    Function worker;
    Token *index, *output;
    unsigned flags, grain, ordinal;
} ParallelLoop;

void check_parallel(Check *s, Node *n);
void check_parallel_effects(Program *p);
void prepare_first_touch(Instance *fn);
void validate_parallel(Instance *caller, Instruction *op);

#endif
