#ifndef QS_TRIAL_SEARCH_H
#define QS_TRIAL_SEARCH_H

#include "trial_internal.h"
#include "coverage_samples.h"

enum {
    SEARCH_CONTEXTS = 4,
    SEARCH_PREFIXES = 64,
    SEARCH_CHOICES = 1024,
    SEARCH_LITERALS = 1024,
    SEARCH_PATHS = 4096,
    SEARCH_GROUPS = 2048
};

typedef enum {
    SEARCH_CONSTANT, SEARCH_EDGE, SEARCH_NEAR, SEARCH_COPY, SEARCH_RESTART,
    SEARCH_SPLICE, SEARCH_COMBINE, SEARCH_SUFFIX, SEARCH_OPERATORS
} SearchOp;

typedef struct {
    uint64_t reward, cost;
    unsigned uses, progress;
} SearchScore;

typedef struct {
    uint64_t path;
    unsigned weight, count, reuse;
    TrialDraw draws[SEARCH_CHOICES];
} SearchPrefix;

typedef struct {
    Type type;
    uint64_t bits;
} SearchLiteral;

typedef struct {
    uint64_t identity, score;
} SearchGroup;

typedef struct TrialReport {
    SearchScore operations[SEARCH_OPERATORS];
    uint64_t matches[OBS_COUNT], comparisons[OBS_COUNT];
    unsigned generated, replayed, pinned, discarded, paths, reused, imported;
    unsigned objectives, stalled, streak, first_failure, observed, reachable, steps, shrinks;
    unsigned milestones[4];
    bool focused, fixed, failed, guided, confirmed;
} TrialReport;

typedef struct TrialSearch {
    TrialSuite *suite;
    TrialTest *test;
    TrialReport *report;
    Function *focus;
    unsigned *seen;
    Instance **queue;
    unsigned char *visited, *known;
    uint64_t *constants;
    size_t persisted, imported;
    SearchLiteral literals[SEARCH_LITERALS];
    unsigned literal_count, attempt, prefix_count, context;
    SearchOp operation;
    SearchPrefix *parent;
    SearchScore scores[SEARCH_CONTEXTS][SEARCH_OPERATORS];
    uint64_t paths[SEARCH_PATHS];
    SearchGroup groups[SEARCH_GROUPS];
    SearchPrefix prefixes[SEARCH_PREFIXES];
} TrialSearch;

void trial_collect_goals(TrialSearch *search);
void trial_grow_corpus(TrialSearch *search, unsigned reward, uint64_t path);
void trial_read_corpus(TrialSearch *search);
void trial_write_corpus(TrialSearch *search);

#endif
