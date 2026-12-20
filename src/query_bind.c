#include "query_plan.h"

unsigned q_distance(const char *a, const char *b) {
    unsigned row[129];
    size_t n = strlen(a), m = strlen(b);
    if (n >= 129 || m >= 129) return UINT32_MAX;
    for (unsigned i = 0; i <= m; ++i) row[i] = i;
    for (unsigned i = 1; i <= n; ++i) {
        unsigned previous = row[0];
        row[0] = i;
        for (unsigned j = 1; j <= m; ++j) {
            unsigned x = previous + (a[i - 1] != b[j - 1]);
            previous = row[j];
            if (previous + 1 < x) x = previous + 1;
            if (row[j - 1] + 1 < x) x = row[j - 1] + 1;
            row[j] = x;
        }
    }
    return row[m];
}

QType q_common(QType a, QType b) {
    if (!a) return b;
    if (!b || a == b) return a;
    if (q_numeric(a) && q_numeric(b)) return QT_REAL;
    fatal("incompatible query types %s and %s", q_type_name(a), q_type_name(b));
}

static bool merged(const QSource *source, const char *name) {
    for (QExpr *u = source->using; u; u = u->next)
        if (q_same(u->name, name)) return true;
    return false;
}

static void resolve_column(QScope *scope, QExpr *expr) {
    const char *name = expr->name;
    expr->reference = NULL;
    expr->type = QT_NULL;
    QReference **tail = &expr->reference;
    for (QScope *current = scope; current; current = current->parent) {
        bool found_table = false;
        for (QSource *s = current->select->from; s && s != current->end; s = s->next) {
            if (!s->data || (expr->qualifier && !q_same(s->alias, expr->qualifier))) continue;
            found_table = true;
            for (unsigned i = 0; i < s->data->width; ++i) {
                QColumn c = s->data->columns[i];
                if (!q_same(name, c.name)) continue;
                if (expr->reference && (expr->qualifier || !merged(s, name)))
                    fatal("ambiguous query column '%s', qualify it with a table name", name);
                *tail = allocate(sizeof(QReference));
                (*tail)->source = s;
                (*tail)->column = i;
                tail = &(*tail)->next;
                expr->type = q_common(expr->type, c.type);
                expr->element = q_common(expr->element, c.element);
            }
        }
        if (expr->reference) return;
        if (found_table && expr->qualifier) break;
    }
    const char *suggestion = NULL;
    unsigned best = 4;
    for (QScope *current = scope; current; current = current->parent) {
        for (QSource *s = current->select->from; s && s != current->end; s = s->next) {
            if (!s->data || (expr->qualifier && !q_same(s->alias, expr->qualifier))) continue;
            for (unsigned i = 0; i < s->data->width; ++i) {
                const char *candidate = s->data->columns[i].name;
                unsigned d = q_distance(name, candidate);
                if (d < best) {
                    suggestion = candidate;
                    best = d;
                }
            }
        }
    }
    const char *full = expr->qualifier ? format("%s.%s", expr->qualifier, expr->name) : name;
    if (suggestion) fatal("unknown query column '%s', did you mean '%s'?", full, suggestion);
    fatal("unknown query column '%s'", full);
}

static void require_type(QExpr *expr, QType kind) {
    if (expr->op == QE_PARAM || !expr->type) expr->type = kind;
    if (expr->type && expr->type != kind)
        fatal("query at byte %u requires %s, got %s", expr->pos + 1, q_type_name(kind), q_type_name(expr->type));
}

static QType unify(QExpr *left, QExpr *right) {
    if (left->op == QE_PARAM && right->type) left->type = right->type;
    if (right->op == QE_PARAM && left->type) right->type = left->type;
    return q_common(left->type, right->type);
}

