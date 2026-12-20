#include "query_plan.h"

typedef struct {
    const char *name, *symbol;
    unsigned first, effects;
    bool ambiguous;
} Vertex;

typedef struct {
    const char *key, *context;
    unsigned function, forward, reverse, sibling;
} Specialization;

typedef struct {
    unsigned from, to, next, previous;
    uint8_t flags;
} Arc;

enum { CALL_INACTIVE = 1, CALL_DYNAMIC = 2 };

struct QGraph {
    Vertex *vertices;
    Specialization *nodes;
    Arc *arcs;
    unsigned count, *symbols, *names, capacity;
    unsigned instances, *keys, key_capacity;
    unsigned *next_effect;
    QTable *closure[2][2];
};

static unsigned *function_slot(QGraph *graph, const char *id, bool by_symbol) {
    unsigned mask = graph->capacity - 1;
    unsigned pos = (unsigned)q_hash_text(id) & mask;
    unsigned *slots = by_symbol ? graph->symbols : graph->names;
    while (slots[pos]) {
        Vertex *v = &graph->vertices[slots[pos] - 1];
        if (q_same(by_symbol ? v->symbol : v->name, id)) break;
        pos = (pos + 1) & mask;
    }
    return slots + pos;
}

static unsigned resolve_symbol(QGraph *graph, const char *symbol) {
    unsigned id = *function_slot(graph, symbol, true);
    if (!id) fatal("unknown symbol '%s' in query index", symbol);
    return id - 1;
}

static unsigned *key_slot(QGraph *graph, const char *key, unsigned function) {
    unsigned mask = graph->key_capacity - 1;
    unsigned pos = (unsigned)q_hash_text(key) & mask;
    while (graph->keys[pos]) {
        Specialization *node = &graph->nodes[graph->keys[pos] - 1];
        if ((function == UINT32_MAX || node->function == function) && q_same(node->key, key)) break;
        pos = (pos + 1) & mask;
    }
    return graph->keys + pos;
}

static unsigned resolve_key(QGraph *graph, const char *key, const char *symbol) {
    unsigned id = *key_slot(graph, key, resolve_symbol(graph, symbol));
    if (!id) fatal("unknown instance of '%s' in query index", symbol);
    return id - 1;
}

static void index_functions(QGraph *graph, const QTable *functions, const QTable *instances) {
    graph->count = functions->count;
    graph->vertices = allocate(graph->count * sizeof(Vertex));
    graph->capacity = 16;
    while (graph->capacity < graph->count * 2) graph->capacity *= 2;
    graph->symbols = allocate(graph->capacity * sizeof(unsigned));
    graph->names = allocate(graph->capacity * sizeof(unsigned));
    unsigned name = q_column(functions, "name"), symbol = q_column(functions, "symbol");
    for (unsigned i = 0; i < graph->count; ++i) {
        Vertex *v = graph->vertices + i;
        v->name = q_get(functions, i, name).data.text;
        v->symbol = q_get(functions, i, symbol).data.text;
        unsigned *slot = function_slot(graph, v->symbol, true);
        if (*slot) fatal("duplicate symbol '%s' in query index", v->symbol);
        *slot = i + 1;
        slot = function_slot(graph, v->name, false);
        if (*slot) graph->vertices[*slot - 1].ambiguous = true;
        else *slot = i + 1;
    }
    graph->instances = instances->count;
    graph->nodes = allocate(graph->instances * sizeof(Specialization));
    graph->key_capacity = 16;
    while (graph->key_capacity < graph->instances * 2) graph->key_capacity *= 2;
    graph->keys = allocate(graph->key_capacity * sizeof(unsigned));
    symbol = q_column(instances, "symbol");
    unsigned key = q_column(instances, "key"), context = q_column(instances, "context");
    for (unsigned i = instances->count; i; --i) {
        Specialization *node = &graph->nodes[i - 1];
        node->function = resolve_symbol(graph, q_get(instances, i - 1, symbol).data.text);
        node->key = q_get(instances, i - 1, key).data.text;
        node->context = q_get(instances, i - 1, context).data.text;
        Vertex *v = &graph->vertices[node->function];
        node->sibling = v->first;
        v->first = i;
        unsigned *slot = key_slot(graph, node->key, node->function);
        if (*slot) fatal("duplicate instance key for '%s' in query index", v->symbol);
        *slot = i;
    }
}

