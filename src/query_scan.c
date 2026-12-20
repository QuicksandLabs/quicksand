#include "query_plan.h"

QValue q_read(const QSource *source, unsigned column) {
    return q_get(source->data, source->row, column);
}

static QTable *lookup(QExecution *exec, QScope *scope, QSource *source) {
    const char *name = source->name;
    for (QScope *s = scope; !source->revision && s; s = s->parent) {
        for (QWith *cte = s->select->with; cte; cte = cte->next)
            if (cte->data && q_same(cte->name, name)) return cte->data;
    }
    unsigned best = 4;
    const char *suggestion = NULL;
    QueryIndex *index = source->revision ? source->revision->index : exec->index;
    for (unsigned i = 0; i < QT_SOURCES; ++i) {
        QTable *table = &index->tables[i];
        if (q_same(table->name, name)) return table;
        unsigned d = q_distance(name, table->name);
        if (d < best) {
            best = d;
            suggestion = table->name;
        }
    }
    if (suggestion) fatal("unknown query table '%s', did you mean '%s'?", name, suggestion);
    fatal("unknown query table '%s', use DESCRIBE to list tables", name);
}

static QTable *series(QExecution *exec, QScope *scope, QSource *s) {
    if (s->join == QJ_RIGHT || s->join == QJ_FULL)
        fatal("a lateral array requires an inner, cross or left join");
    q_bind(exec, scope, s->series, false, false);
    QTable *table = q_table(s->name, 1);
    QType nested = q_same(s->name, "regexp_matches") ? QT_TEXT : QT_NULL;
    table->columns[0] = (QColumn){s->alias, s->series->element, nested};
    return table;
}

QTable *q_rename(QTable *table, QExpr *names) {
    if (!names) return table;
    QTable *result = q_table(table->name, table->width);
    QColumn *columns = result->columns;
    *result = *table;
    result->columns = columns;
    memcpy(columns, table->columns, table->width * sizeof(QColumn));
    unsigned i = 0;
    for (QExpr *n = names; n; n = n->next) {
        if (i >= table->width) fatal("too many column names for '%s'", table->name);
        columns[i++].name = n->name;
    }
    return result;
}

static void bind_using(QExecution *exec, QScope *scope, QSource *s) {
    s->on = NULL;
    for (QExpr *key = s->using; key; key = key->next) {
        scope->end = s;
        q_bind(exec, scope, key, false, false);
        scope->end = s->next;
        QExpr *right = allocate(sizeof(QExpr));
        *right = (QExpr){.op = QE_COLUMN, .name = key->name, .qualifier = s->alias};
        q_bind(exec, scope, right, false, false);
        q_common(key->type, right->type);
        QExpr *test = allocate(sizeof(QExpr));
        *test = (QExpr){.op = QE_EQ, .a = key, .b = right, .type = QT_BOOL};
        if (s->on) {
            QExpr *both = allocate(sizeof(QExpr));
            *both = (QExpr){.op = QE_AND, .a = s->on, .b = test, .type = QT_BOOL};
            s->on = both;
        } else s->on = test;
    }
}

static QReference *equijoin(const QSource *s, QReference **left) {
    QExpr *test = s->on;
    while (test && test->op == QE_AND) test = test->a;
    if (!test || test->op != QE_EQ || test->any || test->all || !test->b ||
        test->a->op != QE_COLUMN || test->b->op != QE_COLUMN) return NULL;
    QReference *a = test->a->reference, *b = test->b->reference;
    if (a->next || b->next || a->source == b->source) return NULL;
    if (b->source == s) {
        *left = a;
        return b;
    }
    if (a->source == s) {
        *left = b;
        return a;
    }
    return NULL;
}

void q_sources(QExecution *exec, QScope *scope) {
    for (QSource *s = scope->select->from; s; s = s->next) {
        scope->end = s;
        s->row = UINT32_MAX;
        if (s->select) {
            scope->end = scope->select->from;
            s->data = q_execute(exec, scope, s->select);
        } else if (s->series) s->data = series(exec, scope, s);
        else if (s->closure) {
            if (!q_same(s->name, "calls")) fatal("closure is defined only for calls");
            QueryIndex *current = exec->index;
            if (s->revision) exec->index = s->revision->index;
            s->data = q_closure(exec, scope, s);
            exec->index = current;
        } else s->data = lookup(exec, scope, s);
        s->data = q_rename(s->data, s->aliases);
        scope->end = s->next;
        if (s->using) bind_using(exec, scope, s);
        else if (s->on) {
            q_bind(exec, scope, s->on, false, false);
            if (s->on->type && s->on->type != QT_BOOL) fatal("JOIN condition must be boolean");
        }
        QReference *probe = NULL;
        const char *step = !s->slot ? "scan" : !s->series && equijoin(s, &probe) ? "hash join" : "nested join";
        const char *name = s->name;
        if (exec->explain && s->revision) name = format("%s as of %s", name, s->revision->commit);
        q_note(exec, step, name, s->data->count);
    }
    scope->end = NULL;
}

