#include "query_plan.h"
#include <ctype.h>
#include <math.h>

typedef struct {
    const char *name;
    unsigned min, max;
    const char *args;
    QType result;
    QOp kind;
} Builtin;

#define FN(name, lower, upper, args, result) {#name, lower, upper, args, result, QE_FUNCTION}
#define AGG(name, count, args, result) {#name, count, count, args, result, QE_AGGREGATE}
#define WIN(name, lower, upper, args, result) {#name, lower, upper, args, result, QE_WINDOW}

static const Builtin functions[] = {
    FN(length, 1, 1, "t", QT_INT), FN(lower, 1, 1, "t", QT_TEXT), FN(upper, 1, 1, "t", QT_TEXT),
    FN(substr, 2, 3, "tii", QT_TEXT), FN(substring, 2, 3, "tii", QT_TEXT),
    FN(position, 2, 2, "tt", QT_INT), FN(replace, 3, 3, "ttt", QT_TEXT), FN(trim, 1, 2, "tt", QT_TEXT),
    FN(split_part, 3, 3, "tti", QT_TEXT), FN(starts_with, 2, 2, "tt", QT_BOOL),
    FN(left, 2, 2, "ti", QT_TEXT), FN(right, 2, 2, "ti", QT_TEXT),
    FN(format, 1, Q_MAX_COLUMNS, "t", QT_TEXT), FN(concat, 1, Q_MAX_COLUMNS, "", QT_TEXT),
    FN(abs, 1, 1, "n", QT_NULL), FN(round, 1, 2, "ni", QT_NULL),
    FN(least, 1, Q_MAX_COLUMNS, "", QT_NULL), FN(greatest, 1, Q_MAX_COLUMNS, "", QT_NULL),
    FN(coalesce, 1, Q_MAX_COLUMNS, "", QT_NULL), FN(nullif, 2, 2, "", QT_NULL),
    FN(array_length, 1, 2, "ai", QT_INT), FN(cardinality, 1, 1, "a", QT_INT),
    FN(unnest, 1, 1, "a", QT_LIST), FN(regexp_match, 2, 3, "ttt", QT_LIST),
    FN(regexp_matches, 2, 3, "ttt", QT_LIST), FN(regexp_replace, 3, 4, "tttt", QT_TEXT),
    FN(regexp_split_to_table, 2, 3, "ttt", QT_LIST), FN(subtype_of, 2, 2, "tt", QT_BOOL),
    FN(unifies, 2, 2, "tt", QT_BOOL), FN(type_of, 1, 2, "tt", QT_TEXT),
    FN(effects, 1, 1, "t", QT_LIST), FN(can_panic, 1, 1, "t", QT_BOOL),
    FN(uses_slot, 2, 2, "tt", QT_BOOL), FN(source, 1, 1, "t", QT_TEXT),
    FN(at_position, 4, 4, "ttii", QT_BOOL),
    FN(grep, 1, 2, "tt", QT_BOOL), FN(matches, 2, 2, "tt", QT_BOOL),
    AGG(count, 1, "", QT_INT), AGG(sum, 1, "n", QT_NULL), AGG(avg, 1, "n", QT_REAL),
    AGG(min, 1, "", QT_NULL), AGG(max, 1, "", QT_NULL),
    AGG(array_agg, 1, "", QT_LIST), AGG(string_agg, 2, "tt", QT_TEXT),
    WIN(row_number, 0, 0, "", QT_INT), WIN(rank, 0, 0, "", QT_INT),
    WIN(lag, 1, 3, "*i", QT_NULL), WIN(lead, 1, 3, "*i", QT_NULL)
};

static void argument_type(const char *name, unsigned i, QExpr *e, char expect) {
    if (expect == '*') return;
    QType type = expect == 'a' ? QT_LIST : expect == 'i' ? QT_INT : expect == 'n' ? QT_REAL : QT_TEXT;
    if (e->op == QE_PARAM || !e->type) e->type = type;
    if (!e->type || e->type == type || (expect == 'n' && q_numeric(e->type))) return;
    fatal("argument %u of '%s' requires %s, got %s", i + 1, name,
          expect == 'n' ? "a number" : q_type_name(type), q_type_name(e->type));
}

