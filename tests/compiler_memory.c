#include "compiler.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(Storage) <= 16, "typed storage planning remains compact");

static void storage_flags(void) {
    for (unsigned reg = 0; reg < 16; ++reg) {
        Storage slot = {.length_reg = reg, .raw_task = true, .list_home = true,
                        .slice_home = true, .dynamic_slice = true};
        assert(slot.length_reg == reg && slot.raw_task && slot.list_home &&
               slot.slice_home && slot.dynamic_slice);
        slot.raw_task = false;
        assert(slot.length_reg == reg && !slot.raw_task && slot.list_home &&
               slot.slice_home && slot.dynamic_slice);
    }
}

static unsigned char *fresh(size_t size, unsigned char value) {
    unsigned char *data = allocate(size);
    assert((uintptr_t)data % _Alignof(max_align_t) == 0);
    for (size_t i = 0; i < size; ++i) assert(data[i] == 0);
    memset(data, value, size);
    return data;
}

static void mixed(size_t large) {
    unsigned char *first = fresh(513, 17);
    size_t base = memory_reserved();
    unsigned char *big = fresh(large, 31);
    size_t reserved = memory_reserved();
    assert(reserved >= base + large);
    unsigned char *last = fresh(1025, 93);
    assert(memory_reserved() == reserved);
    for (int i = 0; i < 513; ++i) assert(first[i] == 17);
    for (size_t i = 0; i < large; ++i) assert(big[i] == 31);
    for (int i = 0; i < 1025; ++i) assert(last[i] == 93);
    void *empty = allocate(0);
    assert(empty != allocate(0));
}

static void growing(void) {
    unsigned char *data = NULL;
    size_t bytes = 0;
    for (size_t next = 32; next <= 1048576; next *= 2) {
        data = resize_array(data, bytes, bytes, next);
        for (size_t i = 0; i < bytes; ++i) assert(data[i] == (unsigned char)(i + 11));
        for (size_t i = bytes; i < next; ++i) data[i] = (unsigned char)(i + 11);
        bytes = next;
    }
}

enum { WORKERS = 4, ROUNDS = 32 };

typedef struct {
    unsigned char marker;
    unsigned char *small[ROUNDS], *large[ROUNDS];
} Batch;

static void *parallel_allocations(void *data) {
    Batch *batch = data;
    for (size_t i = 0; i < ROUNDS; ++i) {
        batch->small[i] = fresh(19 + i, batch->marker);
        batch->large[i] = fresh(65536 + i, batch->marker);
    }
    growing();
    return NULL;
}

static void parallel_pages(void) {
    pthread_t workers[WORKERS];
    Batch batches[WORKERS] = {0};
    for (int i = 0; i < WORKERS; ++i) {
        batches[i].marker = (unsigned char)(i + 1);
        assert(!pthread_create(&workers[i], NULL, parallel_allocations, &batches[i]));
    }
    for (int i = 0; i < WORKERS; ++i) assert(!pthread_join(workers[i], NULL));
    for (int i = 0; i < WORKERS; ++i) {
        Batch *b = &batches[i];
        for (size_t j = 0; j < ROUNDS; ++j) {
            assert(b->small[j][0] == b->marker && b->small[j][18 + j] == b->marker);
            assert(b->large[j][0] == b->marker && b->large[j][65535 + j] == b->marker);
        }
    }
}

int main(void) {
    storage_flags();
    for (size_t trial = 0; trial < 16; ++trial) {
        mixed(65536 + trial);
        mixed(65536 * (trial + 1));
        growing();
        if (!(trial % 4)) parallel_pages();
        release_all();
        assert(!memory_reserved());
    }
    puts("Compiler arena allocation, alignment, worker ownership and reset passed");
}
