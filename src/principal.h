#ifndef QS_PRINCIPAL_H
#define QS_PRINCIPAL_H

#include "compiler.h"

Function *principal_select(Program *p, const char *name);
void principal_type(Program *p, const char *name);
void principal_check_call(Program *p, Function *f, const Type *args, const Type *bindings, Context *context);
/* A thread is nominally tied to its actual checked worker specialization.
 * Preserve the solved worker signature until that specialization exists;
 * do not invent a record for a merely structural Thread(result) term. */
typedef struct PrincipalThreadContext {
    Context *context;
    struct PrincipalThreadContext *next;
} PrincipalThreadContext;

typedef struct PrincipalThreadSeed {
    Function *worker;
    Type result, args[MAX_ARGS];
    unsigned count;
    bool global_atomics;
    PrincipalThreadContext *contexts;
} PrincipalThreadSeed;
Type principal_result_seed(Program *p, Function *f, const Type *args, const Type *size_inputs, Context *context, bool *recursive, const char **gap, PrincipalThreadSeed *thread);

#endif
