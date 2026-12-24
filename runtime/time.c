#include "runtime.h"

typedef struct {
    int64_t seconds, nanos;
} ClockTime;

static inline ScalarNumber clock_failure(State *s, Reason reason) {
    failure(s, reason);
    return (ScalarNumber){.reason = reason};
}

ScalarNumber rt_time_native(State *s, uint64_t input, unsigned kind) {
    if (kind == HOST_SLEEP) {
        if (input > INT64_MAX) return clock_failure(s, P_OVERFLOW);
        ClockTime delay = {(int64_t)(input / 1000000000), (int64_t)(input % 1000000000)};
        for (;;) {
            ClockTime left;
            long status = linux_call(35, (long)&delay, (long)&left, 0, 0, 0, 0);
            if (!status) return (ScalarNumber){0};
            if (status != -4) return clock_failure(s, E_DENIED);
            delay = left;
        }
    }
    ClockTime time;
    if (linux_call(228, kind == HOST_MONOTONIC, (long)&time, 0, 0, 0, 0)) return clock_failure(s, E_DENIED);
    int64_t instant;
    if (__builtin_mul_overflow(time.seconds, INT64_C(1000000000), &instant) ||
        __builtin_add_overflow(instant, time.nanos, &instant)) return clock_failure(s, P_OVERFLOW);
    return (ScalarNumber){.bits = (uint64_t)instant};
}
