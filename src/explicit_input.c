#define _GNU_SOURCE
#include "explicit_data.h"
#include "work.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

static bool ends(const char *name, const char *suffix) {
    size_t a = strlen(name), b = strlen(suffix);
    return a >= b && !memcmp(name + a - b, suffix, b);
}

static bool ignored(const char *name) {
    static const char *const skip[] = {"build", "target", "dist", "node_modules", "__pycache__", "vendor",
                                       "dependencies", "deps", "generated", "out"};
    if (*name == '.') return true;
    for (size_t i = 0; i < sizeof(skip) / sizeof(*skip); ++i) if (!strcmp(name, skip[i])) return true;
    return false;
}

static bool export_asset(const char *name) {
    static const char *const extensions[] = {".md", ".rst", ".qproj", ".toml", ".qmod", ".qwork", ".qlock"};
    static const char *const roots[] = {"assets/", "docs/", "resources/", "static/"};
    if (!strcmp(name, "LICENSE") || !strcmp(name, "README") || !strcmp(name, "qs.lock")) return true;
    for (size_t i = 0; i < sizeof(extensions) / sizeof(*extensions); ++i)
        if (ends(name, extensions[i])) return true;
    for (size_t i = 0; i < sizeof(roots) / sizeof(*roots); ++i)
        if (!strncmp(name, roots[i], strlen(roots[i]))) {
            return !(ends(name, ".o") || ends(name, ".a") || ends(name, ".so") || ends(name, ".pyc"));
        }
    return false;
}

