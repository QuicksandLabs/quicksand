#include "trial_internal.h"
#include "sim_actions.h"
#include <inttypes.h>
#include <string.h>

typedef struct {
    TrialSuite *suite;
    TrialTest *test;
    unsigned attempts, reduced;
    size_t transferred, tasks;
} Shrink;

static void remember(TrialSuite *suite, TrialRequest request) {
    TrialCase *best = &suite->best;
    TrialRun *run = &suite->run;
    best->result = run->result;
    best->request = request;
    best->request.count = run->result.draws;
    best->draws.size = best->notes.size = best->reason.size = 0;
    append(&best->draws, run->draws, run->result.draws * sizeof(TrialDraw));
    append(&best->notes, run->notes, run->result.notes);
    append(&best->reason, run->reason, run->result.reason + run->result.secondary_length);
}

static bool same_failure(TrialCase *best, TrialRun *run) {
    TrialResult result = run->result, prior = best->result;
    if (result.flags != prior.flags || result.status != prior.status ||
        result.problem != prior.problem || result.line != prior.line ||
        result.secondary != prior.secondary || result.secondary_problem != prior.secondary_problem ||
        result.secondary_line != prior.secondary_line || result.outcome != prior.outcome ||
        result.secondary_outcome != prior.secondary_outcome) return false;
    // A nominal packet can change its fields while preserving the exact
    // failure type and site. Legacy textual reasons still compare bytes.
    if (!prior.outcome && (result.reason != prior.reason ||
        (prior.reason && memcmp(best->reason.data, run->reason, prior.reason)))) return false;
    if (!prior.secondary_outcome && (result.secondary_length != prior.secondary_length ||
        (prior.secondary_length && memcmp(best->reason.data + prior.reason,
         run->reason + result.reason, prior.secondary_length)))) return false;
    return true;
}

static bool finished_shrinking(Shrink *search) {
    if (search->attempts >= 2048 || search->transferred >= (32u << 20) || search->tasks >= 4096) return true;
    return search->suite->deadline && nanos() + UINT64_C(1000000000) >= search->suite->deadline;
}

static int candidate(Shrink *search, unsigned at, uint64_t key) {
    TrialSuite *suite = search->suite;
    TrialCase *best = &suite->best;
    TrialRequest request = best->request;
    memcpy(suite->proposal, best->draws.data, best->draws.size);
    suite->proposal[at].value = key;
    request.command = TRIAL_SHRINK;
    ++search->attempts;
    search->transferred += best->draws.size;
    if (!trial_execute(suite, search->test, request, suite->proposal)) return -1;
    TrialRun *run = &suite->run;
    search->tasks += run->result.tasks;
    if (!same_failure(best, run) || run->result.draws > request.count || run->result.draws <= at ||
        run->draws[at].value != key) return 0;
    remember(suite, request);
    ++search->reduced;
    return 1;
}

static int reduce_choice(Shrink *search, unsigned at) {
    TrialCase *best = &search->suite->best;
    TrialDraw draw = ((TrialDraw *)best->draws.data)[at];
    Type type = draw.flags & 255;
    uint64_t target = trial_order(type, 0);
    if (target < draw.low) target = draw.low;
    if (target > draw.high) target = draw.high;
    if (target == draw.value) return 0;
    int accepted = candidate(search, at, target);
    if (accepted || floating(type)) return accepted;
    bool descending = draw.value > target;
    uint64_t lo = 0, hi = descending ? draw.value - target : target - draw.value;
    while (hi - lo > 1 && !finished_shrinking(search)) {
        uint64_t mid = lo + (hi - lo) / 2;
        uint64_t key = descending ? target + mid : target - mid;
        accepted = candidate(search, at, key);
        if (accepted < 0) return -1;
        if (accepted) hi = mid;
        else lo = mid;
    }
    return 0;
}

static int shrink(Shrink *search) {
    TrialSuite *suite = search->suite;
    TrialCase *best = &suite->best;
    for (unsigned pass = 0; pass < 8 && !finished_shrinking(search); ++pass) {
        unsigned before = search->reduced;
        for (unsigned j = 0; j < best->request.count && !finished_shrinking(search); ++j) {
            if (reduce_choice(search, j) < 0) return -1;
        }
        if (before == search->reduced) break;
    }
    TrialRequest request = best->request;
    request.command = TRIAL_CONFIRM;
    if (!trial_execute(suite, search->test, request, (TrialDraw *)best->draws.data)) return -1;
    return same_failure(best, &suite->run) && suite->run.result.draws == request.count;
}

static void display_text(Token *text) {
    fputc('"', stderr);
    for (unsigned j = 0; j < text->length; ++j) {
        unsigned char c = (unsigned char)text->text[j];
        if (c == '"' || c == '\\') fputc('\\', stderr);
        if (c < 32 || c == 127) fprintf(stderr, "\\x%02x", c);
        else fputc(c, stderr);
    }
    fputc('"', stderr);
}

static void display_scalar(Type type, uint64_t bits) {
    if (type == BOOL) fputs(bits ? "true" : "false", stderr);
    else if (floating(type)) fprintf(stderr, "%.17g", real_bits(bits));
    else if (unsigned_type(type)) fprintf(stderr, "%" PRIu64, bits);
    else fprintf(stderr, "%" PRId64, signed_bits(bits));
}

static void display_choice(TrialSite *site, TrialDraw draw) {
    Type type = site->type;
    if (site->action == DRAW_SCHEDULE) fprintf(stderr, "runnable %" PRIu64, draw.value - draw.low);
    else if (site->action == DRAW_CHOICE && record(type))
        fputs(record(type)->fields[draw.value].name->text, stderr);
    else if (site->action == DRAW_CHOICE && string(type)) display_text(site->texts[draw.value]);
    else if (site->action == DRAW_CHOICE) display_scalar(type, site->options[draw.value]);
    else display_scalar(type, trial_order(type, draw.value));
}

