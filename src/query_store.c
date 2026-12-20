#include "query_store.h"
#include "cache.h"
#include "pipeline.h"
#include "server.h"

enum { PACKAGE_VERSION = 1 };

typedef struct QueryStore {
    const QueryIndex *index;
    Digest scope;
    QBoundary *bounds;
    QSize *sizes;
    Digest *checksums;
    Buffer *buffers;
    CachePart *parts;
} QueryStore;

static QueryStore *store(Program *p, unsigned files) {
    QueryStore *s = allocate(sizeof(*s));
    s->scope = cache_key(p, "query-file");
    s->checksums = allocate(files * sizeof(Digest));
    s->buffers = allocate((files + 1) * sizeof(Buffer));
    p->query_store = s;
    return s;
}

static bool split_ranges(QueryStore *s, unsigned files) {
    const QueryIndex *index = s->index;
    s->bounds = allocate((files + 2) * sizeof(QBoundary));
    for (unsigned i = 0; i < files; ++i) {
        const char *path = q_get(&index->tables[QT_FILES], i, 0).data.text;
        for (unsigned t = 0; t < QT_COUNT; ++t) {
            if (t == QT_DIAGNOSTICS) continue;
            const QTable *table = &index->tables[t];
            unsigned row = s->bounds[i].rows[t];
            unsigned column = t == QT_SOURCES ? 0 : table->width - 6;
            while (row < table->count && q_same(path, q_get(table, row, column).data.text)) ++row;
            if ((t == QT_FILES || t == QT_SOURCES) && row != i + 1) return false;
            s->bounds[i + 1].rows[t] = row;
        }
    }
    for (unsigned t = 0; t < QT_COUNT; ++t) {
        unsigned count = index->tables[t].count;
        if (t != QT_DIAGNOSTICS && s->bounds[files].rows[t] != count) return false;
        s->bounds[files + 1].rows[t] = count;
    }
    return true;
}

static Digest file_key(QueryStore *s, unsigned i) {
    Hash hash = hash_start();
    hash_bytes(&hash, &s->scope, sizeof(Digest));
    hash_bytes(&hash, s->checksums + i, sizeof(Digest));
    return hash_end(&hash);
}

static void encode(Program *p, unsigned i) {
    QueryStore *s = p->query_store;
    s->buffers[i] = q_encode_range(s->index, s->bounds + i, s->bounds + i + 1, s->sizes + i);
}

static void prepare(Program *p, unsigned i) {
    QueryStore *s = p->query_store;
    Buffer b = s->buffers[i];
    Digest key = file_key(s, i);
    Buffer prior = cache_load_sized(p, key, b.size);
    if (!prior.size || memcmp(prior.data, b.data, b.size)) cache_prepare_part(p, s->parts + i, key, b);
}

static void load(Program *p, unsigned i) {
    QueryStore *s = p->query_store;
    Buffer b = cache_load_sized(p, file_key(s, i), s->buffers[i].size);
    if (b.size < sizeof(Digest) || memcmp(b.data + b.size - sizeof(Digest), s->checksums + i, sizeof(Digest)))
        b = (Buffer){0};
    s->buffers[i] = b;
}

static void cache_files(Program *p, unsigned files, IndexTask task) {
    if (cache_local(p)) parallel_indices(p, files, task);
    else for (unsigned i = 0; i < files; ++i) task(p, i);
}

static Buffer save_package(Program *p, Digest slot, const QueryIndex *index, unsigned files) {
    QueryStore *s = store(p, files);
    s->index = index;
    if (!split_ranges(s, files)) return (Buffer){0};
    s->sizes = allocate((files + 1) * sizeof(QSize));
    parallel_indices(p, files + 1, encode);
    QSize total = {0};
    for (unsigned i = 0; i <= files; ++i)
        if (!s->buffers[i].size || !q_combined(&total, s->sizes[i])) return (Buffer){0};
    Buffer package = {0};
    append(&package, "QSPK", 4);
    put_number(&package, PACKAGE_VERSION);
    put_number(&package, files);
    for (unsigned i = 0; i < files; ++i) {
        Buffer b = s->buffers[i];
        memcpy(s->checksums + i, b.data + b.size - sizeof(Digest), sizeof(Digest));
        put_number(&package, b.size);
        append(&package, s->checksums + i, sizeof(Digest));
    }
    Buffer diagnostics = s->buffers[files];
    if (package.size > Q_INDEX_BYTES - total.bytes) return (Buffer){0};
    append(&package, diagnostics.data, diagnostics.size);
    s->parts = allocate((files + 1) * sizeof(CachePart));
    cache_files(p, files, prepare);
    cache_prepare_part(p, s->parts + files, slot, package);
    cache_publish_parts(p, s->parts, files + 1);
    return package;
}

Buffer q_save_index(Program *p, Digest slot, const QueryIndex *index) {
    if (!p->cache) return (Buffer){0};
    unsigned files = index->tables[QT_FILES].count;
    if (files > 1 && files <= MAX_FILES && !snapshot_active()) {
        Buffer package = save_package(p, slot, index, files);
        p->query_store = NULL;
        if (package.size) return package;
    }
    Buffer snapshot = query_snapshot(index);
    cache_store(p, slot, snapshot);
    return snapshot;
}

static bool read_parts(Program *p, Buffer bytes, QueryIndex **result) {
    Reader r = reader(bytes);
    take_bytes(&r, 4);
    if (read_number(&r, PACKAGE_VERSION) != PACKAGE_VERSION) return false;
    unsigned files = (unsigned)read_number(&r, MAX_FILES);
    if (files < 2) return false;
    QueryStore *s = store(p, files);
    size_t limit = Q_INDEX_BYTES - bytes.size;
    for (unsigned i = 0; i < files; ++i) {
        size_t length = read_number(&r, limit);
        const unsigned char *checksum = take_bytes(&r, sizeof(Digest));
        if (!checksum || length < sizeof(Digest)) return false;
        memcpy(s->checksums + i, checksum, sizeof(Digest));
        s->buffers[i].size = length;
        limit -= length;
    }
    if (r.invalid || r.left < sizeof(Digest)) return false;
    s->buffers[files] = (Buffer){.data = (unsigned char *)r.data, .size = r.left};
    cache_files(p, files, load);
    for (unsigned i = 0; i < files; ++i)
        if (!s->buffers[i].size) return false;
    if (!result) return true;
    *result = q_decode_ranges(s->buffers, files + 1);
    return *result != NULL;
}

static bool read_index(Program *p, Buffer bytes, QueryIndex **result) {
    if (!bytes.data || bytes.size < 4 || bytes.size > Q_INDEX_BYTES) return false;
    if (!memcmp(bytes.data, "QSIX", 4)) {
        if (!result) return true;
        *result = query_restore(bytes);
        return *result != NULL;
    }
    if (memcmp(bytes.data, "QSPK", 4) || !p->cache) return false;
    bool ok = read_parts(p, bytes, result);
    p->query_store = NULL;
    return ok;
}

QueryIndex *q_load_index(Program *p, Buffer bytes) {
    QueryIndex *index = NULL;
    return read_index(p, bytes, &index) ? index : NULL;
}

bool q_complete_index(Program *p, Buffer bytes) {
    return read_index(p, bytes, NULL);
}
