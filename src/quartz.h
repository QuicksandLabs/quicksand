#ifndef QS_QUARTZ_H
#define QS_QUARTZ_H

#include "proof.h"
#include "quartz_linear.h"

typedef struct QuartzWitness {
    unsigned inputs, variables, steps, result;
    LinearBound *facts;
    LinearRule *rules;
    struct QuartzWitness *next;
} QuartzWitness;

typedef struct {
    int slot;
    RangeFact range;
} QuartzInput;

enum { QUARTZ_GUARDS = 8 };

typedef struct {
    Instruction *test;
    bool positive;
} QuartzGuard;

typedef struct QuartzClause {
    Token *method;
    Function *dependency;
    Obligation *derivation;
    Label *premise_end;
    unsigned *remaining;
    unsigned count, witnesses, steps, guards, cases;
    uint64_t *counterexample;
    QuartzGuard guard[QUARTZ_GUARDS];
    bool observed, published;
    QuartzWitness *proof, *last;
    QuartzInput input[LINEAR_VARIABLES];
} QuartzClause;

typedef struct QuartzCheck QuartzCheck;

Function *resolve_lemma(Module *m, Token *name);
Function *public_lemma(Module *m, Token *name);
void prepare_lemmas(Program *p);
void quartz_use(Check *s, Obligation *goal);
void quartz_observe(Obligation *goal, ProofFrame frame);
ProofState quartz_decide(Instance *i, Obligation *g, unsigned *budget);
void quartz_check(QuartzCheck **checker, Program *p, Instance *i, Obligation *goal);
bool quartz_method(Token *t);
int find_lemmas(Program *p, const char *pattern);
void quartz_lean(Buffer *b, const char *name, const QuartzClause *clause);

#endif
