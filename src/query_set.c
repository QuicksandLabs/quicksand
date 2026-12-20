#include "query_plan.h"
#include <math.h>

typedef struct {
    unsigned row, count;
} Entry;

typedef struct {
    QExecution *exec;
    unsigned mask;
    Entry *slots;
    QTable *keys;
} Dictionary;

static Dictionary dictionary(QExecution *exec, QTable *keys, unsigned count) {
    unsigned size = 16;
    while (size < 2 * count) size *= 2;
    Dictionary dict = {exec, size - 1, allocate(size * sizeof(Entry)), keys};
    return dict;
}

static Entry *find(Dictionary *dict, QTable *table, unsigned row) {
    uint64_t hash = 0;
    for (unsigned j = 0; j < table->width; ++j)
        hash = (hash ^ q_hash(q_get(table, row, j))) * UINT64_C(1099511628211);
    unsigned slot = (unsigned)hash & dict->mask;
    for (;;) {
        q_charge(dict->exec, table->width);
        Entry *entry = dict->slots + slot;
        if (!entry->row) return entry;
        unsigned j = 0;
        while (j < table->width && !q_compare(q_get(dict->keys, entry->row - 1, j), q_get(table, row, j))) ++j;
        if (j == table->width) return entry;
        slot = (slot + 1) & dict->mask;
    }
}

static Entry *insert(Dictionary *dict, unsigned i) {
    Entry *entry = find(dict, dict->keys, i);
    if (!entry->row) entry->row = i + 1;
    ++entry->count;
    return entry;
}

QTable *q_distinct(QExecution *exec, QTable *table) {
    if (table->count < 2) return table;
    Dictionary dict = dictionary(exec, table, table->count);
    unsigned *order = allocate(table->count * sizeof(unsigned));
    unsigned count = 0;
    for (unsigned i = 0; i < table->count; ++i)
        if (insert(&dict, i)->count == 1) order[count++] = i;
    return count == table->count ? table : q_order(table, order, count, table->width);
}

QTable *q_set_op(QExecution *exec, QSetOp op, bool all, QTable *a, QTable *b) {
    if (a->width != b->width) fatal("set operations require matching column counts");
    QTable *out = q_table("set", a->width);
    for (unsigned i = 0; i < a->width; ++i) {
        out->columns[i].name = a->columns[i].name;
        out->columns[i].type = q_common(a->columns[i].type, b->columns[i].type);
        out->columns[i].element = q_common(a->columns[i].element, b->columns[i].element);
    }
    if (exec->planning) return out;
    if (op == QS_UNION) {
        for (unsigned i = 0; i < a->count; ++i) q_copy(out, a, i);
        for (unsigned i = 0; i < b->count; ++i) q_copy(out, b, i);
        return all ? out : q_distinct(exec, out);
    }
    Dictionary right = dictionary(exec, b, b->count);
    for (unsigned i = 0; i < b->count; ++i) insert(&right, i);
    for (unsigned i = 0; i < a->count; ++i) {
        Entry *entry = find(&right, a, i);
        bool present = entry->count > 0;
        if (present == (op == QS_INTERSECT)) q_copy(out, a, i);
        if (all && present) --entry->count;
    }
    return all ? out : q_distinct(exec, out);
}

typedef struct {
    const QTable *table;
    const QOrder *order;
    unsigned partitions;
} Sort;

static int partitions(const Sort *sort, unsigned a, unsigned b) {
    for (unsigned i = 0; i < sort->partitions; ++i) {
        int c = q_compare(q_get(sort->table, a, i), q_get(sort->table, b, i));
        if (c) return c;
    }
    return 0;
}

static int compare_rows(const void *ctx, unsigned a, unsigned b) {
    const Sort *sort = ctx;
    int group = partitions(sort, a, b);
    if (group) return group;
    for (const QOrder *o = sort->order; o; o = o->next) {
        QValue x = q_get(sort->table, a, o->column), y = q_get(sort->table, b, o->column);
        int c = q_compare(x, y);
        if (!c) continue;
        if (!x.type || !y.type) return o->nulls_first ? -c : c;
        return o->descending ? -c : c;
    }
    return 0;
}

