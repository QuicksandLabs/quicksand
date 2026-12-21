#include "query_plan.h"
#include "check.h"
#include <ctype.h>

static bool span_position(const char **p, unsigned *result) {
    if (!isdigit((unsigned char)**p)) return false;
    unsigned n = 0;
    do {
        unsigned digit = (unsigned)(**p - '0');
        if (n > (MAX_SOURCE - digit) / 10) return false;
        n = n * 10 + digit;
        ++*p;
    } while (isdigit((unsigned char)**p));
    *result = n;
    return true;
}

bool q_span_interval(const char *span, size_t *length, unsigned *start, unsigned *end) {
    const char *at = strrchr(span, '@');
    if (!at) return false;
    *length = (size_t)(at - span);
    const char *p = at + 1;
    if (!span_position(&p, start) || *p != '-') return false;
    ++p;
    return span_position(&p, end) && !*p && *end >= *start;
}

typedef struct QPosition {
    const QueryIndex *index;
    const char *file, *text;
    unsigned length, offset, line, column;
} QPosition;

static QPosition *source_position(QExecution *exec, const char *file, unsigned line, unsigned column) {
    QPosition *pos = exec->position;
    if (!pos) exec->position = pos = allocate(sizeof(QPosition));
    if (pos->index != exec->index || strcmp(pos->file, file)) {
        QTable *sources = &exec->index->tables[QT_SOURCES];
        *pos = (QPosition){.index = exec->index, .file = file, .line = 1, .column = 1};
        q_charge(exec, sources->count);
        for (unsigned i = 0; i < sources->count; ++i) {
            if (strcmp(q_get(sources, i, 0).data.text, file)) continue;
            pos->text = q_get(sources, i, 1).data.text;
            pos->length = (unsigned)strlen(pos->text);
            q_charge(exec, pos->length);
            break;
        }
    }
    if (!pos->text) return NULL;
    if (line < pos->line || (line == pos->line && column < pos->column)) {
        pos->offset = 0;
        pos->line = pos->column = 1;
    }
    unsigned first = pos->offset;
    while (pos->offset < pos->length && (pos->line < line || (pos->line == line && pos->column < column))) {
        if (pos->text[pos->offset++] == '\n') {
            ++pos->line;
            pos->column = 1;
        } else {
            ++pos->column;
            while ((pos->text[pos->offset] & 192) == 128) ++pos->offset;
        }
    }
    q_charge(exec, pos->offset - first);
    return line == pos->line && column == pos->column ? pos : NULL;
}

static QValue at_position(QExecution *exec, const QValue *args) {
    const char *span = args[0].data.text, *file = args[1].data.text;
    int64_t line = args[2].data.integer, column = args[3].data.integer;
    if (line < 1 || column < 1) fatal("at_position requires a positive line and column");
    q_charge(exec, strlen(span) + strlen(file));
    unsigned start, end;
    size_t length;
    if (!q_span_interval(span, &length, &start, &end)) return q_null();
    if (line > MAX_SOURCE || column > MAX_SOURCE || strlen(file) != length || memcmp(file, span, length))
        return q_bool(false);
    QPosition *pos = source_position(exec, file, (unsigned)line, (unsigned)column);
    if (!pos) return q_bool(false);
    if (end > pos->length || (pos->text[start] & 192) == 128 || (pos->text[end] & 192) == 128)
        return q_null();
    return q_bool(pos->offset >= start && pos->offset < end);
}

static const char *source_text(QExecution *exec, const char *span, unsigned *start) {
    size_t length;
    unsigned end;
    if (!q_span_interval(span, &length, start, &end)) return NULL;
    QTable *sources = &exec->index->tables[QT_SOURCES];
    for (unsigned i = 0; i < sources->count; ++i) {
        const char *file = q_get(sources, i, 0).data.text;
        if (strlen(file) != length || memcmp(file, span, length)) continue;
        const char *text = q_get(sources, i, 1).data.text;
        QTable *files = &exec->index->tables[QT_FILES];
        if (i >= files->count || end > q_get(files, i, q_column(files, "bytes")).data.integer) return NULL;
        if ((text[*start] & 192) == 128 || (text[end] & 192) == 128) return NULL;
        q_charge(exec, end - *start);
        return slice(text + *start, end - *start);
    }
    return NULL;
}

static const char *current_span(QRun *run) {
    const char *span = NULL;
    for (QSource *s = run->scope->select->from; s && s != run->scope->end; s = s->next) {
        for (unsigned i = 0; i < s->data->width; ++i) {
            if (!q_same(s->data->columns[i].name, "span")) continue;
            if (span) fatal("ambiguous source span, pass a qualified span to grep");
            QValue value = q_read(s, i);
            if (value.type && value.type != QT_TEXT) fatal("grep requires a text span");
            span = value.data.text;
        }
    }
    return span;
}

