#include "runtime.h"
#include "foreign.h"
#include "outcome_layout.h"
#include "outcome_entry.h"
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

static bool read_word(Boundary call, ForeignField field, uint64_t *out) {
    const unsigned char *base = field.indirect ? pointer(call, field.word) :
                                (const unsigned char *)word(call, field.word);
    uint64_t bits = scalar_cell_bits(base + field.offset, field.type);
    if (field.type == BOOL && bits > 1) {
        if (call.plan->checked) return false;
        bits &= 1;
    }
    *out = bits;
    return true;
}

static bool read_arguments(Boundary call, Value *arguments) {
    const ForeignField *fields = foreign_fields(call.plan);
    for (unsigned j = 0; j < call.plan->arguments; ++j) {
        uint64_t bits;
        if (!read_word(call, fields[j], &bits)) return false;
        arguments[j] = number(bits);
    }
    return true;
}

static bool read_word_arguments(Boundary call, uint64_t *arguments) {
    const ForeignField *fields = foreign_fields(call.plan);
    for (unsigned j = 0; j < call.plan->arguments; ++j)
        if (!read_word(call, fields[j], &arguments[j])) return false;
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

static void write_word_result(Boundary call, const uint64_t *result) {
    const ForeignPlan *plan = call.plan;
    const ForeignField *fields = foreign_fields(plan) + plan->arguments;
    for (unsigned j = 0; j < plan->results; ++j) {
        ForeignField field = fields[j];
        if (field.type == VOID) continue;
        unsigned char *base = field.indirect ? pointer(call, field.word) : destination(call);
        store_scalar_cell(base + field.offset, result[j], field.type);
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

/* Native C exports use a flat array of scalar words, even when the
 * external System V result is a split or indirect record. The compiler
 * chooses this entry ABI; the packet contains no Value or ownership data. */
static void invoke_words(WordEntry entry, Boundary call, Machine *machine, uintptr_t *targets) {
    const ForeignPlan *plan = call.plan;
    uint64_t *args = (uint64_t *)(void *)(call.frame + 1);
    uint64_t *result = args + plan->arguments;
    unsigned char *failure = NULL;
    call.frame->result[0] = call.frame->result[1] = 0;
    bool valid = valid_buffers(call, &failure);
    if (!entry) {
        returned(call, plan->wrong_thread, plan->line, failure);
        return;
    }
    if (!valid || !read_word_arguments(call, args)) {
        returned(call, outcome_tag_index(ERROR, plan->order[E_BAD_VALUE]), plan->line, failure);
        return;
    }
    State state = {.limit = MAX_HEAP, .machine = machine,
                   .facilities = machine ? machine->facilities : 0, .targets = targets};
    for (unsigned j = 0; j < plan->results; ++j) result[j] = 0;
    int status = entry(&state, result, args);
#ifdef QS_THREADS
    if (state.parallel) state.stop_parallel(&state);
#endif
    unsigned tag = 0;
    if (status == OK) write_word_result(call, result);
    else if (status == NONE) tag = plan->outcomes == NONE ? 1 : OUTCOME_NONE_TAG;
    else tag = outcome_tag_index((unsigned)status, plan->order[state.problem]);
    returned(call, tag, state.line, failure);
    release_reason_payload(&state.reason);
    release_reason_payload(&state.secondary.reason);
    shutdown_heap(&state);
}

void rt_word_foreign(WordEntry entry, ForeignFrame *frame, const uint64_t *stack, const ForeignPlan *plan) {
    invoke_words(entry, (Boundary){frame, stack, plan}, NULL, NULL);
}

static void detected_words(WordEntry entry, Boundary call, CpuResolver resolve, MachineSnapshot *snapshot,
                           void (*probe)(Machine *)) {
    Machine machine;
    if (entry) library_machine(&machine, snapshot, probe, resolve);
    invoke_words(entry, call, entry ? &machine : NULL, snapshot->targets);
}

void rt_dispatch_word_foreign(WordEntry entry, ForeignFrame *frame, const uint64_t *stack, const ForeignPlan *plan,
                              CpuResolver resolve, MachineSnapshot *snapshot) {
    detected_words(entry, (Boundary){frame, stack, plan}, resolve, snapshot, NULL);
}

void rt_processor_word_foreign(WordEntry entry, ForeignFrame *frame, const uint64_t *stack, const ForeignPlan *plan,
                               CpuResolver resolve, MachineSnapshot *snapshot) {
    detected_words(entry, (Boundary){frame, stack, plan}, resolve, snapshot, snapshot_processor);
}

void rt_machine_word_foreign(WordEntry entry, ForeignFrame *frame, const uint64_t *stack, const ForeignPlan *plan,
                             CpuResolver resolve, MachineSnapshot *snapshot) {
    detected_words(entry, (Boundary){frame, stack, plan}, resolve, snapshot, snapshot_machine);
}

/* Native typed outcome exports receive ordinary scalar words. The payload
 * pointer refers to the host's declared union when indirect; small results
 * carry the actual word in RDX. This adapter never constructs a Value. */
static inline __attribute__((always_inline)) void typed_foreign(uintptr_t entry, ForeignFrame *frame, const uint64_t *stack,
                            const NativeOutcomePlan *plan, Machine *machine, uintptr_t *targets) {
    frame->result[0] = frame->result[1] = 0;
    unsigned char *out = plan->memory ? (unsigned char *)(uintptr_t)frame->words[0] : (unsigned char *)frame->result;
    unsigned char *payload = out + plan->payload_offset;
    uint64_t *arguments = (uint64_t *)(void *)(frame + 1);
    for (unsigned j = 0; j < plan->arguments; ++j) {
        NativeOutcomeArg input = plan->inputs[j];
        const uint64_t *word = input.word < FOREIGN_STACK ? frame->words + input.word : stack + input.word - FOREIGN_STACK;
        uint64_t bits = scalar_cell_bits((const unsigned char *)word, input.type);
        if (input.type == BOOL && bits > 1) {
            if (plan->checked) {
                uint16_t tag = plan->builtin_tags[E_BAD_VALUE];
                __builtin_memcpy(out, &tag, 2);
                __builtin_memcpy(payload, &plan->line, 4);
                return;
            }
            bits &= 1;
        }
        arguments[j] = bits;
    }
    State state = {.limit = MAX_HEAP, .machine = machine,
                   .facilities = machine ? machine->facilities : 0, .targets = targets};
    uint64_t success = 0;
    NativeOutcomePair result;
    if (plan->register_result)
        result = ((NativeOutcomeRegisterEntry)entry)(&state, &success, arguments, 0, payload);
    else {
        result.tag = ((NativeOutcomeIndirectEntry)entry)(&state, &success, arguments, 0, payload);
        result.payload = success;
    }
    uint16_t tag;
    if (result.tag >= OUTCOME_ERROR_TAG) {
        tag = (uint16_t)result.tag;
        unsigned family = outcome_tag_family(tag), index = tag & OUTCOME_INDEX_MASK;
        if ((family == ERROR && index >= plan->errors) || (family == PANIC && index >= plan->panics))
            __builtin_trap();
        if (family == PANIC) index += plan->errors;
        if (plan->register_result) {
            uint32_t bytes = native_outcome_sizes(plan)[index];
            if (bytes > sizeof(result.payload)) __builtin_trap();
            move_bytes(payload, &result.payload, bytes);
        }
    } else if (result.tag == OK) {
        tag = OUTCOME_OK_TAG;
        if (plan->result_type != VOID) {
            if (plan->register_result) move_bytes(payload, &result.payload, element_bytes(plan->result_type));
            else store_scalar_cell(payload, result.payload, plan->result_type);
        }
    } else if (result.tag == NONE) tag = OUTCOME_NONE_TAG;
    else {
        if (state.problem >= R_COUNT || !plan->builtin_tags[state.problem]) __builtin_trap();
        tag = plan->builtin_tags[state.problem];
        __builtin_memcpy(payload, &state.line, 4);
    }
    __builtin_memcpy(out, &tag, 2);
}

void rt_typed_foreign(uintptr_t entry, ForeignFrame *frame, const uint64_t *stack, const NativeOutcomePlan *plan) {
    typed_foreign(entry, frame, stack, plan, NULL, NULL);
}

static inline __attribute__((always_inline)) void detected_typed_foreign(uintptr_t entry, ForeignFrame *frame,
                                   const uint64_t *stack, const NativeOutcomePlan *plan, CpuResolver resolve,
                                   MachineSnapshot *snapshot, void (*probe)(Machine *)) {
    Machine machine;
    library_machine(&machine, snapshot, probe, resolve);
    typed_foreign(entry, frame, stack, plan, &machine, snapshot->targets);
}

void rt_dispatch_typed_foreign(uintptr_t entry, ForeignFrame *frame, const uint64_t *stack,
                               const NativeOutcomePlan *plan, CpuResolver resolve, MachineSnapshot *snapshot) {
    detected_typed_foreign(entry, frame, stack, plan, resolve, snapshot, NULL);
}

void rt_processor_typed_foreign(uintptr_t entry, ForeignFrame *frame, const uint64_t *stack,
                                const NativeOutcomePlan *plan, CpuResolver resolve, MachineSnapshot *snapshot) {
    detected_typed_foreign(entry, frame, stack, plan, resolve, snapshot, snapshot_processor);
}

void rt_machine_typed_foreign(uintptr_t entry, ForeignFrame *frame, const uint64_t *stack,
                              const NativeOutcomePlan *plan, CpuResolver resolve, MachineSnapshot *snapshot) {
    detected_typed_foreign(entry, frame, stack, plan, resolve, snapshot, snapshot_machine);
}