static QType result_type(QExpr *e) {
    QExpr *a = e->a, *b = e->b;
    switch (e->op) {
    case QE_CAST: return q_cast_type(e->name);
    case QE_IS:
        if (b->type) require_type(a, QT_BOOL);
        return QT_BOOL;
    case QE_EQ: case QE_NE: case QE_LT: case QE_LE: case QE_GT: case QE_GE: case QE_DISTINCT:
        if (e->any || e->all) {
            if (b) {
                require_type(b, QT_LIST);
                if (a->op == QE_PARAM && b->element) a->type = b->element;
                q_common(a->type, b->element);
            }
        } else unify(a, b);
        return QT_BOOL;
    case QE_BETWEEN:
        unify(a, b);
        unify(a, e->c);
        return QT_BOOL;
    case QE_IN:
        for (QExpr *item = b; item; item = item->next) unify(a, item);
        return QT_BOOL;
    case QE_NOT: case QE_AND: case QE_OR:
        require_type(a, QT_BOOL);
        if (b) require_type(b, QT_BOOL);
        return QT_BOOL;
    case QE_LIKE: case QE_ILIKE: case QE_MATCH: case QE_IMATCH: case QE_SIMILAR:
        require_type(a, QT_TEXT);
        require_type(b, QT_TEXT);
        return QT_BOOL;
    case QE_CONCAT:
        if (a->type == QT_LIST || b->type == QT_LIST) {
            require_type(a, QT_LIST);
            require_type(b, QT_LIST);
            e->element = q_common(a->element, b->element);
            return QT_LIST;
        }
        if (a->type != QT_TEXT && b->type != QT_TEXT && a->type && b->type)
            fatal("concatenation requires text or arrays");
        return QT_TEXT;
    case QE_ADD: case QE_SUB: case QE_MUL: case QE_DIV: case QE_MOD:
    case QE_POSITIVE: case QE_NEGATE: {
        QType type = b ? unify(a, b) : a->type;
        if (type && !q_numeric(type)) fatal("arithmetic requires numbers");
        if (e->op == QE_MOD && type == QT_REAL) fatal("remainder requires integers");
        return type;
    }
    case QE_CASE: {
        QType type = e->c ? e->c->type : QT_NULL;
        e->element = e->c ? e->c->element : QT_NULL;
        for (QExpr *when = a; when; when = when->next->next) {
            if (b) unify(b, when);
            else require_type(when, QT_BOOL);
            type = q_common(type, when->next->type);
            e->element = q_common(e->element, when->next->element);
        }
        return type;
    }
    case QE_ARRAY: {
        for (QExpr *x = a; x; x = x->next) e->element = q_common(e->element, x->type);
        return QT_LIST;
    }
    case QE_FUNCTION: case QE_AGGREGATE: case QE_WINDOW: return q_function_type(e);
    default: fatal("invalid query expression");
    }
}