static bool subtype(QExecution *exec, const char *from, const char *to) {
    if (q_same(from, to)) return true;
    Type a = type_name(from), b = type_name(to);
    if (a || b) return a && b && type_concrete_subtype(a, b);
    const QTable *types = &exec->index->tables[QT_TYPES];
    unsigned name = q_column(types, "name"), base = q_column(types, "base");
    for (unsigned depth = 0; depth < types->count; ++depth) {
        q_charge(exec, types->count);
        const char *parent = NULL;
        bool found = false;
        for (unsigned i = 0; i < types->count; ++i) {
            if (!q_same(from, q_get(types, i, name).data.text)) continue;
            if (found) fatal("ambiguous class name '%s'", from);
            found = true;
            parent = q_get(types, i, base).data.text;
        }
        if (!parent) return false;
        if (q_same(parent, to)) return true;
        from = parent;
    }
    return false;
}

struct QTypeMap {
    QTable *table;
    unsigned *heads, *next, mask, key, type, instance;
};

static void build_types(QExecution *exec, QTypeMap *map, QTableId id) {
    QTable *table = map->table = &exec->index->tables[id];
    unsigned capacity = 16;
    while (capacity < table->count * 2) capacity *= 2;
    map->mask = capacity - 1;
    map->heads = allocate(capacity * sizeof(unsigned));
    map->next = allocate(table->count * sizeof(unsigned));
    map->key = q_column(table, "span");
    map->type = q_column(table, id == QT_FUNCTIONS ? "signature" : "type");
    if (id != QT_FUNCTIONS) map->instance = q_column(table, "instance");
    q_charge(exec, table->count);
    for (unsigned i = table->count; i; --i) {
        const char *span = q_get(table, i - 1, map->key).data.text;
        unsigned bucket = (unsigned)q_hash_text(span) & map->mask;
        map->next[i - 1] = map->heads[bucket];
        map->heads[bucket] = i;
    }
}

static const char *typed_span(QExecution *exec, const char *span, const char *instance) {
    QTableId tables[] = {QT_EXPRS, QT_REFS, QT_FUNCTIONS};
    if (!exec->index->types)
        exec->index->types = allocate(sizeof(tables) / sizeof(*tables) * sizeof(QTypeMap));
    unsigned hash = (unsigned)q_hash_text(span);
    for (unsigned t = 0; t < sizeof(tables) / sizeof(*tables); ++t) {
        QTypeMap *map = exec->index->types + t;
        if (!map->table) build_types(exec, map, tables[t]);
        const char *answer = NULL;
        for (unsigned i = map->heads[hash & map->mask]; i; i = map->next[i - 1]) {
            q_charge(exec, 1);
            if (!q_same(q_get(map->table, i - 1, map->key).data.text, span)) continue;
            if (instance && tables[t] != QT_FUNCTIONS) {
                const char *candidate = q_get(map->table, i - 1, map->instance).data.text;
                if (candidate && !q_same(candidate, instance)) continue;
            }
            const char *next = q_get(map->table, i - 1, map->type).data.text;
            if (answer && !q_same(answer, next)) fatal("span has different types in multiple instances");
            answer = next;
        }
        if (answer) return answer;
    }
    return NULL;
}

typedef struct BindingSite {
    const char *name;
    unsigned start, end;
    struct BindingSite *next;
} BindingSite;

typedef struct {
    QExecution *exec;
    Tokens text, pattern;
    const char *span, *instance;
    unsigned start;
    bool types, subterm;
    Function *scope;
} PatternInput;

static bool token_equal(const Token *a, const Token *b) {
    return a->kind == b->kind && a->length == b->length && !memcmp(a->text, b->text, a->length);
}

static bool compatible(PatternInput *in, const char *type, unsigned a, unsigned b) {
    if (in->scope) {
        if (b != a + 1) return false;
        for (int j = 0; j < in->scope->count; ++j) {
            Param param = in->scope->params[j];
            if (is(in->text.data + a, param.name->text)) return q_same(type, type_string(param.type));
        }
        return false;
    }
    if (!in->span) return false;
    const char *at = strrchr(in->span, '@');
    if (!at) return false;
    unsigned lo = in->start + in->text.data[a].start, hi = in->start + in->text.data[b - 1].end;
    const char *span = format("%.*s@%u-%u", (int)(at - in->span), in->span, lo, hi);
    const char *actual = typed_span(in->exec, span, in->instance);
    if (!actual) return false;
    return q_same(actual, type) || (q_same(type, "list") && !strncmp(actual, "list(", 5));
}

