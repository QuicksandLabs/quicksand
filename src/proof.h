#ifndef QS_PROOF_H
#define QS_PROOF_H

#include "range.h"

typedef enum {
    OPEN_GOAL, TRUE_CONSTANT, RANGE_CHECKED, FALSE_GOAL, UNDEFINED_GOAL, EXHAUSTED_GOAL, UNREACHED_GOAL,
    QUARTZ_CHECKED, QUARTZ_HOLE, QUARTZ_UNSUPPORTED
} ProofState;

struct Obligation {
    Node *clause;
    struct QuartzClause *quartz;
    Token *site;
    Instruction *first;
    size_t pc;
    int base, limit, result;
    unsigned budget;
    Reason reason;
    const char *unproven;
    bool constant;
    ProofState state, pending;
    Obligation *next;
};

typedef struct {
    RangeFact range;
    int source;
} ProofValue;

typedef struct {
    RangeFact *values, *inputs;
    ProofValue *locals;
    bool *changed;
    Instance *instance;
} ProofFrame;

static inline Instance *first_proof(Program *p) {
    return p->lemmas ? p->lemmas : p->instances;
}

static inline Instance *next_proof(Program *p, Instance *i) {
    return i->next ? i->next : i->function->lemma ? p->instances : NULL;
}

static inline bool proof_open(ProofState state) {
    return state != TRUE_CONSTANT && state != RANGE_CHECKED && state != QUARTZ_CHECKED && state != UNREACHED_GOAL;
}

void check_obligations(Program *p);
ProofState assess(Obligation *goal, ProofFrame frame);
const char *proof_state(ProofState state);
const char *proof_kind(Reason reason);
Tokens clause_tokens(Module *module, Node *node);
const char *clause_text(Module *module, Node *node);
int show_proofs(Program *p, const char *mode, const char *selector);

#endif
