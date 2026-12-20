#include "runtime.h"
#include "sample_layout.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

void rt_cover_sample(State *, Value *, uint64_t, uint64_t, uint64_t);

enum { PREFIX = 17, SITES = 3, WORKERS = 6, VISITS = 2048, PACKETS = 128 };

typedef struct {
    State *state;
    uint64_t layout;
    unsigned worker;
} Job;

static unsigned collect(State *s, uint64_t layout, SamplePacket *packets) {
    FILE *file = tmpfile();
    assert(file);
    int fd = fileno(file);
    assert(fd >= 0);
    assert(!record_samples(s->targets, layout, fd));
    off_t end = lseek(fd, 0, SEEK_END);
    assert(end >= 16 && (size_t)(end - 16) <= PACKETS * sizeof(*packets));
    size_t n = (size_t)(end - 16);
    assert(!(n % sizeof(*packets)));
    assert(pread(fd, packets, n, 0) == (ssize_t)n);
    uint64_t last[2];
    assert(pread(fd, last, sizeof(last), end - 16) == (ssize_t)sizeof(last));
    assert(!last[0] && !last[1]);
    assert(!fclose(file));
    for (unsigned j = 0; j < SAMPLE_ROLES; ++j) assert(!s->targets[PREFIX + 1 + j]);
    return (unsigned)(n / sizeof(*packets));
}

static void *sample_worker(void *argument) {
    Job *job = argument;
    uint64_t boolean = (1u << 16) | (UINT64_C(2) << 40);
    uint64_t tags = (1u << 16) | (UINT64_C(64) << 40) | ((uint64_t)(SAMPLE_RECORDS - 64) << 47) | 1;
    for (unsigned j = 0; j < VISITS; ++j) {
        unsigned n = j + job->worker;
        Value choice = {.bits = n & 1};
        Value tagged = {.bits = ((uint64_t)(n & 63) << 48) | n};
        rt_cover_sample(job->state, &choice, boolean, job->layout, 0);
        rt_cover_sample(job->state, &tagged, tags, job->layout, 48);
    }
    return NULL;
}

static void concurrent(State *s, uint64_t layout, SamplePacket *packets) {
    Job jobs[WORKERS];
    pthread_t threads[WORKERS];
    for (unsigned j = 0; j < WORKERS; ++j) {
        jobs[j] = (Job){s, layout, j};
        assert(!pthread_create(threads + j, NULL, sample_worker, jobs + j));
    }
    for (unsigned j = 0; j < WORKERS; ++j) assert(!pthread_join(threads[j], NULL));
    unsigned n = collect(s, layout, packets);
    assert(n == 68);
    uint64_t tags = 0;
    unsigned booleans = 0;
    for (unsigned j = 0; j < n; ++j) {
        SamplePacket *p = packets + j;
        unsigned site = (uint16_t)p->id - 1u;
        assert(site < 2);
        if (j < 2) {
            assert(p->id == sample_id(site, SAMPLE_GLOBAL));
            assert(p->stats.hits == WORKERS * VISITS);
            continue;
        }
        assert(p->id == sample_id(site, SAMPLE_FREQUENCY));
        uint64_t value = p->values[0];
        if (site) {
            assert(value < 64 && p->stats.hits == WORKERS * VISITS / 64);
            tags |= UINT64_C(1) << value;
        } else {
            assert(value <= 1 && p->stats.hits == WORKERS * VISITS / 2);
            booleans |= 1u << value;
        }
        for (unsigned k = 1; k < SAMPLE_FIELDS; ++k) assert(!p->values[k]);
    }
    assert(tags == UINT64_MAX && booleans == 3);
    assert(!collect(s, layout, packets));
}

static void truncated(State *s, uint64_t layout, SamplePacket *packets) {
    uint64_t schema = (SIGNED_SAMPLE << 24) | (1u << 20) | (1u << 16) | 2;
    s->targets[PREFIX] = SAMPLE_RECORDS - 1;
    Value pair[] = {{.bits = INT64_MAX}, {.bits = 11}};
    rt_cover_sample(s, pair, schema, layout, 0);
    pair[0].bits = UINT64_C(1) << 63;
    rt_cover_sample(s, pair, schema, layout, 0);
    assert(collect(s, layout, packets) == 1);
    assert(s->targets[PREFIX] == SAMPLE_RECORDS);
    SampleStats stats = packets->stats;
    assert(stats.finite == 2 && stats.hits == 2);
    assert(stats.maximum == UINT64_MAX && stats.inverted == UINT64_MAX);
    rt_cover_sample(s, pair, schema, layout, 0);
    assert(!collect(s, layout, packets));
    s->targets[PREFIX] = 0;
    rt_cover_sample(s, pair, schema, layout, 0);
    assert(collect(s, layout, packets) == 4);
    for (unsigned j = 0; j < 4; ++j) {
        assert(packets[j].id == sample_id(2, j));
        assert(packets[j].stats.hits == 1);
    }
    assert(packets[3].values[0] == pair[1].bits);
    assert(packets[3].values[1] == pair[0].bits);
}

void sample_tests(void) {
    assert(!sample_space(0, 0));
    uint64_t layout = sample_layout(PREFIX, SITES);
    unsigned slots = PREFIX + sample_space(SITES, SAMPLE_RECORDS);
    State s = {.targets = calloc(slots, sizeof(uint64_t))};
    assert(s.targets);
    SamplePacket packets[PACKETS];
    concurrent(&s, layout, packets);
    truncated(&s, layout, packets);
    for (unsigned j = 0; j < slots; ++j)
        if (j != PREFIX) assert(!s.targets[j]);
    free(s.targets);
}
