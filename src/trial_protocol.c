#define _POSIX_C_SOURCE 200809L
#include "trial_internal.h"
#include "sample_layout.h"
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

static bool trial_output(TrialSuite *suite) {
    unsigned char bytes[16384];
    ssize_t n = read(suite->output, bytes, sizeof(bytes));
    if (n < 0) return errno == EINTR;
    if (!n) suite->output = -1;
    if ((size_t)n > suite->limit - suite->capture->size) {
        fputs("qs: captured test output exceeds its limit\n", stderr);
        return false;
    }
    append(suite->capture, bytes, (size_t)n);
    return true;
}

static bool trial_wait(TrialSuite *suite) {
    while (suite->deadline || suite->output >= 0) {
        struct pollfd fds[2] = {{suite->results[0], POLLIN, 0}, {suite->output, POLLIN, 0}};
        int timeout = -1;
        if (suite->deadline) {
            uint64_t now = nanos();
            uint64_t left = suite->deadline > now ? suite->deadline - now : 0;
            left = left / 1000000 + (left % 1000000 != 0);
            timeout = left > INT32_MAX ? INT32_MAX : (int)left;
        }
        int n = poll(fds, 2, timeout);
        if (n < 0 && errno == EINTR) continue;
        if (!n && nanos() < suite->deadline) continue;
        if (!n) fputs("qs: test case exceeded its time budget\n", stderr);
        if (n <= 0) return false;
        if (fds[1].revents && !trial_output(suite)) return false;
        if (fds[0].revents) break;
    }
    return true;
}

bool trial_receive(TrialSuite *suite, void *dest, size_t size) {
    unsigned char *to = dest;
    while (size) {
        if (suite->first == suite->end) {
            if (!trial_wait(suite)) return false;
            ssize_t n = read(suite->results[0], suite->channel, sizeof(suite->channel));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            suite->first = 0;
            suite->end = (size_t)n;
        }
        size_t take = suite->end - suite->first;
        if (take > size) take = size;
        memcpy(to, suite->channel + suite->first, take);
        suite->first += take;
        to += take;
        size -= take;
    }
    return true;
}

bool trial_send(TrialSuite *suite, const void *data, size_t size) {
    const unsigned char *from = data;
    while (size) {
        ssize_t sent = write(suite->requests[1], from, size);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) return false;
        from += sent;
        size -= (size_t)sent;
    }
    return true;
}

static bool trial_evidence(TrialSuite *suite, Coverage *all) {
    Buffer *evidence = &suite->run.evidence;
    evidence->size = 0;
    uint64_t previous = 0;
    for (;;) {
        uint64_t pair[2];
        if (!trial_receive(suite, pair, sizeof(pair))) return false;
        append(evidence, pair, sizeof(pair));
        if (!pair[0] && !pair[1]) break;
        if (pair[0] <= previous || pair[0] >= all->count || !pair[1] || pair[1] > INT64_MAX) return false;
        previous = pair[0];
    }
    if (!all->samples) return true;
    for (unsigned n = 0; n <= SAMPLE_RECORDS; ++n) {
        uint64_t words[16];
        if (!trial_receive(suite, words, 16)) return false;
        if (!words[0]) {
            append(evidence, words, 16);
            return !words[1];
        }
        if (!trial_receive(suite, words + 2, sizeof(words) - 16)) return false;
        append(evidence, words, sizeof(words));
    }
    return false;
}

