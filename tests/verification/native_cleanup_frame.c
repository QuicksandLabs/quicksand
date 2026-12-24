#include "native_outcome.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);

int main(void) {
    unsigned frame = nondet_unsigned(), stride = nondet_unsigned(), source = nondet_unsigned();
    unsigned base = 0, end = 0;
    bool fits = native_cleanup_frame_layout(frame, stride, &base, &end);
    size_t aligned = ((size_t)frame + 15u) & ~(size_t)15u;
    assert(fits == (frame <= MAX_STACK && stride >= sizeof(NativeDiagnosticPacket) &&
                    stride <= MAX_STACK / 2 && aligned + 2 * (size_t)stride <= MAX_STACK));
    if (fits) {
        assert(base >= frame && base - frame < 16 && !(base & 15));
        assert(base + sizeof(NativeDiagnosticPacket) <= base + stride);
        assert(base + stride + sizeof(NativeDiagnosticPacket) <= end);
        assert(end == base + 2 * stride && end <= MAX_STACK);
        if (source <= frame) {
            unsigned delta = base - source;
            assert(source + delta == base && source + delta + stride == base + stride);
        }
    }
}
