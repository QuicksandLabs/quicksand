#include "query_plan.h"
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>

QType q_cast_type(const char *name) {
    if (q_same(name, "int") || q_same(name, "integer") || q_same(name, "bigint")) return QT_INT;
    if (q_same(name, "bool") || q_same(name, "boolean")) return QT_BOOL;
    if (q_same(name, "real") || q_same(name, "float") || q_same(name, "double") || q_same(name, "numeric"))
        return QT_REAL;
    if (q_same(name, "text") || q_same(name, "varchar") || q_same(name, "str")) return QT_TEXT;
    fatal("unsupported query type '%s'", name);
}

QValue q_cast(QValue value, QType to) {
    if (!value.type || value.type == to) return value;
    if (to == QT_TEXT) return q_text(q_render(value));
    if (to == QT_BOOL && value.type == QT_INT) return q_bool(value.data.integer != 0);
    if (to == QT_INT && value.type == QT_BOOL) return q_int(value.data.integer);
    if (to == QT_REAL && value.type == QT_INT) return q_real((double)value.data.integer);
    if (to == QT_INT && value.type == QT_REAL) {
        double n = value.data.real;
        if (n >= 0x1p63 || n < -0x1p63) fatal("query cast out of range");
        return q_int((int64_t)n);
    }
    if (value.type == QT_TEXT) {
        const char *s = value.data.text;
        if (to == QT_BOOL) {
            if (q_same(s, "true") || q_same(s, "1")) return q_bool(true);
            if (q_same(s, "false") || q_same(s, "0")) return q_bool(false);
        }
        if (to == QT_INT || to == QT_REAL) {
            char *end;
            errno = 0;
            int64_t integer_value = 0;
            double real = 0;
            if (to == QT_INT) integer_value = strtoll(s, &end, 10);
            else real = strtod(s, &end);
            if (end != s && !errno && isfinite(real)) {
                while (isspace((unsigned char)*end)) ++end;
                if (!*end) return to == QT_INT ? q_int(integer_value) : q_real(real);
            }
        }
    }
    fatal("invalid query cast from %s to %s", q_type_name(value.type), q_type_name(to));
}

static QValue arithmetic(QOp op, QValue a, QValue b) {
    if (!q_numeric(a.type) || !q_numeric(b.type)) fatal("arithmetic requires numbers");
    if (a.type == QT_REAL || b.type == QT_REAL) {
        double x = q_number(a), y = q_number(b), z;
        switch (op) {
        case QE_ADD: z = x + y; break;
        case QE_SUB: z = x - y; break;
        case QE_MUL: z = x * y; break;
        case QE_DIV:
            if (!y) fatal("query division by zero");
            z = x / y;
            break;
        default: fatal("invalid floating operation");
        }
        if (!isfinite(z)) fatal("query floating overflow");
        return q_real(z);
    }
    int64_t x = a.data.integer, y = b.data.integer, z;
    bool overflow = false;
    switch (op) {
    case QE_ADD: overflow = __builtin_add_overflow(x, y, &z); break;
    case QE_SUB: overflow = __builtin_sub_overflow(x, y, &z); break;
    case QE_MUL: overflow = __builtin_mul_overflow(x, y, &z); break;
    case QE_DIV: case QE_MOD:
        if (!y) fatal("query division by zero");
        if (x == INT64_MIN && y == -1) {
            if (op == QE_MOD) return q_int(0);
            fatal("query integer overflow");
        }
        z = op == QE_DIV ? x / y : x % y;
        break;
    default: fatal("invalid arithmetic operation");
    }
    if (overflow) fatal("query integer overflow");
    return q_int(z);
}

static QValue comparison(QOp op, QValue a, QValue b) {
    if (!a.type || !b.type) return q_null();
    int order = q_compare(a, b);
    switch (op) {
    case QE_EQ: case QE_IN: return q_bool(!order);
    case QE_NE: return q_bool(order != 0);
    case QE_LT: return q_bool(order < 0);
    case QE_LE: return q_bool(order <= 0);
    case QE_GT: return q_bool(order > 0);
    case QE_GE: return q_bool(order >= 0);
    default: fatal("invalid comparison");
    }
}

static QValue quantified(QRun *run, QExpr *e, QValue a) {
    const QTable *table = e->subquery ? q_subquery(run, e) : NULL;
    const QList *list = NULL;
    QExpr *items = NULL;
    unsigned count;
    if (table) count = table->count;
    else if (e->op == QE_IN) {
        items = e->b;
        count = q_count_expr(items);
    } else {
        QValue v = q_eval(run, e->b);
        if (!v.type) return q_null();
        if (v.type != QT_LIST) fatal("ANY and ALL require an array");
        list = v.data.list;
        count = list->count;
    }
    bool unknown = false;
    for (unsigned i = 0; i < count; ++i) {
        q_charge(run->exec, 1);
        QValue b;
        if (table) b = q_get(table, i, 0);
        else if (list) b = list->items[i];
        else {
            b = q_eval(run, items);
            items = items->next;
        }
        QValue result = comparison(e->op, a, b);
        if (!result.type) unknown = true;
        else if (result.data.integer != e->all) return q_bool(!e->all);
    }
    return unknown ? q_null() : q_bool(e->all);
}

