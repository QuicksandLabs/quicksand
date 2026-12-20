#define _GNU_SOURCE
#include "explicit_data.h"
#include "doc.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/random.h>
#include <unistd.h>

typedef struct {
    ExplicitFile *file;
    int parent;
    const char *name;
    char pending[64];
    struct stat staged;
    bool installed, prepared;
} Replacement;

static const char *basename_of(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static bool unique_name(char name[64]) {
    uint64_t bytes[2];
    if (getrandom(bytes, sizeof(bytes), 0) != sizeof(bytes)) return false;
    snprintf(name, 64, ".qs-explicit-%016llx%016llx", (unsigned long long)bytes[0], (unsigned long long)bytes[1]);
    return true;
}

static bool file_is(int parent, const char *name, const struct stat *pin, const char *expected, bool moved) {
    int fd = openat(parent, name, O_CLOEXEC | O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat st;
    bool valid = !fstat(fd, &st) && explicit_same(pin, &st, moved);
    char buffer[16384];
    size_t length = (size_t)pin->st_size;
    for (size_t pos = 0; valid && pos < length;) {
        size_t left = length - pos;
        ssize_t n = read(fd, buffer, left < sizeof(buffer) ? left : sizeof(buffer));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0 || memcmp(expected + pos, buffer, (size_t)n)) {
            valid = false;
            break;
        }
        pos += (size_t)n;
    }
    valid = valid && !fstat(fd, &st) && explicit_same(pin, &st, moved);
    return close(fd) == 0 && valid;
}

static bool unchanged(ExplicitProject *project, ExplicitFile *file) {
    struct stat root;
    Workspace *workspace = file->dependency ? &project->dependencies : &project->workspace;
    if (lstat(workspace->root, &root) || root.st_ino != workspace->inode || root.st_dev != workspace->device)
        return false;
    int parent = explicit_parent(workspace->root_fd, file->name, false);
    if (parent < 0) return false;
    bool valid = file_is(parent, basename_of(file->name), &file->pin, file->original, false);
    close(parent);
    return valid;
}

static bool same_file(int parent, const char *name, const struct stat *pin) {
    struct stat st;
    return !fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW) && st.st_dev == pin->st_dev && st.st_ino == pin->st_ino;
}

static bool save(int parent, const char *leaf, ExplicitFile *file, struct stat *staged, bool keep_group) {
    int fd = openat(parent, leaf, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    struct stat pin = {0};
    bool ok = !fstat(fd, &pin);
    for (size_t p = 0; ok && p < file->length;) {
        ssize_t n = write(fd, file->source + p, file->length - p);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            ok = false;
            break;
        }
        p += (size_t)n;
    }
    if (ok && keep_group && pin.st_gid != file->pin.st_gid && fchown(fd, (uid_t)-1, file->pin.st_gid)) ok = false;
    if (ok && (fchmod(fd, file->pin.st_mode & 0777) || fsync(fd) || fstat(fd, staged))) ok = false;
    if (close(fd)) ok = false;
    if (!ok && (!same_file(parent, leaf, &pin) || unlinkat(parent, leaf, 0)))
        fprintf(stderr, "cannot remove incomplete file '%s'\n", leaf);
    return ok;
}

static bool installed(Replacement *change) {
    return file_is(change->parent, change->name, &change->staged, change->file->source, true);
}

static void finish(Replacement *plan, size_t count, bool commit) {
    while (count) {
        Replacement *change = plan + --count;
        if (change->parent < 0) continue;
        ExplicitFile *file = change->file;
        if (change->installed && !commit) {
            if (!installed(change) || !same_file(change->parent, change->pending, &file->pin) ||
                renameat2(change->parent, change->pending, change->parent, change->name, RENAME_EXCHANGE)) {
                fprintf(stderr, "cannot restore '%s', retained backup '%s'\n", file->name, change->pending);
                close(change->parent);
                continue;
            }
            change->installed = false;
        }
        if (change->prepared) {
            const struct stat *pin = change->installed ? &file->pin : &change->staged;
            const char *contents = change->installed ? file->original : file->source;
            if (!file_is(change->parent, change->pending, pin, contents, true) ||
                unlinkat(change->parent, change->pending, 0))
                fprintf(stderr, "cannot safely remove '%s' beside '%s'\n", change->pending, file->name);
        }
        if (fsync(change->parent)) fprintf(stderr, "cannot flush directory for '%s'\n", file->name);
        close(change->parent);
    }
}

static void adopt(ExplicitProject *project) {
    Replacement *plan = allocate(project->sources * sizeof(Replacement));
    size_t count = 0;
    for (size_t i = 0; i < project->count; ++i) {
        ExplicitFile *file = project->files + i;
        if (!file->selected || ((size_t)file->pin.st_size == file->length &&
                               !memcmp(file->original, file->source, file->length))) continue;
        if (file->pin.st_nlink != 1 || file->pin.st_uid != geteuid() ||
            !(file->pin.st_mode & S_IWUSR) || (file->pin.st_mode & 07000))
            fatal("cannot safely replace '%s', expected a writable, owned source with one link", file->name);
        plan[count++] = (Replacement){.file = file, .parent = -1, .name = basename_of(file->name)};
    }
    for (size_t i = 0; i < count; ++i) {
        Replacement *change = plan + i;
        change->parent = explicit_parent(project->workspace.root_fd, change->file->name, false);
        if (change->parent < 0 || !unique_name(change->pending) ||
            !save(change->parent, change->pending, change->file, &change->staged, true)) {
            finish(plan, count, false);
            fatal("cannot stage explicit source for '%s'", change->file->name);
        }
        change->prepared = true;
    }
    for (size_t i = 0; i < project->count; ++i) {
        if (!unchanged(project, project->files + i)) {
            finish(plan, count, false);
            fatal("source changed during explicit analysis: %s", project->files[i].name);
        }
    }
    for (size_t i = 0; i < count; ++i) {
        Replacement *change = plan + i;
        ExplicitFile *file = change->file;
        int reason = 0;
        if (unchanged(project, file) && file_is(change->parent, change->pending, &change->staged, file->source, false)) {
            if (renameat2(change->parent, change->pending, change->parent, change->name, RENAME_EXCHANGE)) reason = errno;
            else change->installed = true;
        }
        if (!change->installed || !installed(change) ||
            !file_is(change->parent, change->pending, &file->pin, file->original, true) || fsync(change->parent)) {
            finish(plan, count, false);
            if (reason) fatal("cannot atomically exchange '%s': %s", file->name, strerror(reason));
            fatal("cannot adopt checked changes, concurrent change or write failure at '%s'", file->name);
        }
    }
    finish(plan, count, true);
}

