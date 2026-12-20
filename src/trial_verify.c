#include "trial_search.h"

static const char *const dimensions[] = {
    "control", "events", "scheduling", "clock", "random", "faults", "properties", "outputs", "lifecycles", "outcome"
};

_Static_assert(sizeof(dimensions) / sizeof(*dimensions) == OBS_COUNT, "simulation observation dimensions");

const char *trial_dimension(unsigned index) {
    return dimensions[index];
}

static int divergent(TrialTest *test, unsigned index, unsigned step) {
    fprintf(stderr, "qs: '%s' diverged in %s at step %u\n", test->name, dimensions[index], step);
    return 1;
}

static int compare_steps(TrialTest *test, TrialRun *first, TrialRun *again, unsigned *steps) {
    unsigned i = 0;
    while (i < first->result.observations || i < again->result.observations) {
        ++*steps;
        bool both = i < first->result.observations && i < again->result.observations;
        uint64_t head = i < first->result.observations ? first->observations[i] : again->observations[i];
        unsigned index = (unsigned)(head >> 56);
        if (index >= OBS_COUNT) return -1;
        ++test->report->comparisons[index];
        if (!both || first->observations[i] != again->observations[i]) return divergent(test, index, *steps);
        ++i;
        if (index != OBS_CONTROL) {
            if (i >= first->result.observations || i >= again->result.observations) return -1;
            if (first->observations[i] != again->observations[i]) return divergent(test, index, *steps);
            ++i;
        }
        ++test->report->matches[index];
    }
    return 0;
}

static bool equivalent(TrialRun *first, TrialRun *again) {
    TrialResult a = first->result, b = again->result;
    return a.draws == b.draws && a.events == b.events && a.notes == b.notes && a.tasks == b.tasks &&
           a.site == b.site && a.divergence == b.divergence &&
           same_digest(trial_outcome(a, first->reason), trial_outcome(b, again->reason)) &&
           !memcmp(first->draws, again->draws, a.draws * sizeof(*first->draws)) &&
           !memcmp(first->events, again->events, a.events * sizeof(*first->events)) &&
           !memcmp(first->notes, again->notes, a.notes) &&
           first->evidence.size == again->evidence.size &&
           (!first->evidence.size || !memcmp(first->evidence.data, again->evidence.data, first->evidence.size));
}

int trial_verify(TrialSuite *suite, TrialTest *test, TrialRequest request) {
    TrialRun original = suite->run;
    suite->run = suite->verifying;
    request.command = TRIAL_CONFIRM;
    request.count = original.result.draws;
    bool executed = trial_execute(suite, test, request, original.draws);
    suite->verifying = suite->run;
    suite->run = original;
    if (!executed) return -1;
    unsigned step = 0;
    int result = compare_steps(test, &suite->run, &suite->verifying, &step);
    if (result) return result;
    ++test->report->comparisons[OBS_OUTCOME];
    if (!equivalent(&suite->run, &suite->verifying)) return divergent(test, OBS_OUTCOME, step + 1);
    ++test->report->matches[OBS_OUTCOME];
    return 0;
}
