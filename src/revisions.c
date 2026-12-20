#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "revisions.h"
#include "work.h"
#include "cache.h"
#include "pipeline.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static Workspace *snapshot;
static const char *object;

static bool ended(pid_t process) {
    int status;
    while (waitpid(process, &status, 0) < 0)
        if (errno != EINTR) return false;
    return WIFEXITED(status) && !WEXITSTATUS(status);
}

static Buffer git_input(const Workspace *repository, size_t limit, const char *operation,
                        const char *const *args, int input) {
    char *command[32] = {
        "/usr/bin/git", "--no-pager", "--no-replace-objects", "--no-optional-locks", "--literal-pathspecs",
        "-c", "core.fsmonitor=false", "-c", "core.hooksPath=/dev/null", (char *)operation
    };
    unsigned argc = 10;
    while (*args) {
        if (argc == 31) fatal("too many Git arguments");
        command[argc++] = (char *)*args++;
    }
    char *const environment[] = {
        "PATH=/usr/bin:/bin", "LANG=C", "GIT_CONFIG_NOSYSTEM=1", "GIT_CONFIG_GLOBAL=/dev/null",
        "GIT_ALLOW_PROTOCOL=", "GIT_NO_LAZY_FETCH=1", "GIT_TERMINAL_PROMPT=0", NULL
    };
    int pipe_fds[2];
    if (pipe2(pipe_fds, O_CLOEXEC)) fatal("cannot create Git input channel");
    pid_t parent = getpid(), process = fork();
    if (process < 0) fatal("cannot start local Git reader");
    if (!process) {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent) _exit(1);
        if (repository && fchdir(repository->root_fd)) _exit(1);
        alarm(15);
        close(pipe_fds[0]);
        int sink = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (sink < 0 || dup2(input < 0 ? sink : input, STDIN_FILENO) < 0 || dup2(sink, STDERR_FILENO) < 0 ||
            dup2(pipe_fds[1], STDOUT_FILENO) < 0) _exit(1);
        execve(command[0], command, environment);
        _exit(127);
    }
    if (input >= 0) close(input);
    close(pipe_fds[1]);
    Buffer out = {0};
    unsigned char bytes[16384];
    bool ok = true;
    for (;;) {
        ssize_t n = read(pipe_fds[0], bytes, sizeof(bytes));
        if (n < 0 && errno == EINTR) continue;
        if (!n) break;
        if (n < 0 || (size_t)n > limit - out.size) {
            ok = false;
            kill(process, SIGKILL);
            break;
        }
        append(&out, bytes, (size_t)n);
    }
    close(pipe_fds[0]);
    if (!ended(process) || !ok) fatal("cannot read local Git history with '%s', fetching is disabled", operation);
    return out;
}

static Buffer git(const Workspace *repository, size_t limit, const char *operation, const char *const *args) {
    return git_input(repository, limit, operation, args, -1);
}

Buffer revision_blobs(Workspace *workspace, Buffer requests, size_t limit) {
    if (!requests.size) return (Buffer){0};
    int fd = memfd_create("qs-history", MFD_CLOEXEC);
    if (fd < 0) fatal("cannot prepare workspace revision");
    for (size_t pos = 0; pos < requests.size;) {
        ssize_t n = write(fd, requests.data + pos, requests.size - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) fatal("cannot prepare workspace revision");
        pos += (size_t)n;
    }
    if (lseek(fd, 0, SEEK_SET)) fatal("cannot read workspace revision");
    return git_input(workspace, limit, "cat-file", (const char *[]){"--batch", NULL}, fd);
}

static char *line(Buffer bytes) {
    if (!bytes.size || bytes.data[bytes.size - 1] != '\n' || memchr(bytes.data, 0, bytes.size))
        fatal("invalid local Git response");
    bytes.data[bytes.size - 1] = 0;
    return (char *)bytes.data;
}

static bool object_id(const char *id) {
    size_t count = strspn(id, "0123456789abcdef");
    return (count == 40 || count == 64) && !id[count];
}