bool trial_draw_valid(TrialTest *test, const TrialDraw *draw) {
    if (draw->site >= test->count || draw->low > draw->value || draw->high < draw->value) return false;
    TrialSite *site = test->sites[draw->site];
    if (!site || !trial_choice(site->action)) return false;
    if (site->pattern) {
        if (draw->flags == (U32 | (DRAW_PATTERN << 8))) return !draw->low && !draw->high;
        unsigned index = draw->flags >> 16;
        if ((draw->flags & 65535) != (U32 | (DRAW_RULE << 8)) || index >= site->pattern->rules)
            return false;
        TrialRule rule = trial_rule((const unsigned char *)site->pattern, index);
        if (rule.kind == RULE_GLYPH) return !draw->low && draw->high == rule.high;
        if (rule.kind == RULE_SPLIT) return draw->high <= 1;
        return rule.kind == RULE_REPEAT && draw->low == rule.low && draw->high <= rule.high &&
               draw->high < TRIAL_DRAWS;
    }
    if (site->action == DRAW_SEQUENCE) {
        if (draw->flags == (U32 | (DRAW_LENGTH << 8)))
            return draw->high < TRIAL_DRAWS && (site->dynamic ||
                   (site->low == draw->low && site->high == draw->high));
        if (site->sequence->length_only) return false;
        Type item = string(site->type) ? U32 : element(site->type);
        if (draw->flags != (item | (DRAW_ELEMENT << 8))) return false;
        if (string(site->type)) {
            unsigned count = site->sequence->count;
            if (count) return !draw->low && draw->high == count - 1;
            return !draw->low && draw->high <= UINT32_C(0x10f7ff);
        }
        if (item == BOOL) return !draw->low && draw->high == 1;
        if (integer(item)) return draw->low == trial_order(item, -negative_limit(item)) &&
                                  draw->high == trial_order(item, maximum(item));
        return floating(item) && !draw->low && draw->high == UINT64_MAX;
    }
    Type t = site->action == DRAW_CHOICE ? U32 : site->type;
    if (draw->flags != (t | (unsigned)site->action << 8)) return false;
    if (site->action == DRAW_CHOICE) return !draw->low && draw->high == site->alternatives - 1;
    if (site->action == DRAW_FAULT)
        return draw->low == (site->low == (UINT64_C(1) << 63)) && draw->high == (site->low != 0);
    if (site->action == DRAW_SCHEDULE)
        return !(draw->low & UINT16_MAX) && draw->high > draw->low && draw->high - draw->low < UINT16_MAX;
    if (t == BOOL) return !draw->low && draw->high == 1;
    if (integer(t)) {
        if (draw->low < trial_order(t, -negative_limit(t)) || draw->high > trial_order(t, maximum(t)))
            return false;
        return site->dynamic || (draw->low == site->low && draw->high == site->high);
    }
    return floating(t) && !draw->low && draw->high == UINT64_MAX;
}

static bool valid_status(unsigned status) {
    return status == OK || status == PANIC || status == NONE || status == ERROR;
}

bool trial_execute(TrialSuite *suite, TrialTest *test, TrialRequest request, const TrialDraw *draws) {
    if (request.count > TRIAL_DRAWS || !trial_send(suite, &request, sizeof(request)) ||
        !trial_send(suite, draws, request.count * sizeof(TrialDraw))) return false;
    TrialRun *run = &suite->run;
    TrialResult *result = &run->result;
    if (!trial_receive(suite, result, sizeof(*result)) ||
        result->version != TRIAL_VERSION || result->index != test->index || result->message != TRIAL_RESULT ||
        result->draws > TRIAL_DRAWS || result->events != test->event_count ||
        result->observations > TRIAL_TRACE || (result->observations && !run->observations) ||
        result->notes > TRIAL_NOTES || result->reason > TRIAL_MESSAGE || result->secondary_length > TRIAL_MESSAGE ||
        result->flags & ~(TRIAL_DECLINED | TRIAL_EXHAUSTED | TRIAL_DIVERGED | TRIAL_IMPOSSIBLE |
                          TRIAL_MORE | TRIAL_TRUNCATED) ||
        !valid_status(result->status) || !valid_status(result->secondary) ||
        (!result->secondary && (result->secondary_length || result->secondary_outcome || (result->flags & TRIAL_MORE))) ||
        (!result->status && (result->secondary || result->reason || result->notes || result->outcome)) ||
        (result->outcome && (result->outcome < 256 || (result->problem != P_CUSTOM && result->problem != E_CUSTOM))) ||
        (result->secondary_outcome && (result->secondary_outcome < 256 ||
          (result->secondary_problem != P_CUSTOM && result->secondary_problem != E_CUSTOM))) ||
        result->problem >= R_COUNT || result->secondary_problem >= R_COUNT ||
        (result->site && result->site >= test->count) ||
        !trial_receive(suite, run->draws, result->draws * sizeof(TrialDraw)) ||
        !trial_receive(suite, run->events, result->events * sizeof(uint64_t)) ||
        (result->observations && !trial_receive(suite, run->observations, result->observations * sizeof(uint64_t))) ||
        !trial_receive(suite, run->notes, result->notes) ||
        !trial_receive(suite, run->reason, result->reason + result->secondary_length)) return false;
    for (unsigned j = 0; j < result->draws; ++j)
        if (!trial_draw_valid(test, run->draws + j)) return false;
    run->notes[result->notes] = 0;
    run->reason[result->reason + result->secondary_length] = 0;
    return !cover_detailed(suite->program) || trial_evidence(suite, suite->program->coverage);
}

