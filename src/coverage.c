#define _GNU_SOURCE
#include "coverage_data.h"
#include "coverage_requirements.h"
#include "coverage_samples.h"
#include "trial_internal.h"
#include "pipeline.h"
#include "listing.h"
#include "incremental.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

static int storage(void) {
    int fd = memfd_create("qs-coverage", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) fatal("cannot create coverage storage: %s", strerror(errno));
    if (fd < 3) {
        int previous = fd;
        fd = fcntl(previous, F_DUPFD_CLOEXEC, 3);
        if (fd < 0) fatal("cannot reserve coverage descriptor: %s", strerror(errno));
        close(previous);
    }
    if (ftruncate(fd, COVER_EVIDENCE) || fcntl(fd, F_ADD_SEALS, F_SEAL_GROW | F_SEAL_SHRINK))
        fatal("cannot bound coverage storage: %s", strerror(errno));
    return fd;
}

static const char *input_label(TrialWitness *input) {
    if (!input || input->label) return input ? input->label : NULL;
    unsigned long long seed = (unsigned long long)input->seed;
    if (input->replay) input->label = format("seed=%llu replay=%s", seed, input->replay);
    else if (input->pin) input->label = format("seed=%llu pin=%u", seed, input->pin);
    else input->label = format("seed=%llu attempt=%u cases=%u", seed, input->attempt, input->goal);
    return input->label;
}

static void witness(Coverage *all, Observation *observation, Instance *test, uint64_t hits, TrialWitness *input) {
    if (!hits) return;
    if (hits > INT64_MAX - observation->hits) error(observation->site, "coverage count overflow");
    observation->hits += hits;
    if (observation->group) {
        if (observation->group->excluded)
            error(observation->site, "coverage witness contradicts the exclusion proof");
        observation->group->exercised = true;
    }
    if (observation->last && observation->last->test == test) return;
    if (++all->witness_count > COVER_EVIDENCE / sizeof(Witness))
        error(observation->site, "coverage witness storage limit exceeded");
    Witness *ref = allocate(sizeof(Witness));
    ref->test = test;
    if (property_test(test->function)) ref->input = input_label(input);
    if (observation->last) observation->last->next = ref;
    else observation->witnesses = ref;
    observation->last = ref;
    ++observation->count;
}

static size_t admission(Coverage *all, Instance *test, const uint64_t *data, size_t words, TrialWitness *input) {
    size_t n = 0;
    uint64_t previous = 0;
    while (n < words && data[n]) {
        uint64_t id = data[n], value = data[n + 1];
        if (id <= previous || id >= all->count || value == 0 || value > INT64_MAX)
            fatal("invalid test coverage counter");
        all->cases[id].current = value;
        previous = id;
        n += 2;
    }
    if (n == words || data[n + 1]) fatal("inconsistent test coverage observations");
    CoverPlan *plan = cover_plan(all, test);
    if (!n && test->function->all_variants) {
        plan->skipped = true;
        return 2 + collect_samples(all, test, data + 2, words - 2);
    }
    if (!all->cases[plan->entry].current) fatal("missing test coverage entry");
    if (++all->admitted == 0) fatal("too many coverage cases");
    for (size_t j = 0; j < n; j += 2) {
        Observation *item = all->cases + data[j];
        witness(all, item, test, item->current, input);
    }
    size_t next = n + 2;
    next += collect_samples(all, test, data + next, words - next);
    for (size_t j = 0; j < n; j += 2) all->cases[data[j]].current = 0;
    return next;
}

void coverage_trial(Program *p, Instance *test, Buffer data, TrialWitness *input) {
    Coverage *all = p->coverage;
    if (!data.size || data.size % 16 || data.size > COVER_EVIDENCE ||
        admission(all, test, (const uint64_t *)data.data, data.size / 8, input) != data.size / 8)
        fatal("invalid property coverage evidence");
}

static void collect(Coverage *all) {
    int fd = all->descriptor;
    if (fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SEAL))
        fatal("cannot seal coverage storage: %s", strerror(errno));
    off_t end = lseek(fd, 0, SEEK_CUR);
    if (end < 0 || end > COVER_EVIDENCE || end % 16) fatal("invalid coverage data length");
    if (!end && !all->launched) return;
    if (!end) fatal("missing coverage records");
    uint64_t *data = mmap(NULL, (size_t)end, PROT_READ, MAP_PRIVATE, fd, 0);
    if (data == MAP_FAILED) fatal("cannot read coverage storage: %s", strerror(errno));
    size_t count = (size_t)end / sizeof(uint64_t), from = 0;
    for (unsigned j = 0; j < all->launched; ++j)
        from += admission(all, all->tests[j], data + from, count - from, NULL);
    if (from != count) fatal("unexpected test coverage records");
    if (munmap(data, (size_t)end)) fatal("cannot release coverage storage: %s", strerror(errno));
}

int cover_program(Program *p, char *path, const char *mode, bool inference, bool inference_all) {
    bool json = mode && !strcmp(mode, "json");
    p->coverage = allocate(sizeof(Coverage));
    p->artifact.kind = EXECUTABLE;
    cache_open(p, path, "query");
    uint64_t start = nanos();
    p->root = parse(p, path, NULL);
    trial_replay_select(p);
    p->parsing_ns = nanos() - start;
    start = nanos();
    analyze(p);
    if (inference) {
        print_inference(p, inference_all);
        finish_incremental(p);
        return 0;
    }
    prepare_samples(p);
    p->analysis_ns = nanos() - start;
    trial_prepare(p);
    if (!p->trials) p->coverage->descriptor = storage();
    start = nanos();
#ifdef QS_AUDIT_NATIVE
    p->listing = allocate(sizeof(Listing));
#endif
    Buffer image = executable(p);
    p->encoding_ns = nanos() - start;
    if (p->listing) check_listing(p, image, false);
    finish_pool(p);
    int status;
    if (p->trials) status = run_trials(p, image, json);
    else {
        status = run_covered(image, p->coverage->descriptor, json);
        if (!status) collect(p->coverage);
        if (close(p->coverage->descriptor)) fatal("cannot close coverage storage: %s", strerror(errno));
    }
    if (status == 125) fputs("qs: test execution or coverage storage failed\n", stderr);
    if (status == 1 && json && p->trials && p->trials->search) {
        Buffer out = {0};
        q_write(&out, p->trial_options->sim ? "{\"suite\":\"sim\",\"failed\":true" : "{\"suite\":\"fuzz\",\"failed\":true");
        trial_search_json(p, &out);
        q_write(&out, "}\n");
        if (fwrite(out.data, 1, out.size, stdout) != out.size || fflush(stdout)) fatal("cannot write fuzz report");
    }
    if (!status) {
        TrialOptions *options = p->trial_options;
        if (!options || !options->fuzz || options->report || json) cover_report(p, json);
        for (unsigned j = 0; j < p->coverage->group_count; ++j) {
            RequirementGroup *group = p->coverage->groups + j;
            if (group->exercised) continue;
            fputs(required_message(group), stderr);
            status = 1;
        }
    }
    return status;
}