static QGraph *graph_index(QExecution *exec) {
    if (exec->index->graph) return exec->index->graph;
    QGraph *graph = allocate(sizeof(QGraph));
    QTable *tables = exec->index->tables;
    QTable *calls = &tables[QT_CALLS], *effects = &tables[QT_EFFECTS];
    index_functions(graph, &tables[QT_FUNCTIONS], &tables[QT_INSTANCES]);
    graph->arcs = allocate(calls->count * sizeof(Arc));
    graph->next_effect = allocate(effects->count * sizeof(unsigned));
    unsigned caller = q_column(calls, "caller_symbol"), callee = q_column(calls, "callee_symbol");
    unsigned source = q_column(calls, "caller_instance"), target = q_column(calls, "callee_instance");
    unsigned active = q_column(calls, "active"), dynamic = q_column(calls, "dynamic");
    for (unsigned i = calls->count; i; --i) {
        unsigned from = resolve_key(graph, q_get(calls, i - 1, source).data.text,
                                    q_get(calls, i - 1, caller).data.text);
        unsigned to = resolve_key(graph, q_get(calls, i - 1, target).data.text,
                                  q_get(calls, i - 1, callee).data.text);
        uint8_t flags = q_get(calls, i - 1, active).data.integer ? 0 : CALL_INACTIVE;
        if (q_get(calls, i - 1, dynamic).data.integer) flags |= CALL_DYNAMIC;
        graph->arcs[i - 1] = (Arc){from, to, graph->nodes[from].forward, graph->nodes[to].reverse, flags};
        graph->nodes[from].forward = graph->nodes[to].reverse = i;
    }
    unsigned symbol = q_column(effects, "symbol");
    for (unsigned i = effects->count; i; --i) {
        Vertex *v = graph->vertices + resolve_symbol(graph, q_get(effects, i - 1, symbol).data.text);
        graph->next_effect[i - 1] = v->effects;
        v->effects = i;
    }
    exec->index->graph = graph;
    return graph;
}

typedef struct {
    const char *value;
    bool reverse, by_symbol;
} RootFilter;

static RootFilter constraint(const QExecution *exec, const QScope *scope, const QSource *s, const QExpr *e) {
    if (!e || s->aliases) return (RootFilter){0};
    if (e->op == QE_AND) {
        RootFilter left = constraint(exec, scope, s, e->a);
        if (left.value) return left;
        return constraint(exec, scope, s, e->b);
    }
    if (e->op != QE_EQ || e->any || e->all || !e->b) return (RootFilter){0};
    const QExpr *column = e->a, *arg = e->b;
    if (column->op != QE_COLUMN) {
        column = e->b;
        arg = e->a;
    }
    if (column->op != QE_COLUMN || (column->qualifier && !q_same(column->qualifier, s->alias)) ||
        (!column->qualifier && scope->select->from->next)) return (RootFilter){0};
    const char *value = NULL;
    if (arg->op == QE_LITERAL && arg->literal.type == QT_TEXT) value = arg->literal.data.text;
    if (arg->op == QE_PARAM && arg->literal.data.integer <= exec->param_count)
        value = exec->params[arg->literal.data.integer - 1];
    const char *name = column->name;
    if (q_same(name, "caller")) return (RootFilter){value, false, false};
    if (q_same(name, "callee")) return (RootFilter){value, true, false};
    if (q_same(name, "caller_symbol")) return (RootFilter){value, false, true};
    if (q_same(name, "callee_symbol")) return (RootFilter){value, true, true};
    return (RootFilter){0};
}

static bool path_in(const QExpr *expr) {
    for (const QExpr *e = expr; e; e = e->next) {
        if (e->op == QE_STAR || e->subquery || e->window) return true;
        if (e->op == QE_COLUMN && q_same(e->name, "path")) return true;
        if (e->op == QE_AGGREGATE && e->a && e->a->op == QE_STAR) {
            if (path_in(e->filter)) return true;
        } else if (path_in(e->a) || path_in(e->b) || path_in(e->c) || path_in(e->filter)) return true;
    }
    return false;
}

static bool needs_path(const QSelect *s) {
    if (path_in(s->fields) || path_in(s->where) || path_in(s->group) || path_in(s->having)) return true;
    for (const QOrder *o = s->order; o; o = o->next)
        if (path_in(o->expr)) return true;
    for (const QSource *t = s->from; t; t = t->next)
        if (t->aliases || path_in(t->on) || path_in(t->series) || path_in(t->using)) return true;
    return false;
}

