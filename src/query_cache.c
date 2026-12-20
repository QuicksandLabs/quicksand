#include "query_store.h"

enum {
    VERSION = 8, HEADER_BYTES = 12 + sizeof(Digest)
};

typedef struct {
    uint64_t hash;
    const char *text;
    uint32_t id;
} Entry;

typedef struct {
    Buffer strings, columns;
    Entry *slots;
    unsigned count, capacity, items;
    bool full;
} Writer;

typedef struct {
    const unsigned char *cursor, *end;
    const char **strings;
    unsigned count, items;
} Reader;

static void write_u32(Buffer *out, uint32_t n) {
    append(out, &n, sizeof(n));
}

static bool read_bytes(Reader *r, void *dest, size_t n) {
    if ((size_t)(r->end - r->cursor) < n) return false;
    memcpy(dest, r->cursor, n);
    r->cursor += n;
    return true;
}

static bool read_u32(Reader *r, uint32_t *n) {
    return read_bytes(r, n, sizeof(*n));
}

static Entry *find_slot(Writer *w, const char *text, uint64_t hash) {
    size_t mask = w->capacity - 1, pos = hash & mask;
    for (;;) {
        Entry *slot = &w->slots[pos];
        if (!slot->text || (slot->hash == hash && q_same(slot->text, text))) return slot;
        pos = (pos + 1) & mask;
    }
}

static uint32_t intern(Writer *w, const char *text) {
    if (w->count * 2 >= w->capacity) {
        unsigned capacity = w->capacity;
        Entry *slots = w->slots;
        w->capacity = capacity ? 2 * capacity : 128;
        w->slots = allocate(w->capacity * sizeof(Entry));
        for (unsigned i = 0; i < capacity; ++i)
            if (slots[i].text) *find_slot(w, slots[i].text, slots[i].hash) = slots[i];
    }
    uint64_t hash = q_hash_text(text);
    Entry *slot = find_slot(w, text, hash);
    if (slot->text) return slot->id;
    size_t size = strlen(text) + 1;
    if (w->count == Q_INDEX_WORDS || w->strings.size + w->columns.size + size + 4 > Q_INDEX_BYTES - HEADER_BYTES) {
        w->full = true;
        return 0;
    }
    *slot = (Entry){hash, text, w->count++};
    write_u32(&w->strings, (uint32_t)size);
    append(&w->strings, text, size);
    return slot->id;
}

static void encode_value(Writer *w, QValue value, QType element_type) {
    if (value.type == QT_TEXT) write_u32(&w->columns, intern(w, value.data.text));
    else if (value.type == QT_LIST) {
        const QList *list = value.data.list;
        if (list->count > Q_INDEX_ITEMS - w->items) {
            w->full = true;
            return;
        }
        w->items += list->count;
        write_u32(&w->columns, list->count);
        for (unsigned i = 0; i < list->count && !w->full; ++i) {
            if (list->items[i].type != element_type) fatal("invalid query index list");
            if (element_type == QT_TEXT) write_u32(&w->columns, intern(w, list->items[i].data.text));
            else if (element_type == QT_INT) append(&w->columns, &list->items[i].data.integer, sizeof(int64_t));
            else fatal("invalid query index list type");
        }
    } else append(&w->columns, &value.data.integer, sizeof(int64_t));
}

static uint64_t valid_bits(const QTable *table, unsigned column, unsigned row, unsigned end) {
    unsigned offset = row % Q_BLOCK;
    uint64_t bits = table->blocks[row / Q_BLOCK][column].valid >> offset;
    if (offset && end - row > Q_BLOCK - offset)
        bits |= table->blocks[row / Q_BLOCK + 1][column].valid << (Q_BLOCK - offset);
    if (end - row < Q_BLOCK) bits &= (UINT64_C(1) << (end - row)) - 1;
    return bits;
}

