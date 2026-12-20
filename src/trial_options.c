#define _GNU_SOURCE
#include "trial.h"
#include <errno.h>
#include <stdlib.h>
#include <sys/random.h>

static uint64_t trial_integer(const char *text, bool hex, char **end) {
    if (!text || *text < '0' || *text > '9') fatal("expected an unsigned test setting");
    errno = 0;
    char *last;
    unsigned long long n = strtoull(text, &last, hex && (!strncmp(text, "0x", 2) || !strncmp(text, "0X", 2)) ? 16 : 10);
    if (errno || (end ? last == text : *last != 0)) fatal("invalid test setting '%s'", text);
    if (end) *end = last;
    return (uint64_t)n;
}

static uint64_t budget(const char *text) {
    char *end;
    uint64_t duration = trial_integer(text, false, &end);
    uint64_t scale = !strcmp(end, "s") ? 1000000000 : !strcmp(end, "ms") ? 1000000 :
                     !strcmp(end, "us") ? 1000 : !strcmp(end, "ns") ? 1 :
                     !strcmp(end, "min") ? UINT64_C(60000000000) : 0;
    if (!scale || !duration || duration > INT64_MAX / scale) fatal("expected a positive test duration");
    return duration * scale;
}

static bool option_name(const char *arg, const char *name) {
    size_t n = strlen(name);
    return !strncmp(arg, name, n) && (!arg[n] || arg[n] == '=');
}

static const char *option_value(const char *arg, const char *next, int *index) {
    const char *value = strchr(arg, '=');
    if (value) ++value;
    else {
        value = next;
        ++*index;
    }
    if (!value || !*value || *value == '-') fatal("%s requires an argument", arg);
    return value;
}

static uint64_t fresh_seed(void) {
    uint64_t seed;
    ssize_t n;
    do n = getrandom(&seed, sizeof(seed), 0); while (n < 0 && errno == EINTR);
    if (n != sizeof(seed)) fatal("cannot choose fresh test seed");
    return seed;
}

bool trial_option(Program *p, const char *arg, const char *next, int *index) {
    if (arg[0] != '-' || arg[1] != '-') return false;
    TrialOptions options = p->trial_options ? *p->trial_options : (TrialOptions){0};
    if (option_name(arg, "--seed") || !strcmp(arg, "--fresh-seed")) {
        if (options.seeded) fatal("expected one test seed");
        options.fresh = !strcmp(arg, "--fresh-seed");
        options.seed = options.fresh ? fresh_seed() : trial_integer(option_value(arg, next, index), true, NULL);
        options.seeded = true;
    } else if (option_name(arg, "--cases")) {
        if (options.cases) fatal("duplicate --cases");
        uint64_t count = trial_integer(option_value(arg, next, index), false, NULL);
        if (!count || count > TRIAL_CASES) fatal("expected 1 to %d test cases", TRIAL_CASES);
        options.cases = (unsigned)count;
    } else if (option_name(arg, "--test")) {
        if (options.name) fatal("expected one test name");
        options.name = option_value(arg, next, index);
    } else if (option_name(arg, "--budget")) {
        if (options.duration) fatal("duplicate --budget");
        options.duration = budget(option_value(arg, next, index));
    } else if (option_name(arg, "--replay")) {
        if (options.replay) fatal("duplicate --replay");
        options.replay = option_value(arg, next, index);
        if (strlen(options.replay) != 64 || strspn(options.replay, "0123456789abcdef") != 64)
            fatal("expected a saved case identifier");
    } else if (options.sim && !strcmp(arg, "--check-determinism")) {
        if (options.check_determinism) fatal("duplicate --check-determinism");
        options.check_determinism = true;
    } else if (options.fuzz && option_name(arg, "--toward")) {
        if (options.focus) fatal("duplicate --toward");
        options.focus = option_value(arg, next, index);
    } else if (options.fuzz && option_name(arg, "--search")) {
        if (options.search_set) fatal("duplicate --search");
        const char *value = option_value(arg, next, index);
        options.search_set = true;
        options.guided = !strcmp(value, "guided");
        if (!options.guided && strcmp(value, "random")) fatal("expected --search guided or random");
    } else if (options.fuzz && !strcmp(arg, "--explain")) {
        if (options.explain) fatal("duplicate --explain");
        options.explain = true;
    } else if (options.fuzz && !strcmp(arg, "--report")) {
        if (options.report) fatal("duplicate --report");
        options.report = true;
    } else return false;
    if (options.replay && (options.seeded || options.duration || options.cases || options.focus ||
                           options.search_set || options.overrides))
        fatal("cannot change generation settings during --replay");
    if (!p->trial_options) p->trial_options = allocate(sizeof(TrialOptions));
    *p->trial_options = options;
    return true;
}
