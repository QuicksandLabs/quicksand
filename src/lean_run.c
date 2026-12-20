#define _GNU_SOURCE
#include "lean.h"
#include "lean_model.h"
#include "pipeline.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

enum { MAX_CAPTURE = 8 << 20 };

typedef struct {
    int status;
    Buffer output, diagnostics;
} Observation;

static Buffer read_output(int fd) {
    struct stat st;
    if (fstat(fd, &st) || st.st_size < 0 || st.st_size >= MAX_CAPTURE)
        fatal("Lean conformance output exceeds the comparison limit");
    size_t size = (size_t)st.st_size;
    unsigned char *data = allocate(size + 1);
    for (size_t pos = 0; pos < size;) {
        ssize_t n = pread(fd, data + pos, size - pos, (off_t)pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) fatal("cannot read conformance output");
        pos += (size_t)n;
    }
    return (Buffer){.data = data, .size = size, .capacity = size + 1};
}

static bool limit_resource(int resource, rlim_t cap) {
    struct rlimit limit;
    if (getrlimit(resource, &limit)) return false;
    if (limit.rlim_cur < cap) cap = limit.rlim_cur;
    limit.rlim_cur = limit.rlim_max = cap;
    return !setrlimit(resource, &limit);
}

static _Noreturn void failed_exec(int fd) {
    int reason = errno;
    ssize_t sent;
    do {
        sent = write(fd, &reason, sizeof(reason));
    } while (sent < 0 && errno == EINTR);
    if (sent != sizeof(reason)) kill(getpid(), SIGKILL);
    _exit(126);
}

static const char *emulator(Architecture arch) {
    if (arch == ARCH_AMD64) return NULL;
    const char *path = getenv(arch == ARCH_AARCH64 ? "QS_QEMU_AARCH64" : "QS_QEMU_RISCV64");
    return path && *path ? path : format("qemu-%s", arch_name(arch));
}

static Observation execute(Buffer input, bool lean, const char *runner) {
    int fd = sealed_image(input, !lean);
    int out = memfd_create("qs-output", MFD_CLOEXEC);
    int err = memfd_create("qs-error", MFD_CLOEXEC);
    int channel[2];
    if (fd <= STDERR_FILENO || out <= STDERR_FILENO || err <= STDERR_FILENO || pipe2(channel, O_CLOEXEC)) {
        close(fd);
        if (out >= 0) close(out);
        if (err >= 0) close(err);
        fatal("cannot create conformance streams");
    }
    char *path = format("/proc/self/fd/%d", fd);
    pid_t child = fork();
    if (child == 0) {
        close(channel[0]);
        if (dup2(out, STDOUT_FILENO) < 0 || dup2(err, STDERR_FILENO) < 0 ||
            !limit_resource(RLIMIT_FSIZE, MAX_CAPTURE) || !limit_resource(RLIMIT_CPU, 30))
            failed_exec(channel[1]);
        alarm(60);
        if (lean || runner) {
            if (fcntl(fd, F_SETFD, 0) < 0) failed_exec(channel[1]);
            char *proof[] = {"lean", "-DwarningAsError=true", "--run", path, NULL};
            char *cross[] = {(char *)runner, path, NULL};
            char **args = lean ? proof : cross;
            execvp(args[0], args);
            failed_exec(channel[1]);
        }
        char *args[] = {"quicksand", NULL};
        fexecve(fd, args, environ);
        failed_exec(channel[1]);
    }
    close(fd);
    close(channel[1]);
    int failure = 0;
    ssize_t received;
    do {
        received = read(channel[0], &failure, sizeof(failure));
    } while (received < 0 && errno == EINTR);
    close(channel[0]);
    int status = 0;
    pid_t result;
    do {
        result = child < 0 ? -1 : waitpid(child, &status, 0);
    } while (result < 0 && child > 0 && errno == EINTR);
    if (result < 0 || received || !WIFEXITED(status)) {
        close(out);
        close(err);
        if (result < 0 || (received && received != sizeof(failure))) fatal("cannot run conformance process");
        if (received) {
            if (lean && failure == ENOENT) fatal("model replay requires the Lean 4 executable 'lean' on PATH");
            const char *tool = lean ? "Lean" : runner ? runner : "compiled program";
            fatal("cannot execute %s for comparison: %s", tool, strerror(failure));
        }
        fatal("%s terminated by signal %d during conformance", lean ? "Lean" : "compiled program", WTERMSIG(status));
    }
    Observation observed = {.status = WEXITSTATUS(status), .output = read_output(out), .diagnostics = read_output(err)};
    close(out);
    close(err);
    return observed;
}

static void sample_arguments(Buffer *b, const Instance *fn, const Conformance *c, unsigned n) {
    lean_write(b, "#[");
    for (int j = 0; j < fn->arguments; ++j) {
        uint64_t v = c->inputs[n * (size_t)fn->arguments + j];
        lean_write(b, "%s{ bits := %" PRIu64 " }", j ? ", " : "", v);
    }
    lean_write(b, "]");
}

