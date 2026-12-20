#include "query_plan.h"
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>

typedef enum {
    TOK_EOF, TOK_NAME, TOK_QUOTED, TOK_SYMBOL, TOK_TEXT, TOK_INT, TOK_REAL, TOK_PARAM
} TokenType;

typedef struct {
    const char *sql, *cursor, *text;
    TokenType type;
    unsigned pos, depth, nodes, shadowed;
    QRevision *revisions;
    bool current, coverage;
} Parser;

static _Noreturn void fail(const Parser *p, const char *message) {
    fatal("query at byte %u near '%.48s': %s", p->pos + 1, p->text, message);
}

static void enter(Parser *p) {
    if (++p->depth > Q_MAX_DEPTH) fail(p, "query nesting too deep");
}

static void next(Parser *p) {
    const char *s = p->cursor;
    while (isspace((unsigned char)*s)) ++s;
    p->pos = (unsigned)(s - p->sql);
    p->text = "";
    if (!*s) {
        p->type = TOK_EOF;
        return;
    }
    const char *start = s;
    if (*s == '\'' || *s == '"') {
        char quote = *s++;
        Buffer value = {0};
        while (*s) {
            if (*s == quote) {
                ++s;
                if (*s != quote) {
                    p->text = q_finish(&value);
                    p->type = quote == '\'' ? TOK_TEXT : TOK_QUOTED;
                    p->cursor = s;
                    if (p->type == TOK_QUOTED && !*p->text) fail(p, "empty identifier");
                    return;
                }
            }
            append(&value, s++, 1);
        }
        fail(p, "unterminated quoted value");
    }
    if (*s == '_' || isalpha((unsigned char)*s) || (unsigned char)*s >= 128) {
        p->type = TOK_NAME;
        while (*s == '_' || isalnum((unsigned char)*s) || (unsigned char)*s >= 128) ++s;
    } else if (*s == '$') {
        p->type = TOK_PARAM;
        ++s;
        if (!isdigit((unsigned char)*s)) fail(p, "expected parameter number");
        while (isdigit((unsigned char)*s)) ++s;
    } else if (isdigit((unsigned char)*s) || (*s == '.' && isdigit((unsigned char)s[1]))) {
        p->type = TOK_INT;
        while (isdigit((unsigned char)*s)) ++s;
        if (*s == '.') {
            p->type = TOK_REAL;
            ++s;
            while (isdigit((unsigned char)*s)) ++s;
        }
        if (*s == 'e' || *s == 'E') {
            p->type = TOK_REAL;
            ++s;
            if (*s == '-' || *s == '+') ++s;
            if (!isdigit((unsigned char)*s)) fail(p, "expected exponent digits");
            while (isdigit((unsigned char)*s)) ++s;
        }
    } else {
        static const char *const symbols[] = {
            "!~*", "!~", "~*", "<=", ">=", "!=", "<>", "::", "||", NULL
        };
        p->type = TOK_SYMBOL;
        for (unsigned i = 0; symbols[i]; ++i) {
            size_t size = strlen(symbols[i]);
            if (strncmp(s, symbols[i], size) == 0) {
                s += size;
                break;
            }
        }
        if (s == start) {
            if (!strchr("+-*/%=<>~.,;()[]", *s)) fail(p, "invalid query character");
            ++s;
        }
    }
    char *text = slice(start, (size_t)(s - start));
    if (p->type == TOK_NAME)
        for (char *at = text; *at; ++at) *at = (char)tolower((unsigned char)*at);
    p->text = text;
    p->cursor = s;
}

static bool at(const Parser *p, const char *text) {
    return (p->type == TOK_NAME || p->type == TOK_SYMBOL) && q_same(p->text, text);
}

static bool take(Parser *p, const char *text) {
    if (!at(p, text)) return false;
    next(p);
    return true;
}

static void expect(Parser *p, const char *text) {
    if (!take(p, text)) fail(p, format("expected '%s'", text));
}

static const char *identifier(Parser *p) {
    if (p->type != TOK_NAME && p->type != TOK_QUOTED) fail(p, "expected an identifier");
    const char *name = p->text;
    next(p);
    return name;
}