QType q_function_type(QExpr *e) {
    const Builtin *definition = NULL;
    for (size_t i = 0; i < sizeof(functions) / sizeof(*functions); ++i) {
        if (q_same(functions[i].name, e->name)) {
            definition = functions + i;
            break;
        }
    }
    if (!definition) {
        unsigned best = 4;
        const char *suggestion = NULL;
        for (size_t i = 0; i < sizeof(functions) / sizeof(*functions); ++i) {
            unsigned distance = q_distance(e->name, functions[i].name);
            if (distance < best) {
                best = distance;
                suggestion = functions[i].name;
            }
        }
        if (suggestion) fatal("unknown query function '%s', did you mean '%s'?", e->name, suggestion);
        fatal("unknown query function '%s'", e->name);
    }
    if (definition->kind != e->op)
        fatal("'%s' %s an OVER clause", e->name, e->op == QE_WINDOW ? "cannot take" : "requires");
    unsigned n = q_count_expr(e->a);
    if (n < definition->min || n > definition->max) fatal("invalid argument count for '%s'", e->name);
    unsigned i = 0;
    for (QExpr *x = e->a; x && definition->args[i]; x = x->next, ++i)
        argument_type(e->name, i, x, definition->args[i]);
    if (definition->result == QT_LIST) {
        if (q_same(e->name, "array_agg")) e->element = e->a->type;
        else if (q_same(e->name, "unnest")) e->element = e->a->element;
        else if (q_same(e->name, "regexp_matches")) e->element = QT_LIST;
        else e->element = QT_TEXT;
    }
    if (definition->result) return definition->result;
    QType type = e->a->type;
    e->element = e->a->element;
    if (e->op == QE_WINDOW) {
        if (n == 3) {
            type = q_common(type, e->a->next->next->type);
            e->element = q_common(e->element, e->a->next->next->element);
        }
    } else if (!q_same(e->name, "round")) {
        for (QExpr *x = e->a->next; x; x = x->next) {
            type = q_common(type, x->type);
            e->element = q_common(e->element, x->element);
        }
    }
    return type;
}

static unsigned characters(const char *s, size_t length) {
    unsigned count = 0;
    for (size_t i = 0; i < length; ++i) count += (s[i] & 192) != 128;
    return count;
}

static const char *advance(const char *s, uint64_t n) {
    while (*s && n) {
        ++s;
        while ((*s & 192) == 128) ++s;
        --n;
    }
    return s;
}

static QValue substring(const char *s, int64_t start, int64_t count) {
    if (count < 0) fatal("negative length in substr");
    if (start < 1) {
        if (start <= 1 - count) return q_text("");
        count -= 1 - start;
        start = 1;
    }
    const char *first = advance(s, (uint64_t)start - 1);
    const char *end = advance(first, (uint64_t)count);
    return q_text(slice(first, (size_t)(end - first)));
}

static QValue split_part(const char *s, const char *delim, int64_t index) {
    if (!index) fatal("split_part field must be nonzero");
    size_t len = strlen(delim);
    if (!len) return q_text(index == 1 || index == -1 ? s : "");
    if (index < 0) {
        const char *part = s;
        int64_t n = 1;
        while ((part = strstr(part, delim))) {
            part += len;
            ++n;
        }
        index += n + 1;
        if (index <= 0) return q_text("");
    }
    while (--index > 0) {
        s = strstr(s, delim);
        if (!s) return q_text("");
        s += len;
    }
    const char *end = strstr(s, delim);
    return q_text(end ? slice(s, (size_t)(end - s)) : s);
}

static QValue replace_text(const char *s, const char *old, const char *replacement) {
    if (!*old) return q_text(s);
    size_t length = strlen(old);
    Buffer out = {0};
    const char *p;
    while ((p = strstr(s, old))) {
        append(&out, s, (size_t)(p - s));
        q_write(&out, replacement);
        s = p + length;
    }
    q_write(&out, s);
    return q_text(q_finish(&out));
}

static QValue trim_text(const char *s, const char *spaces) {
    const char *first = NULL, *end = s;
    size_t length = strlen(spaces);
    for (const char *p = s; *p;) {
        const char *next = advance(p, 1);
        size_t size = (size_t)(next - p);
        bool found = false;
        for (size_t i = 0; i + size <= length; ++i) {
            if (!memcmp(spaces + i, p, size)) {
                found = true;
                break;
            }
        }
        if (!found) {
            if (!first) first = p;
            end = next;
        }
        p = next;
    }
    return q_text(first ? slice(first, (size_t)(end - first)) : "");
}

static QValue format_text(const QValue *args, unsigned count) {
    if (!args[0].type) return q_null();
    unsigned arg = 1;
    Buffer out = {0};
    for (const char *s = args[0].data.text; *s; ++s) {
        if (*s != '%') {
            append(&out, s, 1);
            continue;
        }
        if (*++s == '%') {
            append(&out, s, 1);
            continue;
        }
        if (arg >= count) fatal("missing query format argument");
        QValue v = args[arg++];
        if (*s == 's') {
            if (v.type) q_write(&out, q_render(v));
        } else if (*s == 'I' || *s == 'L') {
            if (!v.type && *s == 'I') fatal("cannot format a null identifier");
            if (!v.type) {
                q_write(&out, "NULL");
                continue;
            }
            char quote = *s == 'I' ? '"' : '\'';
            append(&out, &quote, 1);
            for (const char *p = q_render(v); *p; ++p) {
                if (*p == quote) append(&out, p, 1);
                append(&out, p, 1);
            }
            append(&out, &quote, 1);
        } else fatal("invalid query format conversion");
    }
    return q_text(q_finish(&out));
}

