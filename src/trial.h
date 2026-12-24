#ifndef QS_TRIAL_H
#define QS_TRIAL_H

#include "compiler.h"
#include "trial_layout.h"

typedef struct TrialSettings {
    struct SimSettings *simulation;
    unsigned cases, size;
    uint64_t duration;
    bool has_size, draws, generator, automatic;
} TrialSettings;

static inline bool trial_generator(const Function *f) {
    return f->trial && f->trial->generator;
}

typedef struct TrialSite {
    Node *node;
    Instance *owner;
    Token *name;
    TrialAction action;
    Type type;
    unsigned flags, alternatives, slot, ordinal, event, choice, local;
    Digest *identity;
    TrialSequence *sequence;
    TrialPattern *pattern;
    uint64_t *options;
    Token **texts;
    uint64_t low, high;
    bool dynamic;
    struct TrialRow *pin;
    struct TrialSite *parent;
    struct TrialSite *next;
} TrialSite;

typedef struct TrialPin {
    Token *name;
    TrialSite *site;
    uint64_t value;
    uint64_t *items;
    unsigned count;
    struct TrialPin *next;
} TrialPin;

typedef struct TrialRow {
    Token *site;
    TrialPin *fields;
    struct TrialRow *next;
} TrialRow;

typedef struct TrialOptions {
    struct SimSettings *overrides;
    const char *name, *replay, *focus;
    const char *owner;
    Buffer trace;
    unsigned profile;
    unsigned cases;
    uint64_t seed, duration;
    bool seeded, fresh, fuzz, guided, explain, report, search_set, sim, check_determinism;
} TrialOptions;

typedef struct TrialSuite TrialSuite;

void trial_prepare(Program *p);
unsigned trial_slots(Program *p, unsigned slots);
TrialHeader trial_header(Program *p, Instance *i);
unsigned trial_slot(Program *p);
int trial_control(Program *p, bool redirect, int output, Buffer *capture, size_t limit);
bool trial_child(Program *p);
int run_trials(Program *p, Buffer image, bool redirect);
int run_trial_capture(Program *p, Buffer image, Buffer *out, size_t limit);
bool trial_option(Program *p, const char *arg, const char *next, int *index);
bool property_test(Function *f);
void trial_validate(Program *p);
bool trial_selected(Program *p, Instance *i);
void trial_replay_select(Program *p);
unsigned trial_count(Program *p);

#endif