static QValue choose(QRun *run, QExpr *expr) {
    QValue key = expr->b ? q_eval(run, expr->b) : q_null();
    for (QExpr *test = expr->a; test; test = test->next->next) {
        QValue value = q_eval(run, test);
        if (expr->b) value = comparison(QE_EQ, key, value);
        if (value.type && value.data.integer) return q_eval(run, test->next);
    }
    return expr->c ? q_eval(run, expr->c) : q_null();
}

static QValue concatenate(QValue a, QValue b) {
    if (a.type == QT_LIST) {
        if (b.type != QT_LIST) fatal("array concatenation requires arrays");
        QList *x = a.data.list, *y = b.data.list;
        QList *out = q_array(x->count + y->count);
        memcpy(out->items, x->items, sizeof(QValue) * x->count);
        memcpy(out->items + x->count, y->items, sizeof(QValue) * y->count);
        return q_list(out);
    }
    return q_text(format("%s%s", q_render(a), q_render(b)));
}

static QValue eval(QRun *run, QExpr *e) {
    switch (e->op) {
    case QE_LITERAL: return e->literal;
    case QE_PARAM: return q_cast(q_text(run->exec->params[e->literal.data.integer - 1]), e->type);
    case QE_COLUMN:
        for (QReference *r = e->reference; r; r = r->next) {
            QValue value = q_read(r->source, r->column);
            if (value.type) return value;
        }
        return q_null();
    case QE_ARRAY: {
        QList *array = q_array(q_count_expr(e->a));
        unsigned i = 0;
        for (QExpr *arg = e->a; arg; arg = arg->next) {
            QValue value = q_eval(run, arg);
            array->items[i++] = e->element ? q_cast(value, e->element) : value;
        }
        return q_list(array);
    }
    case QE_CASE: return choose(run, e);
    case QE_CAST: return q_cast(q_eval(run, e->a), e->type);
    case QE_QUERY: case QE_EXISTS: {
        QTable *table = q_subquery(run, e);
        if (e->op == QE_EXISTS) return q_bool(table->count != 0);
        if (table->count > 1) fatal("scalar subquery returned multiple rows");
        return table->count ? q_get(table, 0, 0) : q_null();
    }
    case QE_FUNCTION: return q_call(run, e);
    case QE_AGGREGATE: return q_aggregate(run, e);
    case QE_WINDOW:
        if (!e->window->results || run->row >= run->rows->count) fatal("unavailable window value");
        return e->window->results[run->row];
    case QE_STAR: fatal("unexpected wildcard");
    default: break;
    }
    QValue a = q_eval(run, e->a);
    if (e->any || e->all || e->op == QE_IN) return quantified(run, e, a);
    if (e->op == QE_AND || e->op == QE_OR) {
        bool short_circuit = e->op == QE_OR;
        if (a.type && a.data.integer == short_circuit) return a;
        QValue b = q_eval(run, e->b);
        if (b.type && b.data.integer == short_circuit) return b;
        return a.type && b.type ? b : q_null();
    }
    if (e->op == QE_IS || e->op == QE_DISTINCT) {
        QValue b = q_eval(run, e->b);
        bool equal = !q_compare(a, b);
        return q_bool(e->op == QE_IS ? equal : !equal);
    }
    if (!a.type) return q_null();
    if (e->op == QE_NOT) return q_bool(!a.data.integer);
    if (e->op == QE_POSITIVE) return a;
    if (e->op == QE_NEGATE) return arithmetic(QE_SUB, q_int(0), a);
    QValue b = q_eval(run, e->b);
    if (e->op == QE_BETWEEN) {
        QValue c = q_eval(run, e->c);
        if ((b.type && q_compare(a, b) < 0) || (c.type && q_compare(a, c) > 0)) return q_bool(false);
        return b.type && c.type ? q_bool(true) : q_null();
    }
    if (!b.type) return q_null();
    if (e->op >= QE_EQ && e->op <= QE_GE) return comparison(e->op, a, b);
    if (e->op >= QE_LIKE && e->op <= QE_SIMILAR) {
        if (a.type != QT_TEXT || b.type != QT_TEXT) fatal("pattern matching requires text");
        return q_bool(q_match(run, e, a.data.text, b.data.text));
    }
    if (e->op == QE_CONCAT) return concatenate(a, b);
    return arithmetic(e->op, a, b);
}

QValue q_eval(QRun *run, QExpr *e) {
    q_charge(run->exec, 1);
    QValue v = eval(run, e);
    if (v.type && e->type && v.type != e->type) {
        if (v.type == QT_INT && e->type == QT_REAL) return q_real((double)v.data.integer);
        fatal("query result type mismatch, expected %s and received %s", q_type_name(e->type), q_type_name(v.type));
    }
    return v;
}

bool q_predicate(QRun *run, QExpr *e) {
    QValue condition = q_eval(run, e);
    if (condition.type && condition.type != QT_BOOL) fatal("query predicate requires a boolean");
    return condition.type && condition.data.integer;
}
