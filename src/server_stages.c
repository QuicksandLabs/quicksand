#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "server_cache.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

enum { STAGE_LIMIT = 32, STAGE_BYTES = 64 << 20 };

typedef struct {
    Digest key, signature;
    uint64_t size;
} Header;

typedef struct {
    Header header;
    int fd;
} Stage;

struct ServerStages {
    Cache *cache;
    Stage entries[STAGE_LIMIT];
    unsigned count;
    uint64_t epoch;
    size_t bytes;
};

static ServerStages *current;
static int output = -1;

ServerStages *server_stages(Cache *cache) {
    ServerStages *stages = allocate(sizeof(ServerStages));
    stages->cache = cache;
    return stages;
}

void server_clear_stages(ServerStages *stages) {
    ++stages->epoch;
    for (unsigned i = 0; i < stages->count; ++i) close(stages->entries[i].fd);
    stages->count = 0;
    stages->bytes = 0;
}

uint64_t server_epoch(const ServerStages *stages) {
    return stages->epoch;
}

unsigned server_stage_count(const ServerStages *stages) {
    return stages->count;
}

int server_stage_open(void) {
    return memfd_create("qs-unsaved-stages", MFD_CLOEXEC | MFD_ALLOW_SEALING);
}

void server_stage_enter(ServerStages *stages, int fd) {
    current = stages;
    output = fd;
}

bool server_stage_writable(void) {
    return output >= 0;
}

Buffer server_stage_load(Cache *cache, Digest key) {
    if (!current) return (Buffer){0};
    for (unsigned i = 0; i < current->count; ++i) {
        Stage *entry = current->entries + i;
        if (!same_digest(entry->header.key, key)) continue;
        Buffer bytes = {.data = allocate(entry->header.size), .size = entry->header.size};
        for (size_t offset = 0; offset < bytes.size;) {
            ssize_t n = pread(entry->fd, bytes.data + offset, bytes.size - offset, (off_t)(sizeof(Header) + offset));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return (Buffer){0};
            offset += (size_t)n;
        }
        if (cache_verified(cache, key, entry->header.signature, bytes)) return bytes;
    }
    return (Buffer){0};
}

void server_stage_save(Cache *cache, Digest key, Buffer value) {
    if (output < 0 || !value.size || value.size > STAGE_BYTES) return;
    size_t size = sizeof(Header) + value.size;
    if (ftruncate(output, (off_t)size)) return;
    unsigned char *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, output, 0);
    if (data == MAP_FAILED) return;
    Header header = {key, cache_authenticate(cache, key, value), value.size};
    memcpy(data, &header, sizeof(header));
    memcpy(data + sizeof(header), value.data, value.size);
    if (!munmap(data, size)) fcntl(output, F_ADD_SEALS, SERVER_SEALS);
}

static void drop(ServerStages *stages, unsigned index) {
    Stage *entry = stages->entries + index;
    stages->bytes -= entry->header.size;
    close(entry->fd);
    memmove(entry, entry + 1, (--stages->count - index) * sizeof(*entry));
}

void server_stage_commit(ServerStages *stages, int fd, uint64_t epoch) {
    if (fd < 0 || epoch != stages->epoch) return;
    struct stat st;
    int seals = fcntl(fd, F_GET_SEALS);
    if (seals < 0 || (seals & SERVER_SEALS) != SERVER_SEALS || fstat(fd, &st) ||
        st.st_size <= (off_t)sizeof(Header) || st.st_size > (off_t)(sizeof(Header) + STAGE_BYTES)) return;
    size_t size = (size_t)st.st_size;
    unsigned char *data = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) return;
    Header header;
    memcpy(&header, data, sizeof(header));
    Buffer bytes = {.data = data + sizeof(header), .size = size - sizeof(header)};
    bool ok = header.size == bytes.size && cache_verified(stages->cache, header.key, header.signature, bytes);
    munmap(data, size);
    if (!ok) return;
    int copy = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    if (copy < 0) return;
    for (unsigned i = 0; i < stages->count; ++i) {
        if (same_digest(stages->entries[i].header.key, header.key)) {
            drop(stages, i);
            break;
        }
    }
    while (stages->count == STAGE_LIMIT || stages->bytes + header.size > STAGE_BYTES) drop(stages, 0);
    stages->entries[stages->count++] = (Stage){header, copy};
    stages->bytes += header.size;
}