static void bind(QExecution *exec, QScope *scope, QExpr *e, bool aggregate, bool window, unsigned depth) {
    if (!e) return;
    if (depth == Q_MAX_DEPTH) fatal("query expression depth limit reached");
    q_charge(exec, 1);
    e->element = QT_NULL;
    if (depth && q_series(e)) fatal("table function '%s' must be at the top of SELECT or FROM", e->name);
    switch (e->op) {
    case QE_LITERAL:
        e->type = e->literal.type;
        return;
    case QE_PARAM:
        if (e->literal.data.integer > exec->param_count)
            fatal("missing query parameter $%lld", (long long)e->literal.data.integer);
        e->type = QT_TEXT;
        return;
    case QE_COLUMN:
        resolve_column(scope, e);
        return;
    case QE_STAR:
        fatal("'*' requires a projection or count(*)");
    case QE_AGGREGATE:
        if (!aggregate) fatal("aggregate '%s' is not allowed here", e->name);
        scope->aggregate = true;
        aggregate = window = false;
        break;
    case QE_WINDOW:
        scope->windows = true;
        if (!window) fatal("window function '%s' is not allowed here", e->name);
        aggregate = window = false;
        for (QExpr *x = e->window->partition; x; x = x->next) bind(exec, scope, x, false, false, depth + 1);
        for (QOrder *o = e->window->order; o; o = o->next) bind(exec, scope, o->expr, false, false, depth + 1);
        break;
    default: break;
    }
    if (e->subquery) {
        bool previous = exec->planning;
        exec->planning = true;
        QTable *schema = q_execute(exec, scope, e->subquery);
        exec->planning = previous;
        if (e->op == QE_EXISTS) {
            e->type = QT_BOOL;
            return;
        }
        if (schema->width != 1) fatal("subquery must return exactly one column");
        if (e->op == QE_QUERY) {
            e->type = schema->columns[0].type;
            e->element = schema->columns[0].element;
            return;
        }
        bind(exec, scope, e->a, aggregate, window, depth + 1);
        q_common(e->a->type, schema->columns[0].type);
        e->type = QT_BOOL;
        return;
    }
    bool args = e->op == QE_FUNCTION || e->op == QE_AGGREGATE || e->op == QE_WINDOW ||
                e->op == QE_CASE || e->op == QE_ARRAY;
    for (QExpr *x = e->a; x; x = args ? x->next : NULL) {
        if (x->op == QE_STAR && e->op == QE_AGGREGATE && q_same(e->name, "count") &&
            x == e->a && !x->next && !e->distinct && !x->qualifier) continue;
        bind(exec, scope, x, aggregate, window, depth + 1);
    }
    for (QExpr *x = e->b; x; x = e->op == QE_IN ? x->next : NULL)
        bind(exec, scope, x, aggregate, window, depth + 1);
    bind(exec, scope, e->c, aggregate, window, depth + 1);
    if (e->filter) {
        bind(exec, scope, e->filter, false, false, depth + 1);
        require_type(e->filter, QT_BOOL);
    }
    e->type = result_type(e);
}

void q_bind(QExecution *exec, QScope *scope, QExpr *expr, bool aggregates, bool windows) {
    bind(exec, scope, expr, aggregates, windows, 0);
}

static bool same_expr(const QExpr *a, const QExpr *b) {
    if (a == b) return true;
    if (!a || !b || a->op != b->op || a->subquery || b->subquery || a->window || b->window) return false;
    if (a->op == QE_COLUMN)
        return a->reference->source == b->reference->source && a->reference->column == b->reference->column;
    if (a->op == QE_LITERAL || a->op == QE_PARAM)
        return a->literal.type == b->literal.type && !q_compare(a->literal, b->literal);
    if (a->name && (!b->name || !q_same(a->name, b->name))) return false;
    if (a->distinct != b->distinct || a->any != b->any || a->all != b->all) return false;
    if (!same_expr(a->c, b->c) || !same_expr(a->filter, b->filter)) return false;
    const QExpr *x = a->a, *y = b->a;
    while (x && y) {
        if (!same_expr(x, y)) return false;
        x = x->next;
        y = y->next;
    }
    if (x || y) return false;
    x = a->b;
    y = b->b;
    while (x && y) {
        if (!same_expr(x, y)) return false;
        x = x->next;
        y = y->next;
    }
    return !x && !y;
}

static void check_grouping(QScope *scope, QExpr *e) {
    if (!e || e->op == QE_AGGREGATE) return;
    if (e->window) fatal("window functions over grouped rows require a subquery");
    for (QExpr *key = scope->select->group; key; key = key->next)
        if (same_expr(key, e)) return;
    if (e->op == QE_COLUMN) {
        for (QSource *s = scope->select->from; s; s = s->next)
            if (s == e->reference->source) fatal("column '%s' must be grouped or aggregated", e->name);
        return;
    }
    for (QExpr *x = e->a; x; x = x->next) check_grouping(scope, x);
    for (QExpr *x = e->b; x; x = x->next) check_grouping(scope, x);
    check_grouping(scope, e->c);
}

static const char *heading(QExpr *e, unsigned i) {
    if (e->alias) return e->alias;
    if (e->name && e->op != QE_CAST) return e->name;
    return format("column%u", i + 1);
}

