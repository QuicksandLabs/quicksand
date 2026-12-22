// Scalar span comparison for native locals and borrowed parameters. Keep
// legacy owner/view kernels separate so unrelated programs retain their code.
#define QS_INLINE_SCALAR_COMPARE
#include "runtime.h"

#define SPAN_COMPARE(name, item) \
uint64_t rt_compare_cc_##name(const unsigned char *a, size_t na, \
                              const unsigned char *b, size_t nb, unsigned op) { \
    int32_t width = (int32_t)element_bytes(item); \
    return relation((Operator)op, scalar_span_order(a, na, width, b, nb, width, item)); \
} \
uint64_t rt_compare_ss_##name(const unsigned char *a, uint64_t left, \
                              const unsigned char *b, uint64_t right, unsigned op) { \
    return relation((Operator)op, scalar_span_order(a, (uint32_t)left, (int32_t)(left >> 32), \
                                                   b, (uint32_t)right, (int32_t)(right >> 32), item)); \
}

SPAN_COMPARE(bool, BOOL)
SPAN_COMPARE(i8, I8)
SPAN_COMPARE(u8, U8)
SPAN_COMPARE(i16, I16)
SPAN_COMPARE(u16, U16)
SPAN_COMPARE(i32, I32)
SPAN_COMPARE(u32, U32)
SPAN_COMPARE(i64, I64)
SPAN_COMPARE(u64, U64)
SPAN_COMPARE(f32, F32)
SPAN_COMPARE(f64, F64)