int explicit_parent(int root, const char *name, bool create) {
    int parent = fcntl(root, F_DUPFD_CLOEXEC, 3);
    while (parent >= 0) {
        size_t n = strcspn(name, "/");
        if (!n || n > NAME_MAX || (n == 1 && *name == '.') || (n == 2 && !memcmp(name, "..", 2))) {
            close(parent);
            errno = EINVAL;
            return -1;
        }
        if (!name[n]) return parent;
        char part[NAME_MAX + 1];
        memcpy(part, name, n);
        part[n] = 0;
        if (create && mkdirat(parent, part, 0755) && errno != EEXIST) {
            close(parent);
            return -1;
        }
        int child = openat(parent, part, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        close(parent);
        parent = child;
        name += n + 1;
    }
    return -1;
}

bool explicit_same(const struct stat *pin, const struct stat *st, bool moved) {
    return pin->st_dev == st->st_dev && pin->st_ino == st->st_ino && pin->st_mode == st->st_mode &&
           pin->st_nlink == st->st_nlink && pin->st_uid == st->st_uid && pin->st_gid == st->st_gid &&
           pin->st_size == st->st_size && pin->st_mtim.tv_sec == st->st_mtim.tv_sec &&
           pin->st_mtim.tv_nsec == st->st_mtim.tv_nsec &&
           (moved || (pin->st_ctim.tv_sec == st->st_ctim.tv_sec && pin->st_ctim.tv_nsec == st->st_ctim.tv_nsec));
}

static ExplicitFile *read_input(ExplicitProject *project, const char *name, bool selected, bool asset) {
    if (project->count == 4096 || (!asset && ++project->sources > MAX_FILES)) fatal("too many project files");
    bool dependency = *name == '/';
    Workspace *workspace = dependency ? &project->dependencies : &project->workspace;
    if (dependency) {
        if (selected || asset || project->options.out || !workspace->root[0] ||
            !work_inside(workspace->root, name) || work_inside(project->workspace.root, name))
            fatal("invalid workspace source dependency");
        name += strlen(workspace->root);
        if (*name == '/') ++name;
    }
    if (strlen(name) + strlen(workspace->root) + 4 >= PATH_MAX || strpbrk(name, "\t\r\n"))
        fatal("invalid project path");
    if (project->count == project->capacity) {
        size_t size = project->count * sizeof(ExplicitFile);
        project->capacity = project->count ? project->count * 2 : MAX_FILES;
        project->files = resize_array(project->files, size, size, project->capacity * sizeof(ExplicitFile));
    }
    ExplicitFile *file = project->files + project->count++;
    *file = (ExplicitFile){0};
    file->name = slice(name, strlen(name));
    file->dependency = dependency;
    file->asset = asset;
    file->selected = selected;
    file->path = work_join(workspace->root, name);
    int parent = explicit_parent(workspace->root_fd, name, false);
    if (parent < 0) fatal("cannot resolve project file '%s'", name);
    const char *slash = strrchr(name, '/');
    int fd = openat(parent, slash ? slash + 1 : name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    close(parent);
    struct stat *pin = &file->pin;
    if (fd < 0 || fstat(fd, pin) || !S_ISREG(pin->st_mode)) fatal("expected a regular project file: %s", name);
    if (pin->st_size < 0 || pin->st_size > MAX_SOURCE || (size_t)pin->st_size > WORKSPACE_BYTES - project->bytes)
        fatal("project exceeds explicit source limits");
    project->bytes += file->length = (size_t)pin->st_size;
    file->source = file->original = allocate(file->length + 1);
    for (size_t pos = 0; pos < file->length;) {
        ssize_t n = read(fd, file->source + pos, file->length - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) fatal("cannot read project file '%s'", name);
        pos += (size_t)n;
    }
    struct stat st;
    if (fstat(fd, &st) || !explicit_same(pin, &st, false) || close(fd))
        fatal("project file changed while reading '%s'", name);
    return file;
}

ExplicitFile *explicit_import(ExplicitProject *project, const char *name) {
    if (!ends(name, ".q") || !*name) fatal("invalid imported source");
    return read_input(project, name, false, false);
}

static void collect(ExplicitProject *project, int fd, const char *base, const char *selected, unsigned depth) {
    if (depth > MAX_DEPTH) fatal("project tree too deep");
    ExplicitDirectory *directory = allocate(sizeof(ExplicitDirectory));
    if (fstat(fd, &directory->pin)) fatal("cannot inspect project directory");
    directory->name = base;
    directory->next = project->directories;
    project->directories = directory;
    DIR *dir = fdopendir(fd);
    if (!dir) fatal("cannot read project directory");
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            if (errno) fatal("cannot read project directory");
            break;
        }
        if (++project->entries > 100000) fatal("project tree contains too many entries");
        const char *leaf = entry->d_name;
        if (ignored(leaf)) continue;
        char *name = *base ? format("%s/%s", base, leaf) : slice(leaf, strlen(leaf));
        if (strlen(name) >= PATH_MAX) fatal("project path too long");
        struct stat st;
        if (fstatat(fd, leaf, &st, AT_SYMLINK_NOFOLLOW)) fatal("cannot inspect project file '%s'", name);
        if (S_ISDIR(st.st_mode)) {
            int child = openat(fd, leaf, O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY);
            if (child < 0) fatal("cannot open project directory '%s'", name);
            collect(project, child, name, selected, depth + 1);
        } else if (S_ISREG(st.st_mode)) {
            bool source = ends(leaf, ".q") || ends(leaf, ".q.md");
            if (ends(leaf, ".generated.q") || ends(leaf, ".gen.q")) continue;
            if (source || (project->options.out && export_asset(name)))
                read_input(project, name, source && (!selected || !strcmp(name, selected)), !source);
        }
    }
    struct stat check;
    if (fstat(fd, &check) || !explicit_same(&directory->pin, &check, false))
        fatal("project directory changed while reading '%s'", base);
    if (closedir(dir)) fatal("cannot finish reading project directory");
}

bool explicit_membership(ExplicitProject *project) {
    int root = project->workspace.root_fd;
    for (ExplicitDirectory *dir = project->directories; dir; dir = dir->next) {
        struct stat st;
        if (!*dir->name) {
            if (fstat(root, &st)) return false;
        } else {
            int parent = explicit_parent(root, dir->name, false);
            if (parent < 0) return false;
            const char *slash = strrchr(dir->name, '/');
            int status = fstatat(parent, slash ? slash + 1 : dir->name, &st, AT_SYMLINK_NOFOLLOW);
            close(parent);
            if (status) return false;
        }
        if (!explicit_same(&dir->pin, &st, false)) return false;
    }
    return true;
}

static int by_name(const void *left, const void *right) {
    const ExplicitFile *a = left, *b = right;
    return strcmp(a->name, b->name);
}

static bool sibling(const char *dir, const char *name) {
    struct stat st;
    return !lstat(format("%s/%s", dir, name), &st) && S_ISREG(st.st_mode);
}

static bool select_file(const char *path, struct stat *st) {
    int parent = open(*path == '/' ? "/" : ".", O_PATH | O_DIRECTORY | O_CLOEXEC);
    if (parent < 0) return false;
    while (*path) {
        if (*path == '/') {
            ++path;
            continue;
        }
        size_t n = strcspn(path, "/");
        if (n > NAME_MAX) {
            close(parent);
            return false;
        }
        char part[NAME_MAX + 1];
        memcpy(part, path, n);
        part[n] = 0;
        int fd = openat(parent, part, O_PATH | O_CLOEXEC | O_NOFOLLOW | (path[n] ? O_DIRECTORY : 0));
        close(parent);
        if (fd < 0) return false;
        parent = fd;
        path += n;
    }
    bool ok = !fstat(parent, st) && !S_ISLNK(st->st_mode);
    close(parent);
    return ok;
}

