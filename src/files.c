#define _GNU_SOURCE
#include "compiler.h"
#include "server.h"
#include "coverage.h"
#include "trial.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

Source read_source(const char *path) {
    Source overlay;
    if (source_overlay(path, &overlay)) return overlay;
    int fd = source_open(path);
    if (fd < 0) fatal("cannot open '%s': %s", path, strerror(errno));
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        close(fd);
        fatal("expected a regular file: %s", path);
    }
    if (st.st_size < 0 || st.st_size > MAX_SOURCE) {
        close(fd);
        fatal("source exceeds size limit: %s", path);
    }
    size_t size = (size_t)st.st_size;
    char *bytes = allocate(size + 1);
    size_t n = 0;
    while (n <= size) {
        ssize_t got = read(fd, bytes + n, size + 1 - n);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) {
            int reason = errno;
            close(fd);
            fatal("cannot read '%s': %s", path, strerror(reason));
        }
        if (!got) break;
        n += (size_t)got;
    }
    if (close(fd)) fatal("cannot close '%s'", path);
    if (n != size) fatal("source changed while reading '%s'", path);
    return (Source){slice(path, strlen(path)), bytes, size, NULL};
}

static bool write_contents(int fd, Buffer b, unsigned permissions) {
    size_t pos = 0;
    while (pos < b.size) {
        ssize_t n = write(fd, b.data + pos, b.size - pos);
        if (n < 0 && errno == EINTR) continue;
        if (!n) errno = EIO;
        if (n <= 0) return false;
        pos += (size_t)n;
    }
    return !fchmod(fd, permissions);
}

static bool written_bytes(int fd, Buffer b) {
    unsigned char check[32768];
    size_t pos = 0;
    while (pos < b.size) {
        size_t left = b.size - pos;
        ssize_t n = pread(fd, check, left < sizeof(check) ? left : sizeof(check), (off_t)pos);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return false;
        if (!n || memcmp(check, b.data + pos, (size_t)n)) {
            errno = EIO;
            return false;
        }
        pos += (size_t)n;
    }
    struct stat st;
    if (fstat(fd, &st)) return false;
    if (st.st_size == (off_t)b.size) return true;
    errno = EIO;
    return false;
}

typedef struct {
    const char *name;
    char pending[48];
    struct stat pin;
    bool staged;
} OutputFile;

static bool same_file(int parent, const char *name, const struct stat *expected) {
    struct stat st;
    if (fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW)) return false;
    if (st.st_dev == expected->st_dev && st.st_ino == expected->st_ino) return true;
    errno = ESTALE;
    return false;
}

static bool flush(int fd) {
    int result;
    do result = fsync(fd); while (result < 0 && errno == EINTR);
    return result == 0;
}

static void discard(int parent, OutputFile *file) {
    if (file->staged && same_file(parent, file->pending, &file->pin) && unlinkat(parent, file->pending, 0))
        fprintf(stderr, "qs: cannot remove staged file '%s': %s\n", file->pending, strerror(errno));
}

static bool unique_path(OutputFile *file) {
    unsigned long long id[2];
    ssize_t count;
    do count = getrandom(id, sizeof(id), 0); while (count < 0 && errno == EINTR);
    if (count < 0) return false;
    if (count != sizeof(id)) {
        errno = EIO;
        return false;
    }
    snprintf(file->pending, sizeof(file->pending), ".qs-%016llx%016llx", id[0], id[1]);
    return true;
}

