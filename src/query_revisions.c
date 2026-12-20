#include "query_plan.h"
#include "incremental.h"
#include "revisions.h"
#include <stdlib.h>

enum { REVISION_BYTES = 128 << 20 };

static Workspace repository;

static void close_repository(void) {
    workspace_free(&repository);
}

static Buffer revision_index(Program *program, const char *path, const void *options) {
    (void)options;
    begin_incremental(program);
    program->root = parse(program, (char *)path, NULL);
    analyze(program);
    QueryIndex *index = query_index(program);
    for (Notice *n = program->notices; n; n = n->next) {
        Token *t = n->where;
        query_diagnostic(index, "warning", n->message, t->source->path, t->line, t->column);
    }
    Buffer bytes = query_snapshot(index);
    if (!bytes.size) fatal("historical query index exceeds the snapshot limit");
    return bytes;
}

static Digest revision_key(Program *program, const char *path, const char *commit) {
    Digest scope = cache_key(program, "revision-index");
    Hash hash = hash_start();
    hash_bytes(&hash, &scope, sizeof(scope));
    hash_string(&hash, path);
    hash_string(&hash, commit);
    hash_bytes(&hash, &program->warnings_as_errors, sizeof(program->warnings_as_errors));
    return hash_end(&hash);
}

static void resolve_names(QRevision *revisions, int count, const char *const *params) {
    for (QRevision *r = revisions; r; r = r->next) {
        if (r->parameter) {
            if (r->parameter > (unsigned)count) fatal("missing query parameter $%u", r->parameter);
            r->name = params[r->parameter - 1];
        }
        for (QRevision *prior = revisions; prior != r; prior = prior->next) {
            if (!q_same(prior->name, r->name)) continue;
            r->commit = prior->commit;
            break;
        }
        if (!r->commit) r->commit = revision_commit(&repository, r->name);
    }
}

void q_load_revisions(Program *program, const char *path, bool update,
                      QRevision *revisions, int count, const char *const *params) {
    if (atexit(close_repository)) fatal("cannot register Git workspace cleanup");
    revision_root(&repository);
    path = revision_entry(&repository, path);
    resolve_names(revisions, count, params);
    if (!update) workspace_enter(&repository);
    cache_open(program, repository.root, "query-history");
    size_t limit = REVISION_BYTES;
    for (QRevision *r = revisions; r; r = r->next) {
        for (QRevision *prior = revisions; prior != r; prior = prior->next) {
            if (!q_same(prior->commit, r->commit)) continue;
            r->index = prior->index;
            break;
        }
        if (r->index) continue;
        Digest key = revision_key(program, path, r->commit);
        Buffer bytes = cache_load(program, key);
        if (bytes.size > limit || memory_reserved() > (1024u << 20))
            fatal("historical indexes exceed the query memory limit");
        r->index = query_restore(bytes);
        if (!r->index) {
            if (!update) fatal("no saved query index for revision '%s'", r->name);
            bytes = revision_read(&repository, program, path, r->commit, limit, revision_index, NULL);
            r->index = query_restore(bytes);
            if (!r->index) fatal("invalid query snapshot for '%s'", r->name);
            cache_store(program, key, bytes);
        }
        limit -= bytes.size;
    }
    cache_close(program);
    close_repository();
}

QueryIndex *q_text_origin(QExecution *exec, const char *text) {
    uintptr_t value = (uintptr_t)text;
    for (QRevision *r = exec->revisions; r; r = r->next) {
        uintptr_t base = (uintptr_t)r->index->strings;
        if (value >= base && value - base < r->index->string_bytes) return r->index;
    }
    return exec->index;
}