static const char *alias(Parser *p) {
    static const char *const reserved[] = {
        "select", "from", "where", "join", "left", "right", "inner", "outer", "cross", "full",
        "on", "using", "group", "by", "order", "distinct", "limit", "offset", "having",
        "union", "intersect", "except", "when", "then", "else", "end", "as", "of",
        "asc", "desc", "nulls", "over", "filter", "with", "into", "for", "natural", NULL
    };
    if (take(p, "as") || p->type == TOK_QUOTED) return identifier(p);
    if (p->type != TOK_NAME) return NULL;
    for (unsigned i = 0; reserved[i]; ++i)
        if (at(p, reserved[i])) return NULL;
    return identifier(p);
}

static QSelect *statement(Parser *p, unsigned minimum);
static QExpr *expression(Parser *p, unsigned minimum);
static QOrder *order_by(Parser *p);

static QExpr *node(Parser *p, QOp op) {
    if (++p->nodes > Q_MAX_NODES) fail(p, "query is too complex");
    QExpr *expr = allocate(sizeof(QExpr));
    expr->op = op;
    expr->pos = p->pos;
    return expr;
}

static QExpr *constant(Parser *p, QValue value) {
    QExpr *e = node(p, QE_LITERAL);
    e->literal = value;
    return e;
}

static QExpr *unary(Parser *p, QOp op, QExpr *a) {
    QExpr *e = node(p, op);
    e->a = a;
    return e;
}

static QExpr *binary(Parser *p, QOp op, QExpr *a, QExpr *b) {
    QExpr *e = unary(p, op, a);
    e->b = b;
    return e;
}

static QExpr *expressions(Parser *p, bool aliases) {
    unsigned count = 0;
    QExpr *head = NULL, **tail = &head;
    do {
        if (++count > Q_MAX_COLUMNS) fail(p, "too many expressions");
        *tail = expression(p, 1);
        if (aliases) (*tail)->alias = alias(p);
        tail = &(*tail)->next;
    } while (take(p, ","));
    return head;
}

static QExpr *names(Parser *p) {
    QExpr *head = NULL, **tail = &head;
    unsigned count = 0;
    expect(p, "(");
    do {
        if (++count > Q_MAX_COLUMNS) fail(p, "too many names");
        const char *name = identifier(p);
        for (QExpr *e = head; e; e = e->next)
            if (q_same(e->name, name)) fail(p, "duplicate column name");
        *tail = node(p, QE_COLUMN);
        (*tail)->name = name;
        tail = &(*tail)->next;
    } while (take(p, ","));
    expect(p, ")");
    return head;
}

static QExpr *subquery(Parser *p, QOp op) {
    QExpr *e = node(p, op);
    e->subquery = statement(p, 1);
    expect(p, ")");
    return e;
}

static QExpr *case_expression(Parser *p) {
    QExpr *e = node(p, QE_CASE);
    if (!at(p, "when")) e->b = expression(p, 1);
    QExpr **tail = &e->a;
    do {
        expect(p, "when");
        *tail = expression(p, 1);
        expect(p, "then");
        (*tail)->next = expression(p, 1);
        tail = &(*tail)->next->next;
    } while (at(p, "when"));
    if (take(p, "else")) e->c = expression(p, 1);
    expect(p, "end");
    return e;
}

