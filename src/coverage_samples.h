#ifndef QS_COVERAGE_SAMPLES_H
#define QS_COVERAGE_SAMPLES_H

#include "coverage_data.h"
#include "samples.h"

typedef struct SampleBin SampleBin;

typedef struct {
    SampleStats stats;
    Instance *first, *minimum, *maximum, *negative, *positive;
    SampleBin *bins;
    uint64_t represented, current, assigned;
    unsigned admission, count;
} SampleGroup;

struct SampleBin {
    uint64_t id, values[SAMPLE_FIELDS], count, rank;
    const char *label;
    SampleGroup *group;
    SampleBin *next;
};

typedef struct {
    Projection *projection;
    SampleGroup summary;
    SampleBin *groups;
    uint64_t classified, current;
    unsigned count;
} SampleSite;

typedef struct SampleStore {
    SampleSite *sites;
    SampleBin **entries;
    unsigned records, count, capacity;
} SampleStore;

void prepare_samples(Program *p);
size_t collect_samples(Coverage *all, Instance *test, const uint64_t *data, size_t words);
void sample_rows(QTable *rows, Coverage *all, QFacts *facts);
void sample_placeholders(QTable *rows, Instance *i, QFunction *fn, QFacts *facts, QValue key, QValue context);
void sample_text(QTable *rows);

#endif
