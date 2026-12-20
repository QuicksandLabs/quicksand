#ifndef QS_QUERY_STORE_H
#define QS_QUERY_STORE_H

#include "query_data.h"

enum {
    Q_INDEX_BYTES = (96 << 20) - sizeof(Digest), Q_INDEX_WORDS = 1 << 22,
    Q_INDEX_CELLS = 1 << 24, Q_INDEX_ITEMS = 1 << 22
};

typedef struct {
    unsigned rows[QT_COUNT];
} QBoundary;

typedef struct {
    size_t bytes, words, cells, items;
} QSize;

static inline bool q_combined(QSize *total, QSize delta) {
    total->bytes += delta.bytes;
    total->words += delta.words;
    total->cells += delta.cells;
    total->items += delta.items;
    return total->bytes <= Q_INDEX_BYTES && total->words <= Q_INDEX_WORDS &&
           total->cells <= Q_INDEX_CELLS && total->items <= Q_INDEX_ITEMS;
}

Buffer q_encode_range(const QueryIndex *index, const QBoundary *start, const QBoundary *end, QSize *size);
QueryIndex *q_decode_ranges(Buffer *parts, unsigned count);
Buffer q_save_index(Program *program, Digest slot, const QueryIndex *index);
QueryIndex *q_load_index(Program *program, Buffer bytes);
bool q_complete_index(Program *program, Buffer bytes);

#endif