static int output_column(QScope *scope, QExpr *key) {
    if (key->op == QE_LITERAL && key->literal.type == QT_INT) {
        int64_t n = key->literal.data.integer;
        if (n < 1 || n > scope->width) fatal("invalid query column number %lld", (long long)n);
        return (int)n - 1;
    }
    if (key->op != QE_COLUMN || key->qualifier) return -1;
    int column = -1;
    for (unsigned i = 0; i < scope->width; ++i) {
        if (!q_same(heading(scope->outputs[i], i), key->name)) continue;
        if (column != -1) fatal("ambiguous output column '%s'", key->name);
        column = (int)i;
    }
    return column;
}

static void project(QExecution *exec, QScope *scope, QExpr *e) {
    if (scope->width == Q_MAX_COLUMNS) fatal("too many query columns");
    bind(exec, scope, e, true, true, 0);
    scope->outputs[scope->width++] = e;
}

void q_project(QExecution *exec, QScope *scope) {
    QSelect *select = scope->select;
    scope->outputs = allocate(Q_MAX_COLUMNS * sizeof(QExpr *));
    for (QExpr *e = select->fields; e; e = e->next) {
        if (e->op != QE_STAR) {
            project(exec, scope, e);
            continue;
        }
        if (e->alias) fatal("a wildcard cannot have an alias");
        bool found = false;
        for (QSource *s = select->from; s; s = s->next) {
            if (e->qualifier && !q_same(s->alias, e->qualifier)) continue;
            found = true;
            for (unsigned j = 0; j < s->data->width; ++j) {
                const char *name = s->data->columns[j].name;
                if (!e->qualifier && merged(s, name)) continue;
                QExpr *col = allocate(sizeof(QExpr));
                col->op = QE_COLUMN;
                col->name = name;
                col->qualifier = s->alias;
                for (QSource *other = s->next; !e->qualifier && other; other = other->next)
                    if (merged(other, name)) col->qualifier = NULL;
                project(exec, scope, col);
            }
        }
        if (!found) fatal("wildcard requires a matching source table");
    }
    if (select->where) {
        bind(exec, scope, select->where, false, false, 0);
        require_type(select->where, QT_BOOL);
    }
    for (QExpr *key = select->group; key; key = key->next) {
        int column = output_column(scope, key);
        if (column >= 0) {
            QExpr *next = key->next;
            *key = *scope->outputs[column];
            key->next = next;
        }
        bind(exec, scope, key, false, false, 0);
        if (q_series(key)) fatal("table functions cannot be grouping keys");
        scope->aggregate = true;
    }
    if (select->having) {
        bind(exec, scope, select->having, true, false, 0);
        require_type(select->having, QT_BOOL);
        scope->aggregate = true;
    }
    unsigned width = scope->width;
    for (QOrder *o = select->order; o; o = o->next) {
        int column = output_column(scope, o->expr);
        if (column >= 0) o->column = (unsigned)column;
        else {
            bind(exec, scope, o->expr, true, true, 0);
            unsigned i = 0;
            while (i < scope->width && !same_expr(scope->outputs[i], o->expr)) ++i;
            if (i < scope->width) o->column = i;
            else {
                if (select->distinct) fatal("ORDER BY expression must be selected with DISTINCT");
                if (width == Q_MAX_COLUMNS) fatal("too many query columns");
                scope->outputs[width] = o->expr;
                o->column = width++;
            }
        }
    }
    scope->schema = q_table("result", width);
    for (unsigned i = 0; i < width; ++i) {
        QExpr *e = scope->outputs[i];
        if (scope->aggregate) check_grouping(scope, e);
        QColumn column = {heading(e, i), e->type, e->element};
        if (q_series(e)) {
            scope->expands = true;
            column.type = e->element;
            column.element = q_same(e->name, "regexp_matches") ? QT_TEXT : QT_NULL;
        }
        scope->schema->columns[i] = column;
    }
    if (scope->expands) scope->projected = allocate(width * sizeof(QValue));
    if (select->having) check_grouping(scope, select->having);
}
