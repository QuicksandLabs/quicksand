#include "trial_search.h"
#include "sim_settings.h"

static bool target_name(Function *f, const char *target) {
    if (!strcmp(f->name->text, target)) return true;
    if (!f->receiver) return false;
    Token *r = f->receiver->name;
    return !strncmp(r->text, target, r->length) && target[r->length] == '.' &&
           !strcmp(f->name->text, target + r->length + 1);
}

void trial_search_prepare(TrialSuite *suite) {
    Program *p = suite->program;
    TrialSearch *search = suite->search = allocate(sizeof(*search));
    search->suite = suite;
    search->seen = allocate(p->coverage->count * sizeof(unsigned));
    search->queue = allocate((size_t)p->instance_count * sizeof(Instance *));
    search->visited = allocate((size_t)p->instance_count);
    search->known = allocate(MAX_SLOTS + 1);
    search->constants = allocate((MAX_SLOTS + 1) * sizeof(uint64_t));
    const char *target = p->trial_options->focus;
    if (!target) return;
    for (Module *m = p->modules; m; m = m->next) {
        for (Function *f = m->functions; f; f = f->next) {
            if (!target_name(f, target)) continue;
            if (search->focus) fatal("ambiguous fuzz target '%s'", target);
            search->focus = f;
        }
    }
    if (!search->focus) fatal("unknown fuzz target '%s'", target);
}

bool trial_search_begin(TrialSuite *suite, TrialTest *test) {
    TrialSearch *search = suite->search;
    TrialOptions *options = suite->program->trial_options;
    search->test = test;
    search->report = test->report = allocate(sizeof(TrialReport));
    search->report->fixed = !property_test(test->instance->function);
    Function *f = test->instance->function;
    SimSettings *sim = f->trial ? f->trial->simulation : NULL;
    bool guided = options->guided || (sim && !options->search_set && (options->focus || sim->guided));
    search->report->guided = guided && !search->report->fixed && !options->replay;
    search->literal_count = search->attempt = search->prefix_count = search->context = 0;
    search->operation = SEARCH_RESTART;
    search->parent = NULL;
    memset(search->seen, 0, suite->program->coverage->count * sizeof(unsigned));
    memset(search->scores, 0, sizeof(search->scores));
    memset(search->paths, 0, sizeof(search->paths));
    memset(search->groups, 0, sizeof(search->groups));
    trial_collect_goals(search);
    if (!search->report->fixed && !sim) {
        bool controllable = false;
        for (unsigned j = 0; j < test->choice_count; ++j)
            if (search->visited[test->choices[j]->owner->ordinal]) controllable = true;
        if (!controllable) {
            search->report->guided = false;
            search->report->fixed = true;
        }
    }
    if (search->report->guided) trial_read_corpus(search);
    return search->report->fixed;
}

void trial_search_failure(TrialSuite *suite, bool confirmed, unsigned shrinks) {
    if (!suite->search) return;
    suite->search->report->confirmed = confirmed;
    suite->search->report->shrinks = shrinks;
}

static SearchOp select_operation(TrialSearch *search, unsigned step) {
    TrialReport *report = search->report;
    if (!search->prefix_count || step < 2 || step % 8 == 0) return SEARCH_RESTART;
    if (search->literal_count && step < 6) return SEARCH_CONSTANT;
    search->context = report->streak > 48 ? 3 : search->focus && !report->focused ? 2 : report->paths < 4 ? 0 : 1;
    SearchScore *scores = search->scores[search->context];
    SearchOp best = SEARCH_RESTART;
    uint64_t top = 0;
    for (unsigned j = 0; j < SEARCH_OPERATORS; ++j) {
        if (j == SEARCH_SPLICE && search->prefix_count < 2) continue;
        if (j == SEARCH_CONSTANT && !search->literal_count) continue;
        SearchScore score = scores[j];
        if (!score.uses) return (SearchOp)j;
        uint64_t value = (score.reward * 2048) / (score.cost + 1) + (uint64_t)(step + 1) * 32 / score.uses;
        if (value > top) {
            top = value;
            best = (SearchOp)j;
        }
    }
    return best;
}

static SearchPrefix *select_prefix(TrialSearch *search, uint64_t seed) {
    if (search->report->streak > 24 || !(seed & 3)) return search->prefixes + seed % search->prefix_count;
    unsigned a = (unsigned)seed % search->prefix_count;
    unsigned b = (unsigned)(seed >> 32) % search->prefix_count;
    SearchPrefix *first = search->prefixes + a, *second = search->prefixes + b;
    uint64_t x = (uint64_t)first->weight * (1 + second->reuse), y = (uint64_t)second->weight * (1 + first->reuse);
    return x > y || (x == y && first->count < second->count) ? first : second;
}

