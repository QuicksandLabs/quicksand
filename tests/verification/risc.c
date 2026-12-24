#include "risc_relocation.h"
#include "risc_packet.h"
#include <assert.h>

extern uint32_t nondet_uint32_t(void);
extern uint64_t nondet_uint64_t(void);
extern int64_t nondet_int64_t(void);

static int64_t decode(uint32_t bits, unsigned width) {
    uint32_t sign = 1u << (width - 1);
    return (int64_t)(bits ^ sign) - sign;
}

static void branch(int64_t delta, uint32_t original) {
    uint32_t cond = original & ~0xffffe0u;
    uint32_t arm = original & ~0x3ffffffu;
    uint32_t rv = original & ~0xfe000f80u;
    uint32_t jump = original & 4095;
    bool aligned = ((uint64_t)delta & 3) == 0;
    bool short_range = aligned && delta >= -1048576 && delta <= 1048575;
    bool ok = arm_branch_offset(&cond, delta, true);
    assert(ok == short_range);
    assert((cond & ~0xffffe0u) == (original & ~0xffffe0u));
    assert(ok ? decode((cond >> 5) & 0x7ffff, 19) * 4 == delta : !(cond & 0xffffe0));
    ok = arm_branch_offset(&arm, delta, false);
    assert(ok == (aligned && delta >= -134217728 && delta <= 134217727));
    assert((arm & ~0x3ffffffu) == (original & ~0x3ffffffu));
    assert(ok ? decode(arm & 0x3ffffff, 26) * 4 == delta : !(arm & 0x3ffffff));
    ok = rv_branch_offset(&rv, delta);
    assert(ok == (aligned && delta >= -4096 && delta <= 4095));
    assert((rv & ~0xfe000f80u) == (original & ~0xfe000f80u));
    uint32_t immediate = (rv >> 31) << 12 | ((rv >> 7) & 1) << 11 |
                         ((rv >> 25) & 63) << 5 | ((rv >> 8) & 15) << 1;
    assert(ok ? decode(immediate, 13) == delta : !immediate);
    ok = rv_jump_offset(&jump, delta);
    assert(ok == short_range);
    assert((jump & 4095) == (original & 4095));
    immediate = (jump >> 31) << 20 | ((jump >> 12) & 255) << 12 |
                ((jump >> 20) & 1) << 11 | ((jump >> 21) & 1023) << 1;
    assert(ok ? decode(immediate, 21) == delta : !immediate);
}

static void paired(int64_t delta, uint32_t first, uint32_t second) {
    uint32_t words[] = {first & 4095, second & 0xfffff};
    bool ok = rv_paired_offset(words, delta);
    assert(ok == (delta >= -INT64_C(2147485696) && delta <= INT64_C(2147481599)));
    assert((words[0] & 4095) == (first & 4095));
    assert((words[1] & 0xfffff) == (second & 0xfffff));
    if (ok) assert(4096 * decode(words[0] >> 12, 20) + decode(words[1] >> 20, 12) == delta);
    else assert(!(words[0] >> 12) && !(words[1] >> 20));
}

static void pages(uint64_t origin, uint64_t target, uint32_t first, uint32_t second) {
    uint32_t words[] = {first & ~0x60ffffe0u, second & ~0x3ffc00u};
    bool ok = arm_page_offset(words, origin, target);
    int64_t difference = (int64_t)(target / 4096) - (int64_t)(origin / 4096);
    assert(ok == (difference >= -1048576 && difference <= 1048575));
    assert((words[0] & ~0x60ffffe0u) == (first & ~0x60ffffe0u));
    assert((words[1] & ~0x3ffc00u) == (second & ~0x3ffc00u));
    if (ok) {
        uint32_t immediate = ((words[0] >> 5) & 0x7ffff) << 2 | ((words[0] >> 29) & 3);
        assert(decode(immediate, 21) == difference);
        assert(((words[1] >> 10) & 4095) == target % 4096);
    } else assert(!(words[0] & 0x60ffffe0) && !(words[1] & 0x3ffc00));
}

/* One arbitrary reachable packet-prefix extension. These register and
 * stack ranges must be disjoint regardless of record grouping or nesting. */
static void packet_leaf(void) {
    bool arm = (nondet_uint32_t() & 1) != 0;
    bool real = (nondet_uint32_t() & 1) != 0;
    bool pair = !real && (nondet_uint32_t() & 1) != 0;
    RiscPacket before = {nondet_uint32_t() & 15, nondet_uint32_t() & 15, nondet_uint32_t() & 4095};
    if (before.gp > (arm ? 8u : 9u) || before.fp > 8 ||
        (!arm && before.gp < 8 && before.stack) ||
        (!arm && before.gp == 9 && !before.stack)) return;
    RiscPacket after = before;
    RiscArgumentLocation loc = risc_argument_location(&after, arm, real, pair);
    unsigned words = 1 + pair;
    assert(after.gp >= before.gp && after.fp >= before.fp && after.stack >= before.stack);
    assert(after.gp <= (arm ? 8u : 9u) && after.fp <= 8);
    if (loc.fp) {
        assert(real && !pair && loc.index == before.fp && loc.index < 8);
        assert(after.fp == before.fp + 1 && after.gp == before.gp && after.stack == before.stack);
    } else if (loc.index < 8) {
        assert(loc.index == before.gp && after.gp == loc.index + words);
        assert(after.fp == before.fp);
        if (loc.index + words > 8) {
            assert(!arm && pair && loc.index == 7 && before.stack == 0 && after.stack == 1);
        } else assert(after.stack == before.stack);
    } else {
        assert(loc.index == 8 + before.stack && after.stack == before.stack + words);
        assert(after.fp == before.fp);
    }
}

int main(void) {
    packet_leaf();
    branch(nondet_int64_t(), nondet_uint32_t());
    paired(nondet_int64_t(), nondet_uint32_t(), nondet_uint32_t());
    pages(nondet_uint64_t(), nondet_uint64_t(), nondet_uint32_t(), nondet_uint32_t());
    return 0;
}
