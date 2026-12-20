#include "query_data.h"

QList *q_array(unsigned count) {
    if (count > Q_MAX_ROWS) fatal("query list exceeds %u elements", Q_MAX_ROWS);
    QList *list = allocate(sizeof(QList) + count * sizeof(QValue));
    list->count = count;
    list->weight = count;
    list->depth = 1;
    return list;
}

QValue q_list(QList *items) {
    unsigned depth = 1, weight = items->count;
    for (unsigned i = 0; i < items->count; ++i) {
        if (items->items[i].type != QT_LIST) continue;
        const QList *child = items->items[i].data.list;
        if (child->depth >= Q_MAX_DEPTH || child->weight > Q_MAX_ROWS - weight)
            fatal("nested query array exceeds size limit");
        if (depth <= child->depth) depth = child->depth + 1;
        weight += child->weight;
    }
    items->depth = depth;
    items->weight = weight;
    return (QValue){QT_LIST, {.list = items}};
}

QTable *q_table(const char *name, unsigned width) {
    if (!width || width > Q_MAX_COLUMNS) fatal("invalid query column count");
    QTable *t = allocate(sizeof(QTable));
    t->name = name;
    t->width = width;
    t->columns = allocate(width * sizeof(QColumn));
    return t;
}

unsigned q_column(const QTable *t, const char *name) {
    for (unsigned i = 0; i < t->width; ++i)
        if (q_same(t->columns[i].name, name)) return i;
    fatal("unknown column '%s' in table '%s'", name, t->name);
}

unsigned q_add(QTable *t) {
    if (t->count == Q_MAX_ROWS) fatal("query exceeds %u rows", Q_MAX_ROWS);
    unsigned index = t->count / Q_BLOCK;
    if (!t->width || t->width > Q_MAX_COLUMNS) fatal("invalid query schema");
    if (index == t->capacity) {
        unsigned next = t->capacity ? t->capacity * 2 : 4;
        size_t bytes = t->capacity * sizeof(QBlock *);
        t->blocks = resize_array(t->blocks, bytes, bytes, next * sizeof(QBlock *));
        t->capacity = next;
    }
    if (t->count % Q_BLOCK == 0) t->blocks[index] = allocate(t->width * sizeof(QBlock));
    return t->count++;
}

void q_set(QTable *t, unsigned row, unsigned column, QValue value) {
    if (row >= t->count || column >= t->width) fatal("invalid query cell");
    QBlock *block = &t->blocks[row / Q_BLOCK][column];
    unsigned i = row % Q_BLOCK;
    uint64_t bit = UINT64_C(1) << i;
    if (value.type == QT_NULL) {
        block->valid &= ~bit;
        return;
    }
    QColumn *c = &t->columns[column];
    if (!c->type) c->type = value.type;
    if (c->type == QT_REAL && value.type == QT_INT) value = q_real(q_number(value));
    if (value.type != c->type)
        fatal("query column '%s' requires %s, got %s", c->name, q_type_name(c->type), q_type_name(value.type));
    block->valid |= bit;
    block->values[i] = value.data;
}

void q_row(QTable *t, const QValue *values, unsigned width) {
    if (width != t->width) fatal("invalid row width in '%s'", t->name);
    unsigned row = q_add(t);
    for (unsigned i = 0; i < width; ++i) q_set(t, row, i, values[i]);
}

void q_copy(QTable *to, const QTable *from, unsigned row) {
    if (from->width < to->width || row >= from->count) fatal("invalid query source row");
    unsigned out = q_add(to);
    for (unsigned i = 0; i < to->width; ++i) q_set(to, out, i, q_get(from, row, i));
}

const char *q_type_name(QType type) {
    static const char *const names[] = {"null", "boolean", "integer", "real", "text", "array"};
    return names[type];
}

static int compare_mixed(int64_t n, double d) {
    if (d >= 0x1p63) return -1;
    if (d < -0x1p63) return 1;
    int64_t whole = (int64_t)d;
    if (n != whole) return (n > whole) - (n < whole);
    return ((double)n > d) - ((double)n < d);
}

