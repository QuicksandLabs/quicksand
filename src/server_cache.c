#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "server_cache.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

enum {
    STORE_ENTRIES = 256, STORE_BYTES = 160 << 20, BLOB_BYTES = 96 << 20,
    FETCH = 1, REMEMBER, CLEAR, SNAPSHOT, PROTOCOL = 2,
    SNAPSHOT_MAX = WORKSPACE_BYTES + MAX_FILES * (PATH_MAX + 1) + sizeof(Digest),
    WORKSPACE_KEY_BYTES = PATH_MAX + 96
};

typedef struct {
    uint32_t version, command;
    Digest key, signature;
    uint64_t size, device, inode;
    int64_t seconds, nanos;
} Message;

typedef struct {
    Message tag;
    uint64_t age;
    int fd;
} Resident;

struct ServerStore {
    Cache *cache;
    Workspace *workspace;
    ServerStages *stages;
    uint64_t clock;
    ServerStats stats;
    Resident data[STORE_ENTRIES];
};

static int endpoint(int directory, bool listen_only) {
    struct stat st;
    if (getuid() != geteuid() || fstat(directory, &st) || !S_ISDIR(st.st_mode) ||
        st.st_uid != geteuid() || (st.st_mode & 0077)) return -1;
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    int n = snprintf(address.sun_path + 1, sizeof(address.sun_path) - 1, "qs-%u-%ju-%ju-%u",
                     (unsigned)geteuid(), (uintmax_t)st.st_dev, (uintmax_t)st.st_ino, PROTOCOL);
    if (n <= 0 || (size_t)n >= sizeof(address.sun_path) - 1) return -1;
    socklen_t length = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int on = 1;
    bool ok = !setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &on, sizeof(on));
    if (listen_only) ok = ok && !bind(fd, (struct sockaddr *)&address, length);
    else {
        struct sockaddr_un local = {.sun_family = AF_UNIX};
        ok = ok && !bind(fd, (struct sockaddr *)&local, offsetof(struct sockaddr_un, sun_path)) &&
             !connect(fd, (struct sockaddr *)&address, length);
    }
    if (!ok) {
        int reason = errno;
        close(fd);
        errno = reason;
        return -1;
    }
    return fd;
}

int server_listen(Cache *cache) {
    return endpoint(cache_directory(cache), true);
}

int server_connect(int directory) {
    return endpoint(directory, false);
}

static int receive(int fd, Message *message, struct sockaddr_un *source, socklen_t *length, int *object) {
    union {
        struct cmsghdr alignment;
        unsigned char data[CMSG_SPACE(sizeof(struct ucred)) + CMSG_SPACE(8 * sizeof(int))];
    } ancillary;
    struct iovec item = {message, sizeof(*message)};
    struct msghdr packet = {.msg_iov = &item, .msg_iovlen = 1, .msg_name = source,
                            .msg_namelen = source ? sizeof(*source) : 0,
                            .msg_control = ancillary.data, .msg_controllen = sizeof(ancillary.data)};
    ssize_t n = recvmsg(fd, &packet, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
    if (n < 0) return -1;
    bool valid = n == sizeof(*message) && !(packet.msg_flags & (MSG_CTRUNC | MSG_TRUNC));
    bool trusted = false;
    int descriptor = -1;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&packet); c; c = CMSG_NXTHDR(&packet, c)) {
        if (c->cmsg_level != SOL_SOCKET) continue;
        if (c->cmsg_type == SCM_CREDENTIALS && c->cmsg_len == CMSG_LEN(sizeof(struct ucred))) {
            struct ucred credentials;
            memcpy(&credentials, CMSG_DATA(c), sizeof(credentials));
            trusted = credentials.uid == geteuid();
        } else if (c->cmsg_type == SCM_RIGHTS && c->cmsg_len >= CMSG_LEN(sizeof(int))) {
            size_t count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            for (size_t i = 0; i < count; ++i) {
                int copy;
                memcpy(&copy, CMSG_DATA(c) + i * sizeof(int), sizeof(copy));
                if (object && descriptor < 0) descriptor = copy;
                else {
                    close(copy);
                    valid = false;
                }
            }
        }
    }
    if (source) {
        *length = packet.msg_namelen;
        if (*length <= offsetof(struct sockaddr_un, sun_path) + 1 || *length > sizeof(*source) ||
            source->sun_family != AF_UNIX || source->sun_path[0]) valid = false;
    }
    if (!valid || !trusted || message->version != PROTOCOL) {
        if (descriptor >= 0) close(descriptor);
        return 0;
    }
    if (object) *object = descriptor;
    return 1;
}

