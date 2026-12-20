#include "query_plan.h"
#include "work.h"
#include "cache.h"
#include "index.h"
#include "coverage_data.h"

void q_note(QExecution *exec, const char *step, const char *detail, int64_t rows) {
    if (exec->explain)
        Q_ROW(exec->plan, q_int(exec->depth), q_text(step), q_text(detail), rows < 0 ? q_null() : q_int(rows));
}

static unsigned row_limit(QExecution *exec, QExpr *expr, unsigned fallback) {
    if (!expr) return fallback;
    QSelect select = {0};
    QScope scope = {.select = &select};
    QRun run = {.scope = &scope, .exec = exec};
    q_bind(exec, &scope, expr, false, false);
    if (expr->op == QE_PARAM) expr->type = QT_INT;
    if (expr->type && expr->type != QT_INT) fatal("LIMIT and OFFSET require integers");
    if (exec->planning) return fallback;
    QValue value = q_eval(&run, expr);
    if (!value.type) return fallback;
    if (value.data.integer < 0) fatal("negative query LIMIT or OFFSET");
    return value.data.integer > Q_MAX_ROWS ? Q_MAX_ROWS + 1 : (unsigned)value.data.integer;
}

static bool refers_to(QSelect *select, const char *name) {
    if (!select) return false;
    if (select->set != QS_SELECT)
        return refers_to(select->left, name) || refers_to(select->right, name);
    for (QSource *s = select->from; s; s = s->next)
        if ((!s->revision && q_same(s->name, name)) || refers_to(s->select, name)) return true;
    return false;
}

static void common_table(QExecution *exec, QScope *scope, QWith *cte) {
    QSelect *q = cte->select;
    if (!scope->select->recursive || !refers_to(q, cte->name)) {
        cte->data = q_rename(q_execute(exec, scope, q), cte->columns);
        q_note(exec, "common table", cte->name, -1);
        return;
    }
    if (q->set != QS_UNION || q->with || q->order || q->limit || q->offset || refers_to(q->left, cte->name))
        fatal("recursive query '%s' requires a nonrecursive term UNION a recursive term", cte->name);
    QTable *front = q_rename(q_execute(exec, scope, q->left), cte->columns);
    if (!q->all) front = q_distinct(exec, front);
    QTable *out = q_table(cte->name, front->width);
    memcpy(out->columns, front->columns, front->width * sizeof(QColumn));
    for (unsigned i = 0; i < front->count; ++i) q_copy(out, front, i);
    for (unsigned iteration = 0;; ++iteration) {
        if (iteration == 1024) fatal("recursive query '%s' exceeded 1024 iterations", cte->name);
        cte->data = front;
        QTable *step = q_execute(exec, scope, q->right);
        if (step->width != out->width) fatal("recursive query column count mismatch");
        for (unsigned i = 0; i < step->width; ++i) {
            if (out->columns[i].type != step->columns[i].type ||
                (out->columns[i].element && step->columns[i].element &&
                 out->columns[i].element != step->columns[i].element))
                fatal("recursive query column type mismatch, use an explicit cast");
            step->columns[i].name = out->columns[i].name;
        }
        if (exec->planning || !front->count) break;
        if (!q->all) step = q_set_op(exec, QS_EXCEPT, false, step, out);
        if (!step->count) break;
        for (unsigned i = 0; i < step->count; ++i) q_copy(out, step, i);
        front = step;
    }
    cte->data = out;
    q_note(exec, "recursive union", cte->name, -1);
}

static QTable *set_operation(QExecution *exec, QScope *scope) {
    QSelect *select = scope->select;
    QTable *left = q_execute(exec, scope, select->left);
    QTable *right = q_execute(exec, scope, select->right);
    QTable *table = q_set_op(exec, select->set, select->all, left, right);
    for (QOrder *o = select->order; o; o = o->next) {
        QExpr *e = o->expr;
        if (e->op == QE_COLUMN && !e->qualifier) o->column = q_column(table, e->name);
        else if (e->op == QE_LITERAL && e->literal.type == QT_INT && e->literal.data.integer > 0 &&
                 e->literal.data.integer <= table->width) o->column = (unsigned)e->literal.data.integer - 1;
        else fatal("ORDER BY on a set requires a column name or number");
    }
    scope->width = table->width;
    q_note(exec, select->set == QS_UNION ? "union" : select->set == QS_INTERSECT ? "intersect" : "except",
           select->all ? "all" : "distinct", -1);
    return table;
}

