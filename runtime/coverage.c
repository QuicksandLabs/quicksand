#include "runtime.h"
#include "sample_layout.h"

int rt_cover_record(uint64_t *counters, unsigned count, int fd, uint64_t layout) {
    unsigned char *dirty = (unsigned char *)(counters + count);
    uint64_t pairs[256];
    unsigned n = 0;
    for (unsigned first = 0; first < count; first += 64) {
        if (!dirty[first >> 6]) continue;
        dirty[first >> 6] = 0;
        unsigned end = first + 64 < count ? first + 64 : count;
        for (unsigned i = first; i < end; ++i) {
            if (!counters[i]) continue;
            pairs[n++] = i;
            pairs[n++] = counters[i];
            counters[i] = 0;
            if (n == 256) {
                if (!write_all(fd, bytes(pairs, sizeof(pairs)))) return 125;
                n = 0;
            }
        }
    }
    pairs[n++] = 0;
    pairs[n++] = 0;
    if (!write_all(fd, bytes(pairs, (int64_t)(n * sizeof(*pairs))))) return 125;
    return layout ? record_samples(counters, layout, fd) : 0;
}
