#ifndef QS_HEAP_PROOF_H
#define QS_HEAP_PROOF_H

#include "compiler.h"

void check_heap_bounds(Program *p);
void report_heap_bound(Program *p, Instance *i);
bool output_length_bound(Program *p, Instance *i, unsigned *length);

#endif
