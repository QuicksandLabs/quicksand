#ifndef QS_PRINCIPAL_H
#define QS_PRINCIPAL_H

#include "compiler.h"

Function *principal_select(Program *p, const char *name);
void principal_type(Program *p, const char *name);
void principal_check_call(Program *p, Function *f, const Type *args, const Type *bindings, Context *context);
Type principal_result_seed(Program *p, Function *f, const Type *args, const Type *size_inputs, Context *context, bool *recursive, const char **gap);

#endif
