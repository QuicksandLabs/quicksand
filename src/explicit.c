#define _GNU_SOURCE
#include "explicit_data.h"
#include "work.h"
#include "incremental.h"
#include "pipeline.h"
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

typedef enum { ANNOTATE, EXPLAIN, RECHECK } Phase;

static ExplicitProject *active;

static const char *argument(int argc, char **argv, int *position, const char *option) {
    const char *value = argv[*position] + strlen(option);
    if (*value == '=') ++value;
    else if (*position + 1 < argc) value = argv[++*position];
    if (!*value || *value == '-') fatal("expected an argument to %s", option);
    return value;
}

bool explicit_option(ExplicitOptions *options, int argc, char **argv, int *position) {
    const char *name = argv[*position];
    if (!strcmp(name, "--level") || !strncmp(name, "--level=", 8)) {
        static const char *const levels[] = {"types", "bindings", "effects", "ownership", "all"};
        if (options->level) fatal("duplicate explicit level");
        const char *value = argument(argc, argv, position, "--level");
        for (unsigned i = 0; i < 5; ++i)
            if (!strcmp(value, levels[i]) || (!value[1] && value[0] == '1' + (int)i)) options->level = i + 1;
        if (!options->level) fatal("expected an explicit level from 1 to 5 or types, bindings, effects, ownership, all");
        return true;
    }
    if (!strcmp(name, "--observed") || !strcmp(name, "--constraints")) {
        if (options->policy) fatal("--observed and --constraints are mutually exclusive");
        options->policy = !strcmp(name, "--observed") ? INFER_OBSERVED : INFER_CONSTRAINTS;
        return true;
    }
    ExplicitOutput output;
    if (!strcmp(name, "--out") || !strncmp(name, "--out=", 6)) output = EXPLICIT_EXPORT;
    else if (!strcmp(name, "--diff")) output = EXPLICIT_DIFF;
    else if (!strcmp(name, "--write")) output = EXPLICIT_WRITE;
    else return false;
    if (options->output) fatal("--diff, --out and --write are mutually exclusive");
    options->output = output;
    if (output == EXPLICIT_EXPORT) options->out = argument(argc, argv, position, "--out");
    return true;
}

static ExplicitFile *find_input(const char *path) {
    for (size_t i = 0; i < active->count; ++i) {
        ExplicitFile *file = active->files + i;
        if (!file->asset && !strcmp(file->path, path)) return file;
    }
    return NULL;
}

static Source load_input(const char *path) {
    ExplicitFile *file = find_input(path);
    if (!file) {
        if (active->options.out) fatal("cannot export unresolved project dependency '%s'", path);
        const char *root = active->workspace.root;
        file = explicit_import(active, work_inside(root, path) ? path + strlen(root) + 1 : path);
    }
    return (Source){file->path, file->source, file->length, NULL};
}

static void location(Token *site) {
    if (!site->source) return;
    fprintf(stderr, "%s:%u:%u: ", site->source->path, site->line, site->column);
}

static void warnings(Program *program) {
    for (Notice *n = program->notices; n; n = n->next) {
        location(n->where);
        fprintf(stderr, "warning: %s\n", n->message);
    }
}