static void add_row(QRows *rows, QSource *first, QSource *last) {
    if (rows->count == Q_MAX_ROWS) fatal("query join exceeds row limit, narrow the search");
    if (rows->capacity == rows->count) {
        size_t bytes = rows->capacity * rows->width * sizeof(unsigned);
        rows->capacity = rows->capacity ? rows->capacity * 2 : 64;
        rows->indices = resize_array(rows->indices, bytes, bytes, rows->capacity * rows->width * sizeof(unsigned));
    }
    unsigned *dst = rows->indices + (size_t)rows->count++ * rows->width;
    for (QSource *s = first; s != last; s = s->next) dst[s->slot] = s->row;
}

typedef struct {
    QReference *probe;
    unsigned *buckets, *next, mask;
} HashJoin;

static HashJoin build_hash(QExecution *exec, QSource *s) {
    HashJoin h = {0};
    if (s->series) return h;
    QReference *key = equijoin(s, &h.probe);
    if (!key) return h;
    unsigned count = s->data->count;
    q_charge(exec, count);
    unsigned capacity = 16;
    while (capacity < count * 2) capacity *= 2;
    h.mask = capacity - 1;
    h.buckets = allocate(capacity * sizeof(unsigned));
    h.next = allocate(count * sizeof(unsigned));
    for (unsigned i = count; i > 0; --i) {
        QValue value = q_get(s->data, i - 1, key->column);
        if (!value.type) continue;
        unsigned bucket = (unsigned)q_hash(value) & h.mask;
        h.next[i - 1] = h.buckets[bucket];
        h.buckets[bucket] = i;
    }
    return h;
}

static QRows *join(QRun *run, QRows *input, QSource *s, unsigned ceiling) {
    QSelect *query = run->scope->select;
    QSource *first = query->from;
    QRows *rows = allocate(sizeof(QRows));
    rows->width = s->slot + 1;
    HashJoin h = build_hash(run->exec, s);
    unsigned count = s->data->count;
    bool right = s->join == QJ_RIGHT || s->join == QJ_FULL;
    bool *seen = right ? allocate(count * sizeof(bool)) : NULL;
    QExpr *filter = s->next ? NULL : query->where;
    for (unsigned i = 0; i < input->count && rows->count < ceiling; ++i) {
        unsigned *data = input->indices + (size_t)i * input->width;
        for (QSource *prev = first; prev != s; prev = prev->next) prev->row = data[prev->slot];
        unsigned index = 1;
        if (s->series) {
            run->scope->end = s;
            QValue list = q_eval(run, s->series);
            run->scope->end = NULL;
            if (list.type && list.type != QT_LIST) fatal("table function requires an array result");
            index = s->data->count + 1;
            if (list.type) {
                for (unsigned j = 0; j < list.data.list->count; ++j)
                    Q_ROW(s->data, list.data.list->items[j]);
            }
            count = s->data->count;
        }
        if (h.probe) {
            QValue probe = q_read(h.probe->source, h.probe->column);
            index = probe.type ? h.buckets[q_hash(probe) & h.mask] : 0;
        }
        bool matched = false;
        while (index && index <= count && rows->count < ceiling) {
            q_charge(run->exec, rows->width);
            s->row = index - 1;
            index = h.probe ? h.next[s->row] : index + 1;
            if (s->on && !q_predicate(run, s->on)) continue;
            matched = true;
            if (seen) seen[s->row] = true;
            if (!filter || q_predicate(run, filter)) add_row(rows, first, s->next);
        }
        if (!matched && (s->join == QJ_LEFT || s->join == QJ_FULL)) {
            s->row = UINT32_MAX;
            if (!filter || q_predicate(run, filter)) add_row(rows, first, s->next);
        }
    }
    if (seen) {
        for (QSource *prev = first; prev != s; prev = prev->next) prev->row = UINT32_MAX;
        for (unsigned i = 0; i < count && rows->count < ceiling; ++i) {
            if (seen[i]) continue;
            s->row = i;
            if (!filter || q_predicate(run, filter)) add_row(rows, first, s->next);
        }
    }
    return rows;
}

QRows *q_scan(QExecution *exec, QScope *scope, unsigned ceiling) {
    QRun run = {.exec = exec, .scope = scope};
    QRows *rows = allocate(sizeof(QRows));
    rows->count = 1;
    rows->indices = allocate(sizeof(unsigned));
    QSelect *select = scope->select;
    if (!select->from && select->where && !q_predicate(&run, select->where)) rows->count = 0;
    for (QSource *s = select->from; s; s = s->next)
        rows = join(&run, rows, s, s->next ? Q_MAX_ROWS + 1 : ceiling);
    return rows;
}
