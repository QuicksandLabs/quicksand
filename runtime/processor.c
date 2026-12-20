#include "runtime.h"
#include "native_machine.h"
#include "cpu.h"

enum { CPU_LIMIT = 8192, CPU_WORDS = CPU_LIMIT / 64 };

static unsigned current_cpu(void) {
    unsigned cpu;
    return linux_call(309, (long)&cpu, 0, 0, 0, 0, 0) < 0 ? UINT32_MAX : cpu;
}

static bool cache_parameters(MachineFacts *facts, unsigned leaf) {
    bool found = false;
    for (unsigned i = 0; i < 32; ++i) {
        unsigned a, b, c, d;
        __cpuid_count(leaf, i, a, b, c, d);
        unsigned level = (a >> 5) & 7, type = a & 31;
        if (!type) break;
        if ((type != 1 && type != 3) || level < 1 || level > 3) continue;
        unsigned field = L1_DATA_SIZE + (level - 1) * 3;
        uint64_t line = (b & 4095) + 1;
        uint64_t partitions = ((b >> 12) & 1023) + 1;
        uint64_t ways = (b >> 22) + 1;
        uint64_t sets = (uint64_t)c + 1;
        uint64_t unit = line * partitions * ways;
        if (sets > UINT64_MAX / unit) continue;
        facts->values[field] = unit * sets;
        facts->values[field + 1] = line;
        facts->values[field + 2] = ways;
        found = true;
    }
    return found;
}

static uint64_t translation_entries(unsigned basic, unsigned extended) {
    unsigned a, b, c, d;
    if (basic >= 0x18) {
        __cpuid_count(0x18, 0, a, b, c, d);
        unsigned count = a < 64 ? a : 64;
        for (unsigned i = 1; i <= count; ++i) {
            __cpuid_count(0x18, i, a, b, c, d);
            unsigned type = d & 31;
            if (((d >> 5) & 7) != 1 || !(b & 1) || (type != 1 && type != 3 && type != 4)) continue;
            uint64_t entries = (uint64_t)(b >> 16) * c;
            if (entries) return entries;
        }
    }
    if (extended >= 0x80000005) {
        __cpuid(0x80000005, a, b, c, d);
        if ((b >> 16) & 255) return (b >> 16) & 255;
    }
    if (basic >= 2) {
        __cpuid(2, a, b, c, d);
        unsigned words[] = {a & ~255u, b, c, d};
        for (unsigned i = 0; i < 4; ++i) {
            if (words[i] >> 31) continue;
            for (unsigned word = words[i]; word; word >>= 8) {
                switch (word & 255) {
                case 0x03: case 0x5b: return 64;
                case 0x5c: return 128;
                case 0x5d: return 256;
                default: break;
                }
            }
        }
    }
    return 1;
}

static void read_processor(MachineFacts *facts, unsigned facilities) {
    unsigned basic = __get_cpuid_max(0, NULL);
    unsigned extended = __get_cpuid_max(0x80000000, NULL);
    facts->values[VECTOR_BYTES] = facilities & CPU_HAS_AVX512F ? 64 : facilities & CPU_HAS_AVX2 ? 32 : 16;
    facts->values[L1_DATA_TLB_ENTRIES] = translation_entries(basic, extended);
    if (extended >= 0x8000001d && cache_parameters(facts, 0x8000001d)) return;
    if (basic >= 4 && cache_parameters(facts, 4)) return;
    unsigned a, b, c, d;
    if (extended >= 0x80000005) {
        __cpuid(0x80000005, a, b, c, d);
        if (c >> 24) facts->values[L1_DATA_SIZE] = (uint64_t)(c >> 24) * 1024;
        if (c & 255) facts->values[L1_DATA_LINE] = c & 255;
        unsigned ways = (c >> 16) & 255;
        if (ways && ways != 255) facts->values[L1_DATA_WAYS] = ways;
    }
    if (extended >= 0x80000006) {
        __cpuid(0x80000006, a, b, c, d);
        if (c >> 16) facts->values[L2_SIZE] = (uint64_t)(c >> 16) * 1024;
        if (c & 255) facts->values[L2_LINE] = c & 255;
        if (d >> 18) facts->values[L3_SIZE] = (uint64_t)(d >> 18) * (512 * 1024);
        if (d & 255) facts->values[L3_LINE] = d & 255;
    }
}

static bool number_at(const char **cursor, unsigned *out) {
    const char *p = *cursor;
    unsigned value = 0;
    while (*p >= '0' && *p <= '9') {
        value = value * 10 + (unsigned)(*p++ - '0');
        if (value >= CPU_LIMIT) return false;
    }
    if (p == *cursor) return false;
    *out = value;
    *cursor = p;
    return true;
}

static bool contains(const uint64_t *set, unsigned cpu) {
    return (set[cpu / 64] >> (cpu % 64)) & 1;
}

