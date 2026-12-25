#include "../../runtime/borrowed_view.c"
#include <assert.h>

extern unsigned nondet_unsigned(void);

int rt_fail_code(State *s, Reason reason) {
    (void)s;
    assert(reason == P_INDEX);
    return PANIC;
}

int main(void) {
    unsigned char a[32] = {7}, b[32] = {9};
    unsigned width = 1u << (nondet_unsigned() & 3);
    unsigned na = nondet_unsigned(), nb = nondet_unsigned();
    __ESBMC_assume(na <= 4 && nb <= 4);
    const BorrowedSpan first = {a, na}, second = {b, nb};
    const BorrowedSpan original = first;
    BorrowedSpan parameter = first;
    bool other = nondet_unsigned() % 2;
    BorrowedSpan source = other ? second : first;
    int64_t bounds[2] = {(int8_t)nondet_unsigned(), (int8_t)nondet_unsigned()};
    unsigned flags = nondet_unsigned() & (OMIT_START | OMIT_END | RELATIVE | REL_END);
    SliceWindow logical;
    Reason reason = contiguous_window((uint32_t)source.length, bounds[0], bounds[1], flags, &logical);
    int status = view_contiguous(NULL, &parameter, &source, bounds, flags, (int32_t)width);
    if (reason != R_OK) {
        assert(status == PANIC);
        assert(parameter.data == first.data && parameter.length == first.length);
    } else {
        assert(status == OK);
        assert(parameter.length == logical.length);
        assert(parameter.data == source.data + (logical.length ? logical.first * width : 0));
        assert(logical.first + parameter.length <= source.length);
        BorrowedSpan previous = parameter;
        bounds[0] = (int8_t)nondet_unsigned();
        bounds[1] = (int8_t)nondet_unsigned();
        flags = nondet_unsigned() & (OMIT_START | OMIT_END | RELATIVE | REL_END);
        reason = contiguous_window((uint32_t)previous.length, bounds[0], bounds[1], flags, &logical);
        status = view_contiguous(NULL, &parameter, &parameter, bounds, flags, (int32_t)width);
        if (reason != R_OK) {
            assert(status == PANIC);
            assert(parameter.data == previous.data && parameter.length == previous.length);
        } else {
            assert(status == OK);
            assert(parameter.length == logical.length);
            assert(parameter.data == previous.data + (logical.length ? logical.first * width : 0));
            assert(logical.first + parameter.length <= previous.length);
            assert(parameter.data >= source.data);
            assert(parameter.data + parameter.length * width <= source.data + source.length * width);
        }
    }
    assert(original.data == a && original.length == na);
    assert(first.data == a && first.length == na);
    assert(second.data == b && second.length == nb);
    assert(a[0] == 7 && b[0] == 9);
    return 0;
}