typedef struct {
    unsigned *seen, *emitted, *queue, *first, *parent, *depth;
    uint8_t *flags;
    bool reverse, paths;
} Walk;

static void path_row(QExecution *exec, QTable *out, unsigned from, unsigned to, unsigned call,
                     unsigned source, unsigned target, unsigned depth, QList *path, uint8_t flags) {
    QTable *calls = &exec->index->tables[QT_CALLS], *functions = &exec->index->tables[QT_FUNCTIONS];
    unsigned row = q_add(out);
    if (call != UINT32_MAX) {
        for (unsigned i = 0; i < calls->width; ++i) q_set(out, row, i, q_get(calls, call, i));
    } else {
        for (unsigned i = 0; i < 6; ++i)
            q_set(out, row, calls->width - 6 + i, q_get(functions, from, functions->width - 6 + i));
    }
    q_set(out, row, q_column(out, "dynamic"), q_bool(flags & CALL_DYNAMIC));
    q_set(out, row, q_column(out, "active"), q_bool(!(flags & CALL_INACTIVE)));
    Vertex *vertices = exec->index->graph->vertices;
    q_set(out, row, q_column(out, "caller"), q_text(vertices[from].name));
    q_set(out, row, q_column(out, "callee"), q_text(vertices[to].name));
    q_set(out, row, q_column(out, "caller_symbol"), q_text(vertices[from].symbol));
    q_set(out, row, q_column(out, "callee_symbol"), q_text(vertices[to].symbol));
    if (source != UINT32_MAX) {
        const Specialization *a = &exec->index->graph->nodes[source], *b = &exec->index->graph->nodes[target];
        q_set(out, row, q_column(out, "caller_instance"), q_text(a->key));
        q_set(out, row, q_column(out, "callee_instance"), q_text(b->key));
        q_set(out, row, q_column(out, "caller_context"), q_text(a->context));
        q_set(out, row, q_column(out, "callee_context"), q_text(b->context));
    }
    q_set(out, row, calls->width, q_int(depth));
    if (path) q_set(out, row, calls->width + 1, q_list(path));
}

static void emit_path(QExecution *exec, QTable *out, const Walk *walk, unsigned root, unsigned node,
                      unsigned edge, unsigned first) {
    QGraph *g = exec->index->graph;
    bool reverse = walk->reverse;
    unsigned depth = walk->depth[node] + 1;
    uint8_t flags = walk->flags[node] | g->arcs[edge].flags;
    unsigned from = g->arcs[reverse ? edge : first].from;
    unsigned to = g->arcs[reverse ? first : edge].to;
    unsigned endpoint = g->nodes[reverse ? from : to].function;
    QList *path = NULL;
    q_charge(exec, 16);
    if (walk->paths) {
        q_charge(exec, depth);
        path = q_array(depth + 1);
        path->items[reverse ? 0 : depth] = q_text(g->vertices[endpoint].name);
        for (unsigned i = 0; i < depth; ++i) {
            unsigned position = reverse ? i + 1 : depth - i - 1;
            path->items[position] = q_text(g->vertices[g->nodes[node].function].name);
            node = walk->parent[node];
        }
    }
    path_row(exec, out, reverse ? endpoint : root, reverse ? root : endpoint, reverse ? edge : first,
             from, to, depth, path, flags);
}

static void traverse(QExecution *exec, QTable *out, Walk *walk, unsigned root, bool reflexive) {
    QGraph *g = exec->index->graph;
    Vertex *v = g->vertices + root;
    unsigned marker = root + 1, tail = 0;
    for (unsigned j = v->first; j; j = g->nodes[j - 1].sibling) {
        unsigned node = j - 1;
        walk->seen[node] = marker;
        walk->depth[node] = 0;
        walk->flags[node] = 0;
        walk->queue[tail++] = node;
    }
    if (reflexive) {
        walk->emitted[root] = marker;
        QList *path = walk->paths ? q_array(1) : NULL;
        if (path) path->items[0] = q_text(v->name);
        unsigned identity = tail == 1 ? walk->queue[0] : UINT32_MAX;
        path_row(exec, out, root, root, UINT32_MAX, identity, identity, 0, path, 0);
    }
    for (unsigned head = 0; head < tail; ++head) {
        unsigned node = walk->queue[head];
        unsigned j = walk->reverse ? g->nodes[node].reverse : g->nodes[node].forward;
        while (j) {
            q_charge(exec, 1);
            unsigned edge = j - 1;
            const Arc *arc = g->arcs + edge;
            unsigned target = walk->reverse ? arc->from : arc->to;
            j = walk->reverse ? arc->previous : arc->next;
            unsigned first = walk->depth[node] ? walk->first[node] : edge;
            unsigned function = g->nodes[target].function;
            if (walk->emitted[function] != marker) {
                walk->emitted[function] = marker;
                emit_path(exec, out, walk, root, node, edge, first);
            }
            if (walk->seen[target] == marker) continue;
            walk->seen[target] = marker;
            walk->depth[target] = walk->depth[node] + 1;
            walk->flags[target] = walk->flags[node] | arc->flags;
            walk->first[target] = first;
            if (walk->paths) walk->parent[target] = node;
            walk->queue[tail++] = target;
        }
    }
}

