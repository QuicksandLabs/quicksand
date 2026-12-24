#ifndef QS_SIM_ACTIONS_H
#define QS_SIM_ACTIONS_H

#include "check.h"
#include "trial.h"

bool simulation_active(Check *s);
void simulation_atomic(Check *s, Node *n);
void output_part(Check *s, Token *site, Ref piece, bool end);
bool simulation_excluded(Check *s, Node *n);
Ref simulation_random(Check *s, Node *n);
Token *simulation_fault_name(Node *n, uint64_t *threshold);
Ref simulation_fault(Check *s, Node *n);
Ref time_call(Check *s, Node *n, Token *name);
void simulation_validate(Instance *i);
bool trial_isolated(Instance *i);

#endif
