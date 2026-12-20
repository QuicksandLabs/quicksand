#ifndef QS_EXPLICIT_H
#define QS_EXPLICIT_H

#include "compiler.h"

typedef enum { EXPLICIT_PRINT, EXPLICIT_DIFF, EXPLICIT_EXPORT, EXPLICIT_WRITE } ExplicitOutput;
typedef enum { INFER_OPEN, INFER_CONSTRAINTS, INFER_OBSERVED } ExplicitPolicy;

typedef struct {
    unsigned level;
    ExplicitPolicy policy;
    ExplicitOutput output;
    const char *out;
} ExplicitOptions;

bool explicit_option(ExplicitOptions *options, int argc, char **argv, int *position);
int explicit_source(Program *program, const char *path, ExplicitOptions *options);

#endif
