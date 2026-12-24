#define _GNU_SOURCE
#include "work_tree.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

enum { MEMBER_JOBS = 16, OUTPUT_BYTES = 8 << 20 };

typedef struct {
    pid_t pid;
    WorkMember *member;
    Buffer output[2];
    bool failed;
} Job;

static void cancel(Job *job) {
    if (job->pid > 0) {
        kill(-job->pid, SIGKILL);
        kill(job->pid, SIGKILL);
    }
    job->failed = true;
}

static void start(Program *program, const char *root, const char *command, unsigned workers, const WorkOptions *options,
                  Job *job, struct pollfd *streams) {
    WorkMember *member = job->member;
    if (member->kind == MEMBER_DUNE) {
        job->failed = true;
        return;
    }
    if (member->kind == MEMBER_LIBRARY && !strcmp(command, "build")) command = "check";
    char *args[28] = {"qs", (char *)command, "--root", (char *)root, member->entry->source.path,
                      format("-j%u", workers)};
    int n = 6;
    if (program->written_budget != DEFAULT_WRITTEN_BUDGET) {
        args[n++] = "--proof-budget";
        args[n++] = format("%u", program->proof_budget);
    }
    if (program->explicit_target) args[n++] = format("--target=%s", target_label(program));
    if (program->model) args[n++] = format("--cpu=%s", machine_name(program->model));
    if (program->numa_target) args[n++] = "--numa";
    if (options->listing && !strcmp(command, "build")) args[n++] = options->listing;
    if (options->inference) args[n++] = (char *)options->inference;
    if (program->require_algebraic_result) args[n++] = "--require-algebraic-result";
    if (program->skip_type_seed) args[n++] = "--no-type-seed";
    if (program->examples) args[n++] = "--examples";
    if (program->no_cache) args[n++] = "--no-cache";
    if (program->warnings_as_errors) args[n++] = "-Werror";
    if (program->timings) args[n++] = "--timings";
    int pipes[2][2];
    if (pipe2(pipes[0], O_CLOEXEC)) {
        job->failed = true;
        return;
    }
    if (pipe2(pipes[1], O_CLOEXEC)) {
        close(pipes[0][0]);
        close(pipes[0][1]);
        job->failed = true;
        return;
    }
    pid_t parent = getpid();
    job->pid = fork();
    if (!job->pid) {
        if (setpgid(0, 0) || prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent) _exit(1);
        int input = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (input < 0 || dup2(input, STDIN_FILENO) < 0 || dup2(pipes[0][1], STDOUT_FILENO) < 0 ||
            dup2(pipes[1][1], STDERR_FILENO) < 0) _exit(1);
        execv("/proc/self/exe", args);
        _exit(127);
    }
    for (int i = 0; i < 2; ++i) {
        close(pipes[i][1]);
        if (job->pid < 0) {
            close(pipes[i][0]);
            job->failed = true;
        } else streams[i].fd = pipes[i][0];
    }
}

static bool collect(Job *job, int index, int fd) {
    unsigned char data[16384];
    ssize_t n = read(fd, data, sizeof(data));
    if (n < 0 && errno == EINTR) return true;
    if (n < 0) cancel(job);
    if (n <= 0 || job->failed) return false;
    Buffer *buffer = job->output + index;
    if ((size_t)n > OUTPUT_BYTES - buffer->size) {
        cancel(job);
        return false;
    }
    if (buffer->size + (size_t)n > buffer->capacity) {
        size_t capacity = buffer->capacity ? buffer->capacity * 2 : sizeof(data);
        unsigned char *bytes = realloc(buffer->data, capacity);
        if (!bytes) {
            cancel(job);
            return false;
        }
        buffer->data = bytes;
        buffer->capacity = capacity;
    }
    memcpy(buffer->data + buffer->size, data, (size_t)n);
    buffer->size += (size_t)n;
    return true;
}

static bool finish(Job *job) {
    bool success = false;
    if (job->pid > 0) {
        int status;
        pid_t pid;
        do pid = waitpid(job->pid, &status, 0); while (pid < 0 && errno == EINTR);
        success = pid > 0 && WIFEXITED(status) && !WEXITSTATUS(status) && !job->failed;
    }
    const char *name = job->member->name;
    if (job->failed && job->member->kind == MEMBER_DUNE)
        fprintf(stderr, "qs: %s requires Dune, which this compiler does not support\n", name);
    else if (job->failed)
        fprintf(stderr, "qs: worker or output limit failure in %s\n", name);
    for (int i = 0; i < 2; ++i) {
        Buffer *output = job->output + i;
        FILE *stream = i ? stderr : stdout;
        if (output->size && fwrite(output->data, 1, output->size, stream) != output->size) success = false;
        free(output->data);
    }
    if (!success) fprintf(stderr, "qs: failed workspace member %s\n", name);
    return success;
}

static bool wave(Program *program, const char *root, const char *command, WorkMember **members,
                 size_t count, const WorkOptions *options) {
    Job jobs[MEMBER_JOBS] = {0};
    struct pollfd streams[MEMBER_JOBS * 2];
    size_t active = 0;
    for (size_t i = 0; i < count * 2; ++i) streams[i] = (struct pollfd){.fd = -1, .events = POLLIN};
    for (size_t i = 0; i < count; ++i) {
        jobs[i].member = members[i];
        start(program, root, command, program->jobs / (unsigned)count, options, jobs + i, streams + 2 * i);
        if (jobs[i].pid > 0) active += 2;
    }
    while (active) {
        int n = poll(streams, count * 2, -1);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0)
            for (size_t i = 0; i < count; ++i) cancel(jobs + i);
        for (size_t i = 0; i < count * 2; ++i) {
            if (streams[i].fd < 0 || (n >= 0 && !streams[i].revents)) continue;
            if (n >= 0 && collect(jobs + i / 2, (int)(i % 2), streams[i].fd)) continue;
            close(streams[i].fd);
            streams[i].fd = -1;
            --active;
        }
    }
    bool success = true;
    for (size_t i = 0; i < count; ++i)
        if (!finish(jobs + i)) success = false;
    return success;
}

int work_batch(Program *program, const char *root, const char *command, WorkOptions *options) {
    const char *since = options->since;
    WorkTree *tree = work_tree(root);
    if (!tree->projects) fatal("no workspace members in '%s'", root);
    if (since) work_affected(tree, since);
    WorkMember **selected = allocate(tree->projects * sizeof(WorkMember *));
    size_t count = 0;
    for (size_t i = 0; i < tree->projects; ++i) {
        WorkMember *member = tree->members + i;
        if (since && !member->reason) continue;
        fprintf(stderr, "qs: selected %s (%s)\n", member->name, since ? member->reason : "workspace member");
        selected[count++] = member;
    }
    if (!count) fprintf(stderr, "qs: no affected workspace members\n");
    size_t width = program->jobs < MEMBER_JOBS ? program->jobs : MEMBER_JOBS;
    if (!width) width = 1;
    bool success = true;
    for (size_t i = 0; i < count; i += width) {
        size_t n = count - i < width ? count - i : width;
        if (!wave(program, root, command, selected + i, n, options)) success = false;
    }
    return success ? 0 : 1;
}
