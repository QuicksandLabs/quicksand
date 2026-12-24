#define _GNU_SOURCE
#include "trial_internal.h"
#include "sim_settings.h"
#include "native_target.h"
#include "sample_layout.h"
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

_Static_assert((unsigned)TRIAL_PROBES >= COVER_COUNTERS, "trial snapshot must hold all required witnesses");

static void channel(int ends[2]) {
    if (pipe2(ends, O_CLOEXEC)) fatal("cannot open test channel: %s", strerror(errno));
    for (unsigned j = 0; j < 2; ++j) {
        if (ends[j] > STDERR_FILENO) continue;
        int fd = fcntl(ends[j], F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
        close(ends[j]);
        if (fd < 0) fatal("cannot reserve test channel");
        ends[j] = fd;
    }
}

bool trial_selected(Program *p, Instance *i) {
    TrialOptions *options = p->trial_options;
    if (sim_block(i->function) != (options && options->sim)) return false;
    if (!options) return true;
    Function *f = i->function;
    if (options->name && strcmp(f->name->text, options->name)) return false;
    return !options->replay || (options->profile == i->profile && !strcmp(f->module->source.path, options->owner));
}

static void map_sites(TrialTest *map, Instance *instance, unsigned slot) {
    for (Instruction *op = instance->first; op; op = op->next) {
        if (op->op != TRIAL && !(op->op == SCHED_OPEN && sim_threads(instance))) continue;
        TrialSite *site = op->trial;
        if (map->count == TRIAL_DRAWS) error(op->token, "too many test operations");
        site->slot = slot;
        site->ordinal = map->count;
        map->sites[map->count++] = site;
        if (trial_choice(site->action)) {
            site->choice = map->choice_count;
            map->choices[map->choice_count++] = site;
        }
        if (site->action == TRIAL_EVENT) {
            if (map->event_count == TRIAL_EVENTS) error(op->token, "too many test events");
            site->event = map->event_count;
            map->events[map->event_count++] = site;
        }
    }
}

void trial_activate(TrialSuite *suite, TrialTest *test) {
    TrialTest map = suite->layout;
    map_sites(&map, test->instance, suite->slot);
    if (map.count != test->count || map.event_count != test->event_count || map.choice_count != test->choice_count)
        fatal("inconsistent property site layout");
}

void trial_prepare(Program *p) {
    if (!p->testing || p->trials) return;
    bool selected = false, needed = p->trial_options != NULL;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->reachable || !i->function->test) continue;
        selected = true;
        needed |= i->function->trial != NULL;
    }
    if (!selected && p->trial_options && p->trial_options->name)
        fatal("no matching test '%s'", p->trial_options->name);
    if (!selected && p->trial_options && p->trial_options->fuzz)
        fatal("%s", p->trial_options->sim ? "sim requires at least one simulation" : "fuzz requires at least one test");
    if (!needed) return;
    if (!p->trial_options) p->trial_options = allocate(sizeof(TrialOptions));
    TrialSuite *suite = p->trials = allocate(sizeof(*suite));
    suite->program = p;
    suite->slot = p->coverage ? cover_slots(p) : p->cpu_tables;
    if (p->trial_options->check_determinism) p->coverage->trace_slot = suite->slot + 1;
    suite->tests = allocate((size_t)p->instance_count * sizeof(TrialTest));
    if (p->trial_options->fuzz) trial_search_prepare(suite);
    channel(suite->requests);
    channel(suite->results);
    suite->layout.sites = allocate(TRIAL_DRAWS * sizeof(TrialSite *));
    suite->layout.choices = allocate(TRIAL_DRAWS * sizeof(TrialSite *));
    suite->layout.events = allocate(TRIAL_EVENTS * sizeof(TrialSite *));
    for (Instance *i = p->instances; i; i = i->next)
        if (i->retained && !i->function->test && (sim_threads(i) || trial_generator(i->function)))
            map_sites(&suite->layout, i, suite->slot);
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->reachable || !i->function->test) continue;
        TrialTest map = suite->layout;
        map_sites(&map, i, suite->slot);
    }
}

unsigned trial_slots(Program *p, unsigned slots) {
    if (!p->trials) return slots;
    unsigned added = p->trial_options->check_determinism ? 3 : 1;
    if (slots != p->trials->slot || slots > INT32_MAX / 8 - added) fatal("invalid test storage layout");
    return slots + added;
}

static uint64_t test_seed(Function *f) {
    if (f->trial && f->trial->simulation && f->trial->simulation->seeded) return f->trial->simulation->seed;
    Digest d = digest(f->name->text, f->name->length);
    uint64_t seed;
    memcpy(&seed, d.bytes, sizeof(seed));
    return seed;
}

unsigned trial_slot(Program *p) {
    return p->trials->slot;
}

TrialHeader trial_header(Program *p, Instance *i) {
    TrialSuite *suite = p->trials;
    if (suite->launched >= (unsigned)p->instance_count) fatal("invalid test launch count");
    TrialTest *test = suite->tests + suite->launched;
    *test = suite->layout;
    map_sites(test, i, suite->slot);
    test->index = suite->launched++;
    test->instance = i;
    Function *f = i->function;
    test->name = f->all_variants ? format("%s [%s]", f->name->text, profile_text(i->profile)) : f->name->text;
    test->seed = p->trial_options->seeded ? p->trial_options->seed : test_seed(f);
    TrialRow **tail = &test->pins;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op != TRIAL) continue;
        TrialSite *site = op->trial;
        if (site->action == TRIAL_PIN) {
            *tail = site->pin;
            tail = &site->pin->next;
            ++test->pin_count;
        }
    }
    TrialHeader header = {.version = TRIAL_VERSION, .index = test->index, .slot = suite->slot,
                          .tracing = p->trial_options->check_determinism,
                          .events = test->event_count, .site_count = test->count,
                          .input = suite->requests[0], .output = suite->results[1]};
    Coverage *all = p->coverage;
    if (all) {
        header.offset = all->offset;
        if (all->required_only) header.flags = all->count;
        else {
            all->tests[all->launched++] = i;
            header.probes = all->count;
            header.layout = sample_layout(all->count + (all->count + 511) / 512, all->sample_count);
        }
    }
    return header;
}

bool trial_child(Program *p) {
    TrialSuite *suite = p->trials;
    return !fcntl(suite->requests[0], F_SETFD, 0) && !fcntl(suite->results[1], F_SETFD, 0);
}

unsigned trial_count(Program *p) {
    return p->trials ? p->trials->tests_run : p->coverage->admitted;
}
