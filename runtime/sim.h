#ifndef QS_SIM_H
#define QS_SIM_H

#include "runtime.h"
#include "trial_layout.h"

typedef struct Simulation Simulation;
typedef struct Trial Trial;

void sim_switch(void **previous, void *next, Simulation *pool);
unsigned trial_schedule(Trial *trial, unsigned site, uint64_t signature, unsigned count);
void trial_observe(Trial *trial, TrialDimension kind, unsigned site, uint64_t value);
void trial_launched(Trial *trial, unsigned tasks);
uint64_t *trial_clock(Trial *trial);
void sim_point(State *s, unsigned site);
void sim_sleep(State *s, unsigned site, uint64_t until);
int rt_sim_open(State *s, Duty *node, uint64_t count, uint64_t schema, unsigned slot);
int rt_sim_close(State *s, Duty *node);
int rt_sim_spawn_raw(State *, uint64_t *, Value *, Entry, unsigned, unsigned);
int rt_sim_await_raw(State *, Value *, uint64_t *);
int rt_sim_spawn_words_raw(State *, uint64_t *, const uint64_t *, WordEntry, unsigned, unsigned);
int rt_sim_await_packet_raw(State *, uint64_t *, uint64_t *, unsigned);
TaskWord rt_sim_await_word_raw(State *, uint64_t *);
int rt_sim_start(State *s, Value *handle, Value *args, Entry entry, uint64_t layout, const Value *options);
int rt_sim_join(State *s, Value *out, Value *handle);
int rt_sim_join_raw(State *s, Value *out, uint64_t *handle);

#endif