QTable *q_closure(QExecution *exec, QScope *scope, QSource *source) {
    bool reflexive = source->closure == '*';
    RootFilter filter = constraint(exec, scope, source, scope->select->where);
    bool paths = needs_path(scope->select);
    QTable *calls = &exec->index->tables[QT_CALLS];
    QTable *out = q_table(reflexive ? "calls*" : "calls+", calls->width + 2);
    memcpy(out->columns, calls->columns, calls->width * sizeof(QColumn));
    out->columns[calls->width] = (QColumn){"depth", QT_INT, QT_NULL};
    out->columns[calls->width + 1] = (QColumn){"path", QT_LIST, QT_TEXT};
    q_note(exec, "reachability", filter.reverse ? "reverse breadth-first" : "forward breadth-first", -1);
    if (exec->planning) return out;
    QGraph *g = graph_index(exec);
    if (!filter.value && g->closure[reflexive][paths]) return g->closure[reflexive][paths];
    size_t bytes = g->instances * sizeof(unsigned);
    Walk walk = {
        .seen = allocate(bytes), .queue = allocate(bytes), .depth = allocate(bytes), .first = allocate(bytes),
        .parent = paths ? allocate(bytes) : NULL, .flags = allocate(g->instances),
        .emitted = allocate(g->count * sizeof(unsigned)),
        .reverse = filter.reverse, .paths = paths
    };
    for (unsigned root = 0; root < g->count; ++root) {
        const char *value = filter.by_symbol ? g->vertices[root].symbol : g->vertices[root].name;
        if (filter.value && !q_same(filter.value, value)) continue;
        traverse(exec, out, &walk, root, reflexive);
    }
    if (!filter.value) g->closure[reflexive][paths] = out;
    return out;
}

QValue q_effects(QExecution *exec, const char *name, const char *slot) {
    QGraph *graph = graph_index(exec);
    QTable *effects = &exec->index->tables[QT_EFFECTS];
    unsigned match = *function_slot(graph, name, true);
    const char *instance = NULL;
    if (!match) {
        match = *function_slot(graph, name, false);
        if (match && graph->vertices[match - 1].ambiguous)
            fatal("ambiguous function '%s', use its qualified symbol", name);
    }
    if (!match && strlen(name) == 64) {
        unsigned id = *key_slot(graph, name, UINT32_MAX);
        if (id) {
            match = graph->nodes[id - 1].function + 1;
            instance = name;
        }
    }
    if (!match) return q_null();
    unsigned effect = q_column(effects, "effect"), key = q_column(effects, "instance");
    const char *names[64];
    unsigned count = 0;
    size_t length = slot ? strlen(slot) : 0;
    if (length >= 2 && q_same(slot + length - 2, ".*")) length -= 2;
    for (unsigned i = graph->vertices[match - 1].effects; i; i = graph->next_effect[i - 1]) {
        q_charge(exec, 1);
        if (instance && !q_same(instance, q_get(effects, i - 1, key).data.text)) continue;
        const char *item = q_get(effects, i - 1, effect).data.text;
        if (slot) {
            if (!strncmp(item, slot, length) && (!item[length] || item[length] == '.')) return q_bool(true);
            continue;
        }
        unsigned j = 0;
        while (j < count && !q_same(names[j], item)) ++j;
        if (j == count) {
            if (count == sizeof(names) / sizeof(*names)) fatal("query effect set too large");
            names[count++] = item;
        }
    }
    if (slot) return q_bool(false);
    QList *result = q_array(count);
    for (unsigned i = 0; i < count; ++i) result->items[i] = q_text(names[i]);
    return q_list(result);
}