static Buffer inspect_source(Program *program, ExplicitProject *project, Phase phase, Digest expected) {
    active = project;
    Workspace *view = project->dependencies.root[0] ? &project->dependencies : &project->workspace;
    view->read_snapshot = load_input;
    workspace_enter(view);
    program->no_cache = true;
    program->querying = true;
    begin_incremental(program);
    program->root = parse(program, project->entry, NULL);
    for (size_t i = 0; i < project->count; ++i)
        if (project->files[i].selected) parse(program, project->files[i].path, NULL);
    analyze(program);
    if (phase == ANNOTATE && !project->omit_bindings) warnings(program);
    for (Module *m = program->modules; m; m = m->next) {
        ExplicitFile *file = find_input(m->source.path);
        if (!file) fatal("lost explicit source for '%s'", m->source.path);
        file->module = m;
        if (file->selected) explicit_validate(file);
    }
    bool detailed = phase != RECHECK && !project->omit_bindings && project->options.level >= 2;
    Digest actual = explicit_identity(program, detailed ? project : NULL);
    Buffer result = {0};
    append(&result, actual.bytes, sizeof(actual.bytes));
    if (detailed) put_blob(&result, project->checks, project->check_count * sizeof(Digest));
    if (phase != ANNOTATE && !same_digest(expected, actual)) {
        if (phase == EXPLAIN && !project->minimal) return result;
        fatal("annotations would change the checked program");
    }
    if (phase != RECHECK) explicit_edits(project, program, phase == EXPLAIN);
    put_number(&result, project->count);
    for (size_t i = 0; i < project->count; ++i) {
        ExplicitFile *file = project->files + i;
        put_string(&result, file->dependency ? file->path : file->name);
        Digest input = digest(file->source, file->length);
        append(&result, input.bytes, sizeof(input.bytes));
        if (file->selected && phase != RECHECK) {
            Buffer output = explicit_edited(file);
            put_blob(&result, output.data, output.size);
        }
    }
    return result;
}

static _Noreturn void worker(Program *program, ExplicitProject *project, Phase phase, Digest expected,
                             pid_t parent, int fd, bool quiet) {
    if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent) _exit(2);
    alarm(90);
    Failure *failure = allocate(sizeof(Failure));
    catch_errors(failure);
    if (setjmp(failure->resume)) {
        if (!quiet) {
            if (phase == ANNOTATE && program->warnings_as_errors) warnings(program);
            location(&failure->location);
            fprintf(stderr, "error: %s\n", failure->message);
        }
        _exit(1);
    }
    Buffer out = inspect_source(program, project, phase, expected);
    for (size_t p = 0; p < out.size;) {
        ssize_t n = write(fd, out.data + p, out.size - p);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) _exit(2);
        p += (size_t)n;
    }
    _exit(0);
}

static Digest next_digest(Reader *reader) {
    Digest result;
    const unsigned char *bytes = take_bytes(reader, sizeof(result.bytes));
    if (!bytes) fatal("incomplete explicit source check");
    memcpy(result.bytes, bytes, sizeof(result.bytes));
    return result;
}

