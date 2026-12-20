#ifndef QS_QUERY_DATA_H
#define QS_QUERY_DATA_H

#include "query.h"
#include <string.h>

enum {
    Q_MAX_ROWS = 1 << 21, Q_MAX_COLUMNS = 256, Q_MAX_SOURCES = 32,
    Q_MAX_DEPTH = 96, Q_MAX_NODES = 32768, Q_BLOCK = 64
};

typedef enum {
    QT_NULL, QT_BOOL, QT_INT, QT_REAL, QT_TEXT, QT_LIST
} QType;

typedef struct QList QList;

typedef union {
    int64_t integer;
    double real;
    const char *text;
    QList *list;
} QData;

typedef struct {
    QType type;
    QData data;
} QValue;

struct QList {
    unsigned count, depth, weight;
    QValue items[];
};

typedef struct {
    const char *name;
    QType type, element;
} QColumn;

typedef struct {
    uint64_t valid;
    QData values[Q_BLOCK];
} QBlock;

typedef struct {
    const char *name;
    QColumn *columns;
    unsigned width, count, capacity;
    QBlock **blocks;
} QTable;

typedef enum {
    QT_FILES, QT_FUNCTIONS, QT_INSTANCES, QT_TYPES, QT_CALLS, QT_UNSAFE, QT_DIAGNOSTICS,
    QT_DEPENDENCIES, QT_TESTS, QT_COVERAGE, QT_REFS, QT_EXPRS, QT_EFFECTS, QT_FLOWS,
    QT_CONTRACTS, QT_CHECKS, QT_SERVICE_CALLS, QT_DB_ROUTES, QT_CELLS, QT_FIELDS, QT_BINDINGS,
    QT_MEASUREMENTS, QT_PROOFS, QT_SOURCES, QT_COUNT
} QTableId;

struct QueryIndex {
    QTable tables[QT_COUNT];
    struct QGraph *graph;
    struct QTypeMap *types;
    const unsigned char *strings;
    size_t string_bytes;
    bool restored;
};

static inline QValue q_null(void) {
    return (QValue){0};
}

static inline QValue q_int(int64_t n) {
    return (QValue){QT_INT, {.integer = n}};
}

static inline QValue q_bool(bool p) {
    return (QValue){QT_BOOL, {.integer = p}};
}

static inline QValue q_real(double n) {
    return (QValue){QT_REAL, {.real = n}};
}

static inline QValue q_text(const char *s) {
    return s ? (QValue){QT_TEXT, {.text = s}} : q_null();
}

static inline QValue q_get(const QTable *table, unsigned row, unsigned column) {
    if (row == UINT32_MAX) return q_null();
    if (row >= table->count || column >= table->width) fatal("query cell outside table");
    const QBlock *block = &table->blocks[row / Q_BLOCK][column];
    unsigned i = row % Q_BLOCK;
    if (!(block->valid & (UINT64_C(1) << i))) return q_null();
    return (QValue){table->columns[column].type, block->values[i]};
}

static inline bool q_same(const char *x, const char *y) {
    return !strcmp(x, y);
}

static inline bool q_numeric(QType t) {
    return t == QT_INT || t == QT_REAL;
}

static inline double q_number(QValue v) {
    return v.type == QT_REAL ? v.data.real : (double)v.data.integer;
}

typedef int (*QComparator)(const void *context, unsigned a, unsigned b);

QList *q_array(unsigned count);
bool q_span_interval(const char *span, size_t *length, unsigned *start, unsigned *end);
QValue q_list(QList *items);
QTable *q_table(const char *name, unsigned width);
unsigned q_column(const QTable *t, const char *name);
unsigned q_add(QTable *t);
void q_set(QTable *t, unsigned row, unsigned column, QValue value);
void q_row(QTable *t, const QValue *values, unsigned width);
void q_copy(QTable *to, const QTable *from, unsigned row);
int q_compare(QValue a, QValue b);
uint64_t q_hash(QValue value);
uint64_t q_hash_text(const char *key);
const char *q_type_name(QType type);
unsigned *q_indices(unsigned count);
void q_sort(unsigned *order, unsigned count, const void *context, QComparator compare);
QTable *q_order(const QTable *from, const unsigned *order, unsigned count, unsigned width);
void q_write(Buffer *b, const char *text);
const char *q_finish(Buffer *b);
QueryIndex *q_empty_index(void);
unsigned q_schema_bit(const char *name);
QTable *q_evaluate(QueryIndex *index, const char *sql, int count, const char *const *params);
void q_json_string(Buffer *out, const char *text);
void q_json_table(Buffer *out, const QTable *table);

#define Q_ROW(t, ...) q_row(t, (QValue[]){__VA_ARGS__}, sizeof((QValue[]){__VA_ARGS__}) / sizeof(QValue))

#endif