static bool tree_match(PatternInput *in, unsigned text, unsigned pattern, BindingSite *bound, unsigned depth) {
    if (depth > Q_MAX_DEPTH) fatal("too many structural metavariables");
    unsigned n = (unsigned)in->text.count - 1, m = (unsigned)in->pattern.count - 1;
    Token *t = in->text.data, *p = in->pattern.data;
    while (pattern < m && text < n) {
        q_charge(in->exec, 1);
        bool variable = is(&p[pattern], "?") && p[pattern + 1].kind == NAME;
        bool wildcard = in->types && is(&p[pattern], "_");
        if (!variable && !wildcard) {
            if (!token_equal(t + text, p + pattern)) return false;
            ++text;
            ++pattern;
            continue;
        }
        const char *name = variable ? p[pattern + 1].text : "_";
        pattern += variable ? 2 : 1;
        const char *type = NULL;
        if (pattern + 1 < m && is(p + pattern, ":") && p[pattern + 1].kind == NAME) {
            type = p[pattern + 1].text;
            pattern += 2;
        }
        for (BindingSite *b = bound; b; b = b->next) {
            if (q_same(name, "_") || !q_same(name, b->name)) continue;
            unsigned count = b->end - b->start;
            if (text + count > n) return false;
            q_charge(in->exec, count);
            for (unsigned i = 0; i < count; ++i)
                if (!token_equal(t + b->start + i, t + text + i)) return false;
            if (type && !compatible(in, type, text, text + count)) return false;
            return tree_match(in, text + count, pattern, bound, depth + 1);
        }
        int nesting = 0;
        for (unsigned end = text; end < n; ++end) {
            q_charge(in->exec, 1);
            Token *now = t + end;
            if (is(now, "(") || is(now, "[") || is(now, "{")) ++nesting;
            if (is(now, ")") || is(now, "]") || is(now, "}")) --nesting;
            if (nesting < 0 || (!nesting && (is(now, ";") || is(now, ",")))) break;
            if (nesting || (type && !compatible(in, type, text, end + 1))) continue;
            BindingSite site = {name, text, end + 1, bound};
            if (tree_match(in, end + 1, pattern, &site, depth + 1)) return true;
        }
        return false;
    }
    return (in->subterm || text == n) && pattern == m;
}

bool q_unifies(QExecution *exec, Tokens text, Tokens pattern, Function *scope, bool subterm) {
    if (text.count < 2 || pattern.count < 2) return false;
    PatternInput in = {.exec = exec, .text = text, .pattern = pattern, .types = true,
                       .subterm = subterm, .scope = scope};
    for (unsigned at = 0; at + 1 < text.count; ++at) {
        if (tree_match(&in, at, 0, NULL, 0)) return true;
        if (!subterm) break;
    }
    return false;
}

static bool matches(QExecution *exec, const char *text, const char *pattern, bool types, const char *instance) {
    PatternInput input = {.exec = exec, .types = types, .instance = instance};
    if (!types) {
        const char *source = source_text(exec, text, &input.start);
        if (source) {
            input.span = text;
            text = source;
        }
    }
    if (q_same(text, pattern)) return true;
    Source a = {"<query source>", (char *)text, strlen(text), NULL};
    Source b = {"<query pattern>", (char *)pattern, strlen(pattern), NULL};
    q_charge(exec, a.length + b.length + 128);
    if (a.length > 262144 || b.length > 16384) fatal("structural query pattern exceeds size limit");
    input.text = lex(&a);
    input.pattern = lex(&b);
    return tree_match(&input, 0, 0, NULL, 0);
}

static const char *current_instance(QExecution *exec, const QExpr *column) {
    if (column->op != QE_COLUMN || !column->reference || column->reference->next) return NULL;
    const QSource *source = column->reference->source;
    QTable *tables = exec->index->tables;
    if (source->data != &tables[QT_EXPRS] && source->data != &tables[QT_REFS] &&
        source->data != &tables[QT_BINDINGS]) return NULL;
    return q_read(source, q_column(source->data, "instance")).data.text;
}

static QValue code_function(QRun *run, QExpr *expr, const QValue *args, unsigned count, const char *span) {
    const char *name = expr->name;
    const char *a = args[0].data.text, *b = count == 2 ? args[1].data.text : NULL;
    QExecution *exec = run->exec;
    unsigned start = 0;
    if (q_same(name, "effects")) return q_effects(exec, a, NULL);
    if (q_same(name, "can_panic")) return q_effects(exec, a, "panic");
    if (q_same(name, "uses_slot")) return q_effects(exec, a, b);
    if (q_same(name, "source")) return q_text(source_text(exec, a, &start));
    if (q_same(name, "at_position")) return at_position(exec, args);
    if (q_same(name, "type_of")) return q_text(typed_span(exec, a, b ? b : current_instance(exec, expr->a)));
    if (q_same(name, "subtype_of")) return q_bool(subtype(exec, a, b));
    if (q_same(name, "matches") || q_same(name, "unifies"))
        return q_bool(matches(exec, a, b, q_same(name, "unifies"), current_instance(exec, expr->a)));
    if (q_same(name, "grep")) {
        if (!span) return q_null();
        const char *source = source_text(exec, span, &start);
        if (!source && !b) return q_null();
        return q_bool(q_match(run, expr, source ? source : a, b ? b : a));
    }
    fatal("unknown code query function '%s'", name);
}

QValue q_code_function(QRun *run, QExpr *expr, const QValue *args, unsigned count) {
    const char *span = count == 1 && q_same(expr->name, "grep") ? current_span(run) : args[0].data.text;
    if (!run->exec->revisions || !span) return code_function(run, expr, args, count, span);
    QueryIndex *current = run->exec->index;
    run->exec->index = q_text_origin(run->exec, span);
    QValue result = code_function(run, expr, args, count, span);
    run->exec->index = current;
    return result;
}
