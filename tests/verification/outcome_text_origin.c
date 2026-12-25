#include "outcome_text_origin.h"
#include <assert.h>
#include <stdbool.h>

#ifndef OUTCOME_MODE
#define OUTCOME_MODE 0
#endif

extern unsigned nondet_unsigned(void);

static void check_owner_lanes(void) {
    unsigned lane = 0, expected = OUTCOME_TEXT_STATIC;
    for (unsigned j = 0; j < 4; ++j) {
        unsigned assignment = nondet_unsigned() % 4;
        unsigned next = outcome_text_next_lane(lane, assignment);
        if (assignment == OUTCOME_TEXT_STATIC || assignment == OUTCOME_TEXT_OWNED) expected = assignment;
        assert(next < 2);
        assert((next == 0 ? OUTCOME_TEXT_STATIC : OUTCOME_TEXT_OWNED) == expected);
        if (!assignment || assignment == (OUTCOME_TEXT_STATIC | OUTCOME_TEXT_OWNED)) assert(next == lane);
        lane = next;
    }
}

int main(void) {
    OutcomeTextSite text[5] = {0};
    text[0].kinds = OUTCOME_TEXT_STATIC;
    text[1].kinds = OUTCOME_TEXT_OWNED;
    text[4].kinds = OUTCOME_TEXT_UNKNOWN;
    bool connect = (OUTCOME_MODE & 1) != 0, escape = (OUTCOME_MODE & 2) != 0;
    link_outcome_text(text + 0, text + 2);
    link_outcome_text(text + 1, text + 3);
    if (connect) link_outcome_text(text + 2, text + 3);
    if (escape) link_outcome_text(text + 4, text + 2);
    unsigned expected = OUTCOME_TEXT_STATIC | (connect ? OUTCOME_TEXT_OWNED : 0) |
                        (escape ? OUTCOME_TEXT_UNKNOWN : 0);
    assert(outcome_text_root(text + 0)->kinds == expected);
    assert(outcome_text_root(text + 2) == outcome_text_root(text + 0));
    assert(outcome_text_root(text + 1)->kinds == (connect ? expected : OUTCOME_TEXT_OWNED));
    assert(outcome_text_root(text + 3) == outcome_text_root(text + 1));
    assert(outcome_text_root(text + 4)->kinds == (escape ? expected : OUTCOME_TEXT_UNKNOWN));
    assert((outcome_text_root(text + 0) == outcome_text_root(text + 1)) == connect);
    check_owner_lanes();
}