static int trial_exercise(TrialSuite *suite) {
    int status = 0;
    for (unsigned j = 0; j < suite->launched; ++j) {
        TrialTest *test = suite->tests + j;
        TrialResult ready;
        if (!trial_receive(suite, &ready, sizeof(ready)) || ready.version != TRIAL_VERSION || ready.index != j)
            return -1;
        if (ready.message == TRIAL_SKIP && test->instance->function->all_variants) {
            if (cover_detailed(suite->program)) cover_plan(suite->program->coverage, test->instance)->skipped = true;
            fprintf(suite->redirect ? stderr : stdout, "SKIP %s\n", test->name);
            if (suite->program->trial_options->replay) status = 1;
            continue;
        }
        if (ready.message != TRIAL_READY) return -1;
        trial_activate(suite, test);
        ++suite->tests_run;
        int outcome = trial_campaign(suite, test);
        suite->deadline = 0;
        if (outcome < 0) return -1;
        TrialRequest finish = {.command = outcome ? TRIAL_FAIL : TRIAL_PASS};
        if (!trial_send(suite, &finish, sizeof(finish))) return -1;
        status |= outcome;
    }
    return status;
}

static void trial_storage(TrialRun *run, bool tracing) {
    run->draws = allocate(TRIAL_DRAWS * sizeof(TrialDraw));
    run->events = allocate(TRIAL_EVENTS * sizeof(uint64_t));
    if (tracing) run->observations = allocate(TRIAL_TRACE * sizeof(uint64_t));
    run->notes = allocate(TRIAL_NOTES + 1);
    run->reason = allocate(2 * TRIAL_MESSAGE + 1);
}

int trial_control(Program *p, bool redirect, int output, Buffer *capture, size_t limit) {
    TrialSuite *suite = p->trials;
    close(suite->requests[0]);
    close(suite->results[1]);
    suite->redirect = redirect || capture;
    suite->output = output;
    suite->capture = capture;
    suite->limit = limit;
    trial_storage(&suite->run, p->trial_options->check_determinism);
    if (p->trial_options->check_determinism) trial_storage(&suite->verifying, true);
    suite->proposal = allocate(TRIAL_DRAWS * sizeof(TrialDraw));
    suite->counts = allocate(TRIAL_EVENTS * sizeof(uint64_t));
    struct sigaction ignore = {.sa_handler = SIG_IGN}, previous;
    sigemptyset(&ignore.sa_mask);
    if (sigaction(SIGPIPE, &ignore, &previous)) fatal("cannot configure test pipes");
    int status = trial_exercise(suite);
    close(suite->requests[1]);
    close(suite->results[0]);
    if (sigaction(SIGPIPE, &previous, NULL)) fatal("cannot restore signal handling");
    if (status < 0) fputs("qs: incomplete or invalid property execution\n", stderr);
    return status;
}
