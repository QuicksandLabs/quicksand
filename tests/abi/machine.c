#define _GNU_SOURCE
#include "libmachine.h"
#include <assert.h>
#include <pthread.h>
#include <sched.h>

enum { THREAD_COUNT = 16 };

static pthread_barrier_t start;

static void *exercise(void *output) {
    int status = pthread_barrier_wait(&start);
    assert(status == 0 || status == PTHREAD_BARRIER_SERIAL_THREAD);
    int value = cores();
    assert(value == 0 || value == 1);
    *(int *)output = value;
    for (int i = 0; i < 256; ++i) {
        assert(indirect(1, 2, 3, 4, i, i + 1) == i + value);
        assert(recent() == 1);
        assert(simple() == 77);
    }
    return NULL;
}

int main(void) {
    assert(simple() == 77);
    pthread_t threads[THREAD_COUNT];
    int values[THREAD_COUNT];
    assert(!pthread_barrier_init(&start, NULL, THREAD_COUNT));
    for (int i = 0; i < THREAD_COUNT; ++i)
        assert(!pthread_create(&threads[i], NULL, exercise, &values[i]));
    for (int i = 0; i < THREAD_COUNT; ++i) {
        assert(!pthread_join(threads[i], NULL));
        assert(values[i] == values[0]);
    }
    assert(!pthread_barrier_destroy(&start));
    cpu_set_t allowed, pin;
    if (!sched_getaffinity(0, sizeof(allowed), &allowed)) {
        CPU_ZERO(&pin);
        for (int id = 0; id < CPU_SETSIZE; ++id) {
            if (!CPU_ISSET(id, &allowed)) continue;
            CPU_SET(id, &pin);
            if (!sched_setaffinity(0, sizeof(pin), &pin)) assert(cores() == values[0]);
            break;
        }
    }
    return 0;
}