static QExpr *function(Parser *p, const char *name) {
    static const char *const aggregates[] = {
        "count", "min", "max", "sum", "avg", "array_agg", "string_agg", NULL
    };
    QExpr *e = node(p, QE_FUNCTION);
    e->name = name;
    if (q_same(name, "cast")) {
        e->op = QE_CAST;
        e->a = expression(p, 1);
        expect(p, "as");
        e->name = identifier(p);
        expect(p, ")");
        return e;
    }
    for (unsigned i = 0; aggregates[i]; ++i)
        if (q_same(name, aggregates[i])) e->op = QE_AGGREGATE;
    if (!take(p, ")")) {
        e->distinct = take(p, "distinct");
        if (e->distinct && e->op != QE_AGGREGATE) fail(p, "DISTINCT requires an aggregate");
        if (q_same(name, "position")) {
            e->a = expression(p, 5);
            if (!take(p, "in")) expect(p, ",");
            e->a->next = expression(p, 1);
        } else if (q_same(name, "substr") || q_same(name, "substring")) {
            e->a = expression(p, 1);
            if (!take(p, "from")) expect(p, ",");
            e->a->next = expression(p, 1);
            if (take(p, "for") || take(p, ",")) e->a->next->next = expression(p, 1);
        } else e->a = expressions(p, false);
        expect(p, ")");
    }
    if (take(p, "filter")) {
        if (e->op != QE_AGGREGATE) fail(p, "FILTER requires an aggregate");
        expect(p, "(");
        expect(p, "where");
        e->filter = expression(p, 1);
        expect(p, ")");
    }
    if (take(p, "over")) {
        if (e->op == QE_AGGREGATE) fail(p, "windowed aggregates are unsupported");
        e->op = QE_WINDOW;
        e->window = allocate(sizeof(QWindow));
        expect(p, "(");
        if (take(p, "partition")) {
            expect(p, "by");
            e->window->partition = expressions(p, false);
        }
        e->window->order = order_by(p);
        expect(p, ")");
    }
    return e;
}

static QExpr *primary(Parser *p) {
    if (take(p, "(")) {
        if (at(p, "select") || at(p, "with")) return subquery(p, QE_QUERY);
        QExpr *e = expression(p, 1);
        expect(p, ")");
        return e;
    }
    if (take(p, "case")) return case_expression(p);
    if (take(p, "exists")) {
        expect(p, "(");
        return subquery(p, QE_EXISTS);
    }
    if (take(p, "not")) return unary(p, QE_NOT, expression(p, 3));
    if (take(p, "-")) {
        if (p->type == TOK_INT && q_same(p->text, "9223372036854775808")) {
            next(p);
            return constant(p, q_int(INT64_MIN));
        }
        return unary(p, QE_NEGATE, expression(p, 8));
    }
    if (take(p, "+")) return unary(p, QE_POSITIVE, expression(p, 8));
    if (take(p, "*")) return node(p, QE_STAR);
    if (take(p, "null")) return constant(p, q_null());
    if (take(p, "true")) return constant(p, q_bool(true));
    if (take(p, "false")) return constant(p, q_bool(false));
    if (p->type == TOK_PARAM || p->type == TOK_INT || p->type == TOK_REAL || p->type == TOK_TEXT) {
        QValue value;
        bool param = p->type == TOK_PARAM;
        errno = 0;
        if (p->type == TOK_TEXT) value = q_text(p->text);
        else if (p->type == TOK_REAL) {
            double real = strtod(p->text, NULL);
            if (!isfinite(real)) fail(p, "number is out of range");
            value = q_real(real);
        } else {
            int64_t n = strtoll(p->text + param, NULL, 10);
            if (errno || (param && (n <= 0 || n > Q_MAX_NODES))) fail(p, "integer is out of range");
            value = q_int(n);
        }
        QExpr *e = constant(p, value);
        if (param) e->op = QE_PARAM;
        next(p);
        return e;
    }
    const char *name = identifier(p);
    if (q_same(name, "array") && take(p, "[")) {
        QExpr *e = node(p, QE_ARRAY);
        if (!take(p, "]")) {
            e->a = expressions(p, false);
            expect(p, "]");
        }
        return e;
    }
    if (take(p, "(")) return function(p, name);
    QExpr *e = node(p, QE_COLUMN);
    if (take(p, ".")) {
        e->qualifier = name;
        if (take(p, "*")) e->op = QE_STAR;
        else e->name = identifier(p);
    } else e->name = name;
    return e;
}

