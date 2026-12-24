#include "text_origin.h"
#include <assert.h>

#ifndef ORIGIN_SLOTS
#define ORIGIN_SLOTS 4
#endif

extern bool nondet_bool(void);

int main(void) {
    enum { SLOTS = ORIGIN_SLOTS + 1 };
    TextOrigin origins[SLOTS] = {0};
    bool reach[SLOTS][SLOTS] = {{0}};
    bool defined[SLOTS] = {0}, whole[SLOTS] = {0}, blocked[SLOTS] = {0}, result[SLOTS] = {0};
    for (int j = 1; j < SLOTS; ++j) {
        defined[j] = nondet_bool();
        whole[j] = nondet_bool();
        blocked[j] = nondet_bool();
        result[j] = nondet_bool();
        origins[j] = (TextOrigin){j, defined[j], whole[j], blocked[j], result[j]};
        reach[j][j] = true;
    }
    for (int i = 1; i < SLOTS; ++i) {
        for (int j = i + 1; j < SLOTS; ++j) {
            if (!nondet_bool()) continue;
            reach[i][j] = reach[j][i] = true;
            text_origin_link(origins, i, j);
        }
    }
    for (int k = 1; k < SLOTS; ++k)
        for (int i = 1; i < SLOTS; ++i)
            for (int j = 1; j < SLOTS; ++j)
                reach[i][j] |= reach[i][k] && reach[k][j];
    text_origin_finish(origins, SLOTS);
    for (int i = 1; i < SLOTS; ++i) {
        bool known = false, rejected = false, produced = false;
        for (int j = 1; j < SLOTS; ++j) {
            assert((text_origin_root(origins, i) == text_origin_root(origins, j)) == reach[i][j]);
            if (!reach[i][j]) continue;
            known |= whole[j];
            produced |= result[j];
            rejected |= blocked[j] || !defined[j];
        }
        assert(text_origin_whole(origins, i) == (known && !rejected));
        assert(origins[text_origin_root(origins, i)].result == produced);
    }
    unsigned char kinds[SLOTS] = {0};
    bool literal[SLOTS] = {0}, other[SLOTS] = {0}, external[SLOTS] = {0};
    for (int i = 1; i < SLOTS; ++i) {
        literal[i] = nondet_bool();
        other[i] = nondet_bool();
        external[i] = nondet_bool();
        if (external[i]) text_origin_classify(origins, kinds, i, EXTERNAL_TEXT_ORIGIN);
        if (literal[i]) text_origin_classify(origins, kinds, i, LITERAL_TEXT_ORIGIN);
        if (other[i]) text_origin_classify(origins, kinds, i, OTHER_TEXT_ORIGIN);
    }
    for (int i = 1; i < SLOTS; ++i) {
        bool any_literal = false, any_other = false, any_external = false;
        for (int j = 1; j < SLOTS; ++j) {
            any_literal |= reach[i][j] && literal[j];
            any_other |= reach[i][j] && other[j];
            any_external |= reach[i][j] && external[j];
        }
        assert(text_origin_literal(origins, kinds, i) == (any_literal && !any_other && !any_external));
        assert(text_origin_external(origins, kinds, i) == (any_external && !any_other));
    }
    for (int i = 1; i < SLOTS; ++i) origins[i].whole = false;
    for (int i = 1; i < SLOTS; ++i)
        if (whole[i]) text_origin_mark(origins, i);
    for (int i = 1; i < SLOTS; ++i) {
        bool marked = false;
        for (int j = 1; j < SLOTS; ++j)
            marked |= reach[i][j] && whole[j];
        assert(text_origin_marked(origins, i) == marked);
    }
    bool unsupported[SLOTS] = {0};
    for (int i = 1; i < SLOTS; ++i) origins[i].blocked = false;
    for (int i = 1; i < SLOTS; ++i) {
        unsupported[i] = nondet_bool();
        if (unsupported[i]) text_origin_block(origins, i);
    }
    for (int i = 1; i < SLOTS; ++i) {
        bool any_literal = false, invalid = false;
        for (int j = 1; j < SLOTS; ++j) {
            any_literal |= reach[i][j] && literal[j];
            invalid |= reach[i][j] && (other[j] || external[j] || unsupported[j]);
        }
        assert(text_origin_literal_available(origins, kinds, i) == (any_literal && !invalid));
    }
    return 0;
}
