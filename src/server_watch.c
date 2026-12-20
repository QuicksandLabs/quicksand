#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "server_workspace.h"
#include "cache.h"
#include "pipeline.h"
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

enum {
    WATCH_LIMIT = MAX_FILES * 8,
    EVENTS = IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_CREATE | IN_DELETE | IN_ATTRIB |
             IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR
};

typedef struct {
    int directory;
    char name[NAME_MAX + 1];
} Target;

typedef struct {
    int fd;
    unsigned count;
    Target targets[WATCH_LIMIT];
} Watches;

static Watches *active;
static volatile sig_atomic_t stopping;

static void stop(int reason) {
    (void)reason;
    stopping = 1;
}

bool watching(void) {
    return active != NULL;
}

void watch_source(const char *path) {
    if (!active) return;
    if (strlen(path) >= PATH_MAX) fatal("watch path is too long");
    char location[PATH_MAX];
    memcpy(location, path, strlen(path) + 1);
    for (;;) {
        char *slash = strrchr(location, '/');
        char *name = slash ? slash + 1 : location;
        if (!*name || strlen(name) > NAME_MAX) fatal("invalid watch path");
        if (slash) *slash = 0;
        const char *parent = !slash ? "." : *location ? location : "/";
        int wd = inotify_add_watch(active->fd, parent, EVENTS);
        if (wd < 0 && errno == ENOENT && slash && *location) continue;
        if (wd < 0) fatal("cannot watch '%s': %s", parent, strerror(errno));
        for (unsigned i = 0; i < active->count; ++i) {
            Target *t = active->targets + i;
            if (t->directory == wd && !strcmp(t->name, name)) return;
        }
        if (active->count == WATCH_LIMIT) fatal("too many watched sources");
        Target *target = active->targets + active->count++;
        target->directory = wd;
        memcpy(target->name, name, strlen(name) + 1);
        return;
    }
}

static bool changed(Watches *watches) {
    union {
        struct inotify_event alignment;
        unsigned char bytes[16384];
    } events;
    bool result = false;
    for (;;) {
        ssize_t length = read(watches->fd, events.bytes, sizeof(events.bytes));
        if (length < 0 && errno == EINTR) continue;
        if (length < 0 && errno == EAGAIN) return result;
        if (length <= 0) fatal("cannot read watch events");
        for (size_t offset = 0; offset < (size_t)length;) {
            const struct inotify_event *event = (const struct inotify_event *)(events.bytes + offset);
            offset += sizeof(*event) + event->len;
            if (event->mask & (IN_Q_OVERFLOW | IN_MOVE_SELF | IN_DELETE_SELF | IN_IGNORED)) result = true;
            if (!event->len) continue;
            for (unsigned i = 0; !result && i < watches->count; ++i) {
                Target *target = watches->targets + i;
                if (event->wd == target->directory && !strcmp(event->name, target->name)) result = true;
            }
        }
    }
}

static void wait_for_edit(Watches *watches) {
    bool pending = false;
    struct pollfd event = {.fd = watches->fd, .events = POLLIN};
    while (!stopping) {
        int status = poll(&event, 1, pending ? 60 : 1000);
        if (status < 0 && errno == EINTR) continue;
        if (status < 0 || event.revents & (POLLERR | POLLHUP | POLLNVAL)) fatal("cannot wait for watch events");
        if (!status) {
            if (pending) return;
            continue;
        }
        pending |= changed(watches);
    }
}

static int rebuild(Watches *watches, unsigned jobs, int argc, char **argv, CompileCommand command) {
    active = watches;
    Program *program = allocate(sizeof(Program));
    program->start_ns = nanos();
    program->jobs = jobs;
    Failure *failure = allocate(sizeof(Failure));
    catch_errors(failure);
    if (setjmp(failure->resume)) {
        catch_errors(NULL);
        finish_pool(program);
        cache_close(program);
        error(failure->location.source ? &failure->location : NULL, "%s", failure->message);
    }
    argv[1] = "build";
    int status = command(program, argc, argv);
    catch_errors(NULL);
    report_times(program);
    finish_pool(program);
    cache_close(program);
    return status;
}

int watch(Program *program, int argc, char **argv, CompileCommand command) {
    Watches *watches = mmap(NULL, sizeof(Watches), PROT_WRITE | PROT_READ, MAP_ANONYMOUS | MAP_SHARED, -1, 0);
    if (watches == MAP_FAILED) fatal("cannot allocate file watcher");
    struct sigaction action = {.sa_handler = stop};
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) || sigaction(SIGTERM, &action, NULL)) fatal("cannot install watch signals");
    bool ready = false;
    int result = 0;
    while (!stopping) {
        watches->count = 0;
        watches->fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
        if (watches->fd < 0) fatal("cannot start file watcher");
        pid_t parent = getpid(), child = fork();
        if (child < 0) fatal("cannot start watch build");
        if (!child) {
            signal(SIGTERM, SIG_DFL);
            signal(SIGINT, SIG_DFL);
            if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent) _exit(1);
            int status = rebuild(watches, program->jobs, argc, argv, command);
            fflush(NULL);
            _exit(status);
        }
        int status;
        while (waitpid(child, &status, 0) < 0) {
            if (errno != EINTR) fatal("cannot wait for watch build");
            if (stopping) kill(child, SIGTERM);
        }
        if (!stopping && !watches->count) result = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
        else if (!stopping) {
            if (!ready) fputs("qs: watching for source changes\n", stderr);
            ready = true;
            wait_for_edit(watches);
        }
        close(watches->fd);
        if (!watches->count) break;
    }
    munmap(watches, sizeof(*watches));
    return result;
}
