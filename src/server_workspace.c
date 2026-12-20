#define _GNU_SOURCE
#include "server_workspace.h"
#include "notebook.h"
#include "query_data.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/openat2.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

static Workspace *active;

const Workspace *source_workspace(void) {
    return active;
}

void workspace_enter(Workspace *workspace) {
    active = workspace;
}

bool snapshot_active(void) {
    return active && (active->count || active->readonly);
}

static void clear(Document *doc) {
    free(doc->path);
    free(doc->text);
    *doc = (Document){0};
}

void workspace_free(Workspace *workspace) {
    if (active == workspace) active = NULL;
    if (workspace->root[0]) close(workspace->root_fd);
    workspace->root[0] = 0;
    for (unsigned i = 0; i < workspace->count; ++i) clear(workspace->documents + i);
    workspace->count = 0;
    workspace->bytes = 0;
}

static bool inside(const Workspace *workspace, const char *path) {
    size_t n = strlen(workspace->root);
    return n && !strncmp(workspace->root, path, n) && (!path[n] || path[n] == '/' || n == 1);
}

static int open_components(int dir, const char *relative, bool directory) {
    if (dir < 0) return -1;
    if (directory && !*relative) return dir;
    if (*relative == '/') ++relative;
    char copy[PATH_MAX];
    size_t n = strlen(relative);
    if (n >= sizeof(copy)) {
        close(dir);
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(copy, relative, n + 1);
    for (char *component = copy;;) {
        char *slash = strchr(component, '/');
        if (slash) *slash = 0;
        if (!*component || !strcmp(component, ".") || !strcmp(component, "..")) {
            close(dir);
            errno = EPERM;
            return -1;
        }
        int flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW;
        if (slash || directory) flags |= O_DIRECTORY;
        int fd = openat(dir, component, flags);
        int reason = errno;
        close(dir);
        if (fd < 0) {
            errno = reason;
            return -1;
        }
        if (!slash) return fd;
        dir = fd;
        component = slash + 1;
    }
}

static int open_below(const Workspace *workspace, const char *path, bool directory) {
    int dir = fcntl(workspace->root_fd, F_DUPFD_CLOEXEC, 3);
    return open_components(dir, path + strlen(workspace->root), directory);
}

bool workspace_root(Workspace *workspace, const char *path) {
    char canonical[PATH_MAX];
    struct stat st;
    if (!path || !*path || !realpath(path, canonical) || stat(canonical, &st) || !S_ISDIR(st.st_mode))
        return false;
    if (workspace->count || (workspace->root[0] && !inside(workspace, canonical))) return false;
    int fd = workspace->root[0] ? open_below(workspace, canonical, true) :
                                  open(canonical, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat pinned;
    if (fstat(fd, &pinned) || pinned.st_ino != st.st_ino || pinned.st_dev != st.st_dev) {
        close(fd);
        return false;
    }
    if (workspace->root[0]) close(workspace->root_fd);
    workspace->root_fd = fd;
    workspace->device = pinned.st_dev;
    workspace->inode = pinned.st_ino;
    memcpy(workspace->root, canonical, strlen(canonical) + 1);
    return true;
}

static bool valid_source(const Workspace *workspace, const char *path) {
    size_t n = strlen(path);
    return ((n > 2 && !strcmp(path + n - 2, ".q")) || notebook_path(path)) && inside(workspace, path);
}

static bool snapshot_path(const Workspace *workspace, const char *path, char *result) {
    if (!inside(workspace, path)) return false;
    size_t root = strlen(workspace->root), length = root;
    memcpy(result, workspace->root, root + 1);
    for (const char *s = path + root; *s;) {
        if (*s == '/') {
            ++s;
            continue;
        }
        size_t count = strcspn(s, "/");
        if (count == 2 && !memcmp(s, "..", 2)) {
            if (length == root) return false;
            while (length > root && result[length - 1] != '/') --length;
            if (length > root) --length;
            result[length] = 0;
        } else if (count != 1 || *s != '.') {
            if (length + count + 1 >= PATH_MAX || count > NAME_MAX) return false;
            if (length > 1) result[length++] = '/';
            memcpy(result + length, s, count);
            length += count;
            result[length] = 0;
        }
        s += count;
    }
    return valid_source(workspace, result);
}

bool workspace_path(const Workspace *workspace, const char *input, char *result) {
    if (!input || !*input) return false;
    char requested[PATH_MAX];
    int n = *input == '/' ? snprintf(requested, sizeof(requested), "%s", input) :
                           snprintf(requested, sizeof(requested), "%s/%s", workspace->root, input);
    if (n < 0 || (size_t)n >= sizeof(requested)) return false;
    if (workspace->read_snapshot) return snapshot_path(workspace, requested, result);
    struct stat st;
    if (stat(workspace->root, &st) || st.st_dev != workspace->device || st.st_ino != workspace->inode) return false;
    if (realpath(requested, result))
        return valid_source(workspace, result) && !stat(result, &st) && S_ISREG(st.st_mode);
    if (errno != ENOENT || !lstat(requested, &st) || errno != ENOENT) return false;
    char *base = strrchr(requested, '/');
    if (!base || !base[1]) return false;
    *base++ = 0;
    char parent[PATH_MAX];
    if (!realpath(*requested ? requested : "/", parent) || stat(parent, &st) || !S_ISDIR(st.st_mode))
        return false;
    n = snprintf(result, PATH_MAX, "%s%s%s", parent, !strcmp(parent, "/") ? "" : "/", base);
    return n > 0 && n < PATH_MAX && valid_source(workspace, result);
}

static int digit(unsigned c) {
    if (c >= '0' && c <= '9') return (int)c - '0';
    if (c >= 'a' && c <= 'f') return (int)c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return (int)c - 'A' + 10;
    return -1;
}

bool uri_path(const char *uri, char *result) {
    if (!uri || strncmp(uri, "file://", 7)) return false;
    const char *p = uri + 7;
    if (!strncmp(p, "localhost/", 10)) p += 9;
    if (*p != '/') return false;
    size_t length = 0;
    while (*p) {
        if (length == PATH_MAX - 1 || *p == '?' || *p == '#') return false;
        unsigned char c = (unsigned char)*p++;
        if (c == '%') {
            if (!p[0] || !p[1]) return false;
            int hi = digit((unsigned char)p[0]), lo = digit((unsigned char)p[1]);
            if (hi < 0 || lo < 0) return false;
            c = (unsigned char)(hi * 16 + lo);
            p += 2;
        }
        if (!c) return false;
        result[length++] = (char)c;
    }
    for (size_t i = 0; i < length;) {
        size_t n = scalar_width((const unsigned char *)result + i, length - i);
        if (!n) return false;
        i += n;
    }
    result[length] = 0;
    return true;
}

const char *file_uri(const char *path) {
    static const char hex[] = "0123456789ABCDEF";
    Buffer out = {0};
    q_write(&out, "file://");
    for (const unsigned char *p = (const unsigned char *)path; *p; ++p) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
            (*p >= '0' && *p <= '9') || strchr("/-._~", *p)) append(&out, p, 1);
        else {
            char encoded[] = {'%', hex[*p >> 4], hex[*p & 15]};
            append(&out, encoded, sizeof(encoded));
        }
    }
    return q_finish(&out);
}