static unsigned precedence(const Parser *p, QOp *op) {
    static const struct { const char *token; unsigned priority; QOp op; } tokens[] = {
        {"or", 1, QE_OR}, {"and", 2, QE_AND}, {"=", 4, QE_EQ}, {"<>", 4, QE_NE}, {"!=", 4, QE_NE},
        {"<", 4, QE_LT}, {"<=", 4, QE_LE}, {">", 4, QE_GT}, {">=", 4, QE_GE},
        {"is", 4, QE_IS}, {"between", 4, QE_BETWEEN}, {"in", 4, QE_IN}, {"not", 4, QE_NOT},
        {"like", 4, QE_LIKE}, {"ilike", 4, QE_ILIKE}, {"similar", 4, QE_SIMILAR},
        {"~", 4, QE_MATCH}, {"~*", 4, QE_IMATCH}, {"!~", 4, QE_MATCH}, {"!~*", 4, QE_IMATCH},
        {"||", 5, QE_CONCAT}, {"+", 6, QE_ADD}, {"-", 6, QE_SUB},
        {"*", 7, QE_MUL}, {"/", 7, QE_DIV}, {"%", 7, QE_MOD}, {"::", 9, QE_CAST}
    };
    for (unsigned i = 0; i < sizeof(tokens) / sizeof(*tokens); ++i) {
        if (at(p, tokens[i].token)) {
            *op = tokens[i].op;
            return tokens[i].priority;
        }
    }
    return 0;
}

static QExpr *infix(Parser *p, QExpr *left, QOp op, unsigned priority) {
    if (op == QE_CAST) {
        QExpr *cast = unary(p, QE_CAST, left);
        cast->name = identifier(p);
        return cast;
    }
    if (op == QE_IS) {
        bool negate = take(p, "not");
        QExpr *e;
        if (take(p, "distinct")) {
            expect(p, "from");
            e = binary(p, QE_DISTINCT, left, expression(p, priority + 1));
        } else {
            if (!at(p, "null") && !at(p, "true") && !at(p, "false"))
                fail(p, "expected NULL, TRUE, FALSE or DISTINCT FROM");
            e = binary(p, QE_IS, left, primary(p));
        }
        return negate ? unary(p, QE_NOT, e) : e;
    }
    if (op == QE_BETWEEN) {
        QExpr *e = binary(p, op, left, expression(p, priority + 1));
        expect(p, "and");
        e->c = expression(p, priority + 1);
        return e;
    }
    if (op == QE_IN) {
        QExpr *e = unary(p, op, left);
        expect(p, "(");
        if (at(p, "select") || at(p, "with")) e->subquery = statement(p, 1);
        else e->b = expressions(p, false);
        expect(p, ")");
        return e;
    }
    if (op == QE_SIMILAR) expect(p, "to");
    if (op >= QE_EQ && op <= QE_GE && (at(p, "any") || at(p, "all"))) {
        QExpr *e = unary(p, op, left);
        e->any = at(p, "any");
        e->all = !e->any;
        next(p);
        expect(p, "(");
        if (at(p, "select") || at(p, "with")) e->subquery = statement(p, 1);
        else e->b = expression(p, 1);
        expect(p, ")");
        return e;
    }
    return binary(p, op, left, expression(p, priority + 1));
}

static QExpr *expression(Parser *p, unsigned minimum) {
    enter(p);
    QExpr *left = primary(p);
    unsigned length = 0;
    for (;;) {
        QOp op = QE_LITERAL;
        unsigned priority = precedence(p, &op);
        if (priority < minimum) break;
        if (++length > Q_MAX_DEPTH) fail(p, "expression too complex");
        bool negate = op == QE_NOT || *p->text == '!';
        if (op == QE_NE) negate = false;
        if (op == QE_NOT) {
            next(p);
            precedence(p, &op);
            if (op != QE_IN && op != QE_BETWEEN && op != QE_LIKE && op != QE_ILIKE && op != QE_SIMILAR)
                fail(p, "expected IN, BETWEEN, LIKE, ILIKE or SIMILAR TO");
        }
        next(p);
        left = infix(p, left, op, priority);
        if (negate) left = unary(p, QE_NOT, left);
    }
    --p->depth;
    return left;
}

