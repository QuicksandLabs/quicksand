#include "cache.h"
#include "identity.h"
#include "server.h"
#include "work.h"
#include "server_cache.h"
#include "notebook.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

enum { MAX_ENTRY = 96 << 20, MAX_CACHE = 512 << 20, MAX_FILES_CACHED = 4096 };

struct Cache {
    int directory, server;
    Digest key, project, compiler;
};

typedef struct {
    char name[72];
    struct timespec used;
    size_t size;
} Entry;

static bool read_all(int fd, void *data, size_t size) {
    unsigned char *p = data;
    while (size) {
        ssize_t n = read(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        size -= (size_t)n;
        p += n;
    }
    return true;
}

static bool write_all(int fd, const void *data, size_t size) {
    const unsigned char *p = data;
    while (size) {
        ssize_t n = write(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        size -= (size_t)n;
        p += n;
    }
    return true;
}

static bool owned(const struct stat *st) {
    return st->st_uid == geteuid() && !(st->st_mode & 0077);
}

static int directory(bool state, bool create) {
    const char *root = getenv(state ? "XDG_STATE_HOME" : "XDG_CACHE_HOME");
    if (!root || *root != '/') {
        const char *home = getenv("HOME");
        if (!home || *home != '/') return -1;
        root = format("%s/%s", home, state ? ".local/state" : ".cache");
    }
    char *path = format("%s/quicksand", root);
    if (create) {
        for (char *p = path + 1; *p; ++p) {
            if (*p != '/') continue;
            *p = 0;
            if (mkdir(path, 0700) && errno != EEXIST) return -1;
            *p = '/';
        }
        if (mkdir(path, 0700) && errno != EEXIST) return -1;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) || !owned(&st)) {
        close(fd);
        errno = EPERM;
        return -1;
    }
    return fd;
}

static int open_private(int dir, const char *name) {
    int fd = openat(dir, name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || !owned(&st) || st.st_nlink != 1) {
        close(fd);
        errno = EPERM;
        return -1;
    }
    return fd;
}

static bool publish(int dir, const char *name, const void *prefix, size_t size, Buffer body) {
    uint64_t id;
    if (getrandom(&id, sizeof(id), 0) != sizeof(id)) return false;
    char temp[48];
    snprintf(temp, sizeof(temp), "pending-%016llx", (unsigned long long)id);
    int fd = openat(dir, temp, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    bool ok = write_all(fd, prefix, size) && write_all(fd, body.data, body.size);
    if (close(fd)) ok = false;
    if (ok && !renameat(dir, temp, dir, name)) return true;
    unlinkat(dir, temp, 0);
    return false;
}

static bool private_key(Digest *key, bool create) {
    int dir = directory(true, create);
    if (dir < 0) return false;
    const char *name = "cache-key";
    bool ok = false;
    if (!flock(dir, LOCK_EX)) {
        int fd = open_private(dir, name);
        if (fd >= 0) {
            struct stat st;
            ok = !fstat(fd, &st) && st.st_size == sizeof(*key) && read_all(fd, key, sizeof(*key));
            close(fd);
        } else if (create && errno == ENOENT && getrandom(key, sizeof(*key), 0) == sizeof(*key)) {
            ok = publish(dir, name, key, sizeof(*key), (Buffer){0});
        }
    }
    close(dir);
    return ok;
}

Digest cache_authenticate(Cache *cache, Digest key, Buffer value) {
    unsigned char pad[64];
    memset(pad, 0x36, sizeof(pad));
    for (size_t j = 0; j < sizeof(cache->key.bytes); ++j) pad[j] ^= cache->key.bytes[j];
    Hash inner = hash_start();
    hash_bytes(&inner, pad, sizeof(pad));
    hash_bytes(&inner, &key, sizeof(key));
    hash_bytes(&inner, value.data, value.size);
    Digest message = hash_end(&inner);
    for (size_t j = 0; j < sizeof(pad); ++j) pad[j] ^= 0x36 ^ 0x5c;
    Hash outer = hash_start();
    hash_bytes(&outer, pad, sizeof(pad));
    hash_bytes(&outer, &message, sizeof(message));
    return hash_end(&outer);
}

bool cache_verified(Cache *cache, Digest key, Digest expected, Buffer value) {
    Digest actual = cache_authenticate(cache, key, value);
    unsigned mismatch = 0;
    for (size_t i = 0; i < sizeof(actual.bytes); ++i) mismatch |= actual.bytes[i] ^ expected.bytes[i];
    return !mismatch;
}

int cache_directory(const Cache *cache) {
    return cache->directory;
}

int cache_peer(const Cache *cache) {
    return cache->server;
}

static void entry_path(char *name, Digest key) {
    static const char digits[] = "0123456789abcdef";
    memcpy(name, "qs-", 3);
    for (size_t i = 0; i < sizeof(key.bytes); ++i) {
        name[3 + i * 2] = digits[key.bytes[i] >> 4];
        name[4 + i * 2] = digits[key.bytes[i] & 15];
    }
    memcpy(name + 67, ".bin", 5);
}

bool cache_read_verified(Cache *cache, Digest key, Digest signature, Buffer destination, struct stat *st) {
    if (!destination.size || destination.size > MAX_ENTRY - sizeof(Digest)) return false;
    char name[72];
    entry_path(name, key);
    int fd = open_private(cache->directory, name);
    if (fd < 0) return false;
    Digest saved;
    bool ok = !fstat(fd, st) && st->st_size == (off_t)(destination.size + sizeof(Digest)) &&
              read_all(fd, &saved, sizeof(saved)) && same_digest(saved, signature) &&
              read_all(fd, destination.data, destination.size) && cache_verified(cache, key, signature, destination);
    close(fd);
    return ok;
}

static int oldest(const void *left, const void *right) {
    const Entry *a = left, *b = right;
    if (a->used.tv_sec != b->used.tv_sec) return a->used.tv_sec < b->used.tv_sec ? -1 : 1;
    if (a->used.tv_nsec != b->used.tv_nsec) return a->used.tv_nsec < b->used.tv_nsec ? -1 : 1;
    return strcmp(a->name, b->name);
}

static bool entry_name(const char *s) {
    return !strncmp(s, "qs-", 3) && strspn(s + 3, "0123456789abcdef") == 64 && !strcmp(s + 67, ".bin");
}

static bool trim(int dir, bool clean) {
    int copy = openat(dir, ".", O_RDONLY | O_CLOEXEC | O_DIRECTORY);
    if (copy < 0) return false;
    DIR *entries = fdopendir(copy);
    if (!entries) {
        close(copy);
        return false;
    }
    bool ok = true;
    Entry *list = NULL;
    size_t length = 0, total = 0, capacity = 0;
    for (;;) {
        errno = 0;
        struct dirent *e = readdir(entries);
        if (!e) {
            if (errno) ok = false;
            break;
        }
        if (!entry_name(e->d_name)) continue;
        struct stat st;
        if (fstatat(dir, e->d_name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode) || !owned(&st)) continue;
        if (clean) {
            if (unlinkat(dir, e->d_name, 0)) ok = false;
            continue;
        }
        if (length == capacity) {
            if (capacity >= 2 * MAX_FILES_CACHED) {
                ok = false;
                break;
            }
            capacity = capacity ? capacity * 2 : 32;
            Entry *next = realloc(list, capacity * sizeof(*list));
            if (!next) {
                ok = false;
                break;
            }
            list = next;
        }
        Entry *item = list + length++;
        memcpy(item->name, e->d_name, sizeof(item->name));
        item->size = (size_t)st.st_size;
        item->used = st.st_atim;
        total += item->size;
    }
    closedir(entries);
    if (ok && (total > MAX_CACHE || length > MAX_FILES_CACHED)) {
        qsort(list, length, sizeof(*list), oldest);
        for (size_t j = 0; j < length && (total > MAX_CACHE || length - j > MAX_FILES_CACHED); ++j) {
            if (!unlinkat(dir, list[j].name, 0)) total -= list[j].size;
            else ok = false;
        }
    }
    free(list);
    return ok;
}

void cache_clean(void) {
    int dir = directory(false, false);
    if (dir < 0) {
        if (errno != ENOENT) fatal("cannot open private compiler cache");
        return;
    }
    bool ok = !flock(dir, LOCK_EX) && trim(dir, true);
    if (ok) server_invalidate(dir);
    close(dir);
    if (!ok) fatal("cannot clean compiler cache");
}

static bool compiler_stamp(Digest *result) {
    struct stat st;
    if (stat("/proc/self/exe", &st) || !S_ISREG(st.st_mode)) return false;
    Hash h = hash_start();
    hash_string(&h, "compiler");
    hash_string(&h, QS_ID);
    hash_bytes(&h, &st.st_dev, sizeof(st.st_dev));
    hash_bytes(&h, &st.st_ino, sizeof(st.st_ino));
    hash_bytes(&h, &st.st_size, sizeof(st.st_size));
    hash_bytes(&h, &st.st_ctim.tv_sec, sizeof(st.st_ctim.tv_sec));
    hash_bytes(&h, &st.st_ctim.tv_nsec, sizeof(st.st_ctim.tv_nsec));
    *result = hash_end(&h);
    return true;
}

const char *compiler_identity(Program *p, bool remember) {
    if (p->compiler_identity) return p->compiler_identity;
    Digest value;
    if (p->cache && (!p->proof_report || p->querying)) {
        Buffer stored = cache_load(p, p->cache->compiler);
        if (stored.size == sizeof(value)) {
            memcpy(&value, stored.data, sizeof(value));
            return p->compiler_identity = digest_hex(value);
        }
    }
    int fd = open("/proc/self/exe", O_CLOEXEC | O_RDONLY);
    if (fd < 0) fatal("cannot read compiler identity: %s", strerror(errno));
    Hash hash = hash_start();
    unsigned char buffer[32768];
    while (true) {
        ssize_t n = read(fd, buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR) continue;
        if (!n) break;
        if (n < 0) {
            int reason = errno;
            close(fd);
            fatal("cannot read compiler identity: %s", strerror(reason));
        }
        hash_bytes(&hash, buffer, (size_t)n);
    }
    if (close(fd)) fatal("cannot finish reading compiler identity");
    value = hash_end(&hash);
    if (remember && p->cache)
        cache_store(p, p->cache->compiler, (Buffer){.data = value.bytes, .size = sizeof(value)});
    return p->compiler_identity = digest_hex(value);
}

void cache_open(Program *p, const char *path, const char *kind) {
    if (p->no_cache) return;
    Cache *cache = allocate(sizeof(Cache));
    if (!compiler_stamp(&cache->compiler)) return;
    bool create = !snapshot_active();
    cache->directory = directory(false, create);
    if (cache->directory < 0) return;
    if (!private_key(&cache->key, create)) {
        close(cache->directory);
        return;
    }
    char canonical[PATH_MAX];
    if (!realpath(path, canonical)) {
        if (errno != ENOENT || !snapshot_active() || *path != '/' || strlen(path) >= sizeof(canonical)) {
            close(cache->directory);
            return;
        }
        memcpy(canonical, path, strlen(path) + 1);
    }
    if (notebook_path(path) != notebook_path(canonical)) {
        close(cache->directory);
        return;
    }
    Hash hash = hash_start();
    hash_bytes(&hash, &cache->compiler, sizeof(cache->compiler));
    hash_string(&hash, canonical);
    if (!strcmp(kind, "query")) {
        hash_string(&hash, p->work_root ? p->work_root : work_default(canonical));
        hash_bytes(&hash, &p->warnings_as_errors, sizeof(p->warnings_as_errors));
    } else if (p->work_root && strcmp(p->work_root, work_default(canonical))) hash_string(&hash, p->work_root);
    hash_string(&hash, kind);
    hash_bytes(&hash, &p->arch, sizeof(p->arch));
    hash_bytes(&hash, &p->cpu, sizeof(p->cpu));
    hash_bytes(&hash, &p->explicit_target, sizeof(p->explicit_target));
    hash_bytes(&hash, &p->model, sizeof(p->model));
    hash_bytes(&hash, &p->numa_target, sizeof(p->numa_target));
    hash_bytes(&hash, &p->proof_budget, sizeof(p->proof_budget));
    hash_bytes(&hash, &p->written_budget, sizeof(p->written_budget));
    cache->project = hash_end(&hash);
    cache->server = server_connect(cache->directory);
    p->cache = cache;
}

bool cache_present(Program *p, Digest key) {
    if (!p->cache) return false;
    char name[72];
    entry_path(name, key);
    int fd = open_private(p->cache->directory, name);
    if (fd < 0) return false;
    struct stat st;
    bool ok = !fstat(fd, &st) && st.st_size > (off_t)sizeof(Digest) && st.st_size <= MAX_ENTRY;
    close(fd);
    return ok;
}

void cache_close(Program *p) {
    if (!p->cache) return;
    if (p->cache->server >= 0) close(p->cache->server);
    close(p->cache->directory);
    memset(&p->cache->key, 0, sizeof(p->cache->key));
    p->cache = NULL;
}

Digest cache_key(Program *p, const char *name) {
    Hash h = hash_start();
    if (p->cache) hash_bytes(&h, &p->cache->project, sizeof(Digest));
    hash_string(&h, name);
    return hash_end(&h);
}

Buffer cache_load_sized(Program *p, Digest key, size_t size) {
    if (!p->cache) return (Buffer){0};
    if (snapshot_active()) {
        Buffer resident = server_stage_load(p->cache, key);
        if (resident.size) return !size || size == resident.size ? resident : (Buffer){0};
    }
    char name[72];
    entry_path(name, key);
    int fd = open_private(p->cache->directory, name);
    if (fd < 0) return (Buffer){0};
    struct stat st;
    Digest expected;
    bool ok = !fstat(fd, &st) && st.st_size > (off_t)sizeof(Digest) && st.st_size <= MAX_ENTRY &&
              (!size || (size_t)st.st_size - sizeof(Digest) == size) &&
              read_all(fd, &expected, sizeof(expected));
    Buffer b = {0};
    if (ok) {
        b.size = (size_t)st.st_size - sizeof(Digest);
        b.data = allocate(b.size);
        ok = server_fetch(p->cache->server, key, expected, &st, b) && cache_verified(p->cache, key, expected, b);
        if (!ok) ok = read_all(fd, b.data, b.size) && cache_verified(p->cache, key, expected, b);
    }
    if (ok && !snapshot_active()) {
        struct timespec times[] = {{.tv_nsec = UTIME_NOW}, {.tv_nsec = UTIME_OMIT}};
        futimens(fd, times);
    }
    close(fd);
    return ok ? b : (Buffer){0};
}

Buffer cache_load(Program *p, Digest key) {
    return cache_load_sized(p, key, 0);
}

bool cache_local(Program *p) {
    return p->cache && p->cache->server < 0 && !snapshot_active();
}

bool cache_read_part(Program *p, CachePart *part) {
    if (!p->cache || !part->data.size || part->data.size > MAX_ENTRY - sizeof(Digest)) return false;
    struct stat st;
    part->data.data = allocate(part->data.size);
    return cache_read_verified(p->cache, part->key, part->signature, part->data, &st);
}

void cache_prepare_part(Program *p, CachePart *part, Digest key, Buffer data) {
    part->key = key;
    part->data = data;
    part->signature = cache_authenticate(p->cache, key, data);
    part->changed = true;
}

void cache_publish_parts(Program *p, CachePart *parts, unsigned count) {
    if (!p->cache || snapshot_active() || !count) return;
    int dir = p->cache->directory;
    if (flock(dir, LOCK_EX)) return;
    bool saved = true;
    for (unsigned i = 0; i < count; ++i) {
        CachePart *part = parts + i;
        if (!part->changed) continue;
        char name[72];
        entry_path(name, part->key);
        if (!part->data.size || part->data.size > MAX_ENTRY - sizeof(Digest) ||
            !publish(dir, name, &part->signature, sizeof(part->signature), part->data)) {
            saved = false;
            break;
        }
    }
    trim(dir, false);
    flock(dir, LOCK_UN);
    if (saved && p->cache->server >= 0) {
        for (unsigned i = 0; i < count; ++i) {
            CachePart *part = parts + i;
            if (part->changed) server_remember(p->cache->server, part->key, part->signature, part->data.size);
        }
    }
}

void cache_store(Program *p, Digest key, Buffer value) {
    if (!p->cache || !value.size || value.size > MAX_ENTRY - sizeof(Digest)) return;
    if (snapshot_active()) {
        server_stage_save(p->cache, key, value);
        return;
    }
    CachePart part;
    cache_prepare_part(p, &part, key, value);
    cache_publish_parts(p, &part, 1);
}