Buffer q_encode_range(const QueryIndex *index, const QBoundary *start, const QBoundary *end, QSize *size) {
    Writer w = {0};
    const QTable *files = &index->tables[QT_FILES];
    unsigned bytes = q_column(files, "bytes");
    if (end->rows[QT_FILES] > files->count) return (Buffer){0};
    size_t total = 0;
    for (unsigned i = start->rows[QT_FILES]; i < end->rows[QT_FILES]; ++i) {
        total += (size_t)q_get(files, i, bytes).data.integer;
        if (total > Q_INDEX_BYTES) return (Buffer){0};
    }
    size_t cells = 0;
    for (unsigned t = 0; t < QT_COUNT; ++t) {
        const QTable *table = &index->tables[t];
        unsigned first = start->rows[t], limit = end->rows[t];
        if (first > limit || limit > table->count) return (Buffer){0};
        cells += (size_t)(limit - first) * table->width;
        if (cells > Q_INDEX_CELLS) return (Buffer){0};
        write_u32(&w.columns, limit - first);
        for (unsigned c = 0; c < table->width; ++c) {
            for (unsigned i = first; i < limit; i += Q_BLOCK) {
                uint64_t bits = valid_bits(table, c, i, limit);
                append(&w.columns, &bits, sizeof(bits));
                while (bits) {
                    unsigned row = i + (unsigned)__builtin_ctzll(bits);
                    encode_value(&w, q_get(table, row, c), table->columns[c].element);
                    bits &= bits - 1;
                }
                if (w.full || w.strings.size + w.columns.size > Q_INDEX_BYTES - HEADER_BYTES) return (Buffer){0};
            }
        }
    }
    if (w.strings.size + w.columns.size > Q_INDEX_BYTES - HEADER_BYTES) return (Buffer){0};
    Buffer out = {0};
    append(&out, "QSIX", 4);
    write_u32(&out, VERSION);
    write_u32(&out, w.count);
    if (w.strings.size) append(&out, w.strings.data, w.strings.size);
    append(&out, w.columns.data, w.columns.size);
    Digest checksum = digest(out.data, out.size);
    append(&out, &checksum, sizeof(checksum));
    *size = (QSize){out.size, w.count, cells, w.items};
    return out;
}

Buffer query_snapshot(const QueryIndex *index) {
    QBoundary end = {0};
    for (unsigned t = 0; t < QT_COUNT; ++t) end.rows[t] = index->tables[t].count;
    QSize size;
    return q_encode_range(index, &(QBoundary){0}, &end, &size);
}

static const char *read_text(Reader *r) {
    uint32_t id;
    return read_u32(r, &id) && id < r->count ? r->strings[id] : NULL;
}

static bool decode_value(Reader *r, QColumn column, QData *out) {
    QType type = column.type;
    if (type == QT_TEXT) return (out->text = read_text(r)) != NULL;
    if (type == QT_LIST) {
        uint32_t count;
        size_t width = column.element == QT_TEXT ? sizeof(uint32_t) : sizeof(int64_t);
        if (!read_u32(r, &count) || count > Q_MAX_ROWS || count > Q_INDEX_ITEMS - r->items ||
            (size_t)(r->end - r->cursor) < count * width) return false;
        r->items += count;
        out->list = q_array(count);
        for (unsigned i = 0; i < count; ++i) {
            if (column.element == QT_TEXT) {
                const char *item = read_text(r);
                if (!item) return false;
                out->list->items[i] = q_text(item);
            } else if (column.element == QT_INT) {
                int64_t item;
                if (!read_bytes(r, &item, sizeof(item))) return false;
                out->list->items[i] = q_int(item);
            } else return false;
        }
        return true;
    }
    if (!read_bytes(r, &out->integer, sizeof(int64_t))) return false;
    if (type == QT_BOOL && out->integer != 0 && out->integer != 1) return false;
    return true;
}

static bool valid_text(const unsigned char *p, size_t length) {
    for (size_t i = 0; i < length;) {
        if (!p[i]) return false;
        size_t width = scalar_width(p + i, length - i);
        if (!width) return false;
        i += width;
    }
    return true;
}

