#define _GNU_SOURCE
#include "notebook.h"
#include "explicit_data.h"
#include "pipeline.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    char *path;
    char cell[4096], reviewed[65];
    unsigned jobs;
} Editor;

static bool line(Buffer *text, size_t capacity) {
    text->size = 0;
    for (;;) {
        unsigned char c;
        ssize_t n = read(STDIN_FILENO, &c, 1);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) fatal("cannot read notebook command");
        if (!n && !text->size) return false;
        if (!n || c == '\n') break;
        if (!c || text->size >= capacity) fatal("invalid or oversized notebook line");
        append(text, &c, 1);
    }
    if (text->size && text->data[text->size - 1] == '\r') --text->size;
    append(text, "", 1);
    --text->size;
    return true;
}

static NotebookCell *find_cell(Source *source, const char *name) {
    notebook_open(source);
    for (unsigned i = 0; i < source->book->count; ++i) {
        NotebookCell *cell = source->book->cells + i;
        if (!strcmp(cell->name, name)) return cell;
    }
    fatal("unknown notebook cell '%s'", name);
}

static void show(Editor *editor, const char *name) {
    Source *source = allocate(sizeof(Source));
    *source = read_source(editor->path);
    NotebookCell *cell = find_cell(source, name);
    for (unsigned pos = cell->start; pos < cell->end; ++pos) {
        unsigned char c = (unsigned char)source->bytes[pos];
        if (c == '\r') continue;
        if ((c < 32 && c != '\t' && c != '\n') || c == 127) printf("\\x%02x", (unsigned)c);
        else putchar(c);
    }
}

static void edit(Editor *editor, const char *name) {
    ExplicitProject *project = allocate(sizeof(ExplicitProject));
    project->options.output = EXPLICIT_WRITE;
    explicit_load(project, editor->path, false);
    if (project->count != 1 || !project->files->selected || !notebook_path(project->files->path))
        fatal("expected a single notebook");
    ExplicitFile *file = project->files;
    Source *source = allocate(sizeof(Source));
    *source = (Source){file->path, file->original, file->length, NULL};
    NotebookCell *cell = find_cell(source, name);
    Buffer out = {0};
    append(&out, file->original, cell->start);
    bool crlf = cell->start >= 2 && file->original[cell->start - 2] == '\r';
    puts("Enter replacement lines. Finish with a single dot. Double an initial dot to keep it.");
    fflush(stdout);
    Buffer text = {0};
    for (;;) {
        if (!line(&text, MAX_SOURCE)) fatal("incomplete cell edit");
        if (text.size == 1 && *text.data == '.') break;
        bool doubled = text.size > 1 && text.data[0] == '.' && text.data[1] == '.';
        append(&out, text.data + doubled, text.size - doubled);
        append(&out, crlf ? "\r\n" : "\n", 1 + crlf);
        if (out.size > MAX_SOURCE) fatal("edited notebook exceeds source limit");
    }
    size_t end = out.size;
    append(&out, file->original + cell->end, file->length - cell->end);
    if (out.size > MAX_SOURCE) fatal("edited notebook exceeds source limit");
    file->length = out.size;
    append(&out, "", 1);
    file->source = (char *)out.data;
    Source *proposed = allocate(sizeof(Source));
    *proposed = (Source){file->path, file->source, file->length, NULL};
    NotebookCell *replacement = find_cell(proposed, name);
    if (proposed->book->count != source->book->count || replacement->start != cell->start || replacement->end != end)
        fatal("edit changes notebook boundaries");
    Workspace *workspace = project->dependencies.root[0] ? &project->dependencies : &project->workspace;
    if (!workspace_update(workspace, file->path, file->source, NULL)) fatal("cannot prepare edited notebook");
    workspace_enter(workspace);
    Program *p = allocate(sizeof(Program));
    p->cpu = 3;
    p->jobs = editor->jobs;
    p->proof_budget = DEFAULT_PROOF_BUDGET;
    p->written_budget = DEFAULT_WRITTEN_BUDGET;
    p->no_cache = true;
    p->root = parse(p, file->path, NULL);
    analyze(p);
    finish_pool(p);
    workspace_enter(NULL);
    explicit_publish(project);
    puts("Saved. Previous outputs are stale.");
}

