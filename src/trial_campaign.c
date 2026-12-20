#include "trial_internal.h"
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    TrialSuite *suite;
    TrialTest *test;
    unsigned goal, generated, discarded, attempted, pinned, size, replayed;
    uint64_t deadline;
    TrialSite *filter;
    Digest replayed_inputs[TRIAL_REGRESSIONS];
    bool fixed, expired;
} Campaign;

typedef struct EventCount {
    const char *label;
    uint64_t count;
} EventCount;

static int by_label(const void *x, const void *y) {
    const EventCount *a = x, *b = y;
    return strcmp(a->label, b->label);
}

static void event_counts(TrialSuite *suite, TrialTest *test, FILE *out) {
    if (!test->event_count) return;
    if (!suite->events) suite->events = allocate(TRIAL_EVENTS * sizeof(EventCount));
    EventCount *events = suite->events;
    unsigned n = 0;
    for (unsigned j = 0; j < test->event_count; ++j) {
        if (!suite->counts[j] && trial_generator(test->events[j]->owner->function)) continue;
        events[n++] = (EventCount){test->events[j]->name->text, suite->counts[j]};
    }
    if (n > 1) qsort(events, n, sizeof(EventCount), by_label);
    for (unsigned j = 0; j < n;) {
        EventCount merged = events[j++];
        while (j < n && !strcmp(merged.label, events[j].label)) {
            if (events[j].count > INT64_MAX - merged.count) fatal("event counter overflow");
            merged.count += events[j++].count;
        }
        fprintf(out, "  event %s: %" PRIu64 "\n", merged.label, merged.count);
    }
}

static bool timed_out(Campaign *campaign) {
    return campaign->deadline && nanos() >= campaign->deadline;
}

static int rejected(Campaign *campaign, TrialSite *site, const char *message) {
    Token *token = site ? site->node->token : campaign->test->instance->function->name;
    fprintf(stderr, "%s:%u: %s in test '%s'", token->source->path, token->line, message, campaign->test->name);
    if (site && site->name) fprintf(stderr, " for '%s'", site->name->text);
    fputc('\n', stderr);
    return 1;
}

static bool pinned(TrialRun *run, TrialRow *row) {
    for (TrialPin *part = row->fields; part; part = part->next) {
        bool reached = false;
        for (unsigned j = 0; j < run->result.draws; ++j) {
            TrialDraw *draw = run->draws + j;
            if (draw->site != part->site->ordinal) continue;
            if (draw->value != part->value) return false;
            if (part->count > run->result.draws - j - 1) return false;
            for (unsigned k = 0; k < part->count; ++k) {
                TrialDraw *item = run->draws + ++j;
                if (item->site != draw->site || item->value != part->items[k]) return false;
            }
            reached = true;
        }
        if (!reached) return false;
    }
    return true;
}