static void respond(int socket_fd, struct sockaddr_un *address, socklen_t length, Message *message, int blob) {
    struct iovec item = {message, sizeof(*message)};
    struct msghdr packet = {.msg_iov = &item, .msg_iovlen = 1, .msg_name = address, .msg_namelen = length};
    union {
        struct cmsghdr alignment;
        unsigned char data[CMSG_SPACE(sizeof(int))];
    } ancillary = {0};
    if (blob >= 0) {
        packet.msg_control = ancillary.data;
        packet.msg_controllen = sizeof(ancillary.data);
        struct cmsghdr *c = CMSG_FIRSTHDR(&packet);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &blob, sizeof(blob));
    }
    sendmsg(socket_fd, &packet, MSG_DONTWAIT | MSG_NOSIGNAL);
}

static int request(int socket_fd, const Message *message) {
    if (socket_fd < 0 ||
        send(socket_fd, message, sizeof(*message), MSG_DONTWAIT | MSG_NOSIGNAL) != sizeof(*message)) return -1;
    if (message->command == REMEMBER) return -1;
    struct pollfd client = {socket_fd, POLLIN, 0};
    if (poll(&client, 1, message->command == SNAPSHOT ? 2000 : 30) != 1 || !(client.revents & POLLIN)) return -1;
    Message answer;
    int fd = -1;
    if (receive(socket_fd, &answer, NULL, NULL, &fd) != 1 || memcmp(&answer, message, sizeof(answer))) {
        if (fd >= 0) close(fd);
        return -1;
    }
    return fd;
}

static void stamp(Message *tag, const struct stat *st) {
    tag->device = st->st_dev;
    tag->inode = st->st_ino;
    tag->seconds = st->st_mtim.tv_sec;
    tag->nanos = st->st_mtim.tv_nsec;
}

bool server_fetch(int socket_fd, Digest key, Digest signature, struct stat *st, Buffer destination) {
    if (socket_fd < 0) return false;
    Message message = {.version = PROTOCOL, .command = FETCH, .key = key,
                       .signature = signature, .size = destination.size};
    stamp(&message, st);
    int fd = request(socket_fd, &message);
    if (fd < 0) return false;
    struct stat actual;
    int seals = fcntl(fd, F_GET_SEALS);
    bool ok = seals >= 0 && (seals & SERVER_SEALS) == SERVER_SEALS && !fstat(fd, &actual) && S_ISREG(actual.st_mode) &&
              actual.st_size == (off_t)destination.size;
    for (size_t offset = 0; ok && offset < destination.size;) {
        ssize_t got = pread(fd, destination.data + offset, destination.size - offset, (off_t)offset);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) ok = false;
        else offset += (size_t)got;
    }
    close(fd);
    return ok;
}

void server_remember(int socket_fd, Digest key, Digest signature, size_t bytes) {
    if (socket_fd < 0) return;
    Message message = {.version = PROTOCOL, .command = REMEMBER, .key = key,
                       .signature = signature, .size = bytes};
    request(socket_fd, &message);
}

void server_invalidate(int directory) {
    int fd = server_connect(directory);
    if (fd < 0) return;
    Message message = {.version = PROTOCOL, .command = CLEAR};
    int reply = request(fd, &message);
    if (reply >= 0) close(reply);
    close(fd);
}

ServerStore *server_store(Cache *cache, Workspace *workspace, ServerStages *stages) {
    ServerStore *store = allocate(sizeof(ServerStore));
    store->cache = cache;
    store->workspace = workspace;
    store->stages = stages;
    return store;
}

