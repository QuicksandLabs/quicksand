#include "query_plan.h"
#include "regex_tree.h"
#include <ctype.h>

enum { MAX_STATES = 4096, MAX_CAPTURES = 16 };
static const unsigned UNBOUNDED = UINT32_MAX;

typedef struct {
    unsigned next, other;
    RxNode *node;
} State;

typedef struct {
    unsigned slots[2 + 2 * MAX_CAPTURES];
} Capture;

typedef struct {
    unsigned pc;
    Capture capture;
} Thread;

typedef struct {
    Thread *threads;
    unsigned *seen;
    unsigned count, generation;
} Frontier;

struct QPattern {
    const char *text;
    bool insensitive, anchored;
    unsigned groups, start, count, capacity, compiled;
    State *states;
    Frontier fronts[2];
    Thread *pending;
};

typedef struct {
    const char *cursor, *end;
    bool like, similar;
    unsigned depth, nodes;
    QPattern *pattern;
} RxParser;

typedef struct {
    QExecution *exec;
    QPattern *pattern;
    const char *text;
    unsigned length;
    Capture best;
} Matcher;

static unsigned decode(const char *s, unsigned *width) {
    const unsigned char *p = (const unsigned char *)s;
    if (p[0] < 128) {
        *width = 1;
        return p[0];
    }
    unsigned size = p[0] < 224 ? 2 : p[0] < 240 ? 3 : 4;
    unsigned code = p[0] & (127u >> size);
    for (unsigned i = 1; i < size; ++i) {
        if ((p[i] & 192) != 128) fatal("invalid UTF-8 in query pattern");
        code = code << 6 | (p[i] & 63);
    }
    *width = size;
    return code;
}

static unsigned read_code(RxParser *p) {
    if (p->cursor == p->end) fatal("unexpected end of regular expression");
    unsigned width, code = decode(p->cursor, &width);
    p->cursor += width;
    return code;
}

static RxNode *node(RxParser *p, RxOp op) {
    if (++p->nodes > MAX_STATES) fatal("regular expression too complex");
    RxNode *n = allocate(sizeof(RxNode));
    n->op = op;
    return n;
}

static RxNode *join(RxParser *p, RxOp op, RxNode *a, RxNode *b) {
    RxNode *n = node(p, op);
    n->first = a;
    n->second = b;
    return n;
}

bool regex_category(unsigned kind, unsigned code) {
    if (code > 127) return false;
    int c = (int)code;
    switch (kind) {
    case 1: return isalnum(c);
    case 2: return isalpha(c);
    case 3: return isblank(c);
    case 4: return iscntrl(c);
    case 5: return isdigit(c);
    case 6: return isgraph(c);
    case 7: return islower(c);
    case 8: return isprint(c);
    case 9: return ispunct(c);
    case 10: return isspace(c);
    case 11: return isupper(c);
    case 12: return isxdigit(c);
    case 13: return isalnum(c) || c == '_';
    default: return false;
    }
}

static unsigned category(RxParser *p) {
    static const char *const names[] = {
        "alnum", "alpha", "blank", "cntrl", "digit", "graph", "lower",
        "print", "punct", "space", "upper", "xdigit", "word"
    };
    p->cursor += 2;
    for (unsigned i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        size_t length = strlen(names[i]);
        if (strncmp(p->cursor, names[i], length) || strncmp(p->cursor + length, ":]", 2)) continue;
        p->cursor += length + 2;
        return i + 1;
    }
    fatal("unknown regular expression character class");
}

static unsigned set_item(RxParser *p) {
    if (*p->cursor == '\\') ++p->cursor;
    return read_code(p);
}

static RxNode *set(RxParser *p) {
    RxNode *n = node(p, RX_SET);
    n->set = allocate(sizeof(CharacterSet));
    if (*p->cursor == '^') {
        n->set->negate = true;
        ++p->cursor;
    }
    do {
        if (p->cursor == p->end) fatal("unclosed regular expression character class");
        Range *range = allocate(sizeof(Range));
        if (!strncmp(p->cursor, "[:", 2)) range->category = category(p);
        else {
            range->lo = range->hi = set_item(p);
            if (*p->cursor == '-' && p->cursor[1] != ']') {
                ++p->cursor;
                range->hi = set_item(p);
                if (range->hi < range->lo) fatal("invalid regular expression range");
            }
        }
        range->next = n->set->ranges;
        n->set->ranges = range;
    } while (*p->cursor != ']');
    ++p->cursor;
    return n;
}

