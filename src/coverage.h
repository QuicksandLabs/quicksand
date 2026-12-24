#ifndef QS_COVERAGE_H
#define QS_COVERAGE_H

#include "compiler.h"

typedef struct Coverage Coverage;
typedef struct CoverPlan CoverPlan;

int cover_program(Program *p, char *path, const char *mode, bool inference, bool inference_all);
int run_covered(Buffer image, int descriptor, bool redirect);
void cover_inventory(Program *p);
void cover_cases(Program *p);
bool cover_detailed(Program *p);
const char *cover_requirement(Program *p, unsigned index, unsigned *offset);
CoverPlan *cover_plan(Coverage *coverage, Instance *instance);
void cover_copy(CoverPlan *plan, Instruction *copy, Instruction *original);
void cover_taken(CoverPlan *plan, Instruction *copy, Instruction *original);
Instruction *cover_order(Instance *i, CoverPlan *plan);
void cover_entry(Encoder *e);
Instruction *cover_before(Encoder *e, Instruction *op);
void cover_after(Encoder *e, Instruction *op);
void cover_exits(Encoder *e);
unsigned cover_slots(Program *p);
void cover_record(Encoder *e, Program *p, Instance *instance);
void cover_sample(Encoder *e, Instruction *op);

#endif