static void discard_export(int stage, ExplicitFile *files, struct stat *staged, size_t attempted) {
    while (attempted) {
        size_t index = --attempted;
        ExplicitFile *file = files + index;
        int dir = explicit_parent(stage, file->name, false);
        if (dir >= 0) {
            const char *leaf = basename_of(file->name);
            if (file_is(dir, leaf, staged + index, file->source, false)) unlinkat(dir, leaf, 0);
            close(dir);
        }
        char path[PATH_MAX];
        memcpy(path, file->name, strlen(file->name) + 1);
        for (char *slash = strrchr(path, '/'); slash; slash = strrchr(path, '/')) {
            *slash = 0;
            int parent = explicit_parent(stage, path, false);
            if (parent < 0) continue;
            unlinkat(parent, basename_of(path), AT_REMOVEDIR);
            close(parent);
        }
    }
}

static void export_tree(const char *target, ExplicitFile *files, size_t count, ExplicitProject *project) {
    const char *leaf = basename_of(target);
    if (!*leaf || !strcmp(leaf, ".") || !strcmp(leaf, "..") || strlen(leaf) > NAME_MAX)
        fatal("expected a fresh output directory");
    const char *base = leaf == target ? "." : leaf == target + 1 ? "/" : slice(target, (size_t)(leaf - target - 1));
    char resolved[PATH_MAX], pending[64];
    if (!realpath(base, resolved)) fatal("cannot resolve output parent");
    if (project) {
        const char *root = project->workspace.root;
        size_t prefix = strlen(root);
        if (!strncmp(resolved, root, prefix) && (!resolved[prefix] || resolved[prefix] == '/'))
            fatal("output cannot be inside the source tree");
    }
    int parent = open(resolved, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (parent < 0) fatal("cannot open output parent");
    struct stat exists;
    if (!fstatat(parent, leaf, &exists, AT_SYMLINK_NOFOLLOW) || errno != ENOENT)
        fatal("output must be a fresh directory");
    struct stat *staged = allocate(count * sizeof(struct stat));
    if (!unique_name(pending) || mkdirat(parent, pending, 0700)) fatal("cannot stage output tree");
    int stage = openat(parent, pending, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    struct stat directory = {0};
    size_t attempted = 0;
    bool ok = stage >= 0 && !fstat(stage, &directory);
    for (size_t i = 0; ok && i < count; ++i) {
        ExplicitFile *file = files + i;
        ++attempted;
        int dir = explicit_parent(stage, file->name, true);
        ok = dir >= 0 && save(dir, basename_of(file->name), file, staged + i, false) && !fsync(dir);
        if (dir >= 0) close(dir);
    }
    for (size_t i = 0; project && ok && i < count; ++i)
        ok = unchanged(project, files + i);
    if (!ok || (project && !explicit_membership(project)) || fsync(stage) || !same_file(parent, pending, &directory) ||
        renameat2(parent, pending, parent, leaf, RENAME_NOREPLACE)) {
        if (stage >= 0) discard_export(stage, files, staged, attempted);
        if (!same_file(parent, pending, &directory) || unlinkat(parent, pending, AT_REMOVEDIR))
            fprintf(stderr, "cannot remove incomplete tree '%s/%s'\n", base, pending);
        fatal("could not export checked tree to '%s'", target);
    }
    if (fsync(parent)) fprintf(stderr, "cannot flush output parent '%s'\n", base);
    close(stage);
    close(parent);
}

void publish_html(const char *output, Buffer *pages, size_t count) {
    ExplicitFile *files = allocate(count * sizeof(ExplicitFile));
    for (size_t i = 0; i < count; ++i) {
        files[i].name = html_name(i);
        files[i].source = (char *)pages[i].data;
        files[i].length = pages[i].size;
        files[i].pin.st_mode = 0600;
    }
    export_tree(output, files, count, NULL);
}

void explicit_publish(ExplicitProject *project) {
    if (!explicit_membership(project)) fatal("project directory changed during explicit analysis");
    for (size_t i = 0; i < project->count; ++i)
        if (!unchanged(project, project->files + i))
            fatal("project file changed during explicit analysis: %s", project->files[i].name);
    switch (project->options.output) {
    case EXPLICIT_WRITE: adopt(project); break;
    case EXPLICIT_EXPORT: export_tree(project->options.out, project->files, project->count, project); break;
    case EXPLICIT_DIFF:
    case EXPLICIT_PRINT:
        for (size_t i = 0; i < project->count; ++i) {
            ExplicitFile *file = project->files + i;
            if (!file->selected) continue;
            if (project->options.output == EXPLICIT_DIFF) explicit_diff(file);
            else if (fwrite(file->source, 1, file->length, stdout) != file->length) fatal("cannot write explicit source");
        }
        if (fflush(stdout) || ferror(stdout)) fatal("cannot write explicit source");
        break;
    }
}
