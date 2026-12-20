#include "libowner.h"
#include <assert.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>

_Static_assert(sizeof(identity_result) == 8, "single_thread result size");
_Static_assert(IDENTITY_PANIC_WRONG_THREAD == 0xc000, "first reason");
_Static_assert(RATIO_PANIC_WRONG_THREAD == 0xc002, "last reason");
_Static_assert(RATIO_PANIC_DIVISION_BY_ZERO == 0xc000, "first declared reason");
_Static_assert(RATIO_PANIC_INTEGER_OVERFLOW == 0xc001, "second declared reason");

enum { COUNT = 16 };

static atomic_int ready, accepted;

static void *exercise(void *unused) {
    atomic_fetch_add(&ready, 1);
    while (atomic_load(&ready) < COUNT) {}
    identity_result result = identity(7);
    bool owner = result.tag == IDENTITY_OK;
    if (owner) {
        assert(result.value.ok == 7);
        assert(!atomic_fetch_add(&accepted, 1));
    }
    for (int i = 0; i < 1000; ++i) {
        identity_result x = identity(-i);
        ratio_result y = ratio(-1, 0);
        nonzero_result z = nonzero(0);
        sum6_result six = sum6(-1, -2, -3, -4, -5, -6);
        if (owner) {
            assert(x.tag == IDENTITY_OK && x.value.ok == -i);
            assert(y.tag == RATIO_PANIC_DIVISION_BY_ZERO && y.value.division_by_zero.line == 2);
            assert(z.tag == NONZERO_NONE && nonzero(-i - 1).value.ok == -i - 1);
            assert(six.tag == SUM6_OK && six.value.ok == -21);
            assert(ratio(INT_MIN, -1).tag == RATIO_PANIC_INTEGER_OVERFLOW);
            assert(ratio(5, -2).value.ok == -3);
        } else {
            assert(x.tag == IDENTITY_PANIC_WRONG_THREAD && x.value.wrong_thread.line == 1);
            assert(y.tag == RATIO_PANIC_WRONG_THREAD && y.value.wrong_thread.line == 2);
            assert(z.tag == NONZERO_PANIC_WRONG_THREAD && z.value.wrong_thread.line == 3);
            assert(six.tag == SUM6_PANIC_WRONG_THREAD && six.value.wrong_thread.line == 4);
        }
#ifdef TEST_MACHINE
        topology_result facts = topology();
        if (owner) assert(facts.tag == TOPOLOGY_OK);
        else assert(facts.tag == TOPOLOGY_PANIC_WRONG_THREAD);
#endif
#ifdef TEST_MIXED
        assert(unrestricted(i) == i);
#endif
    }
    return unused;
}

int main(void) {
    pthread_t threads[COUNT];
    for (int i = 0; i < COUNT; ++i) assert(!pthread_create(&threads[i], NULL, exercise, NULL));
    for (int i = 0; i < COUNT; ++i) assert(!pthread_join(threads[i], NULL));
    assert(atomic_load(&accepted) == 1);
    assert(identity(7).tag == IDENTITY_PANIC_WRONG_THREAD);
}
