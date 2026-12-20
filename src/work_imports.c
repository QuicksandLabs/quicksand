#include "work_tree.h"
#include "pipeline.h"
#include <stdlib.h>

static WorkTree *history;

static unsigned historical_markers(const char *directory) {
    WorkMember *member = work_member(history, work_relative(history, directory));
    return member ? member->kind : 0;
}

static Source historical_source(const char *path) {
    WorkFile *file = work_file(history, path);
    if (!file || file->link) fatal("invalid historical source");
    return *work_source(history, file);
}

static void dependency(WorkTree *tree, WorkFile *from, WorkFile *to, Token *site) {
    if (!from->owner || !to->owner) error(site, "import outside a workspace member");
    if (from->owner == to->owner) return;
    if (tree->imports == tree->edge_capacity)
        tree->edges = work_expand(tree->edges, &tree->edge_capacity, sizeof(WorkEdge *), WORK_ENTRIES);
    WorkEdge *edge = allocate(sizeof(WorkEdge));
    *edge = (WorkEdge){from->owner, to->owner, from, site, to->owner->consumers};
    to->owner->consumers = edge;
    tree->edges[tree->imports++] = edge;
}

static void visit(WorkTree *tree, WorkFile *file, unsigned depth) {
    if (file->visited) return;
    file->reading = true;
    Source *source = work_source(tree, file);
    if (memchr(source->bytes, '#', source->length)) {
        if (memory_reserved() > (768u << 20)) fatal("workspace graph exceeds analysis budget");
        Tokens tokens = lex(source);
        Token *end = tokens.data + tokens.count - 1;
        for (Token *t = tokens.data; t < end; ++t) {
            if (!is(t, "#") || (!is(t + 1, "from") && !is(t + 1, "import"))) continue;
            Token *site = t + 2;
            if (is(site, "<")) {
                if (is(site + 1, "http")) {
                    if (tree->services == tree->service_capacity)
                        tree->http = work_expand(tree->http, &tree->service_capacity, sizeof(Token *), WORK_ENTRIES);
                    tree->http[tree->services++] = site + 1;
                }
                continue;
            }
            if (site->kind != STRING) error(site, "expected a local import path");
            char *requested = import_path(&tree->resolver, site);
            char *path = resolve_source(&tree->resolver, requested, site);
            WorkFile *to = work_file(tree, path);
            if (!to || to->link) error(site, "cannot resolve ordinary workspace source '%s'", site->text);
            if (to->reading) error(site, "cyclic import of '%s'", site->text);
            if (depth >= MAX_FILES) error(site, "too many imported files");
            dependency(tree, file, to, site);
            visit(tree, to, depth + 1);
        }
    }
    file->visited = true;
    file->reading = false;
}

static int compare_edges(const void *a, const void *b) {
    const WorkEdge *x = *(WorkEdge *const *)a, *y = *(WorkEdge *const *)b;
    int from = strcmp(x->from->name, y->from->name);
    if (from) return from;
    int to = strcmp(x->to->name, y->to->name);
    if (to) return to;
    int file = strcmp(x->file->name, y->file->name);
    if (file) return file;
    return (x->site->start > y->site->start) - (x->site->start < y->site->start);
}

static void scan(WorkTree *tree) {
    for (size_t i = 0; i < tree->projects; ++i) visit(tree, tree->members[i].entry, 1);
    for (size_t i = 0; i < tree->count; ++i) {
        WorkFile *file = tree->files + i;
        if (!file->owner || file->link || file->owner->kind != MEMBER_DUNE) continue;
        size_t n = strlen(file->name);
        if (n > 2 && !strcmp(file->name + n - 2, ".q")) visit(tree, file, 1);
    }
    if (tree->imports) qsort(tree->edges, tree->imports, sizeof(WorkEdge *), compare_edges);
}

void work_imports(WorkTree *tree) {
    if (!tree->historical) {
        scan(tree);
        return;
    }
    if (source_workspace()) fatal("workspace history unavailable while checking a source overlay");
    Workspace *workspace = allocate(sizeof(Workspace));
    memcpy(workspace->root, tree->root, strlen(tree->root) + 1);
    workspace->read_snapshot = historical_source;
    workspace->markers = historical_markers;
    history = tree;
    workspace_enter(workspace);
    Failure *failure = allocate(sizeof(Failure));
    Failure *outer = catch_errors(failure);
    if (setjmp(failure->resume)) {
        catch_errors(outer);
        workspace_enter(NULL);
        history = NULL;
        error(failure->location.source ? &failure->location : NULL, "%s", failure->message);
    }
    scan(tree);
    catch_errors(outer);
    workspace_enter(NULL);
    history = NULL;
}
