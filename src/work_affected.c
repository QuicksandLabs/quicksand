#include "work_tree.h"
#include "pipeline.h"

typedef struct {
    WorkMember **members;
    size_t count;
    const char *uncertain;
} Selection;

static void select_all(WorkTree *tree, const char *reason) {
    for (size_t i = 0; i < tree->projects; ++i)
        if (!tree->members[i].reason) tree->members[i].reason = reason;
}

static void select_member(Selection *selected, WorkMember *member, const char *reason) {
    if (member->reason) return;
    member->reason = reason;
    selected->members[selected->count++] = member;
}

static bool output(WorkFile *file) {
    if (!file || !file->owner || file->owner->kind != MEMBER_APP) return false;
    size_t n = strlen(file->name);
    const char *entry = file->owner->entry->name;
    return strlen(entry) == n + 2 && !memcmp(entry, file->name, n);
}

static bool same(WorkTree *before, WorkFile *old, WorkTree *tree, WorkFile *file) {
    if (output(old) || output(file)) return true;
    if (!old || !file || old->link != file->link) return false;
    if (!!old->owner != !!file->owner ||
        (old->owner && (old->owner->kind != file->owner->kind || strcmp(old->owner->name, file->owner->name))))
        return false;
    Source *a = work_source(before, old), *b = work_source(tree, file);
    return a->length == b->length && !memcmp(a->bytes, b->bytes, a->length);
}

static void change(Selection *selected, WorkFile *file, const char *event) {
    if (!file) return;
    if (!file->owner) {
        if (!selected->uncertain) selected->uncertain = format("unowned input %s was %s", file->name, event);
        return;
    }
    if (!file->owner->reason)
        select_member(selected, file->owner, format("%s input %s", event, file->name));
}

static void compare(WorkTree *before, WorkTree *tree, Selection *selected) {
    size_t i = 0, j = 0;
    while (i < before->count || j < tree->count) {
        WorkFile *a = i < before->count ? before->files + i : NULL;
        WorkFile *b = j < tree->count ? tree->files + j : NULL;
        int order = !a ? 1 : !b ? -1 : strcmp(a->name, b->name);
        if (order > 0) a = NULL;
        else ++i;
        if (order < 0) b = NULL;
        else ++j;
        if (same(before, a, tree, b)) continue;
        change(selected, a, b ? "changed" : "removed");
        change(selected, b, a ? "changed" : "added");
    }
}

static void expand(WorkTree *before, WorkTree *tree, Selection *selected) {
    if (selected->uncertain) {
        select_all(tree, selected->uncertain);
        return;
    }
    if (selected->count && (before->services || tree->services)) {
        select_all(tree, "HTTP contract dependencies need typed resolution");
        return;
    }
    for (size_t i = 0; i < tree->projects; ++i) {
        WorkMember *member = tree->members + i;
        member->other = work_member(before, member->name);
        if (member->other) member->other->other = member;
    }
    for (size_t i = 0; i < selected->count; ++i) {
        WorkMember *member = selected->members[i];
        if (member->other) select_member(selected, member->other, member->reason);
        for (WorkEdge *edge = member->consumers; edge; edge = edge->next) {
            if (edge->from->reason) continue;
            const char *reason = format("imports %s at %s:%u", member->name, edge->file->name, edge->site->line);
            select_member(selected, edge->from, reason);
        }
    }
}

void work_affected(WorkTree *tree, const char *since) {
    Workspace *repository = allocate(sizeof(Workspace));
    revision_at(repository, tree->root);
    const char *commit = revision_commit(repository, since);
    Failure *failure = allocate(sizeof(Failure));
    Failure *outer = catch_errors(failure);
    if (setjmp(failure->resume)) {
        catch_errors(outer);
        workspace_free(repository);
        select_all(tree, "workspace ownership or import history could not be established safely");
        return;
    }
    WorkTree *before = work_snapshot(tree->root, repository, commit);
    work_imports(before);
    work_imports(tree);
    Selection selected = {.members = allocate((tree->projects + before->projects) * sizeof(WorkMember *))};
    compare(before, tree, &selected);
    expand(before, tree, &selected);
    catch_errors(outer);
    workspace_free(repository);
}
