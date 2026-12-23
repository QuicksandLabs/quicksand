#include "principal_effects.h"
#include "types.h"
#include <assert.h>

extern uint32_t nondet_uint32_t(void);
extern unsigned nondet_unsigned(void);

int main(void) {
    uint32_t incoming = nondet_uint32_t(), handled = nondet_uint32_t();
    uint32_t replaced = nondet_uint32_t(), replacement = nondet_uint32_t();
    uint32_t previous = nondet_uint32_t(), worker = nondet_uint32_t();
    unsigned index = nondet_unsigned();
    __ESBMC_assume(index < 32);
    uint32_t bit = UINT32_C(1) << index;
    uint32_t result = principal_forward_reasons(incoming, handled, replaced, replacement);
    assert(((result & bit) != 0) == (((incoming & bit) && !(handled & bit)) ||
                                   ((incoming & replaced) && (replacement & bit))));
    uint32_t outcomes = PANIC_MASK | ERROR_MASK | ABSENT_MASK;
    uint32_t latent = worker & outcomes;
    assert(principal_forward_reasons(latent, outcomes, 0, 0) == 0);
    uint32_t after_spawn = previous | principal_forward_reasons(latent, outcomes, 0, 0);
    assert(after_spawn == previous);
    PrincipalReasons pair = principal_forward_reason_pair((PrincipalReasons){incoming, worker}, handled, replaced, replacement);
    assert(pair.known == result);
    assert(pair.deferred == principal_forward_reasons(worker, handled, replaced, replacement));
    PrincipalReasons only_deferred = principal_forward_reason_pair((PrincipalReasons){0, latent}, handled, replaced, replacement);
    assert(only_deferred.known == 0);
    PrincipalReasons caught = principal_forward_reason_pair((PrincipalReasons){incoming, latent}, outcomes, 0, 0);
    assert(caught.deferred == 0 && !(caught.known & outcomes));
    uint32_t after_await = after_spawn | principal_forward_reasons(latent, handled, 0, 0);
    assert((after_await & previous) == previous);
    assert((after_await & latent & ~handled) == (latent & ~handled));
}