Buffer revision_listing(Workspace *workspace, const char *commit, const char *const *paths) {
    if (!object_id(commit)) fatal("invalid revision snapshot");
    const char *args[12] = {"-rz", "--full-tree", commit, "--"};
    size_t count = 4;
    while (paths && *paths) {
        if (count >= 11) fatal("too many history roots");
        args[count++] = *paths++;
    }
    return git(workspace, 64u << 20, "ls-tree", args);
}

bool revision_next(Buffer *listing, RevisionFile *file) {
    if (!listing->size) return false;
    char *entry = (char *)listing->data;
    char *end = memchr(entry, 0, listing->size);
    char *tab = end ? memchr(entry, '\t', (size_t)(end - entry)) : NULL;
    if (!tab || tab - entry < 12 || tab + 1 == end) fatal("invalid source tree entry");
    *tab = 0;
    const char *id = strrchr(entry, ' ');
    if (!id || !object_id(id + 1)) fatal("invalid source tree ID");
    file->id = id + 1;
    file->path = tab + 1;
    file->file = !memcmp(entry, "100644 blob ", 12) || !memcmp(entry, "100755 blob ", 12);
    file->link = !memcmp(entry, "120000 blob ", 12);
    size_t bytes = (size_t)(end - entry) + 1;
    listing->size -= bytes;
    listing->data += bytes;
    return true;
}

static unsigned snapshot_markers(const char *directory) {
    if (!work_inside(snapshot->root, directory)) return MEMBER_ERROR;
    const char *prefix = directory + strlen(snapshot->root);
    if (*prefix == '/') ++prefix;
    if (*prefix) prefix = format("%s/", prefix);
    const char *entry = format("%smain.q", prefix);
    const char *library = format("%slib.q", prefix);
    const char *app = format("%sapp", prefix);
    const char *paths[] = {entry, library, app, NULL};
    Buffer listing = revision_listing(snapshot, object, paths);
    RevisionFile file;
    unsigned markers = 0;
    while (revision_next(&listing, &file)) {
        if (!file.file) continue;
        if (!strcmp(file.path, entry)) markers |= MEMBER_APP;
        if (!strcmp(file.path, library)) markers |= MEMBER_LIBRARY;
        if (!work_inside(app, file.path)) continue;
        const char *name = file.path;
        for (const char *slash; (slash = strchr(name, '/')); name = slash + 1)
            if (work_skip(name, (size_t)(slash - name))) break;
        if (!strcmp(name, "page.q") || !strcmp(name, "route.q")) markers |= MEMBER_DUNE;
    }
    return markers;
}

static Source read_snapshot(const char *path) {
    const char *relative = path + strlen(snapshot->root);
    if (*relative == '/') ++relative;
    const char *args[] = {"-z", "--full-tree", object, "--", relative, NULL};
    Buffer entry = git(snapshot, PATH_MAX + 128, "ls-tree", args);
    if (!entry.size) fatal("source '%s' is absent from the selected revision", relative);
    char *data = (char *)entry.data;
    char *tab = memchr(data, '\t', entry.size);
    if (!tab || tab - data < 12 || entry.data[entry.size - 1] || memchr(data, 0, entry.size - 1) ||
        (memcmp(data, "100644 blob ", 12) && memcmp(data, "100755 blob ", 12)) || strcmp(tab + 1, relative))
        fatal("expected a regular source blob in the selected revision");
    *tab = 0;
    const char *id = data + 12;
    if (!object_id(id)) fatal("invalid source blob ID");
    Buffer bytes = git(snapshot, MAX_SOURCE, "cat-file", (const char *[]){"blob", id, NULL});
    size_t length = bytes.size;
    append(&bytes, "", 1);
    return (Source){slice(path, strlen(path)), (char *)bytes.data, length, NULL};
}

