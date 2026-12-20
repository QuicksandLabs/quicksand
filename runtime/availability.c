#include "runtime.h"

enum { CAPACITY_PATH = 4096, MAX_CGROUP_FILE = 4096 };

static const char *space(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
    return p;
}

static uint64_t integer_field(const char **cursor) {
    const char *p = space(*cursor);
    uint64_t total = 0;
    while (*p >= '0' && *p <= '9') {
        unsigned digit = (unsigned)(*p++ - '0');
        if (total > (UINT64_MAX - digit) / 10) return 0;
        total = total * 10 + digit;
    }
    *cursor = p;
    return total;
}

unsigned quota_bound(const char *quota, const char *period, unsigned limit) {
    uint64_t n = integer_field(&quota);
    if (!n || (period && *space(quota))) return limit;
    if (!period) period = quota;
    uint64_t d = integer_field(&period);
    if (!d || *space(period)) return limit;
    uint64_t count = (n - 1) / d + 1;
    return count < limit ? (unsigned)count : limit;
}

static bool read_setting(const char *path, char *data, size_t capacity) {
    long fd = linux_call(257, -100, (long)(uintptr_t)path, 0xa0000, 0, 0, 0);
    if (fd < 0) return false;
    size_t used = 0;
    while (used < capacity) {
        long n = linux_call(0, fd, (long)(uintptr_t)(data + used), (long)(capacity - used), 0, 0, 0);
        if (n == -4) continue;
        if (n < 0) used = capacity;
        if (n <= 0) break;
        used += (size_t)n;
    }
    linux_call(3, fd, 0, 0, 0, 0, 0);
    if (!used || used >= capacity) return false;
    data[used] = 0;
    return true;
}

static unsigned read_limit(char *path, size_t end, unsigned limit, bool legacy) {
    char quota[64], period[64];
    if (legacy) {
        __builtin_memcpy(path + end, "/cpu.cfs_quota_us", sizeof("/cpu.cfs_quota_us"));
        if (!read_setting(path, quota, sizeof(quota))) return limit;
        __builtin_memcpy(path + end, "/cpu.cfs_period_us", sizeof("/cpu.cfs_period_us"));
        if (!read_setting(path, period, sizeof(period))) return limit;
        return quota_bound(quota, period, limit);
    }
    __builtin_memcpy(path + end, "/cpu.max", sizeof("/cpu.max"));
    if (!read_setting(path, quota, sizeof(quota))) return limit;
    return quota_bound(quota, NULL, limit);
}

static unsigned hierarchy(const char *group, unsigned limit, bool legacy, bool combined) {
    char path[CAPACITY_PATH];
    __builtin_memcpy(path, "/sys/fs/cgroup", sizeof("/sys/fs/cgroup"));
    size_t cursor = sizeof("/sys/fs/cgroup") - 1;
    if (legacy) {
        __builtin_memcpy(path + cursor, "/cpu,cpuacct", sizeof("/cpu,cpuacct"));
        cursor += combined ? sizeof("/cpu,cpuacct") - 1 : sizeof("/cpu") - 1;
    }
    limit = read_limit(path, cursor, limit, legacy);
    for (unsigned depth = 0; depth < 128 && limit > 1 && *group == '/'; ++depth) {
        if (!*++group) break;
        size_t begin = cursor;
        path[cursor++] = '/';
        while (*group && *group != '/') {
            if (cursor >= sizeof(path) - sizeof("/cpu.cfs_period_us") || (unsigned char)*group < 32)
                return limit;
            path[cursor++] = *group++;
        }
        if (cursor == begin + 1 || (path[begin + 1] == '.' &&
            (cursor == begin + 2 || (cursor == begin + 3 && path[begin + 2] == '.')))) return limit;
        limit = read_limit(path, cursor, limit, legacy);
    }
    return limit;
}

static unsigned quotas(unsigned limit, char *info) {
    if (!read_setting("/proc/self/cgroup", info, MAX_CGROUP_FILE)) return hierarchy("", limit, false, false);
    const char *unified = NULL, *cpu = NULL;
    char *cursor = info;
    while (*cursor) {
        char *line = cursor;
        while (*cursor && *cursor != '\n') ++cursor;
        if (*cursor) *cursor++ = 0;
        while (*line && *line != ':') ++line;
        if (!*line) continue;
        ++line;
        if (*line == ':') {
            unified = line + 1;
            continue;
        }
        bool matched = false;
        while (*line && *line != ':') {
            char *part = line;
            while (*line && *line != ',' && *line != ':') ++line;
            if (line - part == 3 && part[0] == 'c' && part[1] == 'p' && part[2] == 'u') matched = true;
            if (*line == ',') ++line;
        }
        if (matched && *line) cpu = line + 1;
    }
    if (unified) limit = hierarchy(unified, limit, false, false);
    if (cpu) {
        limit = hierarchy(cpu, limit, true, false);
        limit = hierarchy(cpu, limit, true, true);
    }
    return limit;
}

void rt_available(State *s, Value *dst) {
    (void)s;
    union {
        uint64_t cpus[THREAD_CORES / 64];
        char info[MAX_CGROUP_FILE];
    } scratch;
    long bytes = linux_call(204, 0, sizeof(scratch.cpus), (long)(uintptr_t)scratch.cpus, 0, 0, 0);
    unsigned count = 0;
    if (bytes > 0 && bytes <= (long)sizeof(scratch.cpus)) {
        for (long i = 0; i < bytes / 8; ++i)
            for (uint64_t bits = scratch.cpus[i]; bits; bits &= bits - 1) ++count;
    }
    replace(dst, number(count > 1 ? quotas(count, scratch.info) : 1));
}
