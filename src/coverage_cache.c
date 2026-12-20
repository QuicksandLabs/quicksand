#include "coverage_data.h"
#include "query_store.h"
#include "generic.h"

typedef struct {
    const char *identity, *key;
    bool observed;
} Key;

static Key *lookup(Key *keys, unsigned mask, const char *id) {
    unsigned k = (unsigned)q_hash_text(id) & mask;
    while (keys[k].identity && !q_same(keys[k].identity, id)) k = (k + 1) & mask;
    return keys + k;
}

const char *cover_identity(Instance *i, const char *symbol, const char *context) {
    Hash hash = hash_start();
    hash_string(&hash, symbol);
    hash_string(&hash, context);
    hash_bytes(&hash, &i->profile, sizeof(i->profile));
    hash_bytes(&hash, &i->result, sizeof(i->result));
    hash_bytes(&hash, i->args, (size_t)i->function->count * sizeof(Type));
    if (i->sizes) hash_bytes(&hash, i->sizes, i->function->scheme->count * sizeof(*i->sizes));
    for (int j = 0; j < i->function->count; ++j) {
        unsigned char access = i->text_access ? i->text_access[j] : i->function->params[j].text_access;
        hash_bytes(&hash, &access, 1);
    }
    return digest_hex(hash_end(&hash));
}

Digest cover_sources(Program *p, const QueryIndex *index) {
    const QTable *files = &index->tables[QT_FILES];
    unsigned hash = q_column(files, "hash");
    Hash inputs = hash_start();
    hash_bytes(&inputs, &p->cpu, sizeof(p->cpu));
    hash_bytes(&inputs, &p->explicit_target, sizeof(p->explicit_target));
    hash_bytes(&inputs, &p->model, sizeof(p->model));
    hash_bytes(&inputs, &p->numa_target, sizeof(p->numa_target));
    hash_bytes(&inputs, &p->proof_budget, sizeof(p->proof_budget));
    hash_bytes(&inputs, &p->written_budget, sizeof(p->written_budget));
    for (unsigned j = 0; j < files->count; ++j) {
        hash_string(&inputs, q_get(files, j, 0).data.text);
        hash_string(&inputs, q_get(files, j, hash).data.text);
    }
    return hash_end(&inputs);
}

void cover_publish(Program *p, const QueryIndex *evidence, Digest sources) {
    if (!p->cache) return;
    Buffer snapshot = query_snapshot(evidence);
    Buffer result = {0};
    append(&result, "QSCV", 4);
    append(&result, &sources, sizeof(sources));
    if (snapshot.size && snapshot.size <= Q_INDEX_BYTES - result.size)
        append(&result, snapshot.data, snapshot.size);
    else fputs("qs: coverage evidence exceeds the query cache limit\n", stderr);
    cache_store(p, cache_key(p, "coverage"), result);
}

static void stale(QTable *rows) {
    unsigned status = q_column(rows, "observation");
    for (unsigned j = 0; j < rows->count; ++j) q_set(rows, j, status, q_text("stale"));
}

static bool measurements(QTable *current, QTable *profile, Key *keys, unsigned mask) {
    unsigned samples = q_column(profile, "samples"), frequencies = q_column(profile, "frequencies");
    unsigned identity = q_column(profile, "identity"), instance = q_column(profile, "instance");
    unsigned suite = q_column(profile, "suite"), build = q_column(profile, "build");
    unsigned hits = q_column(profile, "hits"), lost = q_column(profile, "lost_samples");
    unsigned key = q_column(profile, "by_key"), group = q_column(profile, "group_type");
    unsigned missing = q_column(profile, "missing_groups"), observation = q_column(profile, "observation");
    unsigned summaries = 0, parent = UINT32_MAX, span = q_column(profile, "span");
    int64_t pending = 0;
    bool partial = false;
    for (unsigned i = 0; i < profile->count; ++i) {
        Key *entry = lookup(keys, mask, q_get(profile, i, identity).data.text);
        if (!entry->observed || !q_get(profile, i, suite).type || !q_get(profile, i, build).type) return false;
        bool grouped = q_get(profile, i, key).type != QT_NULL;
        bool has_groups = q_get(profile, i, group).type != QT_NULL;
        const QList *labels = q_get(profile, i, samples).data.list;
        const QList *counts = q_get(profile, i, frequencies).data.list;
        if (counts->count != labels->count) return false;
        QValue total = q_get(profile, i, hits), omitted = q_get(profile, i, lost), unassigned = q_get(profile, i, missing);
        if (total.type != omitted.type || ((total.type && !grouped && has_groups) != (unassigned.type != QT_NULL)))
            return false;
        int64_t remaining = total.data.integer;
        if (remaining < 0 || unassigned.data.integer < 0 || unassigned.data.integer > remaining) return false;
        if (!grouped) {
            if (pending) return false;
            parent = i;
            ++summaries;
            partial = unassigned.data.integer > 0;
            pending = has_groups ? remaining - unassigned.data.integer : 0;
        } else {
            if (parent == UINT32_MAX || !has_groups || !remaining || remaining > pending ||
                !q_same(q_get(profile, parent, identity).data.text, entry->identity) ||
                !q_same(q_get(profile, parent, span).data.text, q_get(profile, i, span).data.text))
                return false;
            pending -= remaining;
        }
        if (!total.type && counts->count) return false;
        for (unsigned j = 0; j < counts->count; ++j) {
            int64_t n = counts->items[j].data.integer;
            if (n < 0 || n > remaining) return false;
            remaining -= n;
        }
        if (remaining != omitted.data.integer) return false;
        const char *status = !total.type ? "unavailable" : !total.data.integer ? "unexplored" :
                             remaining || partial ? "partial" : "exercised";
        if (!q_same(status, q_get(profile, i, observation).data.text)) return false;
        q_set(profile, i, instance, q_text(entry->key));
    }
    if (pending || summaries != current->count) return false;
    *current = *profile;
    return true;
}

