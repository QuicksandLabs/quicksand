#ifndef QS_QUERY_PLAN_H
#define QS_QUERY_PLAN_H

#include "query_data.h"

typedef struct QExpr QExpr;
typedef struct QOrder QOrder;
typedef struct QSelect QSelect;
typedef struct QSource QSource;
typedef struct QWith QWith;
typedef struct QWindow QWindow;
typedef struct QRun QRun;
typedef struct QScope QScope;
typedef struct QGraph QGraph;
typedef struct QTypeMap QTypeMap;
typedef struct QPattern QPattern;
typedef struct QRevision QRevision;

struct QRevision {
    const char *name, *commit;
    unsigned parameter;
    QueryIndex *index;
    QRevision *next;
};

typedef enum {
    QE_LITERAL, QE_PARAM, QE_COLUMN, QE_STAR, QE_QUERY, QE_EXISTS, QE_ARRAY, QE_CASE,
    QE_CAST, QE_FUNCTION, QE_AGGREGATE, QE_WINDOW, QE_NOT, QE_NEGATE, QE_POSITIVE,
    QE_OR, QE_AND, QE_EQ, QE_NE, QE_LT, QE_LE, QE_GT, QE_GE, QE_LIKE, QE_ILIKE,
    QE_MATCH, QE_IMATCH, QE_SIMILAR, QE_DISTINCT, QE_IS, QE_BETWEEN, QE_IN, QE_CONCAT,
    QE_ADD, QE_SUB, QE_MUL, QE_DIV, QE_MOD
} QOp;

typedef enum {
    QJ_INNER, QJ_LEFT, QJ_RIGHT, QJ_FULL, QJ_CROSS
} QJoin;

typedef enum {
    QS_SELECT, QS_UNION, QS_EXCEPT, QS_INTERSECT
} QSetOp;

typedef enum {
    QC_SELECT, QC_EXPLAIN, QC_DESCRIBE
} QCommand;

typedef struct QReference {
    QSource *source;
    unsigned column;
    struct QReference *next;
} QReference;

struct QExpr {
    QOp op;
    const char *name, *qualifier, *alias;
    QValue literal;
    QExpr *a, *b, *c, *next, *filter;
    QSelect *subquery;
    QWindow *window;
    QPattern *pattern;
    bool distinct, any, all;
    unsigned depth, pos;
    QType type, element;
    QReference *reference;
};

struct QOrder {
    QExpr *expr;
    bool descending, nulls_first;
    unsigned column;
    QOrder *next;
};

struct QWindow {
    QExpr *partition;
    QOrder *order;
    QValue *results;
};

struct QSource {
    const char *name, *alias;
    char closure;
    QRevision *revision;
    QSelect *select;
    QExpr *series, *aliases, *on, *using;
    QJoin join;
    QSource *next;
    QTable *data;
    unsigned row, slot;
};

struct QWith {
    const char *name;
    QExpr *columns;
    QSelect *select;
    QTable *data;
    QWith *next;
};

struct QSelect {
    QSetOp set;
    bool all, distinct, recursive;
    QSelect *left, *right;
    QWith *with;
    QExpr *fields, *where, *group, *having, *limit, *offset;
    QSource *from;
    QOrder *order;
    unsigned depth;
};

typedef struct {
    QCommand command;
    const char *object;
    QSelect *select;
    QRevision *revisions;
    bool current, coverage;
} QStatement;

typedef struct {
    QueryIndex *index;
    const char *const *params;
    int param_count;
    uint64_t steps;
    unsigned depth;
    bool explain, planning;
    QRevision *revisions;
    QTable *plan;
    struct QPosition *position;
} QExecution;

typedef struct {
    unsigned start, end, count;
} QGroup;

typedef struct {
    unsigned width, count, capacity;
    unsigned *indices;
} QRows;

struct QScope {
    QSelect *select;
    QScope *parent;
    QWith *active;
    QSource *end;
    bool aggregate, windows, expands;
    QTable *schema;
    QExpr **outputs;
    QValue *projected;
    unsigned width;
};

struct QRun {
    QExecution *exec;
    QScope *scope;
    QRows *rows;
    unsigned row;
    QGroup *group;
    unsigned *next;
};

static inline void q_charge(QExecution *exec, size_t units) {
    if (units > exec->steps) fatal("query exceeded its work limit, narrow the search");
    exec->steps -= units;
}

static inline unsigned q_count_expr(const QExpr *arg) {
    unsigned count = 0;
    for (; arg; arg = arg->next) ++count;
    return count;
}

static inline bool q_series(const QExpr *expr) {
    return expr->op == QE_FUNCTION && (q_same(expr->name, "unnest") ||
           q_same(expr->name, "regexp_matches") || q_same(expr->name, "regexp_split_to_table"));
}

static inline void q_load_row(QRun *run, unsigned row) {
    run->row = row;
    QRows *rows = run->rows;
    unsigned *data = rows->indices + (size_t)row * rows->width;
    for (QSource *s = run->scope->select->from; s; s = s->next) s->row = data[s->slot];
}

void q_note(QExecution *exec, const char *step, const char *detail, int64_t rows);
void q_sources(QExecution *exec, QScope *scope);
QTable *q_rename(QTable *table, QExpr *names);
QRows *q_scan(QExecution *exec, QScope *scope, unsigned ceiling);
void q_groups(QRun *run);
void q_emit(QRun *run);
void q_windows(QRun *run);
QTable *q_distinct(QExecution *exec, QTable *table);
QTable *q_set_op(QExecution *exec, QSetOp op, bool all, QTable *left, QTable *right);
QTable *q_sort_result(QTable *table, QOrder *order, unsigned visible, unsigned offset, unsigned limit);
QValue q_read(const QSource *source, unsigned column);
QStatement q_parse(const char *text);
void q_load_revisions(Program *program, const char *path, bool update,
                      QRevision *revisions, int count, const char *const *params);
QueryIndex *q_text_origin(QExecution *exec, const char *text);
QTable *q_execute(QExecution *exec, QScope *outer, QSelect *query);
QTable *q_subquery(QRun *run, QExpr *expr);
QValue q_effects(QExecution *exec, const char *name, const char *slot);
QTable *q_closure(QExecution *exec, QScope *scope, QSource *source);
void q_bind(QExecution *exec, QScope *scope, QExpr *expr, bool aggregates, bool windows);
void q_project(QExecution *exec, QScope *scope);
QValue q_eval(QRun *run, QExpr *expr);
bool q_predicate(QRun *run, QExpr *expr);
QValue q_aggregate(QRun *run, QExpr *expr);
QValue q_call(QRun *run, QExpr *expr);
QType q_function_type(QExpr *expr);
QType q_cast_type(const char *name);
QType q_common(QType a, QType b);
QValue q_cast(QValue value, QType to);
const char *q_render(QValue value);
QValue q_code_function(QRun *run, QExpr *expr, const QValue *args, unsigned count);
QValue q_pattern_function(QRun *run, QExpr *expr, const QValue *args, unsigned count);
bool q_match(QRun *run, QExpr *expr, const char *s, const char *pattern);
bool q_unifies(QExecution *exec, Tokens text, Tokens pattern, Function *scope, bool subterm);
Buffer q_format(const QTable *table, const char *mode);
unsigned q_distance(const char *a, const char *b);

#endif
