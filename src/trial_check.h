#ifndef QS_TRIAL_CHECK_H
#define QS_TRIAL_CHECK_H

#include "check.h"
#include "trial.h"

void trial_statement(Check *s, Node *n);
void trial_pin(Program *p, Instance *i, TrialSite *pin, TrialSite *draws);
TrialSite *trial_site(Check *s, Node *n, TrialAction action, Type type, int dst, int a, int b);
bool trial_bounds(Node *condition, Token *name, Node **lower, Node **upper, unsigned *flags, bool length);
Ref trial_sequence(Check *s, Node *n, Type type, bool *constrained);
Ref trial_pattern(Check *s, Node *n);
Ref trial_default(Check *s, Node *n);
Ref trial_record(Check *s, Node *n, Record *r);
void trial_preconditions(Check *s, Node *n, Function *f);

#endif