static void entry_point(LeanModel *m, unsigned index) {
    Conformance *c = m->program->conformance;
    Instance *fn = m->routines[index].instance;
    Buffer *b = &m->code;
    lean_write(b, "\ndef main : IO UInt32 := Quicksand.reproduce Quicksand.model %u #[\n", index);
    for (unsigned n = 0; n < (c ? c->count : 1); ++n) {
        lean_write(b, "  ");
        sample_arguments(b, fn, c, n);
        lean_write(b, "%s\n", c && n + 1 < c->count ? "," : "");
    }
    lean_write(b, "] %s %s\n", c ? "false" : "true", fn->result == I32 && !fn->function->implicit ? "true" : "false");
}

static void compare_output(Buffer expected, Buffer actual, const char *stream) {
    if (expected.size == actual.size && !memcmp(expected.data, actual.data, actual.size)) return;
    size_t at = 0;
    while (at < expected.size && at < actual.size && expected.data[at] == actual.data[at]) ++at;
    if (at == expected.size || at == actual.size)
        fatal("Lean conformance mismatch on %s at byte %zu, model length %zu, native length %zu",
              stream, at, expected.size, actual.size);
    fatal("Lean conformance mismatch on %s at byte %zu, model 0x%02x, native 0x%02x",
          stream, at, expected.data[at], actual.data[at]);
}

static Observation replay(LeanModel *m, const char *prefix) {
    size_t length = strlen(prefix);
    Observation expected = execute(m->code, true, NULL);
    if (expected.status == 3) fatal("Lean model exhausted its execution budget, replay incomplete");
    if (expected.status || expected.output.size <= length || memcmp(expected.output.data, prefix, length))
        fatal("Lean replay failed with status %d\n%.1024s%.1024s",
              expected.status, expected.diagnostics.data, expected.output.data);
    expected.output.data += length;
    expected.output.size -= length;
    return expected;
}

int lean_conform(LeanModel *m) {
    Program *program = m->program;
    Conformance *c = program->conformance;
    Instance *fn = c ? c->target : program->main;
    if (!fn || !m->ids[fn->ordinal] || (!c && fn->arguments))
        fatal("Lean conformance requires main or a concrete function name");
    entry_point(m, m->ids[fn->ordinal] - 1);
    program->artifact.kind = EXECUTABLE;
    Buffer image = executable(program);
    finish_pool(program);
    Observation expected = replay(m, "Quicksand 1\n");
    expected.status = *expected.output.data++;
    --expected.output.size;
    Observation actual = execute(image, false, emulator(program->arch));
    if (expected.status != actual.status)
        fatal("Lean conformance mismatch, model exit %d, native exit %d", expected.status, actual.status);
    compare_output(expected.output, actual.output, "stdout");
    compare_output(expected.diagnostics, actual.diagnostics, "stderr");
    unsigned count = c ? c->count : 1;
    const char *mode = program->arch == ARCH_AMD64 ? "native" : target_label(program);
    printf("%s: Lean and %s execution agree on %u input%s\n", fn->function->name->text, mode,
           count, count == 1 ? "" : "s");
    return 0;
}

static unsigned observations(LeanModel *m) {
    Buffer *b = &m->code;
    Conformance *c = m->program->conformance;
    unsigned count = 0;
    lean_write(b, "\ndef main : IO UInt32 := Quicksand.observeConditions Quicksand.model %u #[\n", m->sites);
    for (unsigned j = 0; j < m->roots; ++j) {
        Instance *fn = m->routines[j].instance;
        if (c && c->target != fn) continue;
        if (!c && fn->arguments) continue;
        for (unsigned n = 0; n < (c ? c->count : 1); ++n) {
            lean_write(b, "%s  (%u, ", count ? ",\n" : "", j);
            sample_arguments(b, fn, c, n);
            lean_write(b, ")");
            ++count;
        }
    }
    if (!count) fatal("Lean observations require a zero-argument entry or a concrete function name");
    lean_write(b, "\n]\n");
    return count;
}

int lean_vacuity(LeanModel *m) {
    static const char *const states[] = {
        "unobserved", "observed true", "observed false or undefined", "observed both outcomes"
    };
    if (!m->conditions) {
        puts("No conditions to examine");
        return 0;
    }
    unsigned count = observations(m);
    finish_pool(m->program);
    Observation result = replay(m, "Quicksand observations 2\n");
    if (result.output.size != (size_t)m->sites + 1 || result.output.data[0] || result.diagnostics.size)
        fatal("malformed Lean observation report");
    const unsigned char *seen = result.output.data;
    for (LeanCondition *item = m->conditions; item; item = item->next) {
        if (!item->id || item->id > m->sites || seen[item->id] > 7) fatal("invalid Lean observation");
        if (item->unreachable && seen[item->id])
            error(item->site, "observed a condition marked unreachable by control flow");
    }
    printf("Lean observations over %u input%s with successful writes\n", count, count == 1 ? "" : "s");
    for (LeanCondition *item = m->conditions; item; item = item->next) {
        Token *site = item->site;
        unsigned flags = seen[item->id];
        const char *state = item->unreachable ? "unreachable by control flow" :
                            flags == 4 ? "premises never satisfied in sampled inputs" : states[flags & 3];
        printf("%s:%u:%u  %s  %s\n", site->source->path, site->line, site->column, item->name, state);
    }
    return 0;
}