static RxNode *alternatives(RxParser *p);

static unsigned repeat_count(RxParser *p) {
    unsigned n = 0;
    if (!isdigit((unsigned char)*p->cursor)) fatal("expected regular expression repeat count");
    while (isdigit((unsigned char)*p->cursor)) {
        n = n * 10 + (unsigned)(*p->cursor++ - '0');
        if (n > MAX_STATES) fatal("regular expression repeat count too large");
    }
    return n;
}

static RxNode *atom(RxParser *p) {
    unsigned code = read_code(p);
    if (code == '\\') {
        code = read_code(p);
        if (!p->like && !p->similar && code < 128 && strchr("dswDSW", (int)code)) {
            RxNode *n = node(p, RX_SET);
            n->set = allocate(sizeof(CharacterSet));
            n->set->negate = isupper((int)code) != 0;
            code = (unsigned)tolower((int)code);
            n->set->ranges = allocate(sizeof(Range));
            n->set->ranges->category = code == 'd' ? 5 : code == 's' ? 10 : 13;
            return n;
        }
        if (!p->like && !p->similar && code >= '0' && code <= '9')
            fatal("regular expression backreferences are unsupported");
    } else if ((p->like || p->similar) && code == '%') {
        RxNode *n = join(p, RX_REPEAT, node(p, RX_ANY), NULL);
        n->upper = UNBOUNDED;
        return n;
    } else if ((p->like || p->similar) && code == '_') return node(p, RX_ANY);
    else if (!p->like) {
        if (code == '[') return set(p);
        if (code == '(') {
            if (++p->depth > Q_MAX_DEPTH) fatal("regular expression nesting too deep");
            unsigned capture = ++p->pattern->groups;
            if (capture > MAX_CAPTURES) fatal("too many regular expression capture groups");
            RxNode *n = node(p, RX_GROUP);
            n->code = capture;
            n->first = alternatives(p);
            if (*p->cursor != ')') fatal("unclosed regular expression group");
            ++p->cursor;
            --p->depth;
            return n;
        }
        if (!p->similar) {
            if (code == '.') return node(p, RX_ANY);
            if (code == '^') return node(p, RX_HEAD);
            if (code == '$') return node(p, RX_TAIL);
        }
        if (code == '*' || code == '+' || code == '?' || code == '{')
            fatal("regular expression quantifier requires an operand");
    }
    RxNode *n = node(p, RX_CHAR);
    n->code = code;
    return n;
}

static RxNode *piece(RxParser *p) {
    RxNode *a = atom(p);
    if (p->like || !*p->cursor || !strchr("*+?{", *p->cursor)) return a;
    RxNode *n = join(p, RX_REPEAT, a, NULL);
    char op = *p->cursor++;
    if (op == '{') {
        n->lower = n->upper = repeat_count(p);
        if (*p->cursor == ',') {
            ++p->cursor;
            n->upper = *p->cursor == '}' ? UNBOUNDED : repeat_count(p);
        }
        if (*p->cursor != '}' || n->upper < n->lower) fatal("invalid regular expression repetition");
        ++p->cursor;
    } else {
        n->lower = op == '+';
        n->upper = op == '?' ? 1 : UNBOUNDED;
    }
    return n;
}

static RxNode *finish_nodes(RxParser *p, RxOp op, RxNode **nodes, unsigned count) {
    if (!count) return node(p, RX_EMPTY);
    while (count > 1) {
        unsigned at = 0;
        for (unsigned i = 0; i < count; i += 2)
            nodes[at++] = i + 1 == count ? nodes[i] : join(p, op, nodes[i], nodes[i + 1]);
        count = at;
    }
    return nodes[0];
}

