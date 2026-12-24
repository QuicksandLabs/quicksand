#ifndef QS_FAILURE_NAMES_H
#define QS_FAILURE_NAMES_H

#include "compiler.h"

typedef struct {
    unsigned reasons;
    OutcomeRow types;
} Failures;

void add_failure_type(Failures *failures, OutcomeAlternative item);
Failures instance_failures(const Instance *i);
Failures operation_failures(Instruction *op);
Failures without_family(Failures failures, unsigned family);
bool same_failures(Failures a, Failures b);
bool failure_escapes(const Instance *i, const Instruction *op, OutcomeAlternative item);
const char *declared_failures(Failures failures, unsigned family);
const char *listed_failures(Failures failures);

#endif
