#ifndef QS_PRINCIPAL_H
#define QS_PRINCIPAL_H

#include "compiler.h"

Function *principal_select(Program *p, const char *name);
void principal_type(Program *p, const char *name);
void principal_check_call(Program *p, Function *f, const Type *args, const Type *bindings);
Type principal_result_seed(Program *p, Function *f, Node *body, const Type *args, bool *recursive);
Type principal_recursive_seed(Program *p, Function *f, const Type *args);

#endif