static void collect(RxNode ***nodes, unsigned *count, unsigned *cap, RxNode *piece_node) {
    if (*count == *cap) {
        size_t bytes = *cap * sizeof(RxNode *);
        *cap = *cap ? *cap * 2 : 8;
        *nodes = resize_array(*nodes, bytes, bytes, *cap * sizeof(RxNode *));
    }
    (*nodes)[(*count)++] = piece_node;
}

static RxNode *alternatives(RxParser *p) {
    RxNode **branches = NULL;
    unsigned count = 0, cap = 0;
    for (;;) {
        RxNode **terms = NULL;
        unsigned n = 0, capacity = 0;
        while (*p->cursor && (p->like || (*p->cursor != ')' && *p->cursor != '|')))
            collect(&terms, &n, &capacity, piece(p));
        collect(&branches, &count, &cap, finish_nodes(p, RX_SEQUENCE, terms, n));
        if (p->like || *p->cursor != '|') break;
        ++p->cursor;
    }
    return finish_nodes(p, RX_SPLIT, branches, count);
}

RxNode *regex_tree(const char *text) {
    QPattern pattern_data = {0};
    RxParser parser = {.cursor = text, .end = text + strlen(text), .pattern = &pattern_data};
    RxNode *tree = alternatives(&parser);
    if (*parser.cursor) fatal("unexpected ')' in regular expression");
    return tree;
}

static unsigned state(QPattern *re, RxNode *n, unsigned next, unsigned other) {
    if (re->count == MAX_STATES) fatal("regular expression state limit exceeded");
    if (re->count == re->capacity) {
        size_t bytes = re->capacity * sizeof(State);
        re->capacity = re->capacity ? re->capacity * 2 : 16;
        re->states = resize_array(re->states, bytes, bytes, re->capacity * sizeof(State));
    }
    re->states[re->count] = (State){next, other, n};
    return re->count++;
}

static unsigned compile(QPattern *re, RxNode *n, unsigned next, unsigned depth) {
    if (++re->compiled > 4 * MAX_STATES) fatal("regular expression expansion limit exceeded");
    if (depth > Q_MAX_DEPTH * 2) fatal("regular expression nesting too deep");
    unsigned a, b;
    switch (n->op) {
    case RX_EMPTY: return next;
    case RX_SEQUENCE:
        b = compile(re, n->second, next, depth + 1);
        return compile(re, n->first, b, depth + 1);
    case RX_SPLIT:
        a = compile(re, n->first, next, depth + 1);
        b = compile(re, n->second, next, depth + 1);
        return state(re, n, a, b);
    case RX_GROUP: {
        RxNode *open = allocate(sizeof(RxNode)), *close = allocate(sizeof(RxNode));
        open->op = RX_OPEN;
        close->op = RX_CLOSE;
        open->code = 2 * n->code;
        close->code = open->code + 1;
        b = state(re, close, next, 0);
        a = compile(re, n->first, b, depth + 1);
        return state(re, open, a, 0);
    }
    case RX_REPEAT: {
        RxNode *split = allocate(sizeof(RxNode));
        split->op = RX_SPLIT;
        if (n->upper == UNBOUNDED) {
            b = state(re, split, 0, next);
            a = compile(re, n->first, b, depth + 1);
            re->states[b].next = a;
            next = b;
        } else {
            for (unsigned i = n->lower; i < n->upper; ++i) {
                a = compile(re, n->first, next, depth + 1);
                next = state(re, split, a, next);
            }
        }
        for (unsigned i = 0; i < n->lower; ++i) next = compile(re, n->first, next, depth + 1);
        return next;
    }
    default: return state(re, n, next, 0);
    }
}