int q_compare(QValue a, QValue b) {
    if (!a.type || !b.type) return (a.type == QT_NULL) - (b.type == QT_NULL);
    if (a.type != b.type) {
        if (a.type == QT_INT && b.type == QT_REAL) return compare_mixed(a.data.integer, b.data.real);
        if (a.type == QT_REAL && b.type == QT_INT) return -compare_mixed(b.data.integer, a.data.real);
        fatal("cannot compare %s and %s", q_type_name(a.type), q_type_name(b.type));
    }
    if (a.type == QT_TEXT) {
        if (a.data.text == b.data.text) return 0;
        int order = strcmp(a.data.text, b.data.text);
        return (order > 0) - (order < 0);
    }
    if (a.type == QT_LIST) {
        const QList *x = a.data.list, *y = b.data.list;
        unsigned common = x->count < y->count ? x->count : y->count;
        for (unsigned i = 0; i < common; ++i) {
            int order = q_compare(x->items[i], y->items[i]);
            if (order) return order;
        }
        return (x->count > y->count) - (x->count < y->count);
    }
    if (a.type == QT_REAL) return (a.data.real > b.data.real) - (a.data.real < b.data.real);
    return (a.data.integer > b.data.integer) - (a.data.integer < b.data.integer);
}

uint64_t q_hash_text(const char *key) {
    uint64_t value = UINT64_C(14695981039346656037);
    for (const unsigned char *p = (const unsigned char *)key; *p; ++p)
        value = (value ^ *p) * UINT64_C(1099511628211);
    return value;
}

uint64_t q_hash(QValue value) {
    if (value.type == QT_TEXT) return q_hash_text(value.data.text);
    if (value.type == QT_LIST) {
        const QList *array = value.data.list;
        uint64_t h = 1;
        for (unsigned i = 0; i < array->count; ++i)
            h = (h ^ q_hash(array->items[i])) * UINT64_C(1099511628211);
        return h;
    }
    if (!value.type) return UINT64_MAX;
    double number = q_number(value);
    uint64_t raw = 0;
    if (number != 0) memcpy(&raw, &number, sizeof(raw));
    raw ^= raw >> 33;
    raw *= UINT64_C(0xff51afd7ed558ccd);
    raw ^= raw >> 33;
    return raw;
}

unsigned *q_indices(unsigned count) {
    unsigned *order = allocate(count * sizeof(unsigned));
    for (unsigned i = 0; i < count; ++i) order[i] = i;
    return order;
}

void q_sort(unsigned *order, unsigned count, const void *context, QComparator compare) {
    if (count < 2) return;
    unsigned *src = order, *dst = allocate(count * sizeof(unsigned));
    for (unsigned width = 1; width < count; width *= 2) {
        for (unsigned i = 0; i < count; i += 2 * width) {
            unsigned mid = i + width < count ? i + width : count;
            unsigned end = mid + width < count ? mid + width : count;
            unsigned a = i, b = mid;
            for (unsigned k = i; k < end; ++k) {
                if (a < mid && (b == end || compare(context, src[a], src[b]) <= 0)) dst[k] = src[a++];
                else dst[k] = src[b++];
            }
        }
        unsigned *temp = src;
        src = dst;
        dst = temp;
    }
    if (src != order) memcpy(order, src, count * sizeof(unsigned));
}

QTable *q_order(const QTable *from, const unsigned *order, unsigned count, unsigned width) {
    if (width > from->width) fatal("invalid query projection");
    QTable *result = q_table(from->name, width);
    memcpy(result->columns, from->columns, width * sizeof(QColumn));
    for (unsigned i = 0; i < count; ++i) q_copy(result, from, order[i]);
    return result;
}

void q_write(Buffer *b, const char *text) {
    append(b, text, strlen(text));
}

const char *q_finish(Buffer *b) {
    append(b, "", 1);
    return (char *)b->data;
}
