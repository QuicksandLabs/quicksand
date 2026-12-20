#define _GNU_SOURCE
#include "work.h"
#include "server_workspace.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

bool work_inside(const char *root, const char *path) {
    size_t n = strlen(root);
    return n && !strncmp(root, path, n) && ((n == 1 && *root == '/') || !path[n] || path[n] == '/');
}

bool work_skip(const char *component, size_t length) {
    static const char *const skip[] = {
        "build", "target", "dist", "node_modules", "__pycache__", "vendor", "vendored", "third_party",
        "dependencies", "deps", "generated", "out", "cache"
    };
    if (!length || *component == '.') return true;
    for (size_t i = 0; i < sizeof(skip) / sizeof(*skip); ++i)
        if (length == strlen(skip[i]) && !memcmp(component, skip[i], length)) return true;
    return false;
}

char *work_join(const char *root, const char *name) {
    return format("%s%s%s", root, !strcmp(root, "/") ? "" : "/", name);
}

char *work_parent(const char *path) {
    const char *slash = strrchr(path, '/');
    if (!slash) fatal("expected an absolute path");
    return slash == path ? "/" : slice(path, (size_t)(slash - path));
}

static int marker(const char *path, bool repository) {
    const Workspace *workspace = source_workspace();
    if (workspace && !repository) {
        const Document *doc = workspace_find(workspace, path);
        if (doc) return !doc->deleted;
    }
    struct stat st;
    if (lstat(path, &st)) return errno == ENOENT ? 0 : -1;
    return repository || S_ISREG(st.st_mode);
}

static bool repository_root(const char *dir) {
    char *name = work_join(dir, ".git");
    struct stat st;
    if (lstat(name, &st)) {
        if (errno == ENOENT) return false;
        fatal("cannot determine repository boundary at '%s'", dir);
    }
    if (S_ISDIR(st.st_mode)) {
        int head = marker(work_join(name, "HEAD"), true);
        if (head < 0) fatal("cannot determine repository boundary at '%s'", dir);
        return head;
    }
    if (!S_ISREG(st.st_mode)) return false;
    int fd = open(name, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) fatal("cannot read repository marker at '%s'", dir);
    char prefix[8];
    ssize_t count;
    do count = read(fd, prefix, sizeof(prefix)); while (count < 0 && errno == EINTR);
    close(fd);
    if (count < 0) fatal("cannot read repository marker at '%s'", dir);
    return count == 8 && !memcmp(prefix, "gitdir: ", 8);
}

const char *work_default(const char *entry) {
    const Workspace *workspace = source_workspace();
    if (workspace) return workspace->root;
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof(cwd))) fatal("cannot resolve invocation directory");
    const char *start = slice(cwd, strlen(cwd));
    for (const char *dir = start;; dir = work_parent(dir)) {
        bool mark = repository_root(dir);
        if (mark || !dir[1]) {
            const char *root = mark ? dir : start;
            if (!entry || !strcmp(entry, root)) return root;
            if (!work_inside(root, entry)) return work_parent(entry);
            for (const char *parent = work_parent(entry); strcmp(parent, root); parent = work_parent(parent)) {
                int nested = marker(work_join(parent, ".git"), true);
                if (nested < 0) fatal("cannot determine repository boundary at '%s'", parent);
                if (nested) return parent;
            }
            return root;
        }
    }
}

typedef struct {
    WorkVisitor visit;
    void *context;
    unsigned entries;
} DirectoryScan;

static bool compiler_data(const char *parent, const char *leaf) {
    if (strcmp(leaf, "quicksand")) return false;
    const char *locations[] = {getenv("XDG_CACHE_HOME"), getenv("XDG_STATE_HOME")};
    for (unsigned i = 0; i < 2; ++i) {
        char actual[PATH_MAX];
        const char *root = locations[i];
        if (root && *root == '/' && realpath(root, actual) && !strcmp(parent, actual)) return true;
    }
    return false;
}

