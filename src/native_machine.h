#ifndef QS_NATIVE_MACHINE_H
#define QS_NATIVE_MACHINE_H

#include "types.h"

typedef enum {
    L1_DATA_SIZE, L1_DATA_LINE, L1_DATA_WAYS,
    L2_SIZE, L2_LINE, L2_WAYS,
    L3_SIZE, L3_LINE, L3_WAYS,
    L1_DATA_TLB_ENTRIES, PAGE_BYTES, VECTOR_BYTES, PERFORMANCE_CORES, EFFICIENCY_CORES,
    MACHINE_FIELDS
} MachineField;

typedef struct {
    uint64_t values[MACHINE_FIELDS];
} MachineFacts;

#define BASELINE_FACTS {{16384, 64, 1, 131072, 64, 1, 0, 64, 1, 1, 4096, 16, 1, 0}}

typedef struct Machine {
    MachineFacts startup, current;
    unsigned cpu, facilities;
} Machine;

typedef void (*CpuResolver)(uintptr_t *, unsigned);

typedef struct {
    uintptr_t thread;
    MachineFacts startup;
    unsigned facilities, owner;
    uintptr_t targets[];
} MachineSnapshot;

enum {
    FACILITIES_OFFSET = 12, MACHINE_OFFSET = 16, TARGETS_OFFSET = 24,
    THREAD_SPAWN_OFFSET = 32, THREAD_JOIN_OFFSET = 40, THREAD_STATE_BYTES = 16,
    STACK_OFFSET = 32, STACK_LIMIT_OFFSET = 56, FRAME_OFFSET = 72, FRAME_LIMIT_OFFSET = 16
};
enum { DETECT_PROCESSOR = 1, DETECT_TOPOLOGY = 2, DETECT_DISPATCH = 4 };

void snapshot_processor(Machine *machine) __attribute__((visibility("hidden")));
void snapshot_machine(Machine *machine) __attribute__((visibility("hidden")));
void library_machine(Machine *machine, MachineSnapshot *snapshot, void (*detect)(Machine *), CpuResolver resolve);

#endif