static void display_code(unsigned scalar) {
    if (scalar == '"' || scalar == '\\') fputc('\\', stderr);
    if (scalar >= 32 && scalar < 127) fputc((int)scalar, stderr);
    else if (scalar < 256) fprintf(stderr, "\\x%02x", scalar);
    else fprintf(stderr, "\\u{%x}", scalar);
}

static unsigned display_pattern(TrialSite *site, TrialDraw *draws, unsigned count, unsigned index) {
    const unsigned char *source = (const unsigned char *)site->pattern;
    fputc('"', stderr);
    unsigned written = 0;
    while (index + 1 < count && draws[index + 1].site == site->ordinal &&
           ((draws[index + 1].flags >> 8) & 255) == DRAW_RULE) {
        TrialDraw draw = draws[++index];
        TrialRule rule = trial_rule(source, draw.flags >> 16);
        if (rule.kind != RULE_GLYPH) continue;
        if (written++ == 128) fputs("...", stderr);
        if (written <= 128) display_code(trial_glyph(source, rule, (uint32_t)draw.value));
    }
    fputc('"', stderr);
    return index;
}

static unsigned display_sequence(TrialSite *site, TrialDraw *draws, unsigned count, unsigned index) {
    bool text = string(site->type);
    fputc(text ? '"' : '[', stderr);
    unsigned written = 0;
    while (index + 1 < count && draws[index + 1].site == site->ordinal &&
           (draws[index + 1].flags >> 8) == DRAW_ELEMENT) {
        TrialDraw draw = draws[++index];
        if (written++ == 128) fputs("...", stderr);
        if (written > 128) continue;
        if (!text) {
            if (written > 1) fputs(", ", stderr);
            Type item = element(site->type);
            display_scalar(item, trial_order(item, draw.value));
        } else {
            unsigned scalar = (unsigned)draw.value;
            if (site->sequence->count) scalar = site->sequence->alphabet[scalar];
            if (scalar >= 0xd800) scalar += 0x800;
            display_code(scalar);
        }
    }
    fputc(text ? '"' : ']', stderr);
    return index;
}

static void diagnostic(unsigned tag, unsigned line, const unsigned char *text, unsigned length) {
    const char *status = tag == PANIC ? "panic" : tag == ERROR ? "err" : "none";
    fprintf(stderr, "%s at line %u", status, line);
    if (length) {
        fputs(": ", stderr);
        fwrite(text, 1, length, stderr);
    }
}

static void report_case(TrialTest *test, TrialCase *best) {
    unsigned count = best->request.count;
    TrialDraw *draws = (TrialDraw *)best->draws.data;
    unsigned j = 0;
    for (unsigned shown = 0; j < count && shown < 128; ++j, ++shown) {
        TrialDraw draw = draws[j];
        TrialSite *site = test->sites[draw.site];
        bool length = site->sequence && site->sequence->length_only;
        if (site->action == DRAW_SCHEDULE) fprintf(stderr, "    schedule step %u = ", j + 1);
        else fprintf(stderr, "    %s%s = ", site->name->text, length ? ".len()" : "");
        if (length) fprintf(stderr, "%" PRIu64, draw.value);
        else if (site->pattern) j = display_pattern(site, draws, count, j);
        else if (site->sequence) j = display_sequence(site, draws, count, j);
        else display_choice(site, draw);
        fputc('\n', stderr);
    }
    if (count > j) fprintf(stderr, "    %u more choices\n", count - j);
    if (best->notes.size) fwrite(best->notes.data, 1, best->notes.size, stderr);
    TrialResult result = best->result;
    diagnostic(result.status, result.line, best->reason.data, result.reason);
    if (result.secondary) {
        fputs("\nsecondary ", stderr);
        const unsigned char *text = result.secondary_length ? best->reason.data + result.reason : NULL;
        diagnostic(result.secondary, result.secondary_line, text, result.secondary_length);
    }
    if (result.flags & TRIAL_TRUNCATED) fputs(" (truncated)", stderr);
    fputc('\n', stderr);
    if (result.flags & TRIAL_MORE) fputs("additional cleanup failures\n", stderr);
}

int trial_failure(TrialSuite *suite, TrialTest *test, TrialRequest request, unsigned position, unsigned goal) {
    remember(suite, request);
    if (property_test(test->instance->function)) {
        bool isolated = trial_isolated(test->instance);
        Shrink search = {.suite = suite, .test = test};
        bool replay = request.command == TRIAL_REPLAY;
        int confirmed = replay ? !(suite->best.result.flags & TRIAL_DIVERGED) : isolated ? shrink(&search) : 0;
        if (confirmed < 0) return -1;
        trial_search_failure(suite, confirmed, search.attempts);
        fprintf(stderr, "failed: %s (seed %" PRIu64 ", ", test->name, test->seed);
        if (replay) fputs(confirmed ? "replayed case" : "partially replayed case", stderr);
        else if (request.command == TRIAL_PINNED) fputs("pinned case", stderr);
        else fprintf(stderr, "case %u of %u", position, goal);
        fprintf(stderr, ", shrunk %u times)\n", search.reduced);
        if (confirmed && !replay) {
            const char *id = trial_save(suite, test, &suite->best);
            if (id) fprintf(stderr, "    --replay %s\n", id);
            else if (suite->program->cache) fputs("    case could not be saved\n", stderr);
        } else if (!isolated && !replay) fputs("    external effects, case not shrunk or replayed\n", stderr);
        else if (!confirmed && !replay) fputs("    failure did not reproduce on confirmation\n", stderr);
    }
    report_case(test, &suite->best);
    return 1;
}
