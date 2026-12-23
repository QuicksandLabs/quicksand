#include "types.h"
#include <assert.h>

extern Type nondet_type(void);
extern bool nondet_bool(void);

int main(void) {
    Type target = nondet_type(), initial = nondet_type();
    bool indexed = nondet_bool(), read_only = nondet_bool();
    __ESBMC_assume(target < POINTER_TYPE);
    __ESBMC_assume(initial == 0 || pointer_type(initial));
    Type projected = borrow_pointer_type(target, initial, indexed, read_only);
    assert(pointer_type(projected));
    assert(pointee(projected) == target);
    assert(((projected & CONST_POINTER) != 0) == (read_only || (initial & CONST_POINTER)));
    assert(((projected & INDEX_POINTER) != 0) == (indexed || (initial & INDEX_POINTER)));
    assert(!(projected & (OPTIONAL_POINTER | RESTRICT_POINTER | TYPE_VARIABLE)));
    Type second = borrow_pointer_type(target, projected, false, false);
    assert(second == projected);
}
