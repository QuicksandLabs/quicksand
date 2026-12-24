#ifndef QS_TEXT_LOAN_FLOW_H
#define QS_TEXT_LOAN_FLOW_H

#include "text_loan.h"

enum { TEXT_OWNER_UNCHANGED, TEXT_OWNER_DEFINED, TEXT_OWNER_DROPPED };

typedef struct {
    uint64_t uses, kills, make, sources;
    unsigned target;
    uint8_t owner_event;
    bool falls, source_owner, direct_use, consuming_growth;
} TextLoanStep;

typedef struct {
    uint64_t live_origins, dead_origins;
    unsigned char owner;
} TextLoanState;

static inline void text_loan_state_merge(TextLoanState *destination, TextLoanState source) {
    if (!source.owner) return;
    destination->live_origins |= source.live_origins;
    destination->dead_origins |= source.dead_origins;
    text_owner_flow_merge(&destination->owner, source.owner);
}

static inline bool text_loan_origin_flow(const TextLoanStep *steps, int count, TextLoanState *states,
                                         uint64_t *live_in, bool *harmful, bool *direct_future) {
    live_in[count+1] = 0;
    direct_future[count+1] = false;
    for (int pc = count; pc > 0; --pc) {
        TextLoanStep step = steps[pc];
        uint64_t fall = step.falls ? live_in[pc+1] : 0;
        live_in[pc] = step.uses | (fall & ~step.kills) |
                      (step.target ? live_in[step.target] : 0);
        direct_future[pc] = step.direct_use || (step.falls && direct_future[pc+1]) ||
                            (step.target && direct_future[step.target]);
    }
    states[1].owner = 1;
    bool valid = true;
    for (int pc = 1; pc <= count; ++pc) {
        TextLoanState state = states[pc];
        if (!state.owner) continue;
        TextLoanStep step = steps[pc];
        if (step.target) text_loan_state_merge(states + step.target, state);
        if (step.uses & state.dead_origins) valid = false;
        bool make_live = (step.sources & state.live_origins) != 0;
        bool make_dead = (step.sources & state.dead_origins) != 0;
        if (step.source_owner) {
            make_live = true;
            if (state.owner != 2) { make_dead = true; valid = false; }
        }
        if (step.owner_event != TEXT_OWNER_UNCHANGED) {
            uint64_t origins = state.live_origins | state.dead_origins;
            bool survives = step.falls && (origins & live_in[pc+1] & ~step.kills);
            if (step.owner_event == TEXT_OWNER_DROPPED) harmful[pc] = survives;
            if (survives || ((step.uses & origins) && !step.consuming_growth)) valid = false;
            state.dead_origins |= state.live_origins;
            state.live_origins = 0;
            state.owner = step.owner_event == TEXT_OWNER_DEFINED ? 2 : 1;
        }
        state.live_origins &= ~step.kills;
        state.dead_origins &= ~step.kills;
        if (make_live) state.live_origins |= step.make;
        if (make_dead) state.dead_origins |= step.make;
        if (step.falls) text_loan_state_merge(states + pc+1, state);
    }
    return valid;
}

#endif