static bool nullable(QTableId t, const char *field) {
    switch (t) {
        case QT_FUNCTIONS: return q_same(field, "receiver");
        case QT_INSTANCES: return q_same(field, "stack_bound");
        case QT_TYPES: return q_same(field, "base");
        case QT_FIELDS: return q_same(field, "byte_offset");
        case QT_REFS: return q_same(field, "function") || q_same(field, "instance") || q_same(field, "context");
        case QT_BINDINGS: return q_same(field, "scope");
        case QT_EFFECTS: return q_same(field, "via");
        case QT_DIAGNOSTICS: return q_same(field, "file") || q_same(field, "span") || q_same(field, "hash");
        case QT_DEPENDENCIES: return q_same(field, "signer");
        case QT_FLOWS: return q_same(field, "from_slot") || q_same(field, "to_slot");
        case QT_DB_ROUTES:
            return q_same(field, "transaction") || q_same(field, "target") ||
                   q_same(field, "owner") || q_same(field, "participants");
        case QT_TESTS: return q_same(field, "cell") || q_same(field, "example_for");
        case QT_COVERAGE:
            return q_same(field, "cell") || q_same(field, "suite") || q_same(field, "build") || q_same(field, "hits") ||
                   q_same(field, "proof") || q_same(field, "stability") || q_same(field, "witness");
        case QT_MEASUREMENTS:
            return q_same(field, "suite") || q_same(field, "build") || q_same(field, "group_type") ||
                   q_same(field, "by_key") || q_same(field, "direction") || q_same(field, "threshold") ||
                   q_same(field, "reached") || q_same(field, "best") || q_same(field, "minimum") ||
                   q_same(field, "maximum") || q_same(field, "hits") || q_same(field, "finite") ||
                   q_same(field, "nan_count") || q_same(field, "positive_infinity") ||
                   q_same(field, "negative_infinity") || q_same(field, "lost_samples") ||
                   q_same(field, "missing_groups") || q_same(field, "witness");
        default: return false;
    }
}

static bool valid_sources(const QueryIndex *index) {
    const QTable *files = &index->tables[QT_FILES], *sources = &index->tables[QT_SOURCES];
    if (sources->count != files->count) return false;
    unsigned bytes = q_column(files, "bytes"), hash = q_column(files, "hash");
    const char *previous = NULL;
    size_t total = 0;
    for (unsigned i = 0; i < sources->count; ++i) {
        const char *path = q_get(sources, i, 0).data.text;
        const char *text = q_get(sources, i, 1).data.text;
        int64_t n = q_get(files, i, bytes).data.integer;
        if (!*path || (previous && strcmp(previous, path) >= 0) ||
            !q_same(path, q_get(files, i, 0).data.text) || n < 0 || n > MAX_SOURCE ||
            (total += (size_t)n) > Q_INDEX_BYTES || (size_t)n != strlen(text)) return false;
        if (!q_same(digest_hex(digest(text, (size_t)n)), q_get(files, i, hash).data.text)) return false;
        previous = path;
    }
    return true;
}

typedef enum { COMPLETE, FILE_ROWS, DIAGNOSTIC_ROWS } Section;

static bool decode_rows(Reader *reader, QTable *table, unsigned count, unsigned column, bool required) {
    unsigned start = table->count - count;
    for (unsigned i = 0; i < count; i += Q_BLOCK) {
        uint64_t bits;
        if (!read_bytes(reader, &bits, sizeof(bits))) return false;
        uint64_t valid = count - i < Q_BLOCK ? (UINT64_C(1) << (count - i)) - 1 : UINT64_MAX;
        if ((bits & ~valid) || (required && bits != valid)) return false;
        while (bits) {
            unsigned row = start + i + (unsigned)__builtin_ctzll(bits);
            QBlock *block = &table->blocks[row / Q_BLOCK][column];
            if (!decode_value(reader, table->columns[column], &block->values[row % Q_BLOCK]))
                return false;
            block->valid |= UINT64_C(1) << (row % Q_BLOCK);
            bits &= bits - 1;
        }
    }
    return true;
}

