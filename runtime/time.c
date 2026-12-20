#include "runtime.h"

typedef struct {
    int64_t seconds, nanos;
} ClockTime;

int rt_time_slot(State *s, Value *dst, Value *input, Value *unused, unsigned kind) {
    (void)unused;
    if (kind == HOST_SLEEP) {
        if (input->bits > INT64_MAX) return failure(s, P_OVERFLOW);
        ClockTime delay = {(int64_t)(input->bits / 1000000000), (int64_t)(input->bits % 1000000000)};
        for (;;) {
            ClockTime left;
            long status = linux_call(35, (long)&delay, (long)&left, 0, 0, 0, 0);
            if (!status) return OK;
            if (status != -4) return failure(s, E_DENIED);
            delay = left;
        }
    }
    ClockTime time;
    if (linux_call(228, kind == HOST_MONOTONIC, (long)&time, 0, 0, 0, 0)) return failure(s, E_DENIED);
    int64_t instant;
    if (__builtin_mul_overflow(time.seconds, INT64_C(1000000000), &instant) ||
        __builtin_add_overflow(instant, time.nanos, &instant)) return failure(s, P_OVERFLOW);
    replace(dst, number((uint64_t)instant));
    return OK;
}
