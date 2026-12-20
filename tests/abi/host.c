#include "libapi.h"
#include <assert.h>
#include <limits.h>
#include <pthread.h>

_Static_assert(API_PANIC_ABORT == 0, "host requires result mode");
_Static_assert(API_STACK_ENTRY_MIN >= API_STACK_MAX, "host reserves full stack");
_Static_assert(sizeof(twice_result) == 8, "unexpected outcome layout");
_Static_assert(FLOOR_RATIO_PANIC_DIVISION_BY_ZERO == 0xc000, "declaration order");
_Static_assert(FLOOR_RATIO_PANIC_INTEGER_OVERFLOW == 0xc001, "declaration order");

static void *exercise(void *unused) {
    for (int i = 0; i < 1000; ++i) {
        twice_result x = twice(INT_MAX);
        assert(x.tag == TWICE_PANIC_INTEGER_OVERFLOW);
        assert(x.value.integer_overflow.line == 1);
        x = twice(-20);
        assert(x.tag == TWICE_OK && x.value.ok == -40);
        assert(nonzero(0).tag == NONZERO_NONE);
        assert(nonzero(-1).value.ok == -1);
        floor_ratio_result r = floor_ratio(INT_MIN, -1);
        assert(r.tag == FLOOR_RATIO_PANIC_INTEGER_OVERFLOW && r.value.integer_overflow.line == 3);
        r = floor_ratio(12, 0);
        assert(r.tag == FLOOR_RATIO_PANIC_DIVISION_BY_ZERO && r.value.division_by_zero.line == 3);
        r = floor_ratio(5, -2);
        assert(r.tag == FLOOR_RATIO_OK && r.value.ok == -3);
        sum6_result sum = sum6(-1, -2, -3, -4, -5, -6);
        assert(sum.tag == SUM6_OK && sum.value.ok == -21);
    }
    return unused;
}

int main(void) {
    pthread_t threads[4];
    for (int i = 0; i < 4; ++i) assert(!pthread_create(&threads[i], NULL, exercise, NULL));
    for (int i = 0; i < 4; ++i) assert(!pthread_join(threads[i], NULL));
}