static int exercise(Campaign *campaign, TrialRequest request, TrialRow *row, TrialReplay *saved) {
    TrialSuite *suite = campaign->suite;
    TrialTest *test = campaign->test;
    TrialRun *run = &suite->run;
    if (!trial_execute(suite, test, request, suite->proposal)) return -1;
    TrialResult result = run->result;
    if (suite->program->trial_options->check_determinism && !(result.flags & (TRIAL_DIVERGED | TRIAL_EXHAUSTED))) {
        int verification = trial_verify(suite, test, request);
        if (verification) return verification;
    }
    bool aborted = (result.flags & (TRIAL_DECLINED | TRIAL_IMPOSSIBLE)) ||
                   ((result.flags & TRIAL_DIVERGED) && result.divergence <= result.draws);
    bool failure = result.status != OK && !(result.status == NONE && aborted);
    if (suite->search) trial_feedback(suite, request, !result.status && !result.flags);
    TrialSite *site = result.flags && test->count ? test->sites[result.site] : NULL;
    if (result.flags & TRIAL_EXHAUSTED) return rejected(campaign, site, "test choice or diagnostic limit exceeded");
    if (saved) {
        bool strict = suite->program->trial_options->replay != NULL;
        if (result.flags & (TRIAL_DECLINED | TRIAL_IMPOSSIBLE | TRIAL_DIVERGED)) {
            unsigned choice = result.divergence ? result.divergence : result.draws + 1;
            fprintf(stderr, "qs: incompatible saved case for '%s': execution diverged at choice %u\n",
                    test->name, choice);
            if (failure) {
                test->seed = saved->seed;
                return trial_failure(suite, test, request, 0, campaign->goal);
            }
            return strict || saved->exact;
        }
        if (saved->exact && !same_digest(saved->failure, trial_outcome(result, run->reason)))
            return rejected(campaign, site, "unstable saved case, outcome changed");
        fprintf(stderr, "qs: %s %s for '%s', seed %" PRIu64 "\n",
                saved->exact ? "exact replay" : "regression on changed build", saved->id, test->name, saved->seed);
        if (strict) test->seed = saved->seed;
        ++campaign->replayed;
    }
    if (result.flags & TRIAL_DIVERGED) return rejected(campaign, site, "invalid test execution");
    if (failure) {
        if (saved) test->seed = saved->seed;
        return trial_failure(suite, test, request, campaign->generated + 1, campaign->goal);
    }
    if (result.flags & (TRIAL_DECLINED | TRIAL_IMPOSSIBLE)) {
        if (row || campaign->fixed) return rejected(campaign, site, row ? "pin rejected by constraint" : "fixed case rejected");
        ++campaign->discarded;
        campaign->filter = site;
        if (result.flags & TRIAL_IMPOSSIBLE) {
            if (campaign->discarded >= 100 && !campaign->generated)
                return rejected(campaign, site, "impossible draw, unsatisfied constraint");
        }
        return 0;
    }
    if (row && !pinned(run, row)) return rejected(campaign, NULL, "pinned property not reached");
    if (cover_detailed(suite->program)) {
        TrialWitness input = {.seed = saved ? saved->seed : test->seed,
                              .attempt = request.ordinal + 1, .goal = campaign->goal,
                              .pin = row ? campaign->pinned + 1 : 0, .replay = saved ? saved->id : NULL};
        coverage_trial(suite->program, test->instance, run->evidence, &input);
    }
    for (unsigned j = 0; j < test->event_count; ++j) {
        if (run->events[j] > INT64_MAX - suite->counts[j])
            return rejected(campaign, test->events[j], "event counter overflow");
        suite->counts[j] += run->events[j];
    }
    if (row) ++campaign->pinned;
    else if (!saved) ++campaign->generated;
    return 0;
}

