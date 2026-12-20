#ifndef QS_SIM_SETTINGS_H
#define QS_SIM_SETTINGS_H

#include "context.h"
#include "trial.h"

typedef struct SimSettings {
    Token *scheduler, *clock, *faults, *search;
    uint64_t seed;
    unsigned threads;
    bool block, atomics, seeded, guided;
} SimSettings;

static inline bool sim_block(const Function *f) {
    return f->trial && f->trial->simulation && f->trial->simulation->block;
}

SimSettings *sim_settings(Function *f);
bool sim_setting(Function *f, Token *slot, Token **at);
void sim_configure(Program *p, Function *f);
void sim_options(TrialOptions *options, const char *input);
void sim_replay(Program *p, unsigned threads, bool atomics);

#endif
