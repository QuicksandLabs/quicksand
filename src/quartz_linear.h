#ifndef QS_QUARTZ_LINEAR_H
#define QS_QUARTZ_LINEAR_H

#include <stdbool.h>
#include <stdint.h>

enum { LINEAR_VARIABLES = 32, LINEAR_INPUTS = 256, LINEAR_CAPACITY = 1024 };

typedef struct {
    int64_t coefficient[LINEAR_VARIABLES];
    __int128_t limit;
} LinearBound;

typedef struct {
    uint16_t left, right;
    uint64_t p, q, divisor;
} LinearRule;

typedef struct {
    LinearRule steps[LINEAR_CAPACITY];
    unsigned count, result;
} LinearProof;

typedef struct {
    LinearBound rows[LINEAR_CAPACITY];
    uint16_t live[LINEAR_CAPACITY], next[LINEAR_CAPACITY];
    LinearProof proof;
} LinearWorkspace;

bool linear_reduce(const LinearBound *a, const LinearBound *b, LinearRule rule, LinearBound *out);
bool linear_check(const LinearBound *inputs, unsigned count, const LinearProof *proof,
                  LinearBound rows[LINEAR_CAPACITY], unsigned *budget);
bool linear_search(const LinearBound *inputs, unsigned count, LinearWorkspace *work, unsigned *budget);

#endif