static int generate(Campaign *campaign) {
    TrialSuite *suite = campaign->suite;
    TrialTest *test = campaign->test;
    TrialOptions *options = suite->program->trial_options;
    if (!campaign->fixed || options->replay) {
        if (options->replay && campaign->fixed) return rejected(campaign, NULL, "saved property is now fixed");
        TrialReplay saved;
        int loaded;
        while ((loaded = trial_load(suite, test, &saved))) {
            if (loaded < 0) {
                if (options->replay) return 1;
                continue;
            }
            Digest tape = digest(suite->proposal, saved.request.count * sizeof(TrialDraw));
            bool duplicate = false;
            for (unsigned j = 0; j < campaign->replayed; ++j)
                if (same_digest(tape, campaign->replayed_inputs[j])) duplicate = true;
            if (duplicate) continue;
            campaign->replayed_inputs[campaign->replayed] = tape;
            int outcome = exercise(campaign, saved.request, NULL, &saved);
            if (outcome || options->replay) return outcome;
        }
    }
    for (TrialRow *row = test->pins; row; row = row->next) {
        TrialRequest request = {.seed = trial_mix(test->seed - campaign->pinned - 1),
                                .command = TRIAL_PINNED, .size = campaign->size};
        for (TrialPin *part = row->fields; part; part = part->next) {
            if (part->count >= TRIAL_DRAWS - request.count) fatal("too many pinned properties");
            unsigned site = part->site->ordinal;
            suite->proposal[request.count++] = (TrialDraw){.site = site, .value = part->value,
                                                          .pinned_elements = part->count};
            if (part->site->sequence && part->value > request.size) request.size = (unsigned)part->value;
            for (unsigned k = 0; k < part->count; ++k)
                suite->proposal[request.count++] = (TrialDraw){.site = site, .value = part->items[k]};
        }
        int outcome = exercise(campaign, request, row, NULL);
        if (outcome) return outcome;
    }
    while (campaign->generated < campaign->goal) {
        if (timed_out(campaign)) {
            campaign->expired = true;
            break;
        }
        unsigned ordinal = campaign->attempted++;
        uint64_t seed = trial_mix(test->seed + (uint64_t)ordinal * UINT64_C(0x9e3779b97f4a7c15));
        unsigned step = campaign->goal < 100 ? campaign->goal : 100;
        unsigned size = campaign->generated >= step ? campaign->size :
                        (unsigned)(((uint64_t)campaign->size * (campaign->generated + 1)) / step);
        TrialRequest request = {.seed = seed, .command = TRIAL_GENERATE, .ordinal = ordinal, .size = size};
        if (suite->search) trial_propose(suite, &request);
        int outcome = exercise(campaign, request, NULL, NULL);
        if (outcome) return outcome;
        if (campaign->attempted >= 100 && campaign->discarded >= 9 * campaign->generated)
            return rejected(campaign, campaign->filter, "too many cases discarded by filter, use a generator");
    }
    if (campaign->discarded && campaign->discarded >= 9 * campaign->generated)
        return rejected(campaign, campaign->filter, "too many cases discarded by filter, use a generator");
    if (!campaign->generated) return rejected(campaign, NULL, "time limit elapsed before any complete case");
    return 0;
}

int trial_campaign(TrialSuite *suite, TrialTest *test) {
    TrialOptions *options = suite->program->trial_options;
    Function *f = test->instance->function;
    TrialSettings settings = f->trial ? *f->trial : (TrialSettings){0};
    Campaign campaign = {.suite = suite, .test = test, .fixed = !property_test(f)};
    campaign.goal = campaign.fixed ? 1 : options->cases ? options->cases : settings.cases ? settings.cases :
                    options->fuzz ? options->duration || settings.duration ? TRIAL_CASES : options->sim ? 1 : 1000 : 100;
    campaign.size = settings.has_size ? settings.size : 100;
    if (!campaign.fixed && !settings.draws) fatal("missing property settings");
    memset(suite->counts, 0, test->event_count * sizeof(uint64_t));
    uint64_t duration = options->duration ? options->duration : settings.duration;
    uint64_t now = nanos();
    if (duration && duration < UINT64_MAX - now - UINT64_C(1000000000)) {
        campaign.deadline = now + duration;
        suite->deadline = campaign.deadline + UINT64_C(1000000000);
    }
    if (suite->search && trial_search_begin(suite, test)) {
        campaign.fixed = true;
        campaign.goal = 1;
    }
    int status = generate(&campaign);
    if (status < 0) return status;
    FILE *out = suite->redirect ? stderr : stdout;
    fprintf(out, "%s %s", status ? "FAIL" : "PASS", test->name);
    if (!campaign.fixed) {
        fprintf(out, " (%u cases, %u pinned, %u discarded, seed %" PRIu64 "%s)",
                campaign.generated, campaign.pinned, campaign.discarded, test->seed,
                campaign.expired ? ", time limit reached" : "");
    } else if (options->fuzz) fputs(" (fixed)", out);
    if (campaign.replayed) fprintf(out, " (%u replayed)", campaign.replayed);
    fputc('\n', out);
    event_counts(suite, test, out);
    if (suite->search) trial_search_end(suite, test, status);
    if (fflush(out)) return -1;
    return status;
}
