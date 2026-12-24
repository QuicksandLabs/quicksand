#include "outcome_text_origin.h"
#include <assert.h>
#include <stdbool.h>

#ifndef OUTCOME_MODE
#define OUTCOME_MODE 0
#endif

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
}
