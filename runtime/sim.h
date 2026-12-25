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
void rt_sim_point(State *s, unsigned site);
void rt_sim_sleep(State *s, unsigned site, uint64_t until);
typedef struct {
    uintptr_t entry;
    const NativeDiagnosticPlan *plan;
} NativeDiagnosticEntry;

typedef struct {
    unsigned char *data;
    size_t stride;
} NativeDiagnosticScope;

_Static_assert(sizeof(NativeDiagnosticEntry) == 2 * WHOLE_SLOT_SIZE &&
               sizeof(NativeDiagnosticScope) == 2 * WHOLE_SLOT_SIZE, "native simulated diagnostic layout");

void rt_sim_native_point(State *, unsigned);
void rt_sim_native_sleep(State *, unsigned, uint64_t);
int rt_sim_open_native_outcomes(State *, Duty *, uint64_t, uint64_t, unsigned, const NativeDiagnosticScope *);
int rt_sim_close_native_outcomes(State *, Duty *);
int rt_sim_enter_native_outcomes(State *, Duty *, uint64_t, const NativeDiagnosticScope *);
int rt_sim_spawn_native_owned_text_outcome_raw(State *, uint64_t *, const uint64_t *, const NativeDiagnosticEntry *, unsigned, unsigned);
int rt_sim_spawn_native_owned_list_outcome_raw(State *, uint64_t *, const uint64_t *, const NativeDiagnosticEntry *, unsigned, unsigned);
int rt_sim_spawn_native_header_outcome_raw(State *,uint64_t *,const uint64_t *,const NativeHeaderResultEntry *,unsigned,unsigned);
int rt_sim_spawn_native_outcome_raw(State *, uint64_t *, const uint64_t *, const NativeDiagnosticEntry *, unsigned, unsigned);
int rt_sim_await_native_outcome_raw(State *, uint64_t *, uint64_t *, const NativeDiagnosticTarget *, unsigned);
int rt_sim_spawn_native_words_raw(State *, uint64_t *, const uint64_t *, WordEntry, unsigned, unsigned);
int rt_sim_spawn_native_owned_words_raw(State *, uint64_t *, const uint64_t *, const ThreadResultEntry *, unsigned, unsigned);
int rt_sim_await_native_packet_raw(State *, uint64_t *, uint64_t *, unsigned);
int rt_sim_await_native_unique_text_raw(State *, unsigned char **, uint64_t *);
TaskWord rt_sim_await_native_word_raw(State *, uint64_t *);
int rt_thread_start_native_outcome_words(State *, uint64_t *, const uint64_t *, const NativeDiagnosticEntry *, uint64_t, const ThreadOptions *);
int rt_thread_join_native_managed_outcome_words(State *, uint64_t *, uint64_t *, const NativeDiagnosticTarget *);
int rt_thread_join_native_header_outcome_words(State *,uint64_t *,uint64_t *,const NativeDiagnosticTarget *);
int rt_thread_join_native_outcome_words(State *, uint64_t *, uint64_t *, const NativeDiagnosticTarget *);
int rt_sim_thread_start_native_owned_text_outcome_words(State *, uint64_t *, const uint64_t *, const NativeDiagnosticEntry *, uint64_t, const ThreadOptions *);
int rt_sim_thread_start_native_owned_list_outcome_words(State *, uint64_t *, const uint64_t *, const NativeDiagnosticEntry *, uint64_t, const ThreadOptions *);
int rt_sim_thread_start_native_header_outcome_words(State *,uint64_t *,const uint64_t *,const NativeHeaderResultEntry *,uint64_t,const ThreadOptions *);
int rt_sim_thread_start_native_outcome_words(State *, uint64_t *, const uint64_t *, const NativeDiagnosticEntry *, uint64_t, const ThreadOptions *);
int rt_sim_thread_join_native_outcome_words(State *, uint64_t *, uint64_t *, const NativeDiagnosticTarget *);
int rt_sim_native_start(State *, uint64_t *, const void *, ThreadEntry, uint64_t, const ThreadOptions *);
int rt_sim_native_join(State *, void *, uint64_t *);
int rt_sim_open(State *s, Duty *node, uint64_t count, uint64_t schema, unsigned slot);
int rt_sim_close(State *s, Duty *node);
int rt_sim_enter(State *, Duty *, uint64_t);
int rt_sim_spawn_raw(State *, uint64_t *, Value *, Entry, unsigned, unsigned);
int rt_sim_await_raw(State *, Value *, uint64_t *);
int rt_sim_spawn_words_raw(State *, uint64_t *, const uint64_t *, WordEntry, unsigned, unsigned);
int rt_sim_await_packet_raw(State *, uint64_t *, uint64_t *, unsigned);
int rt_sim_spawn_typed_words_raw(State *, uint64_t *, const uint64_t *, const ThreadResultEntry *, unsigned, unsigned);
int rt_sim_await_unique_text_raw(State *, unsigned char **, uint64_t *);
TaskWord rt_sim_await_word_raw(State *, uint64_t *);
int rt_sim_start(State *, uint64_t *, const void *, ThreadEntry, uint64_t, const ThreadOptions *);
int rt_sim_join(State *, void *, uint64_t *);

#endif