QTable *q_sort_result(QTable *table, QOrder *order, unsigned visible, unsigned offset, unsigned limit) {
    if (offset > table->count) offset = table->count;
    unsigned count = table->count - offset;
    if (count > limit) count = limit;
    if (!order && count == table->count && visible == table->width) return table;
    unsigned *indices = q_indices(table->count);
    if (order) {
        Sort sort = {table, order, 0};
        q_sort(indices, table->count, &sort, compare_rows);
    }
    return q_order(table, indices + offset, count, visible);
}

static void window(QRun *run, QExpr *e) {
    QWindow *w = e->window;
    unsigned n = run->rows->count;
    unsigned p = q_count_expr(w->partition);
    unsigned width = p;
    for (QOrder *o = w->order; o; o = o->next) o->column = width++;
    QTable *keys = q_table("window", width ? width : 1);
    for (unsigned i = 0; i < n; ++i) {
        q_load_row(run, i);
        unsigned row = q_add(keys), col = 0;
        for (QExpr *x = w->partition; x; x = x->next) q_set(keys, row, col++, q_eval(run, x));
        for (QOrder *o = w->order; o; o = o->next) q_set(keys, row, o->column, q_eval(run, o->expr));
    }
    unsigned *order = q_indices(n);
    Sort sort = {keys, w->order, p};
    if (width) q_sort(order, n, &sort, compare_rows);
    w->results = allocate(n * sizeof(QValue));
    for (unsigned start = 0; start < n;) {
        unsigned end = start + 1;
        while (end < n && !partitions(&sort, order[start], order[end])) ++end;
        unsigned rank = start;
        for (unsigned i = start; i < end; ++i) {
            if (i != start && compare_rows(&sort, order[i - 1], order[i])) rank = i;
            QValue *value = &w->results[order[i]];
            if (q_same(e->name, "row_number")) *value = q_int(i - start + 1);
            else if (q_same(e->name, "rank")) *value = q_int(rank - start + 1);
            else {
                q_load_row(run, order[i]);
                QExpr *offset = e->a->next;
                QValue distance = offset ? q_eval(run, offset) : q_int(1);
                if (!distance.type) continue;
                int64_t j;
                bool overflow = q_same(e->name, "lag") ?
                    __builtin_sub_overflow((int64_t)i, distance.data.integer, &j) :
                    __builtin_add_overflow((int64_t)i, distance.data.integer, &j);
                if (overflow || j < start || j >= end) {
                    if (offset && offset->next) *value = q_eval(run, offset->next);
                } else {
                    q_load_row(run, order[j]);
                    *value = q_eval(run, e->a);
                }
            }
        }
        start = end;
    }
}

static void windows(QRun *run, QExpr *e) {
    for (; e; e = e->next) {
        if (e->op == QE_WINDOW) window(run, e);
        else {
            windows(run, e->a);
            windows(run, e->b);
            windows(run, e->c);
        }
    }
}

void q_windows(QRun *run) {
    windows(run, run->scope->select->fields);
    for (QOrder *o = run->scope->select->order; o; o = o->next) windows(run, o->expr);
}

static unsigned groups(QRun *run, QGroup **out) {
    QExpr *by = run->scope->select->group;
    unsigned n = run->rows->count;
    run->next = allocate(sizeof(unsigned) * n);
    unsigned width = q_count_expr(by);
    if (!width) {
        *out = allocate(sizeof(QGroup));
        **out = (QGroup){n ? 0 : UINT32_MAX, n ? n - 1 : UINT32_MAX, n};
        for (unsigned i = 0; i < n; ++i) run->next[i] = i + 1 < n ? i + 1 : UINT32_MAX;
        return 1;
    }
    QTable *keys = q_table("group", width);
    unsigned col = 0;
    for (QExpr *e = by; e; e = e->next) keys->columns[col++] = (QColumn){"key", e->type, e->element};
    Dictionary dict = dictionary(run->exec, keys, n);
    QGroup *group = allocate(n * sizeof(QGroup));
    *out = group;
    unsigned count = 0;
    for (unsigned i = 0; i < n; ++i) {
        q_load_row(run, i);
        unsigned row = q_add(keys);
        col = 0;
        for (QExpr *e = by; e; e = e->next) q_set(keys, row, col++, q_eval(run, e));
        Entry *entry = find(&dict, keys, i);
        if (!entry->row) {
            entry->row = i + 1;
            entry->count = count;
            group[count++].start = i;
        }
        QGroup *g = group + entry->count;
        if (g->count) run->next[g->end] = i;
        g->end = i;
        run->next[i] = UINT32_MAX;
        ++g->count;
    }
    return count;
}