static void drop(ServerStore *store, Resident *item) {
    if (!item->age) return;
    close(item->fd);
    item->age = 0;
    store->stats.bytes -= item->tag.size;
    --store->stats.entries;
}

void server_dispose(ServerStore *store) {
    for (unsigned i = 0; i < STORE_ENTRIES; ++i) drop(store, store->data + i);
    server_clear_stages(store->stages);
}

ServerStats server_stats(const ServerStore *store) {
    return store ? store->stats : (ServerStats){0};
}

static Resident *oldest(ServerStore *store) {
    Resident *result = NULL;
    for (unsigned i = 0; i < STORE_ENTRIES; ++i) {
        Resident *item = store->data + i;
        if (item->age && (!result || result->age > item->age)) result = item;
    }
    return result;
}

static Resident *lookup(ServerStore *store, const Message *message) {
    for (unsigned i = 0; i < STORE_ENTRIES; ++i) {
        Resident *item = store->data + i;
        if (!item->age || !same_digest(message->key, item->tag.key)) continue;
        if (message->command != FETCH || memcmp(message, &item->tag, sizeof(*message))) {
            drop(store, item);
            return NULL;
        }
        item->age = ++store->clock;
        return item;
    }
    return NULL;
}

static void load(ServerStore *store, Message message) {
    if (!message.size || message.size >= BLOB_BYTES) return;
    while (store->stats.entries == STORE_ENTRIES || store->stats.bytes + message.size > STORE_BYTES) {
        Resident *victim = oldest(store);
        if (!victim) return;
        drop(store, victim);
    }
    int fd = memfd_create("qs-stage", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) return;
    bool ok = !ftruncate(fd, (off_t)message.size);
    struct stat st;
    if (ok) {
        void *ptr = mmap(NULL, message.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (ptr == MAP_FAILED) ok = false;
        else {
            Buffer buffer = {.data = ptr, .size = message.size};
            ok = cache_read_verified(store->cache, message.key, message.signature, buffer, &st);
            if (munmap(ptr, message.size)) ok = false;
        }
    }
    if (!ok || fcntl(fd, F_ADD_SEALS, SERVER_SEALS)) {
        close(fd);
        return;
    }
    message.command = FETCH;
    stamp(&message, &st);
    for (unsigned i = 0; i < STORE_ENTRIES; ++i) {
        Resident *item = store->data + i;
        if (item->age) continue;
        *item = (Resident){message, ++store->clock, fd};
        store->stats.bytes += message.size;
        ++store->stats.entries;
        return;
    }
    close(fd);
}

static Buffer workspace_key(const Workspace *workspace, char *key) {
    int length = snprintf(key, WORKSPACE_KEY_BYTES, "qs-workspace-%d:%ju-%ju:%s", PROTOCOL,
                          (uintmax_t)workspace->device, (uintmax_t)workspace->inode, workspace->root);
    if (length < 0 || length >= WORKSPACE_KEY_BYTES) return (Buffer){0};
    return (Buffer){.data = (unsigned char *)key, .size = (size_t)length};
}

static int workspace_copy(ServerStore *store, const Message *message) {
    const Workspace *workspace = store->workspace;
    char key[WORKSPACE_KEY_BYTES];
    Buffer root = workspace_key(workspace, key);
    if (!root.size || !cache_verified(store->cache, message->key, message->signature, root)) return -1;
    size_t size = sizeof(Digest) + workspace->bytes;
    for (unsigned i = 0; i < workspace->count; ++i) size += strlen(workspace->documents[i].path) + 2;
    if (size > SNAPSHOT_MAX) return -1;
    int fd = memfd_create("qs-workspace", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)size)) {
        close(fd);
        return -1;
    }
    unsigned char *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        close(fd);
        return -1;
    }
    unsigned char *cursor = data + sizeof(Digest);
    for (unsigned i = 0; i < workspace->count; ++i) {
        const Document *doc = workspace->documents + i;
        size_t n = strlen(doc->path) + 1;
        memcpy(cursor, doc->path, n);
        cursor += n;
        memcpy(cursor, doc->text, doc->length + 1);
        cursor += doc->length + 1;
    }
    Buffer body = {.data = data + sizeof(Digest), .size = size - sizeof(Digest)};
    Digest signature = cache_authenticate(store->cache, message->signature, body);
    memcpy(data, &signature, sizeof(signature));
    if (munmap(data, size) || fcntl(fd, F_ADD_SEALS, SERVER_SEALS)) {
        close(fd);
        return -1;
    }
    return fd;
}