static bool check(Program *program, ExplicitProject *project, Phase phase, Digest *identity, bool quiet) {
    int fd = memfd_create("qs-explicit", MFD_CLOEXEC);
    if (fd < 0) fatal("cannot allocate explicit source snapshot");
    pid_t parent = getpid(), pid = fork();
    if (pid < 0) fatal("cannot start explicit source check");
    if (!pid) worker(program, project, phase, *identity, parent, fd, quiet);
    int status;
    pid_t result;
    do result = waitpid(pid, &status, 0); while (result < 0 && errno == EINTR);
    if (result != pid || !WIFEXITED(status) || WEXITSTATUS(status) > 1) fatal("explicit source check interrupted");
    if (WEXITSTATUS(status)) {
        close(fd);
        return false;
    }
    struct stat st;
    if (fstat(fd, &st) || st.st_size < 1 || st.st_size > (128 << 20)) fatal("invalid explicit source snapshot");
    size_t size = (size_t)st.st_size;
    void *data = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (data == MAP_FAILED) fatal("cannot map explicit source snapshot");
    Reader r = {.data = data, .left = size};
    Digest actual = next_digest(&r);
    bool changed = phase != ANNOTATE && !same_digest(actual, *identity);
    if (phase == ANNOTATE && project->omit_bindings && !same_digest(actual, *identity))
        fatal("original program changed during explicit analysis");
    if (phase != RECHECK && !project->omit_bindings && project->options.level >= 2) {
        Buffer checks = read_blob(&r);
        if (r.invalid || checks.size % sizeof(Digest) || checks.size > MAX_INSTANCES * sizeof(Digest))
            fatal("invalid explicit declaration checks");
        unsigned n = (unsigned)(checks.size / sizeof(Digest));
        if (phase == ANNOTATE) {
            project->check_count = n;
            project->checks = allocate(checks.size);
            if (checks.size) memcpy(project->checks, checks.data, checks.size);
        } else if (changed && n == project->check_count && n) {
            bool *conflicts = allocate(n * sizeof(bool));
            unsigned affected = 0;
            for (unsigned j = 0; j < n; ++j) {
                conflicts[j] = memcmp(project->checks + j, checks.data + j * sizeof(Digest), sizeof(Digest)) != 0;
                affected += conflicts[j];
            }
            if (affected && affected < n) project->conflicts = conflicts;
        }
    }
    if (changed) {
        if (phase != EXPLAIN || project->minimal || !finished(&r)) fatal("explicit source check disagrees");
        munmap(data, size);
        return false;
    }
    *identity = actual;
    size_t count = read_number(&r, 4096);
    if (count < project->count || (phase != ANNOTATE && count != project->count))
        fatal("project membership changed during explicit analysis");
    size_t total = 0;
    for (size_t i = 0; i < count; ++i) {
        const char *name = read_string(&r);
        if (i == project->count) explicit_import(project, name);
        ExplicitFile *file = project->files + i;
        if (strcmp(name, file->dependency ? file->path : file->name)) fatal("source snapshot path mismatch");
        Digest original = next_digest(&r);
        if (!same_digest(original, digest(file->source, file->length))) fatal("project changed while checking '%s'", name);
        if (file->selected && phase != RECHECK) {
            Buffer proposed = read_blob(&r);
            if (r.invalid || proposed.size > MAX_SOURCE) fatal("invalid explicit source proposal");
            if (proposed.size != file->length || (proposed.size && memcmp(file->source, proposed.data, proposed.size)))
                file->source = slice((const char *)proposed.data, proposed.size);
            file->length = proposed.size;
        }
        if (file->length > WORKSPACE_BYTES - total) fatal("annotated project exceeds size limit");
        total += file->length;
    }
    if (!finished(&r)) fatal("malformed explicit source snapshot");
    munmap(data, size);
    return true;
}

int explicit_source(Program *program, const char *path, ExplicitOptions *options) {
    if (!options->level) options->level = 1;
    ExplicitProject *project = allocate(sizeof(ExplicitProject));
    project->options = *options;
    explicit_load(project, path, program->library);
    const char *root = program->work_root ? program->work_root : work_default(project->entry);
    if (!program->work_root && !work_inside(root, project->workspace.root)) root = project->workspace.root;
    if (strcmp(root, project->workspace.root)) {
        if (!work_inside(root, project->workspace.root) || !workspace_root(&project->dependencies, root))
            fatal("invalid workspace root for explicit sources");
        project->dependencies.readonly = true;
    }
    Digest identity = {0};
    for (;;) {
        if (!check(program, project, ANNOTATE, &identity, false)) return 1;
        if (check(program, project, EXPLAIN, &identity, !project->minimal)) break;
        if (project->minimal) return 1;
        if (project->omit_bindings && project->conflicts) project->conflicts = NULL;
        else project->minimal = project->omit_bindings || options->level == 1;
        project->omit_bindings = true;
        for (size_t i = 0; i < project->count; ++i) {
            ExplicitFile *file = project->files + i;
            file->source = file->original;
            file->length = (size_t)file->pin.st_size;
        }
    }
    if (project->omit_bindings)
        fprintf(stderr, "keeping inference where explicit restrictions would change the checked program\n");
    if (!check(program, project, RECHECK, &identity, false)) return 1;
    if (options->policy == INFER_OBSERVED)
        fprintf(stderr, "observed parameter types restrict future calls to the selected build\n");
    if (options->policy == INFER_CONSTRAINTS)
        fprintf(stderr, "inferred parameter requirements become checked restrictions on future calls\n");
    fprintf(stderr, "rechecked explicit source for this build (unverified)\n");
    explicit_publish(project);
    workspace_free(&project->dependencies);
    workspace_free(&project->workspace);
    return 0;
}
