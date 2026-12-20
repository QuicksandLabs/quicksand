#include "runtime.h"
#include "native_fma.h"

void rt_fma(State *s, Value *dst, Value *x, Value *y, unsigned info, Value *z) {
    (void)s;
    replace(dst, number(fused_bits(info & 255, x->bits, y->bits, z->bits)));
}