static const char *project_root(const char *parent, const char *cwd, const char *entry) {
    size_t limit = strlen(cwd);
    if (strncmp(parent, cwd, limit) || (parent[limit] && parent[limit] != '/')) return parent;
    for (const char *dir = parent; strlen(dir) >= limit;) {
        if (sibling(dir, entry)) return dir;
        const char *slash = strrchr(dir, '/');
        if (!slash || slash == dir || strlen(dir) == limit) break;
        dir = slice(dir, (size_t)(slash - dir));
    }
    return parent;
}

static bool first_party(const char *path, const char *cwd) {
    size_t prefix = strlen(cwd);
    if (!strcmp(path, cwd)) return true;
    if (!strncmp(path, cwd, prefix) && path[prefix] == '/') path += prefix + 1;
    else path = strrchr(path, '/') + 1;
    for (;;) {
        size_t n = strcspn(path, "/");
        if (ignored(slice(path, n))) return false;
        if (!path[n]) return !ends(path, ".generated.q") && !ends(path, ".gen.q");
        path += n + 1;
    }
}

void explicit_load(ExplicitProject *project, const char *path, bool library) {
    char full[PATH_MAX], cwd[PATH_MAX];
    struct stat st;
    if (!path || !*path || !select_file(path, &st) || !realpath(path, full) || !getcwd(cwd, sizeof(cwd)))
        fatal("cannot resolve explicit source '%s'", path);
    if (project->options.output == EXPLICIT_WRITE && !first_party(full, cwd))
        fatal("cannot adopt annotations outside first-party sources");
    project->directory = S_ISDIR(st.st_mode);
    if (project->directory && project->options.output == EXPLICIT_PRINT)
        fatal("a directory requires --diff, --out or --write");
    if (!project->directory && (!S_ISREG(st.st_mode) || (!ends(path, ".q") && !ends(path, ".q.md"))))
        fatal("expected a regular .q or .q.md source file");
    const char *root = full, *selected = NULL, *entry = library ? "lib.q" : "main.q";
    if (!project->directory) {
        const char *base = strrchr(full, '/');
        root = base == full ? "/" : slice(full, (size_t)(base - full));
        if (!ends(full, ".q.md")) root = project_root(root, cwd, entry);
        selected = full + strlen(root) + (strlen(root) > 1);
    }
    if (!strcmp(root, "/") || !workspace_root(&project->workspace, root))
        fatal("invalid explicit source root");
    if (project->directory && (project->workspace.device != st.st_dev || project->workspace.inode != st.st_ino))
        fatal("explicit source directory changed while opening");
    if (!selected || project->options.out) {
        int fd = openat(project->workspace.root_fd, ".", O_DIRECTORY | O_RDONLY | O_CLOEXEC);
        if (fd < 0) fatal("cannot open explicit source directory");
        collect(project, fd, "", selected, 0);
    } else {
        read_input(project, selected, true, false);
        if (strcmp(selected, entry) && !ends(selected, ".q.md") && sibling(root, entry))
            read_input(project, entry, false, false);
    }
    if (project->count > 1) qsort(project->files, project->count, sizeof(ExplicitFile), by_name);
    size_t requested = 0;
    for (size_t i = 0; i < project->count; ++i) {
        ExplicitFile *file = project->files + i;
        if (file->asset) continue;
        if (file->selected) {
            ++requested;
            if (!project->directory && !explicit_same(&st, &file->pin, false))
                fatal("selected file changed while opening");
            size_t n = strlen(cwd);
            file->patch = !strncmp(root, cwd, n) && root[n] == '/' ? format("%s/%s", root + n + 1, file->name) :
                                                                        file->name;
            if (strpbrk(file->patch, "\t\r\n")) fatal("invalid patch path");
        }
        if (selected && file->selected && !sibling(root, entry)) project->entry = file->path;
        if (!project->entry || !strcmp(file->name, entry)) project->entry = file->path;
        if (i && !strcmp(project->files[i - 1].path, file->path)) fatal("ambiguous source path: %s", file->name);
    }
    if (!requested) fatal("no first-party sources selected");
    project->workspace.readonly = true;
}
