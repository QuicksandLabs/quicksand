#include "scalar_cell.h"
#include <assert.h>

extern uint64_t nondet_uint64_t(void);
extern unsigned nondet_unsigned(void);

int main(void) {
    uint64_t bits = nondet_uint64_t();
    unsigned type = nondet_unsigned();
    if (type == BOOL) {
        unsigned char b = (unsigned char)bits;
        assert(scalar_cell_bits(&b, BOOL) == b);
    } else if (type >= I8 && type <= U64) {
        unsigned char payload[8];
        __builtin_memcpy(payload, &bits, sizeof(bits));
        assert(scalar_cell_bits(payload, type) == normalize(type, bits));
    } else if (type == F32) {
        uint32_t raw = (uint32_t)bits;
        unsigned char payload[4];
        float value;
        __builtin_memcpy(payload, &raw, sizeof(raw));
        __builtin_memcpy(&value, &raw, sizeof(raw));
        if ((raw & UINT32_C(0x7f800000)) != UINT32_C(0x7f800000))
            assert(scalar_cell_bits(payload, F32) == bits_real((double)value));
    } else if (type == F64) {
        unsigned char payload[8];
        __builtin_memcpy(payload, &bits, sizeof(bits));
        assert(scalar_cell_bits(payload, F64) == bits);
    }
    return 0;
}