static QOrder *order_by(Parser *p) {
    if (!take(p, "order")) return NULL;
    expect(p, "by");
    QOrder *order = NULL, **tail = &order;
    unsigned count = 0;
    do {
        if (++count > Q_MAX_COLUMNS) fail(p, "too many ordering keys");
        QOrder *key = allocate(sizeof(QOrder));
        key->expr = expression(p, 1);
        key->descending = take(p, "desc");
        if (!key->descending) take(p, "asc");
        key->nulls_first = key->descending;
        if (take(p, "nulls")) {
            key->nulls_first = take(p, "first");
            if (!key->nulls_first) expect(p, "last");
        }
        *tail = key;
        tail = &key->next;
    } while (take(p, ","));
    return order;
}

static QRevision *as_of(Parser *p) {
    if (!at(p, "as")) return NULL;
    Parser lookahead = *p;
    next(&lookahead);
    if (!take(&lookahead, "of")) return NULL;
    *p = lookahead;
    if (p->type != TOK_TEXT && p->type != TOK_PARAM) fail(p, "AS OF needs a quoted local revision or parameter");
    QExpr *value = primary(p);
    unsigned parameter = value->op == QE_PARAM ? (unsigned)value->literal.data.integer : 0;
    const char *name = parameter ? NULL : value->literal.data.text;
    unsigned count = 0;
    for (QRevision *r = p->revisions; r; r = r->next) {
        if (r->parameter == parameter && (parameter || q_same(r->name, name))) return r;
        ++count;
    }
    if (count == 8) fail(p, "at most eight revisions can be compared in one query");
    QRevision *r = allocate(sizeof(QRevision));
    r->name = name;
    r->parameter = parameter;
    r->next = p->revisions;
    p->revisions = r;
    return r;
}

static QSource *sources(Parser *p) {
    QSource *head = NULL, **tail = &head;
    unsigned count = 0;
    QJoin join = QJ_CROSS;
    for (;;) {
        if (count == Q_MAX_SOURCES) fail(p, "too many joined tables");
        QSource *s = allocate(sizeof(QSource));
        s->slot = count++;
        s->join = join;
        if (take(p, "(")) {
            s->select = statement(p, 1);
            expect(p, ")");
            s->name = format("subquery_%u", count);
        } else {
            s->name = identifier(p);
            if (take(p, "+")) s->closure = '+';
            else if (take(p, "*")) s->closure = '*';
            else if (take(p, "(")) {
                if (!q_same(s->name, "unnest") && !q_same(s->name, "regexp_split_to_table") &&
                    !q_same(s->name, "regexp_matches"))
                    fail(p, "unknown table function");
                s->series = function(p, s->name);
            }
            if (!s->series) {
                s->revision = as_of(p);
                unsigned bit = q_schema_bit(s->name);
                if (s->revision && !bit) fail(p, "AS OF requires a compiler table");
                if (!s->revision && (s->closure || (bit & ~p->shadowed))) p->current = true;
                if (!s->revision && (bit & ~p->shadowed) &&
                    (q_same(s->name, "coverage") || q_same(s->name, "measurements"))) p->coverage = true;
            }
        }
        s->alias = alias(p);
        if (!s->alias) s->alias = s->name;
        if (at(p, "(")) s->aliases = names(p);
        for (QSource *other = head; other; other = other->next)
            if (q_same(other->alias, s->alias)) fail(p, "duplicate table alias");
        if (join != QJ_CROSS) {
            if (take(p, "using")) s->using = names(p);
            else {
                expect(p, "on");
                s->on = expression(p, 1);
            }
        }
        *tail = s;
        tail = &s->next;
        if (take(p, ",")) {
            join = QJ_CROSS;
            continue;
        }
        if (take(p, "cross")) join = QJ_CROSS;
        else if (take(p, "left")) join = QJ_LEFT;
        else if (take(p, "right")) join = QJ_RIGHT;
        else if (take(p, "full")) join = QJ_FULL;
        else if (take(p, "inner") || at(p, "join")) join = QJ_INNER;
        else break;
        if (join != QJ_INNER && join != QJ_CROSS) take(p, "outer");
        expect(p, "join");
    }
    return head;
}

