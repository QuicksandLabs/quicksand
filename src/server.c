#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "server_protocol.h"
#include "server_frames.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

enum { WORKERS = 4, ID_BYTES = 6 * 512 + 3 };

typedef struct {
    pid_t pid;
    int signal, reply, cancelled, stage;
    uint64_t epoch;
    char id[ID_BYTES], path[PATH_MAX];
    bool publish, exclusive;
} Worker;

typedef struct {
    Session session;
    Input input;
    ServerStore *store;
    int socket;
    Worker workers[WORKERS];
    unsigned count;
} Server;

static volatile sig_atomic_t stopping;

static void interrupt(int signal_number) {
    (void)signal_number;
    stopping = 1;
}

static bool send_bytes(int fd, const void *bytes, size_t size) {
    const unsigned char *data = bytes;
    while (size && !stopping) {
        ssize_t n = write(fd, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        data += n;
        size -= (size_t)n;
    }
    return !size;
}

static bool send_frame(Transport transport, const char *bytes, size_t size) {
    if (transport == LSP) {
        char header[80];
        int n = snprintf(header, sizeof(header), "Content-Length: %zu\r\n\r\n", size);
        if (n < 0 || (size_t)n >= sizeof(header) || !send_bytes(STDOUT_FILENO, header, (size_t)n)) return false;
    }
    return send_bytes(STDOUT_FILENO, bytes, size) &&
           (transport == LSP || send_bytes(STDOUT_FILENO, "\n", 1));
}

static bool reply(Transport transport, Worker *worker, bool success) {
    struct stat st;
    if (success && !worker->cancelled && !fstat(worker->reply, &st) && st.st_size > 0 && st.st_size <= MESSAGE_BYTES) {
        size_t length = (size_t)st.st_size;
        char *data = mmap(NULL, length, PROT_READ, MAP_SHARED, worker->reply, 0);
        if (data != MAP_FAILED) {
            bool ok = send_frame(transport, data, length);
            munmap(data, length);
            return ok;
        }
    }
    if (worker->publish) return true;
    char error[ID_BYTES + 128];
    int code = worker->cancelled ? worker->cancelled : -32603;
    const char *message = code == -32800 ? "request cancelled" : code == -32801 ? "content modified" :
                          "compilation worker failed";
    int n = snprintf(error, sizeof(error), "{\"jsonrpc\":\"2.0\",\"id\":%s,\"error\":{\"code\":%d,"
                     "\"message\":\"%s\"}}", worker->id, code, message);
    return n >= 0 && (size_t)n < sizeof(error) && send_frame(transport, error, (size_t)n);
}

static bool finish(Server *server, bool respond) {
    Worker *worker = server->workers;
    int status = 0;
    if (!respond && worker->pid > 0) kill(worker->pid, SIGKILL);
    bool ok = worker->pid > 0;
    while (ok && waitpid(worker->pid, &status, 0) < 0)
        if (errno != EINTR) ok = false;
    ok = ok && WIFEXITED(status) && !WEXITSTATUS(status);
    if (ok && !worker->cancelled && respond)
        server_stage_commit(server->session.stages, worker->stage, worker->epoch);
    bool sent = !respond || reply(server->input.transport, worker, ok);
    if (worker->signal >= 0) close(worker->signal);
    if (worker->reply >= 0) close(worker->reply);
    if (worker->stage >= 0) close(worker->stage);
    memmove(worker, worker + 1, --server->count * sizeof(*worker));
    return sent;
}

static bool identifier(char *out, const Json *id) {
    if (id && id->type == JSON_TEXT) {
        if (strlen(id->text) > 512) return false;
        Buffer encoded = {.data = (unsigned char *)out, .capacity = ID_BYTES - 1};
        json_quote(&encoded, id->text);
        out[encoded.size] = 0;
    } else if (id && id->type == JSON_INT) snprintf(out, ID_BYTES, "%lld", (long long)id->number);
    else memcpy(out, "null", 5);
    return true;
}

static void cancel(Server *server, const Request *request) {
    if (request->error || !request->method) return;
    const Json *cancelled = q_same(request->method, "$/cancelRequest") ? json_get(request->params, "id") : NULL;
    char id[ID_BYTES];
    if (!request->publish && (!cancelled || !identifier(id, cancelled))) return;
    for (unsigned i = 0; i < server->count; ++i) {
        Worker *worker = server->workers + i;
        if (worker->pid <= 0 || worker->cancelled) continue;
        if (request->publish && *worker->path && (!worker->publish || q_same(worker->path, request->path)))
            worker->cancelled = -32801;
        if (cancelled && q_same(worker->id, id)) worker->cancelled = -32800;
        if (worker->cancelled) kill(worker->pid, SIGKILL);
    }
}

static _Noreturn void run_worker(Server *server, Worker *worker, const Request *request, pid_t parent) {
    signal(SIGTERM, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    signal(SIGALRM, SIG_DFL);
    if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent) _exit(1);
    alarm(60);
    if (server->socket >= 0) close(server->socket);
    close(worker->signal);
    close(STDIN_FILENO);
    close(STDOUT_FILENO);
    server_stage_enter(server->session.stages, worker->stage);
    Buffer out = server_response(&server->session, request);
    _exit(send_bytes(worker->reply, out.data, out.size) ? 0 : 1);
}

static void start(Server *server, const Request *request) {
    cancel(server, request);
    if (request->clear) server_clear_stages(server->session.stages);
    if (request->ignore) return;
    Worker *worker = server->workers + server->count++;
    *worker = (Worker){.signal = -1, .reply = -1, .stage = -1, .publish = request->publish};
    bool proposed = json_get(request->params, "patch") || json_get(request->params, "text") ||
                    json_get(request->params, "files");
    worker->exclusive = !request->lsp && !(proposed && request->method && q_same(request->method, "check"));
    if (server->session.workspace.count && *request->path && !request->error && !request->clear &&
        (!proposed || request->uri)) {
        worker->epoch = server_epoch(server->session.stages);
        worker->stage = server_stage_open();
    }
    if (request->uri || (request->method && q_same(request->method, "workspace/symbol")))
        memcpy(worker->path, request->path, strlen(request->path) + 1);
    if (!identifier(worker->id, request->id)) memcpy(worker->id, "null", 5);
    worker->reply = memfd_create("qs-response", MFD_CLOEXEC);
    int signals[2];
    if (worker->reply < 0 || pipe2(signals, O_CLOEXEC)) return;
    worker->signal = signals[0];
    server->session.cache = server_stats(server->store);
    server->session.cache.snapshots = server_stage_count(server->session.stages);
    pid_t parent = getpid();
    worker->pid = fork();
    if (!worker->pid) run_worker(server, worker, request, parent);
    close(signals[1]);
}

static bool accepts(const Server *server) {
    if (server->session.exit_requested || server->count == WORKERS) return false;
    return !server->count || !server->workers[server->count - 1].exclusive;
}

static bool process(Server *server) {
    Input *input = &server->input;
    while (!stopping) {
        server_drain(server->store, server->socket);
        while (accepts(server)) {
            Frame frame;
            if (!next_frame(input, &frame)) return false;
            if (!frame.data) break;
            JsonDoc document;
            json_parse(&document, frame.data, frame.length);
            Request request = prepare_request(&server->session, &document, input->transport == LSP);
            start(server, &request);
            json_free(&document);
        }
        if (!server->count && (server->session.exit_requested || input->eof)) break;
        if (server->count && server->workers[0].pid <= 0) {
            if (!finish(server, true)) return false;
            continue;
        }
        bool can_read = !input->eof && input->transport != DAEMON && accepts(server);
        struct pollfd ready[] = {
            {server->socket, POLLIN, 0},
            {can_read ? STDIN_FILENO : -1, POLLIN, 0},
            {server->count ? server->workers[0].signal : -1, POLLIN, 0}
        };
        int status = poll(ready, 3, 1000);
        if (status < 0 && errno == EINTR) continue;
        if (status < 0 || ready[0].revents & (POLLERR | POLLHUP | POLLNVAL)) return false;
        if (ready[1].revents && !read_input(input)) return false;
        if (ready[2].revents && !finish(server, true)) return false;
    }
    return true;
}

static void options(Server *server, Program *program, int argc, char **argv) {
    const char *root = NULL;
    bool jobs_set = false;
    server->session.jobs = program->jobs;
    for (int i = 2; i < argc; ++i) {
        const char *arg = argv[i];
        if (!strncmp(arg, "-j", 2)) {
            if (jobs_set) fatal("duplicate worker count");
            server->session.jobs = worker_count(argc, argv, &i);
            jobs_set = true;
        } else if (q_same(arg, "--root") && !root && i + 1 < argc) root = argv[++i];
        else if (q_same(arg, "--file") && !server->session.entry && i + 1 < argc)
            server->session.entry = argv[++i];
        else if (q_same(arg, "--lsp") || q_same(arg, "--json") || q_same(arg, "--daemon")) {
            if (server->input.transport != AUTO) fatal("expected one server transport");
            server->input.transport = q_same(arg, "--lsp") ? LSP : q_same(arg, "--daemon") ? DAEMON : JSON_LINES;
        } else fatal("invalid serve option '%s'", arg);
    }
    if (!server->session.entry) server->session.entry = "main.q";
    if (!workspace_root(&server->session.workspace, root ? root : ".")) fatal("invalid server root");
}

int serve(Program *program, int argc, char **argv) {
    Server server = {0};
    options(&server, program, argc, argv);
    cache_open(program, server.session.workspace.root, "server");
    if (!program->cache) fatal("server requires a private compiler cache");
    server.session.stages = server_stages(program->cache);
    server.socket = server_listen(program->cache);
    if (server.socket < 0) {
        if ((errno != EADDRINUSE && errno != EPERM && errno != EACCES && errno != EAFNOSUPPORT) ||
            server.input.transport == DAEMON) fatal("cannot start compiler server: %s", strerror(errno));
        server.session.cache_mode = errno == EADDRINUSE ? "peer" : "disk";
    } else {
        server.store = server_store(program->cache, &server.session.workspace, server.session.stages);
        server.session.cache_mode = "unix";
    }
    struct sigaction action = {.sa_handler = interrupt};
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) || sigaction(SIGTERM, &action, NULL) || signal(SIGPIPE, SIG_IGN) == SIG_ERR)
        fatal("cannot install compiler server signals");
    bool ok = process(&server);
    while (server.count) finish(&server, false);
    if (server.store) server_dispose(server.store);
    else server_clear_stages(server.session.stages);
    if (server.socket >= 0) close(server.socket);
    free(server.input.data);
    workspace_free(&server.session.workspace);
    if (!ok && !stopping) fatal("invalid or interrupted compiler server stream");
    return server.input.transport == LSP && server.session.exit_requested && !server.session.shutdown;
}
