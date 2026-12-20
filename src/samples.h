#ifndef QS_SAMPLES_H
#define QS_SAMPLES_H

#include "check.h"
#include "sample_layout.h"

typedef enum { SAMPLE_TRACK, SAMPLE_MIN, SAMPLE_MAX } SampleMode;

typedef struct ProjectionCall {
    Instruction *operation;
    struct ProjectionCall *next;
} ProjectionCall;

typedef struct Projection {
    Token *site;
    SampleMode mode;
    SampleOrder order;
    bool bounded;
    unsigned values, keys, ordinal, counter, reals;
    Type source, grouping;
    unsigned shape, categories, first_category;
    uint64_t limit, shifts;
    ProjectionCall *calls;
    struct Projection *next;
} Projection;

static inline uint64_t sample_schema(const Projection *p) {
    return p->ordinal | (p->values << 16) | (p->keys << 20) | (p->order << 24) |
           ((uint64_t)p->reals << 32) | ((uint64_t)p->categories << 40) |
           ((uint64_t)p->first_category << 47);
}

bool track_call(Check *s, Node *n);
void sample_projection(Check *s, Node *n);
void projection_calls(Projection *projection, Instruction *first);

#endif