static QWith *common_tables(Parser *p, bool recursive) {
    QWith *head = NULL, **tail = &head;
    unsigned count = 0;
    do {
        if (++count > Q_MAX_COLUMNS) fail(p, "too many common tables");
        QWith *c = allocate(sizeof(QWith));
        c->name = identifier(p);
        for (QWith *other = head; other; other = other->next)
            if (q_same(other->name, c->name)) fail(p, "duplicate common table");
        if (at(p, "(")) c->columns = names(p);
        expect(p, "as");
        expect(p, "(");
        unsigned bit = q_schema_bit(c->name);
        if (recursive) p->shadowed |= bit;
        c->select = statement(p, 1);
        p->shadowed |= bit;
        expect(p, ")");
        *tail = c;
        tail = &c->next;
    } while (take(p, ","));
    return head;
}

static QSelect *select_body(Parser *p, unsigned minimum) {
    QSelect *left;
    if (take(p, "(")) {
        left = statement(p, 1);
        expect(p, ")");
    } else {
        if (!take(p, "select")) fail(p, "queries are read-only, expected SELECT");
        left = allocate(sizeof(QSelect));
        left->distinct = take(p, "distinct");
        if (!left->distinct) take(p, "all");
        left->fields = expressions(p, true);
        if (take(p, "from")) left->from = sources(p);
        if (take(p, "where")) left->where = expression(p, 1);
        if (take(p, "group")) {
            expect(p, "by");
            left->group = expressions(p, false);
        }
        if (take(p, "having")) left->having = expression(p, 1);
    }
    for (;;) {
        unsigned prec = at(p, "intersect") ? 2 : at(p, "union") || at(p, "except") ? 1 : 0;
        if (prec < minimum) break;
        QSelect *compound = allocate(sizeof(QSelect));
        compound->set = at(p, "intersect") ? QS_INTERSECT : at(p, "except") ? QS_EXCEPT : QS_UNION;
        next(p);
        compound->all = take(p, "all");
        if (!compound->all) take(p, "distinct");
        compound->left = left;
        compound->right = select_body(p, prec + 1);
        unsigned depth = left->depth > compound->right->depth ? left->depth : compound->right->depth;
        if (depth >= Q_MAX_DEPTH) fail(p, "too many nested set operations");
        compound->depth = depth + 1;
        left = compound;
    }
    return left;
}

static QSelect *statement(Parser *p, unsigned minimum) {
    enter(p);
    bool with = take(p, "with");
    bool recursive = with && take(p, "recursive");
    unsigned shadowed = p->shadowed;
    QWith *ctes = with ? common_tables(p, recursive) : NULL;
    QSelect *select = select_body(p, minimum);
    if (with) {
        if (select->with) fail(p, "unexpected nested WITH");
        select->with = ctes;
        select->recursive = recursive;
    }
    if (at(p, "order")) {
        if (select->order) fail(p, "duplicate ORDER BY");
        select->order = order_by(p);
    }
    bool limited = select->limit != NULL;
    for (;;) {
        if (take(p, "limit")) {
            if (limited) fail(p, "duplicate LIMIT");
            limited = true;
            if (!take(p, "all")) select->limit = expression(p, 1);
        } else if (take(p, "offset")) {
            if (select->offset) fail(p, "duplicate OFFSET");
            select->offset = expression(p, 1);
        } else break;
    }
    p->shadowed = shadowed;
    --p->depth;
    return select;
}

QStatement q_parse(const char *text) {
    size_t length = strlen(text);
    if (length > (1 << 20)) fatal("query is too long");
    for (size_t i = 0; i < length;) {
        size_t width = scalar_width((const unsigned char *)text + i, length - i);
        if (!width) fatal("invalid UTF-8 in query at byte %zu", i + 1);
        i += width;
    }
    Parser parser = {.sql = text, .cursor = text};
    Parser *p = &parser;
    next(p);
    QStatement result = {0};
    if (take(p, "describe")) {
        result.command = QC_DESCRIBE;
        if (p->type == TOK_NAME || p->type == TOK_QUOTED) result.object = identifier(p);
    } else {
        if (take(p, "explain")) result.command = QC_EXPLAIN;
        result.select = statement(p, 1);
    }
    take(p, ";");
    if (p->type != TOK_EOF) fail(p, "unexpected input after query");
    result.revisions = p->revisions;
    result.current = p->current;
    result.coverage = p->coverage;
    return result;
}