static bool stage(int parent, OutputFile *file, Buffer b, unsigned mode) {
    if (!unique_path(file)) return false;
    int fd = openat(parent, file->pending, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    file->staged = !fstat(fd, &file->pin);
    bool ok = file->staged && write_contents(fd, b, mode) && flush(fd);
    int reason = ok ? 0 : errno;
    if (close(fd) && !reason) reason = errno;
    if (!reason) {
        fd = openat(parent, file->pending, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) reason = errno;
        else {
            struct stat st;
            if (fstat(fd, &st)) reason = errno;
            else if (st.st_dev != file->pin.st_dev || st.st_ino != file->pin.st_ino || st.st_nlink != 1)
                reason = ESTALE;
            else if (!written_bytes(fd, b)) reason = errno;
            if (close(fd) && !reason) reason = errno;
        }
    }
    if (!reason) return true;
    errno = reason;
    return false;
}

static bool regular(int parent, const char *name, struct stat *st) {
    if (fstatat(parent, name, st, AT_SYMLINK_NOFOLLOW)) {
        if (errno != ENOENT) return false;
        st->st_ino = 0;
        return true;
    }
    if (S_ISREG(st->st_mode)) return true;
    errno = EINVAL;
    return false;
}

static bool install(int parent, OutputFile *file, bool fresh) {
    if (fresh)
        return same_file(parent, file->pending, &file->pin) &&
               !linkat(parent, file->pending, parent, file->name, 0) && same_file(parent, file->name, &file->pin);
    struct stat st;
    if (!regular(parent, file->name, &st) || !same_file(parent, file->pending, &file->pin) ||
        renameat(parent, file->pending, parent, file->name)) return false;
    file->staged = false;
    return true;
}

static bool save_previous(int parent, OutputFile *file, OutputFile *backup) {
    if (!regular(parent, file->name, &backup->pin)) return false;
    if (!backup->pin.st_ino) return true;
    if (!unique_path(backup) || linkat(parent, file->name, parent, backup->pending, 0)) return false;
    backup->staged = true;
    return same_file(parent, backup->pending, &backup->pin);
}

static void restore(int parent, OutputFile *file, OutputFile *backup) {
    bool ok = same_file(parent, file->name, &file->pin);
    if (backup->staged) {
        if (!ok || !same_file(parent, backup->pending, &backup->pin) ||
            renameat(parent, backup->pending, parent, file->name))
            fprintf(stderr, "qs: cannot restore '%s', retained '%s'\n", file->name, backup->pending);
        backup->staged = false;
    } else if (!ok || unlinkat(parent, file->name, 0)) {
        fprintf(stderr, "qs: cannot revert '%s'\n", file->name);
    }
}

static void publish(const char *path, Buffer b, unsigned mode, const char *header, Buffer declarations, bool fresh) {
    const char *slash = strrchr(path, '/');
    size_t prefix = slash ? (size_t)(slash - path) + 1 : 0;
    if (header && (strncmp(header, path, prefix) || strchr(header + prefix, '/')))
        fatal("paired outputs must share a directory");
    const char *directory = prefix ? slice(path, prefix) : ".";
    OutputFile target = {.name = path + prefix}, include = {.name = header ? header + prefix : NULL}, backup = {0};
    int parent = open(directory, O_DIRECTORY | O_CLOEXEC | O_RDONLY);
    if (parent < 0) fatal("cannot create '%s': %s", path, strerror(errno));
    bool ok = stage(parent, &target, b, mode);
    bool installed = false;
    if (ok && header) {
        ok = stage(parent, &include, declarations, fresh ? mode : 0644) && !flock(parent, LOCK_EX | LOCK_NB) &&
             (fresh || save_previous(parent, &include, &backup)) && install(parent, &include, fresh);
        installed = ok;
    }
    if (ok) ok = install(parent, &target, fresh);
    int reason = ok ? 0 : errno;
    if (!ok && installed) restore(parent, &include, &backup);
    discard(parent, &target);
    discard(parent, &include);
    discard(parent, &backup);
    if (ok && !flush(parent)) reason = errno;
    if (close(parent) && !reason) reason = errno;
    if (reason) fatal("cannot write '%s': %s", path, strerror(reason));
}

void write_buffer(const char *path, Buffer b, unsigned permissions) {
    publish(path, b, permissions, NULL, (Buffer){0}, false);
}

void write_library(const char *path, Buffer b, const char *header, Buffer declarations) {
    publish(path, b, 0644, header, declarations, false);
}

void write_new(const char *path, Buffer b, const char *companion, Buffer metadata) {
    publish(path, b, 0600, companion, metadata, true);
}

int sealed_image(Buffer b, bool executable_image) {
    unsigned flags = MFD_CLOEXEC | MFD_ALLOW_SEALING;
#ifdef MFD_EXEC
    int fd = memfd_create("qs-run", executable_image ? flags | MFD_EXEC : flags);
    if (fd < 0 && errno == EINVAL) fd = memfd_create("qs-run", flags);
#else
    int fd = memfd_create("qs-run", flags);
#endif
    if (fd < 0) fatal("cannot create executable image: %s", strerror(errno));
    int seals = F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL;
    if (write_contents(fd, b, executable_image ? 0700 : 0400) && !fcntl(fd, F_ADD_SEALS, seals) &&
        written_bytes(fd, b)) return fd;
    int reason = errno;
    close(fd);
    fatal("cannot prepare executable image: %s", strerror(reason));
}

static int capture_output(int channel, Buffer *out, size_t limit) {
    unsigned char bytes[16384];
    for (;;) {
        ssize_t n = read(channel, bytes, sizeof(bytes));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return errno;
        if (!n) return 0;
        if ((size_t)n > limit - out->size) return EFBIG;
        append(out, bytes, (size_t)n);
    }
}

static int launch_image(Buffer b, Buffer *out, size_t limit, int descriptor, bool redirect, Program *controlled) {
    if (out && (out->size || !limit || limit > (128u << 20))) fatal("invalid output capture limit");
    int fd = sealed_image(b, true);
    int channel[2];
    if (out && (fd <= STDERR_FILENO || pipe2(channel, O_CLOEXEC))) {
        close(fd);
        fatal("cannot open program output capture");
    }
    pid_t child = fork();
    if (child == -1) {
        int reason = errno;
        close(fd);
        if (out) {
            close(channel[0]);
            close(channel[1]);
        }
        fatal("cannot start executable: %s", strerror(reason));
    }
    if (!child) {
        if (out && dup2(channel[1], STDOUT_FILENO) < 0) _exit(126);
        if (descriptor >= 0 && fcntl(descriptor, F_SETFD, 0) < 0) _exit(126);
        if (redirect && dup2(STDERR_FILENO, STDOUT_FILENO) < 0) _exit(126);
        if (controlled && !trial_child(controlled)) _exit(126);
        char *args[] = {"quicksand", NULL};
        fexecve(fd, args, environ);
        static const char message[] = "qs: cannot execute program\n";
        ssize_t sent = write(STDERR_FILENO, message, sizeof(message) - 1);
        (void)sent;
        _exit(126);
    }
    close(fd);
    int failure = 0;
    if (out) close(channel[1]);
    int trials = controlled ? trial_control(controlled, redirect, out ? channel[0] : -1, out, limit) : 0;
    if (trials < 0) kill(child, SIGKILL);
    if (out) {
        if (trials >= 0) failure = capture_output(channel[0], out, limit);
        close(channel[0]);
        if (failure) kill(child, SIGKILL);
    }
    int status;
    while (waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) fatal("cannot wait for program: %s", strerror(errno));
    }
    if (failure) fatal("cannot capture program output: %s", strerror(failure));
    if (trials < 0) return 125;
    if (WIFEXITED(status)) return WEXITSTATUS(status) ? WEXITSTATUS(status) : trials;
    if (WIFSIGNALED(status)) {
        fprintf(stderr, "qs: program terminated by signal %d\n", WTERMSIG(status));
        return 128 + WTERMSIG(status);
    }
    return 1;
}

int run_capture(Buffer b, Buffer *out, size_t limit) {
    return launch_image(b, out, limit, -1, false, NULL);
}

int run_covered(Buffer image, int descriptor, bool redirect) {
    return launch_image(image, NULL, 0, descriptor, redirect, NULL);
}

int run_trials(Program *p, Buffer image, bool redirect) {
    return launch_image(image, NULL, 0, -1, redirect, p);
}

int run_trial_capture(Program *p, Buffer image, Buffer *out, size_t limit) {
    return launch_image(image, out, limit, -1, false, p);
}

int run(Buffer b) {
    return run_capture(b, NULL, 0);
}