const Document *workspace_find(const Workspace *workspace, const char *path) {
    for (unsigned i = 0; i < workspace->count; ++i)
        if (!strcmp(workspace->documents[i].path, path)) return workspace->documents + i;
    return NULL;
}

bool workspace_update(Workspace *workspace, const char *path, const char *text, const Json *version) {
    if (!valid_source(workspace, path) || !text || (version && version->type != JSON_INT)) return false;
    unsigned slot = 0;
    while (slot < workspace->count && strcmp(workspace->documents[slot].path, path)) ++slot;
    if (slot == MAX_FILES) return false;
    Document *doc = workspace->documents + slot;
    if (version && doc->versioned && version->number <= doc->version) return false;
    size_t length = strlen(text);
    if (length > MAX_SOURCE || workspace->bytes - doc->length + length > WORKSPACE_BYTES) return false;
    char *copy = strdup(text);
    if (!copy) return false;
    if (slot == workspace->count) {
        doc->path = strdup(path);
        if (!doc->path) {
            free(copy);
            return false;
        }
        ++workspace->count;
    }
    workspace->bytes = workspace->bytes - doc->length + length;
    free(doc->text);
    doc->text = copy;
    doc->length = length;
    doc->deleted = false;
    if (version) {
        doc->versioned = true;
        doc->version = version->number;
    }
    return true;
}

void workspace_close(Workspace *workspace, const char *path) {
    for (unsigned i = 0; i < workspace->count; ++i) {
        Document *doc = workspace->documents + i;
        if (strcmp(doc->path, path)) continue;
        workspace->bytes -= doc->length;
        clear(doc);
        *doc = workspace->documents[--workspace->count];
        workspace->documents[workspace->count] = (Document){0};
        return;
    }
}

bool text_offset(const char *text, size_t length, unsigned line, unsigned character, size_t *offset) {
    size_t start = 0;
    while (line--) {
        const char *next = memchr(text + start, '\n', length - start);
        if (!next) return false;
        start = (size_t)(next - text) + 1;
    }
    while (character) {
        if (start == length || text[start] == '\r' || text[start] == '\n') return false;
        size_t width = scalar_width((const unsigned char *)text + start, length - start);
        if (!width || (width == 4 && character < 2)) return false;
        character -= 1 + (width == 4);
        start += width;
    }
    *offset = start;
    return true;
}

char *source_path(const char *path, Token *site) {
    watch_source(path);
    if (!active) {
        char *resolved = realpath(path, NULL);
        if (resolved && watching() && strcmp(path, resolved)) watch_source(resolved);
        return resolved;
    }
    char result[PATH_MAX];
    if (!workspace_path(active, path, result)) error(site, "invalid source path or source outside the workspace");
    return strdup(result);
}

bool source_overlay(const char *path, Source *out) {
    if (!active) return false;
    if (active->read_snapshot) {
        *out = active->read_snapshot(path);
        return true;
    }
    const Document *doc = workspace_find(active, path);
    if (!doc) return false;
    if (doc->deleted) fatal("source removed by proposed patch: %s", path);
    *out = (Source){slice(path, strlen(path)), doc->text, doc->length, NULL};
    return true;
}

int source_open(const char *path) {
    if (!active) {
        if (*path != '/') {
            errno = EINVAL;
            return -1;
        }
        struct open_how how = {.flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK, .resolve = RESOLVE_NO_SYMLINKS};
        int fd = (int)syscall(SYS_openat2, AT_FDCWD, path, &how, sizeof(how));
        if (fd >= 0 || (errno != ENOSYS && errno != EPERM)) return fd;
        return open_components(open("/", O_PATH | O_DIRECTORY | O_CLOEXEC), path, false);
    }
    if (active->read_snapshot || !valid_source(active, path)) {
        errno = EPERM;
        return -1;
    }
    return open_below(active, path, false);
}
