#ifndef QS_PROOF_H
#define QS_PROOF_H

#include "range.h"

typedef enum {
    OPEN_GOAL, TRUE_CONSTANT, RANGE_CHECKED, FALSE_GOAL, UNDEFINED_GOAL, EXHAUSTED_GOAL, UNREACHED_GOAL
} ProofState;

struct Obligation {
    Node *clause;
    Token *site;
    Instruction *first;
    size_t pc;
    int base, limit, result;
    unsigned budget;
    Reason reason;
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

void check_obligations(Program *p);
ProofState assess(Obligation *goal, ProofFrame frame);
const char *proof_state(ProofState state);
const char *proof_kind(Reason reason);
const char *clause_text(Module *module, Node *node);
int show_proofs(Program *p, const char *mode, const char *selector);

#endif