void q_emit(QRun *run) {
    QScope *scope = run->scope;
    QTable *out = scope->schema;
    if (!scope->expands) {
        unsigned row = q_add(out);
        for (unsigned j = 0; j < out->width; ++j)
            q_set(out, row, j, q_eval(run, scope->outputs[j]));
        return;
    }
    unsigned count = 0;
    for (unsigned j = 0; j < out->width; ++j) {
        QExpr *expr = scope->outputs[j];
        QValue value = q_eval(run, expr);
        scope->projected[j] = value;
        if (q_series(expr) && value.type && value.data.list->count > count) count = value.data.list->count;
    }
    q_charge(run->exec, (size_t)count * out->width);
    for (unsigned i = 0; i < count; ++i) {
        unsigned row = q_add(out);
        for (unsigned j = 0; j < out->width; ++j) {
            QValue value = scope->projected[j];
            if (q_series(scope->outputs[j]) && value.type)
                value = i < value.data.list->count ? value.data.list->items[i] : q_null();
            q_set(out, row, j, value);
        }
    }
}

static QTable *selection(QExecution *exec, QScope *scope, unsigned ceiling) {
    QSelect *select = scope->select;
    q_sources(exec, scope);
    q_project(exec, scope);
    if (select->where) q_note(exec, "filter", NULL, -1);
    if (scope->aggregate) q_note(exec, "aggregate", select->group ? "hash groups" : "all rows", -1);
    if (scope->windows) q_note(exec, "window", NULL, -1);
    if (scope->expands) q_note(exec, "expand", NULL, -1);
    if (select->distinct) q_note(exec, "distinct", NULL, -1);
    if (exec->planning) return scope->schema;
    if (select->distinct || select->order || scope->aggregate || scope->windows || scope->expands)
        ceiling = Q_MAX_ROWS + 1;
    QRun run = {.exec = exec, .scope = scope};
    run.rows = q_scan(exec, scope, ceiling);
    if (scope->aggregate) q_groups(&run);
    else {
        if (scope->windows) q_windows(&run);
        for (unsigned i = 0; i < run.rows->count; ++i) {
            q_load_row(&run, i);
            q_emit(&run);
        }
    }
    return select->distinct ? q_distinct(exec, scope->schema) : scope->schema;
}

QTable *q_execute(QExecution *exec, QScope *outer, QSelect *select) {
    if (++exec->depth > Q_MAX_DEPTH) fatal("query nesting too deep");
    q_charge(exec, 256);
    QScope scope = {.select = select, .parent = outer, .end = select->from};
    for (QWith *cte = select->with; cte; cte = cte->next) cte->data = NULL;
    for (QWith *cte = select->with; cte; cte = cte->next) common_table(exec, &scope, cte);
    unsigned limit = row_limit(exec, select->limit, Q_MAX_ROWS + 1);
    unsigned offset = row_limit(exec, select->offset, 0);
    QTable *table = select->set == QS_SELECT ?
        selection(exec, &scope, limit + offset) : set_operation(exec, &scope);
    if (select->order) q_note(exec, "sort", "stable", -1);
    if (select->limit || select->offset) q_note(exec, "limit", NULL, -1);
    --exec->depth;
    return q_sort_result(table, select->order, scope.width, offset, limit);
}

QTable *q_subquery(QRun *run, QExpr *expr) {
    QTable *result = q_execute(run->exec, run->scope, expr->subquery);
    if (expr->op != QE_EXISTS && result->width != 1)
        fatal("subquery must return exactly one column");
    return result;
}

static QTable *describe(QueryIndex *index, const char *name) {
    QTable *out = q_table("describe", 4);
    out->columns[0] = (QColumn){"table", QT_TEXT, QT_NULL};
    out->columns[1] = (QColumn){"column", QT_TEXT, QT_NULL};
    out->columns[2] = (QColumn){"type", QT_TEXT, QT_NULL};
    out->columns[3] = (QColumn){"example", QT_TEXT, QT_NULL};
    for (unsigned i = 0; i < QT_SOURCES; ++i) {
        QTable *table = &index->tables[i];
        if (name && !q_same(name, table->name)) continue;
        for (unsigned j = 0; j < table->width; ++j) {
            const char *column = table->columns[j].name;
            const char *example = format("select %s from %s limit 10", column, table->name);
            Q_ROW(out, q_text(table->name), q_text(column), q_text(q_type_name(table->columns[j].type)),
                  q_text(example));
        }
    }
    if (!out->count) fatal("unknown query table '%s'", name);
    return out;
}