static int descend(DirectoryScan *scan, int fd, const char *path, unsigned depth) {
    DIR *dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        return -1;
    }
    int result = 0;
    if (watching()) {
        watch_source(work_join(path, "page.q"));
        watch_source(work_join(path, "route.q"));
    }
    while (!result) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            if (errno) result = -1;
            break;
        }
        const char *leaf = entry->d_name;
        if (*leaf == '.') continue;
        size_t length = strlen(leaf);
        if (++scan->entries > WORK_ENTRIES || strlen(path) + length + 2 > PATH_MAX) {
            result = -1;
            break;
        }
        struct stat st;
        if (fstatat(fd, leaf, &st, AT_SYMLINK_NOFOLLOW)) {
            result = -1;
            break;
        }
        if (S_ISDIR(st.st_mode)) {
            if (work_skip(leaf, length) || compiler_data(path, leaf)) continue;
            int next = openat(fd, leaf, O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY);
            if (next < 0) {
                result = -1;
                break;
            }
            if (!fstatat(next, ".git", &st, AT_SYMLINK_NOFOLLOW)) {
                close(next);
                continue;
            }
            if (errno != ENOENT || depth == WORK_DEPTH) {
                close(next);
                result = -1;
                break;
            }
            result = descend(scan, next, work_join(path, leaf), depth + 1);
        } else if (S_ISREG(st.st_mode) || S_ISLNK(st.st_mode)) {
            if (scan->visit(scan->context, work_join(path, leaf), leaf, S_ISLNK(st.st_mode))) result = 1;
        }
    }
    if (closedir(dir)) return -1;
    return result;
}

int work_scan(const char *directory, WorkVisitor visit, void *context) {
    int fd = open(directory, O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY);
    if (fd < 0) return -1;
    DirectoryScan scan = {.visit = visit, .context = context};
    return descend(&scan, fd, directory, 0);
}

static bool dune_file(void *context, const char *path, const char *leaf, bool symlink) {
    const Workspace *workspace = context;
    if (symlink || (strcmp(leaf, "page.q") && strcmp(leaf, "route.q"))) return false;
    const Document *doc = workspace ? workspace_find(workspace, path) : NULL;
    return !doc || !doc->deleted;
}

static int dune(const char *app, const Workspace *workspace) {
    struct stat st;
    if (workspace) {
        for (unsigned i = 0; i < workspace->count; ++i) {
            const Document *doc = workspace->documents + i;
            if (!doc->deleted && work_inside(app, doc->path) &&
                dune_file(NULL, doc->path, strrchr(doc->path, '/') + 1, false)) return 1;
        }
    }
    if (lstat(app, &st)) return errno == ENOENT ? 0 : -1;
    if (!S_ISDIR(st.st_mode)) return 0;
    int nested = marker(work_join(app, ".git"), true);
    if (nested) return nested < 0 ? -1 : 0;
    return work_scan(app, dune_file, (void *)workspace);
}

unsigned work_markers(const char *directory) {
    const Workspace *workspace = source_workspace();
    if (workspace && workspace->markers) return workspace->markers(directory);
    const char *main = work_join(directory, "main.q");
    const char *lib = work_join(directory, "lib.q");
    const char *repo = work_join(directory, ".git");
    const char *app = work_join(directory, "app");
    if (watching()) {
        watch_source(main);
        watch_source(lib);
        watch_source(repo);
        watch_source(app);
    }
    int program = marker(main, false);
    int library = marker(lib, false);
    int nested = marker(repo, true);
    int page = dune(app, workspace);
    if (program < 0 || library < 0 || nested < 0 || page < 0) return MEMBER_ERROR;
    return (program ? MEMBER_APP : 0) | (library ? MEMBER_LIBRARY : 0) |
           (page ? MEMBER_DUNE : 0) | (nested ? MEMBER_NESTED : 0);
}
