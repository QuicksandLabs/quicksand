#define _GNU_SOURCE
#include "notebook_plan.h"
#include "cache.h"
#include "pipeline.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned capability(const char *name, size_t length) {
    for (unsigned i = 0; i < EFFECT_COUNT; ++i) {
        const char *label = effect_name(i);
        if (strlen(label) == length && !memcmp(label, name, length)) return 1u << i;
    }
    fatal("unknown notebook capability '%.*s'", (int)length, name);
}

static const char *argument(int argc, char **argv, int *position) {
    const char *key = argv[*position], *eq = strchr(key, '=');
    const char *value = eq ? eq + 1 : ++*position < argc ? argv[*position] : NULL;
    if (!value || !*value || *value == '-') fatal("expected a value after %s", key);
    return value;
}

bool notebook_option(NotebookRun *run, int argc, char **argv, int *position) {
    const char *option = argv[*position];
    if (!strcmp(option, "--fresh")) return true;
    if (!strcmp(option, "--plan")) run->plan = true;
    else if (!strcmp(option, "--json")) run->json = true;
    else if (!strcmp(option, "--cell") || !strncmp(option, "--cell=", 7)) {
        if (run->cell) fatal("expected one notebook cell");
        run->cell = argument(argc, argv, position);
        if (!notebook_name(run->cell)) fatal("invalid cell name");
    } else if (!strcmp(option, "--expect") || !strncmp(option, "--expect=", 9)) {
        if (run->expect) fatal("duplicate notebook identity");
        run->expect = argument(argc, argv, position);
    } else if (!strcmp(option, "--bundle") || !strncmp(option, "--bundle=", 9)) {
        if (run->bundle) fatal("duplicate notebook output bundle");
        run->bundle = argument(argc, argv, position);
    } else if (!strcmp(option, "--allow") || !strncmp(option, "--allow=", 8)) {
        const char *names = argument(argc, argv, position);
        run->restricted = true;
        if (!strcmp(names, "none")) return true;
        for (;;) {
            size_t n = strcspn(names, ",");
            run->allowed |= capability(names, n);
            if (!names[n]) break;
            names += n + 1;
        }
    } else return false;
    return true;
}

static const char *identity(Program *p, const NotebookRun *run) {
    Hash hash = hash_start();
    hash_string(&hash, compiler_identity(p, false));
    hash_bytes(&hash, &p->cpu, sizeof(p->cpu));
    hash_bytes(&hash, &p->model, sizeof(p->model));
    hash_bytes(&hash, &p->numa_target, sizeof(p->numa_target));
    hash_bytes(&hash, &p->explicit_target, sizeof(p->explicit_target));
    hash_bytes(&hash, &p->proof_budget, sizeof(p->proof_budget));
    hash_bytes(&hash, &p->written_budget, sizeof(p->written_budget));
    hash_string(&hash, run->cell ? run->cell : "");
    for (Module *m = p->modules; m; m = m->next) {
        hash_string(&hash, m->source.path);
        hash_field(&hash, m->source.bytes, m->source.length);
    }
    return digest_hex(hash_end(&hash));
}

static void grants(unsigned effects, unsigned allowed) {
    unsigned external = effects & ~((1u << EFFECT_ALLOC) | (1u << EFFECT_PANIC));
    for (unsigned i = 0; i < EFFECT_COUNT; ++i)
        if (external & ~allowed & (1u << i))
            fatal("notebook run requires --allow %s, use --plan to review", effect_name(i));
}

void notebook_guard(Program *p, const NotebookRun *run) {
    if (!run->cell && !run->restricted && !run->bundle) return;
    for (Instance *i = p->instances; i; i = i->next) {
        if (i != p->main && !i->external_variant && !(i->function->test && i->reachable)) continue;
        if (run->cell || run->restricted) grants(i->effects, run->allowed);
        unsigned live = i->effects & ~((1u << EFFECT_ALLOC) | (1u << EFFECT_PANIC) | (1u << EFFECT_WRITE));
        if (run->bundle && (live || i->reads_cpu))
            fatal("notebook bundles cannot record live inputs, CPU introspection or nondeterministic effects");
    }
}

