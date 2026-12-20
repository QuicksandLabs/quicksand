#ifndef QS_PIPELINE_H
#define QS_PIPELINE_H

#include "compiler.h"
#include <setjmp.h>

typedef struct {
    jmp_buf resume;
    Token location;
    char message[4096];
} Failure;

typedef void (*Task)(Program *program, Instance *instance);
typedef void (*IndexTask)(Program *program, unsigned index);

Failure *catch_errors(Failure *failure);
void parallel(Program *p, Task task);
void parallel_inference(Program *p, Instance **items, unsigned count, Task task);
void parallel_indices(Program *p, unsigned count, IndexTask task);
void parallel_files(Program *p, unsigned count, unsigned capacity, IndexTask task);
void finish_pool(Program *p);
unsigned available_jobs(void);
uint64_t nanos(void);
void report_times(Program *p);

#endif
