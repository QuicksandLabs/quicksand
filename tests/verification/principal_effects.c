#include "principal_effects.h"
#include "types.h"
#include <assert.h>

extern uint32_t nondet_uint32_t(void);
extern unsigned nondet_unsigned(void);

static PrincipalReasons any_reasons(void) {
    return (PrincipalReasons){nondet_uint32_t(), nondet_uint32_t(), nondet_uint32_t(),
                              nondet_uint32_t(), nondet_uint32_t()};
}

static int within(PrincipalReasons small, PrincipalReasons large) {
    return !(small.known & ~large.known) && !(small.deferred & ~large.deferred) && !(small.hidden & ~large.hidden) &&
           !(small.left & ~large.left) && !(small.maybe_left & ~large.maybe_left);
}

static int same(PrincipalReasons a, PrincipalReasons b) {
    return within(a, b) && within(b, a);
}

static void check_handlers(void) {
    uint32_t incoming = nondet_uint32_t(), handled = nondet_uint32_t();
    uint32_t replaced = nondet_uint32_t(), replacement = nondet_uint32_t();
    unsigned index = nondet_unsigned();
    __ESBMC_assume(index < 32);
    uint32_t bit = UINT32_C(1) << index;
    uint32_t result = principal_forward_reasons(incoming, handled, replaced, replacement);
    assert(((result & bit) != 0) == (((incoming & bit) && !(handled & bit)) ||
                                   ((incoming & replaced) && (replacement & bit))));
    PrincipalReasons from = any_reasons();
    PrincipalReasons on = principal_handle(from, handled, replaced, replacement);
    assert(on.known == principal_forward_reasons(from.known, handled, replaced, replacement));
    assert(on.deferred == principal_forward_reasons(from.deferred, handled, replaced, replacement));
    assert(on.hidden == principal_forward_reasons(from.hidden, handled, replaced, replacement));
    assert(on.left == from.left && on.maybe_left == from.maybe_left);
    PrincipalReasons established = principal_handle((PrincipalReasons){.deferred = from.deferred}, handled, replaced, replacement);
    assert(!established.known && !established.hidden);
}

/* A handler around a spawn, or around a call that leaves tasks behind, cannot
 * catch what those tasks fail with. An await and the end of a scheduler's scope
 * deliver all of it. */
static void check_tasks(void) {
    uint32_t outcomes = PANIC_MASK | ERROR_MASK | ABSENT_MASK;
    PrincipalReasons worker = any_reasons(), caller = any_reasons();
    PrincipalReasons task = principal_route(worker, ROUTE_REPORT);
    assert(!task.left && !task.maybe_left && principal_any(task) == principal_any(worker));
    assert(task.known == worker.known && !((worker.deferred | worker.left) & ~task.deferred));

    PrincipalRoute spawn = nondet_unsigned() & 1 ? ROUTE_ABANDON : ROUTE_HOLD;
    PrincipalReasons after = caller;
    principal_merge(&after, principal_route(task, spawn));
    assert(after.known == caller.known && after.deferred == caller.deferred && after.hidden == caller.hidden);
    PrincipalReasons outside = principal_handle(after, outcomes, 0, 0);
    assert(!((outside.known | outside.deferred | outside.hidden) & outcomes));
    assert(outside.left == after.left && outside.maybe_left == after.maybe_left);

    PrincipalReasons end = principal_route(outside, ROUTE_REPORT);
    assert(!(principal_any(task) & ~(end.deferred | end.hidden)));
    if (spawn == ROUTE_ABANDON) assert(!((task.known | task.deferred) & ~end.deferred));
    else assert(!(end.deferred & ~(outside.deferred | caller.left)));

    PrincipalReasons awaited = caller;
    principal_merge(&awaited, principal_handle(task, 0, 0, 0));
    assert(within(caller, awaited) && within(task, awaited));
}

static void check_routes(void) {
    PrincipalReasons small = any_reasons(), large = small;
    principal_merge(&large, any_reasons());
    assert(within(small, large));
    PrincipalRoute route = nondet_unsigned();
    __ESBMC_assume(route <= ROUTE_MAY_REPORT);
    PrincipalReasons moved = principal_route(small, route);
    assert(principal_any(moved) == principal_any(small));
    assert(within(moved, principal_route(large, route)));
    // Nothing becomes established on the way.
    assert(!(moved.known & ~small.known));
    assert(!(moved.deferred & ~(small.deferred | small.left)));
    assert(!(moved.left & ~(small.known | small.deferred | small.left)));
    if (route == ROUTE_CALL) assert(same(moved, small));
    PrincipalReasons again = large;
    assert(!principal_merge(&again, small) && same(again, large));
}

int main(void) {
    check_handlers();
    check_tasks();
    check_routes();
}
