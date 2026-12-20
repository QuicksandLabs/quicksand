#include "incremental.h"
#include "pipeline.h"
#include "index.h"
#include "query_store.h"

enum { MAX_QUERY_RESULT = 256 << 10 };

static Digest answer_key(Digest request, Digest snapshot) {
    Hash hash = hash_start();
    hash_bytes(&hash, &request, sizeof(request));
    hash_bytes(&hash, &snapshot, sizeof(snapshot));
    return hash_end(&hash);
}

void save_query_result(Program *p, QueryMemo *memo, Buffer result) {
    if (!memo->publish || !result.size || result.size > MAX_QUERY_RESULT) return;
    Buffer bytes = {0};
    append(&bytes, "QSQR", 4);
    append(&bytes, result.data, result.size);
    cache_store(p, memo->key, bytes);
}

static QueryIndex *cached_index(Program *p, Buffer snapshot, QueryMemo *memo) {
    if (!snapshot.size) return NULL;
    Program cached = *p;
    Buffer stamp, header;
    if (!restore_result(&cached, &stamp, &header) || stamp.size != sizeof(Digest)) return NULL;
    Digest key = digest(snapshot.data, snapshot.size);
    if (memcmp(&key, stamp.data, sizeof(key))) return NULL;
    if (memo) {
        memo->key = answer_key(memo->request, key);
        Buffer output = cache_load(p, memo->key);
        if (output.size > 4 && output.size <= MAX_QUERY_RESULT + 4 && !memcmp(output.data, "QSQR", 4)) {
            if (!q_complete_index(p, snapshot)) return NULL;
            memo->output = (Buffer){.data = output.data + 4, .size = output.size - 4};
        }
    }
    QueryIndex *index = NULL;
    if (!memo || !memo->output.size) {
        index = q_load_index(p, snapshot);
        if (!index) return NULL;
        if (memo) memo->publish = true;
    }
    p->cache_hit = true;
    p->module_count = cached.module_count;
    return index;
}

static QueryIndex *build_index(Program *p, const char *path, Buffer previous, Digest slot, QueryMemo *memo) {
    Failure *failure = allocate(sizeof(Failure));
    Failure *outer = catch_errors(failure);
    if (setjmp(failure->resume)) {
        catch_errors(outer);
        finish_pool(p);
        QueryIndex *index = q_load_index(p, previous);
        if (!index) index = query_index(NULL);
        Token *t = &failure->location;
        query_diagnostic(index, "error", failure->message, t->source ? t->source->path : path, t->line, t->column);
        q_save_index(p, slot, index);
        return index;
    }
    uint64_t start = nanos();
    begin_incremental(p);
    p->root = parse(p, (char *)path, NULL);
    p->parsing_ns = nanos() - start;
    start = nanos();
    analyze(p);
    p->analysis_ns = nanos() - start;
    catch_errors(outer);
    QueryIndex *index = query_index(p);
    for (Notice *n = p->notices; n; n = n->next) {
        Token *t = n->where;
        query_diagnostic(index, "warning", n->message, t->source->path, t->line, t->column);
    }
    if (p->cache) {
        Buffer bytes = q_save_index(p, slot, index);
        if (bytes.size) {
            Digest key = digest(bytes.data, bytes.size);
            save_result(p, (Buffer){.data = key.bytes, .size = sizeof(key)}, (Buffer){0});
            if (memo) {
                memo->key = answer_key(memo->request, key);
                memo->publish = true;
            }
        }
    }
    return index;
}

QueryIndex *project_index(Program *p, const char *path, bool update, QueryMemo *memo) {
    Digest slot = cache_key(p, "query");
    Buffer snapshot = cache_load(p, slot);
    if (!update) {
        QueryIndex *index = q_load_index(p, snapshot);
        if (!index) fatal("no saved query index, run qs query without --no-update first");
        return index;
    }
    QueryIndex *index = cached_index(p, snapshot, memo);
    if (index || (memo && memo->output.size)) return index;
    return build_index(p, path, snapshot, slot, memo);
}