static QPattern *pattern(QExecution *exec, QExpr *expr, const char *text, bool insensitive) {
    QPattern *re = expr->pattern;
    if (re && re->insensitive == insensitive && q_same(re->text, text)) return re;
    size_t length = strlen(text);
    if (length > 16384) fatal("query pattern too long");
    re = allocate(sizeof(QPattern));
    re->text = text;
    re->insensitive = insensitive;
    RxParser p = {.cursor = text, .end = text + length, .pattern = re,
                  .like = expr->op == QE_LIKE || expr->op == QE_ILIKE, .similar = expr->op == QE_SIMILAR};
    RxNode *tree = alternatives(&p);
    if (*p.cursor) fatal("unexpected ')' in regular expression");
    re->anchored = p.like || p.similar;
    unsigned end = state(re, node(&p, RX_END), 0, 0);
    if (re->anchored) end = state(re, node(&p, RX_TAIL), end, 0);
    re->start = compile(re, tree, end, 0);
    q_charge(exec, re->count * 128);
    for (unsigned i = 0; i < 2; ++i) {
        re->fronts[i].threads = allocate(re->count * sizeof(Thread));
        re->fronts[i].seen = allocate(re->count * sizeof(unsigned));
    }
    re->pending = allocate(re->count * sizeof(Thread));
    expr->pattern = re;
    return re;
}

static void reset(Frontier *f) {
    f->count = 0;
    ++f->generation;
}

static void enqueue(Matcher *m, Frontier *f, Thread t, unsigned position) {
    QPattern *re = m->pattern;
    unsigned pending = 0;
    for (;;) {
        q_charge(m->exec, 1);
        if (f->seen[t.pc] != f->generation) {
            f->seen[t.pc] = f->generation;
            State state_data = re->states[t.pc];
            const RxNode *n = state_data.node;
            switch (n->op) {
            case RX_SPLIT:
                re->pending[pending] = t;
                re->pending[pending++].pc = state_data.other;
                t.pc = state_data.next;
                continue;
            case RX_OPEN: case RX_CLOSE:
                t.capture.slots[n->code] = position;
                t.pc = state_data.next;
                continue;
            case RX_HEAD: case RX_TAIL:
                if (position == (n->op == RX_HEAD ? 0 : m->length)) {
                    t.pc = state_data.next;
                    continue;
                }
                break;
            case RX_END:
                if (t.capture.slots[0] < m->best.slots[0] ||
                    (t.capture.slots[0] == m->best.slots[0] && position > m->best.slots[1])) {
                    m->best = t.capture;
                    m->best.slots[1] = position;
                }
                break;
            default:
                f->threads[f->count++] = t;
                break;
            }
        }
        if (!pending) break;
        t = re->pending[--pending];
    }
}

static bool member(QExecution *exec, const CharacterSet *chars, unsigned code) {
    for (const Range *range = chars->ranges; range; range = range->next) {
        q_charge(exec, 1);
        if (range->category ? regex_category(range->category, code) : code >= range->lo && code <= range->hi)
            return true;
    }
    return false;
}

static bool accepts(Matcher *m, RxNode *n, unsigned code) {
    if (n->op == RX_ANY) return true;
    unsigned alternate = code;
    if (m->pattern->insensitive && code < 128)
        alternate = (unsigned)(islower((int)code) ? toupper((int)code) : tolower((int)code));
    if (n->op == RX_CHAR) return n->code == code || n->code == alternate;
    if (n->op != RX_SET) fatal("invalid regular expression state");
    bool found = member(m->exec, n->set, code);
    if (!found && alternate != code) found = member(m->exec, n->set, alternate);
    return found != n->set->negate;
}

static bool search(Matcher *m, unsigned offset) {
    QPattern *re = m->pattern;
    Frontier *current = &re->fronts[0], *next = &re->fronts[1];
    reset(current);
    m->best.slots[0] = UINT32_MAX;
    for (unsigned pos = offset;;) {
        if (m->best.slots[0] == UINT32_MAX && (!re->anchored || !pos)) {
            Thread t = {.pc = re->start};
            memset(&t.capture, 255, sizeof(t.capture));
            t.capture.slots[0] = pos;
            enqueue(m, current, t, pos);
        }
        if (pos == m->length || (!current->count && (re->anchored || m->best.slots[0] != UINT32_MAX))) break;
        unsigned width, code = decode(m->text + pos, &width);
        pos += width;
        reset(next);
        for (unsigned i = 0; i < current->count; ++i) {
            Thread t = current->threads[i];
            if (t.capture.slots[0] > m->best.slots[0]) continue;
            State state_data = re->states[t.pc];
            if (accepts(m, state_data.node, code)) {
                t.pc = state_data.next;
                enqueue(m, next, t, pos);
            }
        }
        Frontier *tmp = current;
        current = next;
        next = tmp;
    }
    return m->best.slots[0] != UINT32_MAX;
}