static bool apply(QTable *rows, QTable *profile, QTable *current, QTable *measured) {
    unsigned capacity = 16;
    while (capacity < rows->count * 2) capacity *= 2;
    Key *keys = allocate(capacity * sizeof(Key));
    unsigned instance = q_column(rows, "instance"), identity = q_column(rows, "identity");
    unsigned kind = q_column(rows, "kind"), hits = q_column(rows, "hits");
    unsigned witness = q_column(rows, "witness"), observation = q_column(rows, "observation");
    unsigned suite = q_column(rows, "suite"), build = q_column(rows, "build");
    unsigned witnesses = q_column(rows, "witnesses");
    for (unsigned j = 0; j < rows->count; ++j) {
        const char *id = q_get(rows, j, identity).data.text;
        Key *entry = lookup(keys, capacity - 1, id);
        if (entry->identity) return false;
        *entry = (Key){.identity = id, .key = q_get(rows, j, instance).data.text};
    }
    unsigned matches = 0;
    for (unsigned j = 0; j < profile->count; ++j) {
        const char *id = q_get(profile, j, identity).data.text;
        Key *entry = lookup(keys, capacity - 1, id);
        if (!entry->identity || !q_get(profile, j, suite).type || !q_get(profile, j, build).type) return false;
        if (q_same(q_get(profile, j, kind).data.text, "instance")) {
            if (entry->observed) return false;
            entry->observed = true;
            ++matches;
        }
        QValue count = q_get(profile, j, hits);
        bool exercised = count.type && count.data.integer > 0;
        const char *status = count.type ? exercised ? "exercised" : "unexplored" : "unavailable";
        if ((count.type && count.data.integer < 0) ||
            !q_same(status, q_get(profile, j, observation).data.text) ||
            exercised != (q_get(profile, j, witness).type != QT_NULL) ||
            exercised != (q_get(profile, j, witnesses).data.list->count != 0)) return false;
        q_set(profile, j, instance, q_text(entry->key));
    }
    if (matches != rows->count || !measurements(current, measured, keys, capacity - 1)) return false;
    *rows = *profile;
    return true;
}

void cover_join(Program *p, QueryIndex *index, Buffer evidence) {
    size_t header = 4 + sizeof(Digest);
    if (evidence.size <= header || memcmp(evidence.data, "QSCV", 4)) return;
    QTable *rows = &index->tables[QT_COVERAGE];
    QTable *current = &index->tables[QT_MEASUREMENTS];
    QTable *errors = &index->tables[QT_DIAGNOSTICS];
    for (unsigned j = 0; j < errors->count; ++j)
        if (q_same(q_get(errors, j, 0).data.text, "error")) {
            stale(rows);
            stale(current);
            return;
        }
    Digest state = cover_sources(p, index);
    if (memcmp(evidence.data + 4, &state, sizeof(state))) {
        stale(rows);
        stale(current);
        return;
    }
    Buffer payload = {.data = evidence.data + header, .size = evidence.size - header};
    QueryIndex *observed = query_restore(payload);
    if (observed && !apply(rows, &observed->tables[QT_COVERAGE], current, &observed->tables[QT_MEASUREMENTS])) {
        stale(rows);
        stale(current);
    }
}
