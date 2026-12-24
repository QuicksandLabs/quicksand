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
int rt_sim_open(State *s, Value *handle, Value *count, Value *node, uint64_t schema, unsigned slot);
int rt_sim_enter(State *s, Value *handle, Value *count, Value *node);
int rt_sim_close(State *s, Value *handle, Value *node);
uint64_t rt_sim_close_outcome(State *s, uint64_t *handle, Value *node, unsigned bytes, unsigned char *payload);
int rt_sim_spawn(State *s, Value *handle, Value *args, Entry entry, unsigned layout, unsigned stack);
int rt_sim_spawn_outcome(State *s, uint64_t *handle, Value *args, Entry entry, const WorkerPlan *plan);
int rt_sim_await(State *s, Value *out, Value *handle);
uint64_t rt_sim_await_outcome(State *s, Value *out, uint64_t *handle, unsigned bytes, unsigned char *payload);
int rt_sim_start(State *s, Value *handle, Value *args, Entry entry, uint64_t layout, const Value *options);
int rt_sim_join(State *s, Value *out, Value *handle);
int rt_sim_start_outcome(State *s, uint64_t *handle, Value *args, Entry entry, const WorkerPlan *plan, const Value *options);
uint64_t rt_sim_join_outcome(State *s, Value *out, uint64_t *handle, unsigned bytes, unsigned char *payload);

#endif
