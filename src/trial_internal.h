#ifndef QS_TRIAL_INTERNAL_H
#define QS_TRIAL_INTERNAL_H

#include "trial.h"
#include "pipeline.h"
#include "coverage_data.h"

enum { TRIAL_REGRESSIONS = 16 };

typedef struct {
    Instance *instance;
    TrialSite **sites, **events, **choices;
    TrialRow *pins;
    unsigned count, event_count, pin_count, choice_count, index;
    Digest *regressions;
    unsigned saved, cursor;
    bool indexed;
    bool mapped;
    struct TrialReport *report;
    const char *name;
    uint64_t seed;
} TrialTest;

typedef struct {
    TrialResult result;
    TrialDraw *draws;
    uint64_t *events;
    uint64_t *observations;
    unsigned char *notes, *reason;
    Buffer evidence;
} TrialRun;

typedef struct {
    TrialResult result;
    TrialRequest request;
    Buffer draws, notes, reason;
} TrialCase;

typedef struct {
    TrialRequest request;
    const char *id;
    uint64_t seed;
    Digest failure;
    bool exact;
} TrialReplay;

typedef struct {
    uint64_t seed;
    unsigned attempt, goal, pin;
    const char *replay, *label;
} TrialWitness;

struct TrialSuite {
    Program *program;
    TrialTest *tests;
    TrialTest layout;
    TrialSite **identities;
    struct TrialSearch *search;
    unsigned slot, launched, tests_run;
    int requests[2], results[2];
    unsigned char channel[65536];
    size_t first, end;
    TrialRun run, verifying;
    TrialCase best;
    TrialDraw *proposal;
    uint64_t *counts;
    struct EventCount *events;
    Digest build, target;
    size_t loaded;
    bool identified;
    bool redirect;
    int output;
    Buffer *capture;
    size_t limit;
    uint64_t deadline;
};

bool trial_receive(TrialSuite *suite, void *dest, size_t size);
int trial_verify(TrialSuite *suite, TrialTest *test, TrialRequest request);
const char *trial_dimension(unsigned index);
void trial_activate(TrialSuite *suite, TrialTest *test);
bool trial_draw_valid(TrialTest *test, const TrialDraw *draw);
bool trial_send(TrialSuite *suite, const void *data, size_t size);
bool trial_execute(TrialSuite *suite, TrialTest *test, TrialRequest request, const TrialDraw *draws);
int trial_campaign(TrialSuite *suite, TrialTest *test);
int trial_failure(TrialSuite *suite, TrialTest *test, TrialRequest request, unsigned position, unsigned goal);
void coverage_trial(Program *p, Instance *test, Buffer data, TrialWitness *input);
const char *trial_save(TrialSuite *suite, TrialTest *test, TrialCase *finding);
int trial_load(TrialSuite *suite, TrialTest *test, TrialReplay *saved);
Digest trial_outcome(TrialResult result, const unsigned char *text);
void trial_search_prepare(TrialSuite *suite);
bool trial_search_begin(TrialSuite *suite, TrialTest *test);
void trial_propose(TrialSuite *suite, TrialRequest *request);
void trial_feedback(TrialSuite *suite, TrialRequest request, bool admitted);
void trial_search_end(TrialSuite *suite, TrialTest *test, int status);
void trial_search_json(Program *p, Buffer *out);
void trial_search_failure(TrialSuite *suite, bool confirmed, unsigned shrinks);

#endif