void q_groups(QRun *run) {
    QGroup *data;
    unsigned count = groups(run, &data);
    QScope *scope = run->scope;
    for (unsigned i = 0; i < count; ++i) {
        run->group = &data[i];
        if (run->group->count) q_load_row(run, run->group->start);
        else for (QSource *s = scope->select->from; s; s = s->next) s->row = UINT32_MAX;
        if (scope->select->having && !q_predicate(run, scope->select->having)) continue;
        q_emit(run);
    }
}

QValue q_aggregate(QRun *run, QExpr *e) {
    if (!run->group) fatal("aggregate outside a group");
    bool count = q_same(e->name, "count"), sum = q_same(e->name, "sum");
    bool average = q_same(e->name, "avg"), array = q_same(e->name, "array_agg");
    bool strings = q_same(e->name, "string_agg"), minimum = q_same(e->name, "min");
    bool star = e->a->op == QE_STAR;
    if (star && !e->filter) return q_int(run->group->count);
    unsigned previous = run->row;
    QList *items = array ? q_array(run->group->count) : NULL;
    QValue best = q_null();
    int64_t integer_sum = 0;
    double real_sum = 0;
    unsigned accepted = 0;
    Buffer out = {0};
    Dictionary distinct = {0};
    if (e->distinct && run->group->count > 1) {
        QTable *keys = q_table("aggregate", strings ? 2 : 1);
        keys->columns[0] = (QColumn){"value", e->a->type, e->a->element};
        if (strings) keys->columns[1] = (QColumn){"delimiter", QT_TEXT, QT_NULL};
        distinct = dictionary(run->exec, keys, run->group->count);
    }
    for (unsigned i = run->group->start; i != UINT32_MAX; i = run->next[i]) {
        q_load_row(run, i);
        if (e->filter && !q_predicate(run, e->filter)) continue;
        QValue v = star ? q_int(1) : q_eval(run, e->a);
        if (!v.type && !array) continue;
        QValue delimiter = strings ? q_eval(run, e->a->next) : q_null();
        if (distinct.keys) {
            unsigned row = q_add(distinct.keys);
            q_set(distinct.keys, row, 0, v);
            if (strings) q_set(distinct.keys, row, 1, delimiter);
            if (insert(&distinct, row)->count > 1) continue;
        }
        if (items) items->items[accepted] = v;
        else if (strings) {
            if (accepted && delimiter.type) q_write(&out, delimiter.data.text);
            q_write(&out, v.data.text);
        } else if (sum || average) {
            if (v.type == QT_REAL || average) {
                real_sum += q_number(v);
                if (!isfinite(real_sum)) fatal("query aggregate overflow");
            } else if (__builtin_add_overflow(integer_sum, v.data.integer, &integer_sum))
                fatal("query aggregate overflow");
        } else if (!count && (!accepted || q_compare(v, best) == (minimum ? -1 : 1))) best = v;
        ++accepted;
    }
    if (run->group->count) q_load_row(run, previous);
    if (count) return q_int(accepted);
    if (!accepted) return q_null();
    if (items) {
        items->count = accepted;
        return q_list(items);
    }
    if (strings) return q_text(q_finish(&out));
    if (average) return q_real(real_sum / accepted);
    if (sum) return e->type == QT_REAL ? q_real(real_sum) : q_int(integer_sum);
    return best;
}