static bool decode_workspace(Workspace *workspace, Cache *cache, Digest key, unsigned char *data, size_t size) {
    Digest signature;
    memcpy(&signature, data, sizeof(signature));
    Buffer body = {.data = data + sizeof(signature), .size = size - sizeof(signature)};
    if (!cache_verified(cache, key, signature, body)) return false;
    const char *cursor = (const char *)body.data, *end = cursor + body.size;
    while (cursor < end) {
        const char *path = cursor;
        const char *separator = memchr(path, 0, (size_t)(end - path));
        if (!separator || separator - path >= PATH_MAX) return false;
        const char *text = separator + 1;
        separator = memchr(text, 0, (size_t)(end - text));
        if (!separator || separator - text > MAX_SOURCE) return false;
        char canonical[PATH_MAX];
        if (!workspace_path(workspace, path, canonical) || strcmp(canonical, path) ||
            workspace_find(workspace, path) || !workspace_update(workspace, path, text, NULL)) return false;
        cursor = separator + 1;
    }
    return true;
}

void server_read_workspace(Workspace *workspace) {
    Program *program = allocate(sizeof(Program));
    cache_open(program, workspace->root, "server");
    if (!program->cache) return;
    int socket_fd = cache_peer(program->cache);
    char key[WORKSPACE_KEY_BYTES];
    Buffer root = workspace_key(workspace, key);
    Message message = {.version = PROTOCOL, .command = SNAPSHOT};
    if (socket_fd < 0 || !root.size || getrandom(&message.key, sizeof(message.key), 0) != sizeof(message.key)) {
        cache_close(program);
        return;
    }
    message.signature = cache_authenticate(program->cache, message.key, root);
    int fd = request(socket_fd, &message);
    bool valid = fd < 0;
    if (fd >= 0) {
        struct stat st;
        int seals = fcntl(fd, F_GET_SEALS);
        if (seals >= 0 && (seals & SERVER_SEALS) == SERVER_SEALS && !fstat(fd, &st) && S_ISREG(st.st_mode) &&
            st.st_size >= (off_t)sizeof(Digest) && st.st_size <= SNAPSHOT_MAX) {
            size_t size = (size_t)st.st_size;
            unsigned char *data = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
            if (data != MAP_FAILED) {
                valid = decode_workspace(workspace, program->cache, message.signature, data, size);
                munmap(data, size);
            }
        }
        close(fd);
    }
    cache_close(program);
    if (!valid) fatal("could not authenticate the editor workspace snapshot");
}

void server_drain(ServerStore *store, int socket_fd) {
    if (!store || socket_fd < 0) return;
    for (unsigned i = 0; i < 16; ++i) {
        Message message;
        struct sockaddr_un source;
        socklen_t length;
        int status = receive(socket_fd, &message, &source, &length, NULL);
        if (status < 0) return;
        if (!status) continue;
        if (message.command == CLEAR) {
            server_dispose(store);
            respond(socket_fd, &source, length, &message, -1);
        } else if (message.command == SNAPSHOT) {
            int copy = workspace_copy(store, &message);
            respond(socket_fd, &source, length, &message, copy);
            if (copy >= 0) close(copy);
        } else if (message.command == FETCH || message.command == REMEMBER) {
            Resident *item = lookup(store, &message);
            if (message.command == FETCH) {
                if (item) ++store->stats.hits;
                else ++store->stats.misses;
                respond(socket_fd, &source, length, &message, item ? item->fd : -1);
            }
            if (!item) load(store, message);
        }
    }
}