static uint64_t adjusted(TrialDraw draw, uint64_t key) {
    return key < draw.low ? draw.low : key > draw.high ? draw.high : key;
}

static bool try_constant(TrialSearch *search, TrialDraw *draws, unsigned count) {
    if (!search->literal_count) return false;
    unsigned attempt = search->attempt++;
    SearchLiteral literal = search->literals[attempt % search->literal_count];
    unsigned offset = attempt / search->literal_count;
    unsigned first = offset % count;
    for (unsigned j = 0; j < count; ++j) {
        TrialDraw *draw = draws + ((j + first) % count);
        Type type = draw->flags & 255;
        if (type != literal.type && (!integer(type) || !integer(literal.type))) continue;
        uint64_t key = trial_order(type, literal.bits);
        if (key < draw->low || key > draw->high) continue;
        unsigned side = (offset / count) % 3;
        if (side == 1 && key < draw->high) ++key;
        if (side == 2 && key > draw->low) --key;
        if (draw->value == key) continue;
        draw->value = key;
        return true;
    }
    return false;
}

static void mutate(TrialDraw *draws, unsigned count, unsigned index, SearchOp op, uint64_t seed) {
    TrialDraw *draw = draws + index;
    Type type = draw->flags & 255;
    if (floating(type)) {
        draw->value = bits_real(seed & 1 ? 0.0 : seed & 2 ? 1.0 : -1.0);
        return;
    }
    if (op == SEARCH_COPY) {
        unsigned source = (unsigned)(seed >> 16) % count;
        for (unsigned j = 0; j < count; ++j) {
            TrialDraw other = draws[(source + j) % count];
            if (other.flags == draw->flags && other.value != draw->value) {
                draw->value = adjusted(*draw, other.value);
                return;
            }
        }
    }
    if (op == SEARCH_NEAR) {
        uint64_t bit = UINT64_C(1) << (seed & 63);
        switch ((seed >> 8) & 3) {
        case 0: draw->value += draw->value < draw->high; return;
        case 1: draw->value -= draw->value > draw->low; return;
        case 2: draw->value = adjusted(*draw, draw->value ^ bit); return;
        default: draw->value = draw->low + (draw->high - draw->low) / 2; return;
        }
    }
    uint64_t bound = seed & 1 ? draw->high : seed & 2 ? draw->low : adjusted(*draw, trial_order(type, 0));
    if (bound == draw->value) bound = bound == draw->low ? draw->high : draw->low;
    draw->value = bound;
}

void trial_propose(TrialSuite *suite, TrialRequest *request) {
    TrialSearch *search = suite->search;
    search->parent = NULL;
    search->operation = SEARCH_RESTART;
    if (!search->report->guided) return;
    SearchOp op = search->operation = select_operation(search, request->ordinal);
    if (op == SEARCH_RESTART) return;
    uint64_t seed = trial_mix(request->seed);
    SearchPrefix *parent = search->parent = select_prefix(search, seed);
    ++parent->reuse;
    ++search->report->reused;
    unsigned count = parent->count;
    unsigned index = (unsigned)(seed >> 32) % count;
    TrialDraw *draws = suite->proposal;
    memcpy(draws, parent->draws, count * sizeof(TrialDraw));
    request->command = TRIAL_MUTATE;
    request->count = count;
    if (op == SEARCH_SUFFIX) {
        request->count = index;
    } else if (op == SEARCH_SPLICE) {
        SearchPrefix *other = search->prefixes + (parent - search->prefixes + 1) % search->prefix_count;
        if (index < other->count) {
            memcpy(draws + index, other->draws + index, (other->count - index) * sizeof(TrialDraw));
            request->count = other->count;
        }
    } else if (op == SEARCH_CONSTANT) {
        if (!try_constant(search, draws, count)) mutate(draws, count, index, SEARCH_EDGE, seed);
    } else if (op == SEARCH_COMBINE) {
        unsigned changes = 2 + (unsigned)(seed & 3);
        for (unsigned j = 0; j < changes; ++j) {
            seed = trial_mix(seed + j);
            index = (unsigned)(seed >> 32) % count;
            if (!(seed & 1) || !try_constant(search, draws, count))
                mutate(draws, count, index, seed & 2 ? SEARCH_NEAR : SEARCH_EDGE, seed);
        }
    } else mutate(draws, count, index, op, seed);
}
