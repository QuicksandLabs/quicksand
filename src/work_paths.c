#include "work.h"
#include "notebook.h"
#include "server_workspace.h"
#include "source_queue.h"
#include <stdlib.h>

typedef struct WorkDirectory {
    const char *path;
    unsigned markers;
    struct WorkDirectory *owner;
    struct WorkDirectory *next;
} WorkDirectory;

typedef struct WorkScope {
    const char *root, *entry;
    WorkDirectory **buckets;
    size_t capacity, count;
} WorkScope;

static const char *workspace_of(Program *program, const char *entry) {
    return program->work_root ? program->work_root : work_default(entry);
}

const char *import_root(Program *program) {
    return program->scope ? program->scope->root : program->work_root;
}

static WorkScope *scope_of(Program *program, const char *entry) {
    if (!program->scope) {
        WorkScope *scope = program->scope = allocate(sizeof(WorkScope));
        scope->entry = entry;
        scope->root = workspace_of(program, entry);
    }
    return program->scope;
}

static size_t position(WorkScope *scope, const char *path) {
    uint64_t h = UINT64_C(14695981039346656037);
    while (*path) h = (h ^ (unsigned char)*path++) * UINT64_C(1099511628211);
    return (h ^ (h >> 32)) & (scope->capacity - 1);
}

static void grow(WorkScope *scope) {
    size_t n = scope->capacity;
    WorkDirectory **old = scope->buckets;
    scope->capacity = n ? n * 2 : 32;
    scope->buckets = allocate(scope->capacity * sizeof(WorkDirectory *));
    for (size_t i = 0; i < n; ++i) {
        for (WorkDirectory *d = old[i]; d;) {
            WorkDirectory *next = d->next;
            size_t bucket = position(scope, d->path);
            d->next = scope->buckets[bucket];
            scope->buckets[bucket] = d;
            d = next;
        }
    }
}

static WorkDirectory *directory(WorkScope *scope, const char *path, Token *site, unsigned depth) {
    if (depth > WORK_DEPTH) error(site, "workspace directory nesting exceeds %u", WORK_DEPTH);
    if (scope->count == scope->capacity) grow(scope);
    size_t bucket = position(scope, path);
    for (WorkDirectory *d = scope->buckets[bucket]; d; d = d->next)
        if (!strcmp(path, d->path)) return d;
    if (++scope->count > WORK_ENTRIES) error(site, "too many workspace directories");
    unsigned markers = work_markers(path);
    bool root = !strcmp(path, scope->root);
    if (markers & MEMBER_ERROR) error(site, "cannot determine project ownership of '%s'", path);
    if (!root && (markers & MEMBER_NESTED)) error(site, "import crosses a nested repository at '%s'", path);
    unsigned kind = markers & (MEMBER_APP | MEMBER_LIBRARY | MEMBER_DUNE);
    if (kind & (kind - 1)) error(site, "conflicting entry points in '%s'", path);
    WorkDirectory *d = allocate(sizeof(WorkDirectory));
    d->path = path;
    d->markers = markers;
    d->next = scope->buckets[bucket];
    scope->buckets[bucket] = d;
    WorkDirectory *parent = root ? NULL : directory(scope, work_parent(path), site, depth + 1);
    d->owner = !parent || kind ? d : parent->owner;
    return d;
}

static WorkDirectory *owner(WorkScope *scope, const char *path, Token *site) {
    if (!work_inside(scope->root, path) || !strcmp(scope->root, path))
        error(site, "import outside the workspace: '%s'", path);
    return directory(scope, work_parent(path), site, 0)->owner;
}

static const char *member_name(Token *site) {
    return site && !strncmp(site->text, "workspace:", 10) ? site->text + 10 : NULL;
}

bool work_dependency(Program *program, const char *path, Token *site) {
    WorkScope *scope = program->scope;
    return site && owner(scope, scope->entry, site) != owner(scope, path, site);
}

static void validate_member(Token *site, const char *name) {
    if (!strcmp(name, ".")) return;
    for (const char *p = name;;) {
        size_t length = strcspn(p, "/");
        if (length > NAME_MAX || work_skip(p, length)) error(site, "invalid workspace member '%s'", name);
        for (size_t j = 0; j < length; ++j)
            if ((unsigned char)p[j] < ' ' || p[j] == '\\' || p[j] == ':' || p[j] == 127)
                error(site, "invalid workspace member '%s'", name);
        p += length;
        if (!*p) return;
        ++p;
    }
}

char *import_path(Program *program, Token *site) {
    if (memchr(site->text, 0, site->length)) error(site, "NUL in import path");
    if (site->length >= PATH_MAX) error(site, "import path is too long");
    const char *name = member_name(site);
    if (name) {
        validate_member(site, name);
        WorkScope *scope = scope_of(program, site->source->path);
        const char *member = !strcmp(name, ".") ? scope->root : work_join(scope->root, name);
        return work_join(member, "lib.q");
    }
    if (site->length < 3 || strcmp(site->text + site->length - 2, ".q")) error(site, "expected a .q file");
    if (*site->text == '/') return site->text;
    return work_join(work_parent(site->source->path), site->text);
}

char *resolve_source(Program *program, char *requested, Token *site) {
    const char *member = member_name(site);
    char *file = planned_path(program, site);
    if (!file) {
        char *canonical = source_path(requested, site);
        if (!canonical) {
            if (member) error(site, "cannot resolve workspace library '%s', expected '%s'", member, requested);
            error(site, "cannot resolve '%s'", requested);
        }
        file = slice(canonical, strlen(canonical));
        free(canonical);
    }
    if (notebook_path(requested) != notebook_path(file))
        error(site, "source symlink cannot change notebook format");
    if (!site) {
        if (program->work_root && !work_inside(program->work_root, file))
            error(NULL, "source outside the workspace: '%s'", file);
        return file;
    }
    WorkScope *scope = scope_of(program, site->source->path);
    WorkDirectory *from = owner(scope, site->source->path, site);
    if (member && strcmp(file, requested))
        error(site, "workspace library '%s' must not traverse a symlink", member);
    WorkDirectory *to = owner(scope, file, site);
    if (member) {
        if (!(to->markers & MEMBER_LIBRARY) || strcmp(to->path, work_parent(file)))
            error(site, "cannot resolve workspace library '%s', expected '%s'", member, requested);
    } else if (from != to) {
        error(site, "ordinary import crosses project boundary from '%s' to '%s'", from->path, to->path);
    }
    return file;
}

void save_owners(Program *program, Buffer *out) {
    WorkScope *scope = program->scope;
    if (!scope || !scope->count) fatal("missing workspace ownership evidence");
    put_string(out, scope->root);
    put_string(out, scope->entry);
    put_number(out, scope->count);
    for (size_t i = 0; i < scope->capacity; ++i) {
        for (WorkDirectory *d = scope->buckets[i]; d; d = d->next) {
            put_string(out, d->path);
            put_number(out, d->markers);
        }
    }
}

bool current_owners(Program *program, Reader *r) {
    const char *root = read_string(r);
    const char *entry = read_string(r);
    size_t n = read_number(r, WORK_ENTRIES);
    if (r->invalid || !n || *root != '/' || *entry != '/' || !work_inside(root, entry) ||
        strcmp(root, workspace_of(program, entry))) return false;
    for (size_t i = 0; i < n; ++i) {
        const char *path = read_string(r);
        unsigned markers = (unsigned)read_number(r, MEMBER_ERROR - 1);
        if (r->invalid || !work_inside(root, path) || markers != work_markers(path)) return false;
    }
    return true;
}