static void notices(Program *p) {
    for (Notice *n = p->notices; n; n = n->next) {
        Token *site = n->where;
        fprintf(stderr, "%s:%u:%u: warning: %s\n", site->source->path, site->line, site->column, n->message);
    }
}

static void preflight(Program *p, CellPlan *plan) {
    p->querying = true;
    bool strict = p->warnings_as_errors;
    p->warnings_as_errors = false;
    analyze(p);
    finish_pool(p);
    notices(p);
    if (strict && p->warnings) fatal("warnings treated as errors");
    notebook_dependencies(plan, p);
}

static _Noreturn void select_child(Program *p, CellPlan *plan, unsigned allowed, int channel, pid_t parent) {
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
    preflight(p, plan);
    grants(plan->required, allowed);
    for (unsigned pos = 0; pos < plan->count;) {
        ssize_t sent = write(channel, plan->selected + pos, plan->count - pos);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) _exit(2);
        pos += (unsigned)sent;
    }
    _exit(0);
}

static bool preflight_child(Program *p, CellPlan *plan, unsigned allowed) {
    int channel[2];
    if (pipe2(channel, O_CLOEXEC)) fatal("cannot open notebook plan channel");
    pid_t parent = getpid();
    pid_t child = fork();
    if (!child) {
        close(channel[0]);
        select_child(p, plan, allowed, channel[1], parent);
    }
    close(channel[1]);
    if (child < 0) {
        close(channel[0]);
        fatal("cannot start notebook checker");
    }
    unsigned count = p->root->source.book->count, pos = 0;
    plan->selected = allocate(count);
    while (pos < count) {
        ssize_t got = read(channel[0], plan->selected + pos, count - pos);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        pos += (unsigned)got;
    }
    close(channel[0]);
    int status;
    while (waitpid(child, &status, 0) < 0)
        if (errno != EINTR) fatal("cannot wait for notebook checker");
    if (WIFEXITED(status) && WEXITSTATUS(status) == 1) return false;
    if (!WIFEXITED(status) || WEXITSTATUS(status) || pos != count) fatal("notebook checker failed");
    return true;
}

static void select_statements(Program *p, CellPlan *plan) {
    Source *source = &p->root->source;
    Notebook *book = source->book;
    book->selected = plan->target;
    for (Function *f = p->root->functions; f; f = f->next) {
        if (!f->implicit) continue;
        Node **cursor = &f->body->a;
        while (*cursor) {
            Node *n = *cursor;
            NotebookCell *owner = notebook_cell(source, n->token->start);
            if (!owner || n->token->source != source) fatal("invalid notebook statement origin");
            if (plan->selected[owner - book->cells]) cursor = &n->next;
            else *cursor = n->next;
        }
    }
    p->querying = true;
    p->warnings_as_errors = false;
}

int notebook_select(Program *p, NotebookRun *run) {
    Notebook *book = p->root->source.book;
    if (!book) fatal("expected a .q.md notebook");
    if (!run->cell && !run->plan && !run->expect) return -1;
    CellPlan plan = {0};
    if (run->cell) {
        for (unsigned i = 0; i < book->count; ++i)
            if (!strcmp(run->cell, book->cells[i].name)) plan.target = book->cells + i;
        if (!plan.target) fatal("unknown notebook cell '%s'", run->cell);
    }
    const char *key = run->expect || run->plan ? identity(p, run) : NULL;
    if (run->expect && strcmp(key, run->expect)) fatal("stale notebook plan, review a new --plan");
    if (run->plan) {
        preflight(p, &plan);
        notebook_report(&plan, key, run->json);
        run->reviewed = key;
        return 0;
    }
    if (!run->cell) return -1;
    if (!preflight_child(p, &plan, run->allowed)) return 1;
    select_statements(p, &plan);
    return -1;
}
