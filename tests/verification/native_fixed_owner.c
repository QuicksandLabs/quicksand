#include "../../runtime/packed_list.c"
#include <assert.h>

extern unsigned nondet_unsigned(void);
extern uint64_t nondet_uint64_t(void);
enum { CAPACITY = 4 };
static _Alignas(uintptr_t) unsigned char blocks[2][sizeof(Allocation) + 32];
static bool fail;
static unsigned attempts, drops;
static size_t bytes_expected;

static Allocation *block(unsigned index) { return (Allocation *)(void *)blocks[index]; }

Allocation *acquire_unique(State *s, size_t bytes) {
    (void)s;
    ++attempts;
    assert(bytes == bytes_expected);
    return fail ? NULL : block(1);
}

void release_unique_packed(PackedList list) {
    assert(list.allocation == block(0));
    ++drops;
    assert(drops == 1);
}

int rt_fail_code(State *s, Reason reason) {
    (void)s;
    assert(reason == E_MEMORY);
    return ERROR;
}

int main(void) {
    unsigned power = nondet_unsigned() & 3;
    unsigned width = 1u << power;
    Type type = (Type)(U8 + 2 * power);
    unsigned count = nondet_unsigned();
    __ESBMC_assume(count > 0 && count <= CAPACITY);
    if (FIXED_ZERO) __ESBMC_assume(count * width <= 8);
    fail = nondet_unsigned() % 2;
    unsigned mode = FIXED_ZERO ? ARRAY_ZERO : ARRAY_VALUES;
    uint64_t words[CAPACITY];
    for (unsigned j = 0; j < CAPACITY; ++j) words[j] = nondet_uint64_t();
    bytes_expected = count * width;
    block(0)->data[0] = 71;
    block(1)->data[bytes_expected < 32 ? bytes_expected : 0] = 95;
    PackedList dst = {block(0), 1};
    uint64_t info = ((uint64_t)count << 32) | ((uint64_t)mode << 8) | LIST | type | PACK_OWNED;
    int status = rt_array_unique_packed(NULL, &dst, mode == ARRAY_VALUES ? words : NULL, info);
    assert(attempts == 1);
    if (fail) {
        assert(status == ERROR && dst.allocation == block(0) && dst.length == 1);
        assert(drops == 0 && block(0)->data[0] == 71);
    } else {
        assert(status == OK && dst.allocation == block(1) && dst.length == count);
        assert(drops == 1);
        unsigned j = nondet_unsigned(), k = nondet_unsigned();
        __ESBMC_assume(j < count && k < width);
        assert(block(1)->data[j * width + k] ==
               (mode == ARRAY_ZERO ? 0 : (unsigned char)(words[j] >> (8 * k))));
        if (bytes_expected < 32) assert(block(1)->data[bytes_expected] == 95);
    }
    return 0;
}
