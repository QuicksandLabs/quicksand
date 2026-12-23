#include "task_layout.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);
extern bool nondet_bool(void);

int main(void) {
    unsigned arguments = nondet_unsigned(), results = nondet_unsigned();
    bool words = nondet_bool(), state = nondet_bool(), custom = nondet_bool();
    __ESBMC_assume(arguments <= MAX_STACK / SLOT_SIZE && results < (TASK_STATE >> 16));
    __ESBMC_assume(!words || results == 1);
    __ESBMC_assume(words || !custom);
    unsigned layout = arguments | (results << 16) | (custom ? TASK_LAYOUT_REASON_VALUES : 0) | (state ? TASK_STATE : 0);
    assert(task_argument_count(layout) == arguments);
    assert(task_result_count(layout) == results);
    size_t args = task_payload_bytes(arguments, 0, words);
    size_t payload = task_payload_bytes(arguments, results, words);
    assert(args <= payload && payload <= 2 * MAX_STACK);
    bool reasons = !words || custom;
    unsigned packed = task_argument_layout(arguments, words, reasons);
    assert(task_argument_bytes(packed) == args);
    assert(((packed & TASK_WORDS) != 0) == words);
    assert(((packed & TASK_ARGUMENT_REASON_VALUES) != 0) == reasons);
    size_t reason_bytes = task_reason_bytes(reasons);
    assert(reason_bytes == (reasons ? 64 : 0));
    assert(payload + reason_bytes >= payload && payload + reason_bytes <= 2 * MAX_STACK + 64);
    assert((payload + reason_bytes) % WHOLE_SLOT_SIZE == 0);
    if (!reasons) assert(words && !custom && reason_bytes == 0);
    assert(args % WHOLE_SLOT_SIZE == 0 && payload % WHOLE_SLOT_SIZE == 0);
    assert(payload - args == (size_t)results * (words ? WHOLE_SLOT_SIZE : SLOT_SIZE));
    if (words) assert(4 * payload == task_payload_bytes(arguments, results, false));
}