void revision_at(Workspace *workspace, const char *path) {
    Workspace *base = NULL;
    if (path) {
        base = allocate(sizeof(Workspace));
        if (!workspace_root(base, path)) fatal("cannot inspect workspace repository");
    }
    const char *bare = line(git(base, 8, "rev-parse", (const char *[]){"--is-bare-repository", NULL}));
    const char *flag = !strcmp(bare, "true") ? "--absolute-git-dir" : "--show-toplevel";
    const char *root = line(git(base, PATH_MAX, "rev-parse", (const char *[]){flag, NULL}));
    if (base) workspace_free(base);
    if (!workspace_root(workspace, root)) fatal("cannot resolve local Git workspace");
    workspace->readonly = true;
    workspace->read_snapshot = read_snapshot;
    workspace->markers = snapshot_markers;
}

void revision_root(Workspace *workspace) {
    revision_at(workspace, NULL);
}

const char *revision_entry(Workspace *workspace, const char *path) {
    if (*path != '/') {
        char cwd[PATH_MAX];
        if (!getcwd(cwd, sizeof(cwd))) fatal("cannot resolve working directory");
        path = format("%s/%s", cwd, path);
    }
    char normalized[PATH_MAX];
    if (!workspace_path(workspace, path, normalized)) fatal("entry file is outside the workspace");
    return slice(normalized, strlen(normalized));
}

const char *revision_commit(Workspace *workspace, const char *revision) {
    const char *allowed = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_./~^-";
    size_t length = strlen(revision);
    if (!length || length > 256 || *revision == '-' || *revision == '/' || strspn(revision, allowed) != length ||
        strstr(revision, "..")) fatal("expected a local Git branch, tag or commit");
    const char *value = format("%s^{commit}", revision);
    const char *args[] = {"--verify", "--end-of-options", value, NULL};
    const char *id = line(git(workspace, 65, "rev-parse", args));
    if (!object_id(id)) fatal("invalid local Git commit ID");
    return id;
}

static _Noreturn void inspect_tree(Program *program, const char *path, int fd, pid_t parent,
                                   RevisionAnalysis analyze_revision, const void *options) {
    if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent) _exit(1);
    alarm(60);
    Failure *failure = allocate(sizeof(Failure));
    catch_errors(failure);
    if (setjmp(failure->resume)) {
        Token *site = &failure->location;
        if (site->source) fprintf(stderr, "%s:%u:%u: ", site->source->path, site->line, site->column);
        fprintf(stderr, "error: %s\n", failure->message);
        _exit(1);
    }
    cache_close(program);
    program->no_cache = true;
    Buffer bytes = analyze_revision(program, path, options);
    for (size_t pos = 0; pos < bytes.size;) {
        ssize_t n = write(fd, bytes.data + pos, bytes.size - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) _exit(1);
        pos += (size_t)n;
    }
    _exit(0);
}

Buffer revision_read(Workspace *workspace, Program *program, const char *path, const char *commit,
                     size_t limit, RevisionAnalysis analyze_revision, const void *options) {
    if (!object_id(commit) || !workspace->read_snapshot || program->pool)
        fatal("invalid revision analysis state");
    int fd = memfd_create("qs-review", MFD_CLOEXEC);
    if (fd < 0) fatal("cannot allocate a revision snapshot");
    pid_t parent = getpid(), process = fork();
    if (process < 0) fatal("cannot start a revision analysis");
    if (!process) {
        snapshot = workspace;
        object = commit;
        workspace_enter(workspace);
        inspect_tree(program, path, fd, parent, analyze_revision, options);
    }
    struct stat st;
    if (!ended(process) || fstat(fd, &st) || st.st_size <= 0 || (size_t)st.st_size > limit)
        fatal("cannot inspect local revision '%s'", commit);
    Buffer bytes = {.data = allocate((size_t)st.st_size), .size = (size_t)st.st_size};
    for (size_t pos = 0; pos < bytes.size;) {
        ssize_t n = pread(fd, bytes.data + pos, bytes.size - pos, (off_t)pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) fatal("cannot read revision snapshot");
        pos += (size_t)n;
    }
    close(fd);
    return bytes;
}
