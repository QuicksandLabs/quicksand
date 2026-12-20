#include "quartz_linear.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static LinearWorkspace workspace;
static LinearBound replay[LINEAR_CAPACITY];
static unsigned tried, checked;

static bool verify(LinearBound *facts, unsigned n) {
    unsigned budget = 1000000;
    return linear_check(facts, n, &workspace.proof, replay, &budget);
}

static bool solve(LinearBound *facts, unsigned n) {
    ++tried;
    unsigned budget = 1000000;
    if (!linear_search(facts, n, &workspace, &budget)) return false;
    assert(verify(facts, n));
    ++checked;
    return true;
}

static void invalid_rules(void) {
    LinearBound facts[] = {{{2}, -1}, {{-1}, 0}};
    assert(solve(facts, 2));
    assert(workspace.proof.count == 2);
    LinearProof *p = &workspace.proof;
    LinearRule first = p->steps[0];
    assert(first.divisor == 2);
    assert(replay[2].limit == -1);
    p->steps[0].divisor = 3;
    assert(!verify(facts, 2));
    p->steps[0].divisor = 0;
    assert(!verify(facts, 2));
    p->steps[0] = first;
    p->steps[0].p = p->steps[0].q = 0;
    assert(!verify(facts, 2));
    p->steps[0] = first;
    p->steps[0].left = 2;
    assert(!verify(facts, 2));
    p->steps[0] = first;
    p->steps[1].right = UINT16_MAX;
    assert(!verify(facts, 2));
    assert(solve(facts, 2));
    unsigned budget = p->count;
    assert(!linear_check(facts, 2, p, replay, &budget));
    budget = p->count + 1;
    assert(linear_check(facts, 2, p, replay, &budget));
    assert(!budget);
    facts[0].limit = 0;
    assert(!verify(facts, 2));
    facts[0].limit = -1;
    ++facts[0].coefficient[LINEAR_VARIABLES - 1];
    assert(!verify(facts, 2));
    p->result = 0;
    assert(!verify(facts, 2));
    p->result = UINT32_MAX;
    assert(!verify(facts, 2));
    p->count = UINT32_MAX;
    assert(!verify(facts, 2));
    assert(!solve(facts, 0));
    assert(!solve(facts, LINEAR_INPUTS + 1));
    assert(!linear_search(facts, 2, &workspace, &budget));
}

static void extremes(void) {
    LinearBound a = {{INT64_MIN}, INT64_MIN};
    LinearBound b = {{INT64_MAX}, INT64_MAX};
    LinearBound result;
    LinearRule rule = {.p = 1, .divisor = UINT64_C(1) << 63};
    assert(linear_reduce(&a, &b, rule, &result));
    assert(result.coefficient[0] == -1 && result.limit == -1);
    rule = (LinearRule){0, 0, UINT64_MAX, UINT64_MAX, 1};
    assert(!linear_reduce(&a, &a, rule, &result));
    assert(!linear_reduce(&b, &b, rule, &result));
    rule = (LinearRule){0, 0, 1, 1, 1};
    a.limit = ((__int128_t)INT64_MAX << 64) | UINT64_MAX;
    b.limit = 1;
    assert(!linear_reduce(&a, &b, rule, &result));
    a.limit = -a.limit - 1;
    b.limit = -1;
    assert(!linear_reduce(&a, &b, rule, &result));
    rule = (LinearRule){0, 0, 1, 0, 1};
    assert(linear_reduce(&a, &b, rule, &result));
    assert(result.limit == a.limit);
    rule.p = 2;
    assert(!linear_reduce(&a, &b, rule, &result));
    LinearBound huge[] = {{{INT64_MIN}, -1}, {{1}, 0}};
    assert(solve(huge, 2));
    LinearBound zero[] = {{{0}, 0}};
    assert(!solve(zero, 1));
    zero->limit = -1;
    assert(solve(zero, 1));
    assert(!workspace.proof.count);
}

static void single_variable(void) {
    LinearBound pair[] = {{{1}, 0}, {{-1}, 0}};
    for (int a = 1; a <= 9; ++a) {
        for (int b = -9; b < 0; ++b) {
            for (int p = -12; p <= 12; ++p) {
                for (int q = -12; q <= 12; ++q) {
                    pair[0] = (LinearBound){{a}, p};
                    pair[1] = (LinearBound){{b}, q};
                    bool feasible = false;
                    for (int x = -12; x <= 12; ++x)
                        if (a * x <= p && b * x <= q) feasible = true;
                    assert(solve(pair, 2) != feasible);
                }
            }
        }
    }
}

static uint32_t random_state = 42;

static int small(int radius) {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return (int)(random_state % (unsigned)(2 * radius + 1)) - radius;
}

static void paired_variables(void) {
    unsigned before = checked;
    for (unsigned trial = 0; trial < 12000; ++trial) {
        LinearBound bounds[10] = {{{1}, 5}, {{-1}, 5}, {{0, 1}, 5}, {{0, -1}, 5}};
        for (unsigned j = 4; j < 10; ++j) {
            bounds[j].coefficient[0] = small(8);
            bounds[j].coefficient[1] = small(8);
            bounds[j].limit = small(32);
        }
        if (!solve(bounds, 10)) continue;
        for (int x = -5; x <= 5; ++x) {
            for (int y = -5; y <= 5; ++y) {
                bool accepted = true;
                for (unsigned j = 4; j < 10; ++j) {
                    LinearBound *b = &bounds[j];
                    if (b->coefficient[0] * x + b->coefficient[1] * y > b->limit) accepted = false;
                }
                assert(!accepted);
            }
        }
    }
    assert(checked - before > 6000);
}

static void chain(void) {
    LinearBound bounds[LINEAR_VARIABLES + 1] = {0};
    for (unsigned j = 0; j < LINEAR_VARIABLES; ++j) {
        bounds[j].coefficient[j] = 1;
        if (j) bounds[j].coefficient[j - 1] = -1;
    }
    bounds[LINEAR_VARIABLES].coefficient[LINEAR_VARIABLES - 1] = -1;
    bounds[LINEAR_VARIABLES].limit = -1;
    assert(solve(bounds, LINEAR_VARIABLES + 1));
    for (unsigned j = 0; j <= LINEAR_VARIABLES; ++j) {
        ++bounds[j].limit;
        assert(!verify(bounds, LINEAR_VARIABLES + 1));
        --bounds[j].limit;
    }
    bounds[0].limit = 1;
    assert(!solve(bounds, LINEAR_VARIABLES + 1));
}

int main(void) {
    invalid_rules();
    extremes();
    single_variable();
    paired_variables();
    chain();
    printf("%u Quartz linear systems, %u contradictions replayed\n", tried, checked);
    return 0;
}