static QStatement prepare(const char *sql, int count, const char *const *params) {
    for (int i = 0; i < count; ++i) {
        size_t length = strlen(params[i]);
        for (size_t at = 0; at < length;) {
            size_t width = scalar_width((const unsigned char *)params[i] + at, length - at);
            if (!width) fatal("invalid UTF-8 in query parameter $%d", i + 1);
            at += width;
        }
    }
    return q_parse(sql);
}

static QTable *evaluate(QueryIndex *index, QStatement statement, int count, const char *const *params) {
    QExecution exec = {.index = index, .params = params, .param_count = count, .steps = 100000000,
                       .revisions = statement.revisions};
    QTable *result;
    if (statement.command == QC_DESCRIBE) result = describe(index, statement.object);
    else if (statement.command == QC_EXPLAIN) {
        exec.explain = exec.planning = true;
        exec.plan = q_table("plan", 4);
        exec.plan->columns[0] = (QColumn){"depth", QT_INT, QT_NULL};
        exec.plan->columns[1] = (QColumn){"operation", QT_TEXT, QT_NULL};
        exec.plan->columns[2] = (QColumn){"source", QT_TEXT, QT_NULL};
        exec.plan->columns[3] = (QColumn){"rows", QT_INT, QT_NULL};
        q_execute(&exec, NULL, statement.select);
        q_note(&exec, "project", NULL, -1);
        result = exec.plan;
    } else result = q_execute(&exec, NULL, statement.select);
    return result;
}

QTable *q_evaluate(QueryIndex *index, const char *sql, int count, const char *const *params) {
    QStatement statement = prepare(sql, count, params);
    if (statement.revisions) fatal("AS OF requires qs query with a local Git repository");
    return evaluate(index, statement, count, params);
}

static Digest request_key(Program *p, const char *sql, const char *mode, int count, const char *const *params) {
    Digest scope = cache_key(p, "query-answer");
    Hash hash = hash_start();
    hash_bytes(&hash, &scope, sizeof(scope));
    hash_string(&hash, sql);
    hash_string(&hash, mode ? mode : "table");
    for (int i = 0; i < count; ++i) hash_string(&hash, params[i]);
    return hash_end(&hash);
}

void query_run(Program *program, const char *path, bool update, const char *sql, const char *mode,
               int count, const char *const *params) {
    QStatement statement = prepare(sql, count, params);
    if (!path) {
        char *entry = NULL;
        if (!statement.revisions) work_select(program, &(WorkOptions){0}, "query", &entry, false);
        path = entry ? entry : program->work_root ? work_join(program->work_root, "main.q") : "main.q";
    }
    if (statement.revisions) q_load_revisions(program, path, update, statement.revisions, count, params);
    QueryIndex *index;
    QueryMemo memo = {0};
    if (!statement.revisions || statement.current) {
        cache_open(program, path, "query");
        bool reusable = update && program->cache && statement.current && !statement.revisions &&
                        statement.command == QC_SELECT;
        Buffer evidence = {0};
        if (statement.coverage) evidence = cache_load(program, cache_key(program, "coverage"));
        if (reusable) {
            memo.request = request_key(program, sql, mode, count, params);
            if (evidence.size) {
                Hash hash = hash_start();
                hash_bytes(&hash, &memo.request, sizeof(memo.request));
                hash_bytes(&hash, evidence.data, evidence.size);
                memo.request = hash_end(&hash);
            }
        }
        index = project_index(program, path, update, reusable ? &memo : NULL);
        if (index && evidence.size) cover_join(program, index, evidence);
    } else {
        index = statement.revisions->next ? q_empty_index() : statement.revisions->index;
    }
    Buffer output = memo.output;
    if (!output.size) {
        output = q_format(evaluate(index, statement, count, params), mode);
        save_query_result(program, &memo, output);
    }
    if (fwrite(output.data, 1, output.size, stdout) != output.size || fflush(stdout))
        fatal("cannot write query output");
}
