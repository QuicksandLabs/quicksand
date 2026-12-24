#include "risc_outcome_layout.h"
#include <assert.h>
#include <stdint.h>

extern unsigned nondet_unsigned(void);
extern uint64_t nondet_uint64(void);
extern _Bool nondet_bool(void);

static uint64_t mask(unsigned bytes) {
    return bytes == 8 ? UINT64_MAX : (UINT64_C(1) << (8 * bytes)) - 1;
}

int main(void) {
    unsigned offset = nondet_unsigned(), bytes = nondet_unsigned();
    __ESBMC_assume(offset < 40 && (bytes == 1 || bytes == 2 || bytes == 4 || bytes == 8) && bytes <= 40 - offset);
    uint64_t input = nondet_uint64() & mask(bytes);
    uint64_t words[RISC_OUTCOME_WORDS] = {0};
    unsigned covered = 0;
    for (unsigned w = 0; w < RISC_OUTCOME_WORDS; ++w) {
        RiscOutcomePart part = risc_outcome_word_part(offset, bytes, w);
        if (!part.bytes) continue;
        assert(part.source < bytes && part.bytes <= bytes - part.source);
        assert(part.target < 8 && part.bytes <= 8 - part.target);
        assert(offset + part.source == w * 8 + part.target);
        uint64_t chunk = (input >> (part.source * 8)) & mask(part.bytes);
        words[w] |= chunk << (part.target * 8);
        covered += part.bytes;
    }
    assert(covered == bytes);
    unsigned shift = (offset % 8) * 8;
    uint64_t output = words[offset / 8] >> shift;
    if (shift + bytes * 8 > 64) {
        assert(offset / 8 + 1 < RISC_OUTCOME_WORDS && shift > 0);
        output |= words[offset / 8 + 1] << (64 - shift);
    }
    assert((output & mask(bytes)) == input);

    unsigned address = nondet_unsigned(), remaining = nondet_unsigned();
    __ESBMC_assume(address < 524288 && remaining > 0 && remaining <= 8);
    unsigned used = 0;
    while (used < remaining) {
        unsigned piece = risc_outcome_memory_piece(address + used, remaining - used);
        assert(piece == 1 || piece == 2 || piece == 4 || piece == 8);
        assert((address + used) % piece == 0);
        assert(piece <= remaining - used);
        used += piece;
    }
    assert(used == remaining);

    unsigned active = nondet_unsigned(), result = nondet_unsigned(), requested = nondet_unsigned();
    bool caught = nondet_bool();
    __ESBMC_assume(requested <= active);
    if (risc_outcome_forward(active, result, caught)) assert(requested <= result && !caught && result);
}