static QValue round_number(QValue value, int64_t digits) {
    if (digits < -18 || digits > 18) fatal("round precision out of range");
    double scale = 1;
    for (int i = 0; i < (digits < 0 ? -digits : digits); ++i) scale *= 10;
    if (value.type == QT_INT && digits >= 0) return value;
    double input = q_number(value);
    double x = digits < 0 ? input / scale : input * scale;
    if (x >= 0x1p52 || x <= -0x1p52) return value;
    double rounded = (double)(int64_t)(x + (x < 0 ? -0.5 : 0.5));
    rounded = digits < 0 ? rounded * scale : rounded / scale;
    return q_cast(q_real(rounded), value.type);
}

QValue q_call(QRun *run, QExpr *e) {
    const char *name = e->name;
    if (q_same(name, "coalesce") || q_same(name, "least") || q_same(name, "greatest")) {
        bool first = q_same(name, "coalesce");
        int best = q_same(name, "least") ? -1 : 1;
        QValue result = q_null();
        for (QExpr *x = e->a; x; x = x->next) {
            QValue value = q_eval(run, x);
            if (value.type && (!result.type || q_compare(value, result) == best)) result = value;
            if (first && result.type) break;
        }
        return result;
    }
    unsigned n = q_count_expr(e->a);
    QValue local[4];
    QValue *args = n <= 4 ? local : allocate(sizeof(QValue) * n);
    bool missing = false;
    unsigned at = 0;
    for (QExpr *x = e->a; x; x = x->next) {
        args[at] = q_eval(run, x);
        if (!args[at++].type) missing = true;
    }
    if (q_same(name, "format")) return format_text(args, n);
    if (q_same(name, "concat")) {
        Buffer out = {0};
        for (unsigned i = 0; i < n; ++i)
            if (args[i].type) q_write(&out, q_render(args[i]));
        return q_text(q_finish(&out));
    }
    QValue a = args[0];
    if (q_same(name, "nullif")) return q_compare(a, args[1]) ? a : q_null();
    if (missing) return q_null();
    if (q_same(name, "abs")) {
        if (a.type == QT_REAL) return q_real(a.data.real < 0 ? -a.data.real : a.data.real);
        if (a.data.integer == INT64_MIN) fatal("query integer overflow");
        return q_int(a.data.integer < 0 ? -a.data.integer : a.data.integer);
    }
    if (q_same(name, "round")) return round_number(a, n == 1 ? 0 : args[1].data.integer);
    if (q_same(name, "unnest")) return a;
    if (q_same(name, "cardinality") || q_same(name, "array_length")) {
        if (q_same(name, "array_length") && (!a.data.list->count || (n > 1 && args[1].data.integer != 1)))
            return q_null();
        return q_int(a.data.list->count);
    }
    const char *s = a.data.text;
    if (q_same(name, "length")) return q_int(characters(s, strlen(s)));
    if (q_same(name, "upper") || q_same(name, "lower")) {
        bool upper = q_same(name, "upper");
        char *out = slice(s, strlen(s));
        for (char *p = out; *p; ++p)
            *p = (char)(upper ? toupper((unsigned char)*p) : tolower((unsigned char)*p));
        return q_text(out);
    }
    if (q_same(name, "substr") || q_same(name, "substring"))
        return substring(s, args[1].data.integer, n == 3 ? args[2].data.integer : INT64_MAX);
    if (q_same(name, "left") || q_same(name, "right")) {
        int64_t count = args[1].data.integer;
        int64_t length = characters(s, strlen(s));
        if (count < 0) count += length;
        if (count <= 0) return q_text("");
        if (count >= length) return a;
        return substring(s, q_same(name, "left") ? 1 : length - count + 1, count);
    }
    if (q_same(name, "position")) {
        const char *base = args[1].data.text, *found = strstr(base, s);
        return q_int(found ? 1 + characters(base, (size_t)(found - base)) : 0);
    }
    if (q_same(name, "replace")) return replace_text(s, args[1].data.text, args[2].data.text);
    if (q_same(name, "trim")) {
        const char *spaces = n == 1 ? " " : args[1].data.text;
        q_charge(run->exec, strlen(s) * strlen(spaces));
        return trim_text(s, spaces);
    }
    if (q_same(name, "split_part")) return split_part(s, args[1].data.text, args[2].data.integer);
    if (q_same(name, "starts_with")) return q_bool(!strncmp(s, args[1].data.text, strlen(args[1].data.text)));
    if (!strncmp(name, "regexp_", 7)) return q_pattern_function(run, e, args, n);
    return q_code_function(run, e, args, n);
}
