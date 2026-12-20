#include "compiler.h"
#include "native_target.h"
#include <stdlib.h>

const char *arch_name(Architecture arch) {
    switch (arch) {
    case ARCH_AMD64: return "x86_64";
    case ARCH_AARCH64: return "aarch64";
    case ARCH_RISCV64: return "riscv64";
    }
    fatal("invalid target architecture");
}

const char *platform_name(Architecture arch) {
    return arch == ARCH_AMD64 ? "amd64" : arch_name(arch);
}

const char *target_label(Program *p) {
    return p->arch == ARCH_AMD64 ? format("x86-64-v%u", p->cpu) :
           p->arch == ARCH_AARCH64 ? "armv8.2-a" : "rv64gc";
}

unsigned target_width(Program *p) {
    return p->arch == ARCH_RISCV64 ? 0 : p->arch == ARCH_AARCH64 ? 16 : target_bytes(p->cpu);
}

static Architecture architecture(const char *name, bool environment) {
    if (environment && !strcmp(name, "amd64")) return ARCH_AMD64;
    if (!strcmp(name, "aarch64")) return ARCH_AARCH64;
    if (!strcmp(name, "riscv64")) return ARCH_RISCV64;
    if (environment) fatal("unsupported QSARCH '%s', choose amd64, aarch64 or riscv64", name);
    fatal("unsupported CPU target '%s', choose x86-64-v1, x86-64-v2, x86-64-v3, x86-64-v4, armv8.2-a or rv64gc", name);
}

void select_target(Program *p, const char *name) {
    const char *os = getenv("QSOS"), *arch = getenv("QSARCH");
    if ((os && strcmp(os, "linux")) || getenv("QSCHIP"))
        fatal("unsupported target, this development compiler emits Linux amd64, aarch64 and riscv64");
    Architecture selected = arch ? architecture(arch, true) : ARCH_AMD64;
    p->arch = selected;
    unsigned cpu = 3;
    if (name) {
        const char *level = !strncmp(name, "x86-64-", 7) ? name + 7 : name;
        if (*level == 'v' && level[1] >= '1' && level[1] <= '4' && !level[2]) {
            p->arch = ARCH_AMD64;
            cpu = (unsigned)(level[1] - '0');
        } else if (!strcmp(name, "armv8.2-a")) p->arch = ARCH_AARCH64;
        else if (!strcmp(name, "rv64gc")) p->arch = ARCH_RISCV64;
        else p->arch = architecture(name, false);
        if (arch && selected != p->arch) fatal("target '%s' conflicts with QSARCH=%s", name, arch);
    }
    p->explicit_target = name || p->arch != ARCH_AMD64;
    p->cpu = p->arch == ARCH_AMD64 ? cpu : 1;
    if (p->arch == ARCH_AMD64) return;
    if (p->model) fatal("CPU model '%s' is unavailable on %s", machine_name(p->model), arch_name(p->arch));
    if (p->numa_target) fatal("NUMA placement is unavailable on %s", arch_name(p->arch));
    if (p->library) fatal("C libraries are unavailable on %s", arch_name(p->arch));
}