static bool read_cpus(const char *path, uint64_t *set) {
    char data[4096];
    long fd = linux_call(257, -100, (long)path, 0xa0000, 0, 0, 0);
    if (fd < 0) return false;
    long n = linux_call(0, fd, (long)data, sizeof(data), 0, 0, 0);
    linux_call(3, fd, 0, 0, 0, 0, 0);
    if (n <= 0 || n >= (long)sizeof(data)) return false;
    data[n] = 0;
    const char *p = data;
    for (;;) {
        unsigned start, end;
        if (!number_at(&p, &start)) return false;
        end = start;
        if (*p == '-') {
            ++p;
            if (!number_at(&p, &end) || end < start) return false;
        }
        for (unsigned j = start; j <= end; ++j) set[j / 64] |= UINT64_C(1) << (j % 64);
        if (*p != ',') break;
        ++p;
    }
    return p == data + n || (p == data + n - 1 && *p == '\n');
}

static void count_cores(MachineFacts *facts) {
    static const char hybrid_path[] __attribute__((section(".rodata.topology"))) = "/sys/devices/cpu_atom/cpus";
    static const char suffix[] __attribute__((section(".rodata.topology"))) = "/topology/thread_siblings_list";
    uint64_t allowed[CPU_WORDS], visited[CPU_WORDS], efficiency[CPU_WORDS];
    long bytes = linux_call(204, 0, sizeof(allowed), (long)allowed, 0, 0, 0);
    if (bytes <= 0 || bytes > (long)sizeof(allowed) || bytes % 8) return;
    for (unsigned j = 0; j < CPU_WORDS; ++j) visited[j] = efficiency[j] = 0;
    bool hybrid = read_cpus(hybrid_path, efficiency);
    unsigned p = 0, e = 0;
    for (unsigned id = 0; id < (unsigned)bytes * 8; ++id) {
        if (!contains(allowed, id) || contains(visited, id)) continue;
        char path[96] = "/sys/devices/system/cpu/cpu";
        size_t pos = sizeof("/sys/devices/system/cpu/cpu") - 1;
        pos += decimal(path + pos, id, false);
        __builtin_memcpy(path + pos, suffix, sizeof(suffix));
        if (!read_cpus(path, visited) || !contains(visited, id)) return;
        if (hybrid && contains(efficiency, id)) ++e;
        else ++p;
    }
    if (p || e) {
        facts->values[PERFORMANCE_CORES] = p;
        facts->values[EFFICIENCY_CORES] = e;
    }
}

static void refresh(Machine *machine, unsigned cpu) {
    machine->current = machine->startup;
    read_processor(&machine->current, machine->facilities);
    unsigned after = current_cpu();
    if (after != cpu) {
        read_processor(&machine->current, machine->facilities);
        if (after != current_cpu()) after = UINT32_MAX;
    }
    machine->cpu = after;
}

void snapshot_processor(Machine *machine) {
    static const MachineFacts defaults __attribute__((section(".rodata.processor"))) = BASELINE_FACTS;
    machine->facilities = cpu_facilities();
    machine->startup = defaults;
    refresh(machine, current_cpu());
    machine->startup = machine->current;
}

void snapshot_machine(Machine *machine) {
    snapshot_processor(machine);
    count_cores(&machine->startup);
    machine->current = machine->startup;
}

void library_machine(Machine *machine, MachineSnapshot *snapshot, void (*detect)(Machine *), CpuResolver resolve) {
    unsigned owner = __atomic_load_n(&snapshot->owner, __ATOMIC_ACQUIRE);
    if (owner != UINT32_MAX) {
        long pid = linux_call(39, 0, 0, 0, 0, 0, 0);
        if (pid <= 0) pid = INT32_MAX;
        while (owner != UINT32_MAX) {
            if (owner != (unsigned)pid) {
                if (!__atomic_compare_exchange_n(&snapshot->owner, &owner, (unsigned)pid, false,
                                                 __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) continue;
                if (detect) {
                    detect(machine);
                    snapshot->startup = machine->startup;
                } else machine->facilities = cpu_facilities();
                snapshot->facilities = machine->facilities;
                if (resolve) resolve(snapshot->targets, machine->facilities);
                __atomic_store_n(&snapshot->owner, UINT32_MAX, __ATOMIC_RELEASE);
                linux_call(202, (long)&snapshot->owner, 129, INT32_MAX, 0, 0, 0);
                return;
            }
            const long timeout[] = {0, 250000000};
            long result = linux_call(202, (long)&snapshot->owner, 128, pid, (long)timeout, 0, 0);
            if (result < 0 && result != -11 && result != -4) {
                if (detect) detect(machine);
                else machine->facilities = cpu_facilities();
                if (resolve) resolve(snapshot->targets, machine->facilities);
                return;
            }
            owner = __atomic_load_n(&snapshot->owner, __ATOMIC_ACQUIRE);
        }
    }
    if (detect) machine->startup = snapshot->startup;
    machine->facilities = snapshot->facilities;
    machine->cpu = UINT32_MAX;
}

void rt_cpu_here(State *s, Value *dst, Value *unused, Value *other, unsigned field) {
    (void)unused;
    (void)other;
    unsigned cpu = current_cpu();
    if (cpu != s->machine->cpu || cpu == UINT32_MAX) refresh(s->machine, cpu);
    replace(dst, number(s->machine->current.values[field]));
}
