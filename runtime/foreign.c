#include "runtime.h"
#include "foreign.h"
#include "outcome_layout.h"
#include "native_machine.h"

typedef struct {
    ForeignFrame *frame;
    const uint64_t *stack;
    const ForeignPlan *plan;
} Boundary;

static const uint64_t *word(Boundary call, unsigned index) {
    if (index < FOREIGN_STACK) return call.frame->words + index;
    return call.stack + (index - FOREIGN_STACK);
}

static unsigned char *pointer(Boundary call, unsigned index) {
    return (unsigned char *)(uintptr_t)*word(call, index);
}

static bool valid_buffers(Boundary call, unsigned char **failure) {
    const ForeignPlan *plan = call.plan;
    bool valid = true;
    for (unsigned j = 0; j < plan->pointers; ++j) {
        ForeignBuffer b = plan->buffers[j];
        uintptr_t base = *word(call, b.word);
        if (!base || (base & (b.alignment - 1)) || base > UINTPTR_MAX - b.size) valid = false;
        else if (!j && plan->split) *failure = (unsigned char *)base;
        for (unsigned k = 0; k < j; ++k) {
            ForeignBuffer a = plan->buffers[k];
            if (a.access < FOREIGN_WRITE) break;
            uintptr_t other = *word(call, a.word);
            if (other >= base ? other - base >= b.size : base - other >= a.size) continue;
            if (a.access == FOREIGN_UPDATE && b.access == FOREIGN_SOURCE && base == other) continue;
            if (!k) *failure = NULL;
            valid = false;
        }
    }
    return valid;
}

static bool read_arguments(Boundary call, Value *arguments) {
    const ForeignPlan *plan = call.plan;
    const ForeignField *fields = foreign_fields(plan);
    for (unsigned j = 0; j < plan->arguments; ++j) {
        ForeignField field = fields[j];
        const unsigned char *base = field.indirect ? pointer(call, field.word) :
                                    (const unsigned char *)word(call, field.word);
        Value v = load_cell(base + field.offset, field.type);
        if (field.type == BOOL && v.bits > 1) {
            if (plan->checked) return false;
            v.bits &= 1;
        }
        arguments[j] = v;
    }
    return true;
}

static unsigned char *destination(Boundary call) {
    return call.plan->memory ? pointer(call, 0) : (unsigned char *)call.frame->result;
}

static void write_result(Boundary call, const Value *result) {
    const ForeignPlan *plan = call.plan;
    const ForeignField *fields = foreign_fields(plan) + plan->arguments;
    for (unsigned j = 0; j < plan->results; ++j) {
        ForeignField field = fields[j];
        if (field.type == VOID) continue;
        unsigned char *base = field.indirect ? pointer(call, field.word) : destination(call);
        store_cell(base + field.offset, result[j], field.type);
    }
}

static void returned(Boundary call, unsigned tag, unsigned line, unsigned char *failure) {
    const ForeignPlan *plan = call.plan;
    unsigned char *out = destination(call);
    if (!plan->outcomes) return;
    if (plan->outcomes == NONE) *out = (unsigned char)tag;
    else __builtin_memcpy(out, &tag, 2);
    if (tag < 0x8000) return;
    if (!plan->split) failure = out + plan->payload;
    if (failure) __builtin_memcpy(failure, &line, 4);
}

static void invoke(Entry entry, Boundary call, Machine *machine, uintptr_t *targets) {
    const ForeignPlan *plan = call.plan;
    Value *args = (Value *)(void *)(call.frame + 1);
    Value *result = args + plan->arguments;
    unsigned char *failure = NULL;
    call.frame->result[0] = call.frame->result[1] = 0;
    bool valid = valid_buffers(call, &failure);
    if (!entry) {
        returned(call, plan->wrong_thread, plan->line, failure);
        return;
    }
    if (!valid || !read_arguments(call, args)) {
        returned(call, outcome_tag_index(ERROR, plan->order[E_BAD_VALUE]), plan->line, failure);
        return;
    }
    State state = {.limit = MAX_HEAP, .machine = machine,
                   .facilities = machine ? machine->facilities : 0, .targets = targets};
    for (unsigned j = 0; j < plan->results; ++j) result[j] = (Value){0};
    int status = entry(&state, result, args);
#ifdef QS_THREADS
    if (state.parallel) state.stop_parallel(&state);
#endif
    unsigned tag = 0;
    if (status == OK) write_result(call, result);
    else if (status == NONE) tag = plan->outcomes == NONE ? 1 : OUTCOME_NONE_TAG;
    else tag = outcome_tag_index((unsigned)status, plan->order[state.problem]);
    returned(call, tag, state.line, failure);
    release_reason_payload(&state.reason);
    release_reason_payload(&state.secondary.reason);
    shutdown_heap(&state);
}

void rt_foreign(Entry entry, ForeignFrame *frame, const uint64_t *stack, const ForeignPlan *plan) {
    invoke(entry, (Boundary){frame, stack, plan}, NULL, NULL);
}

static void detected(Entry entry, Boundary call, CpuResolver resolve, MachineSnapshot *snapshot,
                     void (*probe)(Machine *)) {
    Machine machine;
    if (entry) library_machine(&machine, snapshot, probe, resolve);
    invoke(entry, call, entry ? &machine : NULL, snapshot->targets);
}

void rt_dispatch_foreign(Entry entry, ForeignFrame *frame, const uint64_t *stack, const ForeignPlan *plan,
                         CpuResolver resolve, MachineSnapshot *snapshot) {
    detected(entry, (Boundary){frame, stack, plan}, resolve, snapshot, NULL);
}

void rt_processor_foreign(Entry entry, ForeignFrame *frame, const uint64_t *stack, const ForeignPlan *plan,
                          CpuResolver resolve, MachineSnapshot *snapshot) {
    detected(entry, (Boundary){frame, stack, plan}, resolve, snapshot, snapshot_processor);
}

void rt_machine_foreign(Entry entry, ForeignFrame *frame, const uint64_t *stack, const ForeignPlan *plan,
                        CpuResolver resolve, MachineSnapshot *snapshot) {
    detected(entry, (Boundary){frame, stack, plan}, resolve, snapshot, snapshot_machine);
}