static bool decode_range(QueryIndex *index, Buffer bytes, Section section, QSize *total) {
    if (!bytes.data || bytes.size < HEADER_BYTES || bytes.size > Q_INDEX_BYTES || memcmp(bytes.data, "QSIX", 4))
        return false;
    Digest sum = digest(bytes.data, bytes.size - sizeof(Digest));
    Reader r = {.cursor = bytes.data + 4, .end = bytes.data + bytes.size - sizeof(Digest)};
    uint32_t version;
    if (memcmp(&sum, r.end, sizeof(sum)) || !read_u32(&r, &version) || version != VERSION ||
        !read_u32(&r, &r.count) || r.count > (size_t)(r.end - r.cursor) / 5 ||
        !q_combined(total, (QSize){.bytes = bytes.size, .words = r.count})) return false;
    r.items = (unsigned)total->items;
    r.strings = allocate(r.count * sizeof(char *));
    const unsigned char *strings = r.cursor;
    for (unsigned i = 0; i < r.count; ++i) {
        uint32_t n;
        if (!read_u32(&r, &n) || !n || (size_t)(r.end - r.cursor) < n ||
            r.cursor[n - 1] || !valid_text(r.cursor, n - 1)) return false;
        r.strings[i] = (const char *)r.cursor;
        r.cursor += n;
    }
    if (section == COMPLETE) {
        index->strings = strings;
        index->string_bytes = (size_t)(r.cursor - strings);
    }
    const char *file = NULL;
    for (unsigned t = 0; t < QT_COUNT; ++t) {
        QTable *table = &index->tables[t];
        unsigned first = table->count;
        uint32_t count;
        bool source = t == QT_FILES || t == QT_SOURCES;
        if (!read_u32(&r, &count) || count > Q_MAX_ROWS - first ||
            (source && first + count > MAX_FILES) ||
            (section == FILE_ROWS && ((source && count != 1) || (t == QT_DIAGNOSTICS && count))) ||
            (section == DIAGNOSTIC_ROWS && t != QT_DIAGNOSTICS && count)) return false;
        total->cells += (size_t)count * table->width;
        size_t minimum = (count + 63) / 64 * table->width * sizeof(uint64_t);
        for (unsigned c = 0; c < table->width; ++c)
            if (!nullable(t, table->columns[c].name)) minimum += count * sizeof(uint32_t);
        if (total->cells > Q_INDEX_CELLS || (size_t)(r.end - r.cursor) < minimum) return false;
        for (unsigned i = 0; i < count; ++i) q_add(table);
        for (unsigned c = 0; c < table->width; ++c)
            if (!decode_rows(&r, table, count, c, !nullable(t, table->columns[c].name))) return false;
        if (section == FILE_ROWS && count) {
            if (t == QT_FILES) file = q_get(table, first, 0).data.text;
            unsigned column = t == QT_SOURCES ? 0 : table->width - 6;
            for (unsigned i = first; i < table->count; ++i)
                if (!file || !q_same(file, q_get(table, i, column).data.text)) return false;
        }
    }
    total->items = r.items;
    return r.cursor == r.end;
}

QueryIndex *q_decode_ranges(Buffer *parts, unsigned count) {
    if (!count || count > MAX_FILES + 1) return NULL;
    QueryIndex *index = q_empty_index();
    QSize total = {0};
    for (unsigned i = 0; i < count; ++i) {
        Section section = count == 1 ? COMPLETE : i + 1 == count ? DIAGNOSTIC_ROWS : FILE_ROWS;
        if (!decode_range(index, parts[i], section, &total)) return NULL;
    }
    if (!valid_sources(index)) return NULL;
    index->restored = true;
    return index;
}

QueryIndex *query_restore(Buffer bytes) {
    return bytes.size ? q_decode_ranges(&bytes, 1) : NULL;
}