static void preview(Editor *editor, const char *name, int channel) {
    Program *p = allocate(sizeof(Program));
    p->cpu = 3;
    p->jobs = editor->jobs;
    p->proof_budget = DEFAULT_PROOF_BUDGET;
    p->written_budget = DEFAULT_WRITTEN_BUDGET;
    p->no_cache = p->testing = p->notebook_tests = true;
    p->root = parse(p, editor->path, NULL);
    NotebookRun run_options = {.plan = true, .cell = name};
    if (notebook_select(p, &run_options) || !run_options.reviewed) fatal("cannot review notebook");
    ssize_t sent;
    do sent = write(channel, run_options.reviewed, 64); while (sent < 0 && errno == EINTR);
    if (sent != 64) fatal("cannot record notebook plan");
}

static _Noreturn void execute(Editor *editor, const char *effects) {
    if (!editor->reviewed[0]) fatal("review a plan before running");
    if (!isatty(STDIN_FILENO)) {
        int empty = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (empty < 0 || dup2(empty, STDIN_FILENO) < 0) fatal("cannot isolate notebook input");
        close(empty);
    }
    char *args[] = {"qs", "notebook", "run", editor->path, "--fresh", "--expect", editor->reviewed,
                    "--allow", (char *)(effects ? effects : "none"), "--cell", editor->cell, NULL};
    if (!editor->cell[0]) args[9] = NULL;
    execv("/proc/self/exe", args);
    fatal("cannot start notebook run");
}

static _Noreturn void action(Editor *editor, const char *command, const char *arg, int channel, pid_t parent) {
    if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent) _exit(2);
    Failure *failure = allocate(sizeof(Failure));
    catch_errors(failure);
    if (setjmp(failure->resume)) {
        Token *t = &failure->location;
        if (t->source) fprintf(stderr, "%s:%u:%u: ", t->source->path, t->line, t->column);
        else fputs("qs: ", stderr);
        fprintf(stderr, "error: %s\n", failure->message);
        _exit(1);
    }
    if (!strcmp(command, "run")) execute(editor, arg);
    if (!strcmp(command, "plan")) preview(editor, arg, channel);
    else if (!strcmp(command, "show")) show(editor, arg);
    else edit(editor, arg);
    _exit(fflush(stdout) ? 1 : 0);
}

static bool dispatch(Editor *editor, const char *command, const char *arg) {
    int channel[2];
    if (pipe2(channel, O_CLOEXEC)) fatal("cannot open notebook command channel");
    fflush(stdout);
    pid_t parent = getpid();
    pid_t child = fork();
    if (!child) {
        close(channel[0]);
        action(editor, command, arg, channel[1], parent);
    }
    close(channel[1]);
    if (child < 0) fatal("cannot start notebook command");
    int status;
    while (waitpid(child, &status, 0) < 0)
        if (errno != EINTR) fatal("cannot wait for notebook command");
    bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    if (strcmp(command, "show")) editor->reviewed[0] = 0;
    if (ok && !strcmp(command, "plan")) {
        ssize_t count;
        do count = read(channel[0], editor->reviewed, 64); while (count < 0 && errno == EINTR);
        if (count != 64) fatal("lost notebook plan");
        editor->reviewed[64] = 0;
        if (arg) memcpy(editor->cell, arg, strlen(arg) + 1);
        else editor->cell[0] = 0;
    }
    close(channel[0]);
    return ok;
}

int notebook_editor(Program *p, char *path) {
    Editor editor = {.path = path, .jobs = p->jobs};
    puts("Commands  plan [cell]  run [effects]  edit cell  show cell  restart  quit");
    bool ok = dispatch(&editor, "plan", NULL);
    Buffer input = {0};
    for (;;) {
        fputs("notebook> ", stdout);
        fflush(stdout);
        if (!line(&input, sizeof(editor.cell) - 1)) break;
        char *rest;
        char *command = strtok_r((char *)input.data, " \t", &rest);
        if (!command) continue;
        const char *arg = strtok_r(NULL, " \t", &rest);
        if (!strcmp(command, "quit") && !arg) break;
        if (!strcmp(command, "restart") && !arg) {
            editor.reviewed[0] = 0;
            puts("Restarted. Previous outputs are stale.");
            continue;
        }
        bool name = arg && notebook_name(arg);
        if (strtok_r(NULL, " \t", &rest) ||
            !((!strcmp(command, "plan") && (!arg || name)) || !strcmp(command, "run") ||
              ((!strcmp(command, "edit") || !strcmp(command, "show")) && name))) {
            fputs("qs: invalid notebook command\n", stderr);
            ok = false;
            continue;
        }
        ok = dispatch(&editor, command, arg);
        if (!ok && !strcmp(command, "edit") && !isatty(STDIN_FILENO)) break;
    }
    return !ok;
}
