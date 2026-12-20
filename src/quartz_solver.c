#include "quartz_linear.h"
#include <string.h>

typedef struct {
    LinearWorkspace *work;
    unsigned inputs, next, *budget;
} Search;

typedef enum { EXHAUSTED, CONTINUE_SEARCH, CONTRADICTION } Result;

static uint64_t magnitude(int64_t n) {
    return n >= 0 ? (uint64_t)n : (uint64_t)(-(n + 1)) + 1;
}

static uint64_t gcd(uint64_t a, uint64_t b) {
    while (b) {
        uint64_t remainder = a % b;
        a = b;
        b = remainder;
    }
    return a;
}

static bool spend(Search *s, unsigned amount) {
    if (*s->budget < amount) {
        *s->budget = 0;
        return false;
    }
    *s->budget -= amount;
    return true;
}

static int derive(Search *s, LinearRule rule) {
    LinearWorkspace *w = s->work;
    unsigned n = s->inputs + w->proof.count;
    if (n == LINEAR_CAPACITY || !spend(s, 1)) return -1;
    if (!linear_reduce(&w->rows[rule.left], &w->rows[rule.right], rule, &w->rows[n])) return -1;
    w->proof.steps[w->proof.count++] = rule;
    return (int)n;
}

static Result remember(Search *s, uint16_t index) {
    LinearWorkspace *w = s->work;
    const LinearBound *row = &w->rows[index];
    uint64_t scale = 0;
    for (unsigned j = 0; j < LINEAR_VARIABLES && scale != 1; ++j)
        scale = gcd(scale, magnitude(row->coefficient[j]));
    if (!scale) {
        if (row->limit >= 0) return CONTINUE_SEARCH;
        w->proof.result = index;
        return CONTRADICTION;
    }
    if (scale > 1) {
        int cut = derive(s, (LinearRule){index, index, 1, 0, scale});
        if (cut < 0) return EXHAUSTED;
        index = (uint16_t)cut;
        row = &w->rows[index];
    }
    if (!spend(s, s->next + 1)) return EXHAUSTED;
    for (unsigned j = 0; j < s->next; ++j) {
        const LinearBound *old = &w->rows[w->next[j]];
        if (memcmp(old->coefficient, row->coefficient, sizeof(row->coefficient))) continue;
        if (old->limit > row->limit) w->next[j] = index;
        return CONTINUE_SEARCH;
    }
    if (s->next == LINEAR_CAPACITY) return EXHAUSTED;
    w->next[s->next++] = index;
    return CONTINUE_SEARCH;
}

static unsigned select_axis(LinearWorkspace *w, unsigned live) {
    unsigned best = LINEAR_VARIABLES, cost = UINT32_MAX;
    for (unsigned j = 0; j < LINEAR_VARIABLES; ++j) {
        unsigned above = 0, below = 0;
        for (unsigned i = 0; i < live; ++i) {
            int64_t a = w->rows[w->live[i]].coefficient[j];
            above += a > 0;
            below += a < 0;
        }
        if ((above || below) && above * below < cost) {
            cost = above * below;
            best = j;
            if (!cost) break;
        }
    }
    return best;
}

static Result eliminate(Search *s, unsigned live, unsigned axis) {
    LinearWorkspace *w = s->work;
    for (unsigned i = 0; i < live; ++i) {
        uint16_t index = w->live[i];
        if (!w->rows[index].coefficient[axis]) w->next[s->next++] = index;
    }
    for (unsigned i = 0; i < live; ++i) {
        uint16_t left = w->live[i];
        int64_t a = w->rows[left].coefficient[axis];
        if (a <= 0) continue;
        if (!spend(s, live)) return EXHAUSTED;
        for (unsigned j = 0; j < live; ++j) {
            uint16_t right = w->live[j];
            int64_t b = w->rows[right].coefficient[axis];
            if (b >= 0) continue;
            uint64_t divisor = gcd((uint64_t)a, magnitude(b));
            LinearRule rule = {left, right, magnitude(b) / divisor, (uint64_t)a / divisor, 1};
            int n = derive(s, rule);
            if (n < 0) return EXHAUSTED;
            Result r = remember(s, (uint16_t)n);
            if (r != CONTINUE_SEARCH) return r;
        }
    }
    return CONTINUE_SEARCH;
}

static void compact(LinearProof *proof, unsigned count) {
    bool used[LINEAR_CAPACITY] = {0};
    uint16_t index[LINEAR_CAPACITY];
    used[proof->result] = true;
    for (unsigned i = proof->count; i > 0; --i) {
        if (!used[count + i - 1]) continue;
        LinearRule rule = proof->steps[i - 1];
        used[rule.left] = used[rule.right] = true;
    }
    for (unsigned i = 0; i < count; ++i) index[i] = (uint16_t)i;
    unsigned n = 0;
    for (unsigned i = 0; i < proof->count; ++i) {
        if (!used[count + i]) continue;
        LinearRule rule = proof->steps[i];
        rule.left = index[rule.left];
        rule.right = index[rule.right];
        index[count + i] = (uint16_t)(count + n);
        proof->steps[n++] = rule;
    }
    proof->result = index[proof->result];
    proof->count = n;
}

bool linear_search(const LinearBound *inputs, unsigned count, LinearWorkspace *work, unsigned *budget) {
    work->proof.count = 0;
    work->proof.result = LINEAR_CAPACITY;
    if (!count || count > LINEAR_INPUTS) return false;
    Search s = {.inputs = count, .work = work, .budget = budget};
    Result r = CONTINUE_SEARCH;
    for (unsigned i = 0; i < count && r == CONTINUE_SEARCH; ++i) {
        work->rows[i] = inputs[i];
        r = remember(&s, (uint16_t)i);
    }
    while (r == CONTINUE_SEARCH && s.next) {
        unsigned live = s.next;
        if (!spend(&s, live)) return false;
        memcpy(work->live, work->next, live * sizeof(*work->next));
        s.next = 0;
        unsigned axis = select_axis(work, live);
        if (axis == LINEAR_VARIABLES) return false;
        r = eliminate(&s, live, axis);
    }
    if (r != CONTRADICTION) return false;
    compact(&work->proof, count);
    return true;
}