bool q_match(QRun *run, QExpr *expr, const char *s, const char *regex) {
    bool insensitive = expr->op == QE_ILIKE || expr->op == QE_IMATCH;
    QPattern *re = pattern(run->exec, expr, regex, insensitive);
    Matcher m = {.exec = run->exec, .pattern = re, .text = s, .length = (unsigned)strlen(s)};
    return search(&m, 0);
}

static QValue captured(Matcher *m) {
    unsigned count = m->pattern->groups;
    QList *list = q_array(count ? count : 1);
    for (unsigned i = 0; i < list->count; ++i) {
        unsigned index = 2 * (i + (count != 0));
        unsigned lo = m->best.slots[index], hi = m->best.slots[index + 1];
        if (lo <= hi && hi <= m->length) list->items[i] = q_text(slice(m->text + lo, hi - lo));
    }
    return q_list(list);
}

static void replacement(Matcher *m, Buffer *out, const char *replace) {
    for (const char *p = replace; *p; ++p) {
        if (*p == '\\' && p[1]) {
            ++p;
            if (*p == '&' || isdigit((unsigned char)*p)) {
                unsigned group = *p == '&' ? 0 : (unsigned)(*p - '0');
                if (group > m->pattern->groups) continue;
                unsigned lo = m->best.slots[2 * group], hi = m->best.slots[2 * group + 1];
                if (lo <= hi && hi <= m->length) append(out, m->text + lo, hi - lo);
                continue;
            }
            if (*p != '\\') append(out, "\\", 1);
        }
        append(out, p, 1);
    }
}

static void append_result(Buffer *b, QValue v) {
    if (b->size >= Q_MAX_ROWS * sizeof(v)) fatal("too many regular expression matches");
    append(b, &v, sizeof(v));
}

QValue q_pattern_function(QRun *run, QExpr *expr, const QValue *args, unsigned count) {
    bool replace = q_same(expr->name, "regexp_replace");
    bool split = q_same(expr->name, "regexp_split_to_table");
    bool one = q_same(expr->name, "regexp_match");
    unsigned flag = replace ? 3 : 2;
    bool global = split, insensitive = false;
    if (count > flag) {
        for (const char *p = args[flag].data.text; *p; ++p) {
            if (*p == 'i') insensitive = true;
            else if (*p == 'c') insensitive = false;
            else if (*p == 'g' && !one && !split) global = true;
            else fatal("unsupported regular expression option '%c'", *p);
        }
    }
    const char *s = args[0].data.text;
    QPattern *re = pattern(run->exec, expr, args[1].data.text, insensitive);
    Matcher m = {.exec = run->exec, .pattern = re, .text = s, .length = (unsigned)strlen(s)};
    unsigned offset = 0, previous = 0;
    Buffer out = {0};
    while (search(&m, offset)) {
        unsigned lo = m.best.slots[0], hi = m.best.slots[1];
        if (one) return captured(&m);
        if (replace) {
            append(&out, s + previous, lo - previous);
            replacement(&m, &out, args[2].data.text);
        } else if (split) {
            if (lo != hi || (lo != previous && lo < m.length)) {
                append_result(&out, q_text(slice(s + previous, lo - previous)));
                previous = hi;
            }
        } else append_result(&out, captured(&m));
        if (!split) previous = hi;
        if (!global || (lo == hi && hi == m.length)) break;
        offset = hi;
        if (lo == hi) {
            unsigned size;
            decode(s + hi, &size);
            offset += size;
        }
    }
    if (one) return q_null();
    if (replace) {
        q_write(&out, s + previous);
        return q_text(q_finish(&out));
    }
    if (split) append_result(&out, q_text(s + previous));
    QList *list = q_array((unsigned)(out.size / sizeof(QValue)));
    if (out.size) memcpy(list->items, out.data, out.size);
    return q_list(list);
}
