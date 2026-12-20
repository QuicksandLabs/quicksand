#include "query_facts.h"
#include "quartz.h"
#include "generic.h"
#include "type_labels.h"
#include <stdlib.h>

typedef struct {
    unsigned first, end;
} Interval;

typedef struct Slice {
    const char *span;
    struct Slice *next;
} Slice;

typedef struct {
    Token *token;
    QFunction *owner;
    QLocation where;
    const char *kind, *symbol;
    Slice *scope, *last;
    Interval ranges[2];
    unsigned shape, parameter;
} Name;

typedef struct QNames {
    unsigned count, capacity, segments;
    Name **slots, **order;
} QNames;

typedef struct {
    Name *binding;
    Interval range;
} Region;

typedef struct {
    QNames *names;
    Region *holes;
    unsigned count;
} Environment;

static Name **slot(QNames *names, const Token *token) {
    unsigned mask = names->capacity - 1;
    unsigned i = (unsigned)(((uintptr_t)token >> 3) * 2654435761u) & mask;
    while (names->slots[i] && names->slots[i]->token != token) i = (i + 1) & mask;
    return names->slots + i;
}

static void grow(QNames *names) {
    unsigned capacity = names->capacity ? names->capacity * 2 : 32;
    if (capacity > 2 * Q_MAX_ROWS) fatal("too many query bindings");
    names->capacity = capacity;
    names->slots = allocate(capacity * sizeof(Name *));
    Name **order = allocate((capacity / 2) * sizeof(Name *));
    for (unsigned i = 0; i < names->count; ++i) {
        Name *binding = names->order[i];
        order[i] = binding;
        *slot(names, binding->token) = binding;
    }
    names->order = order;
}

static Name *insert(QFacts *facts, QFunction *owner, Token *token, const char *kind) {
    QNames *names = facts->names;
    if (*slot(names, token)) return NULL;
    if (names->count == names->capacity / 2) grow(names);
    Name *binding = allocate(sizeof(Name));
    binding->token = token;
    binding->owner = owner;
    binding->kind = kind;
    binding->where = q_location(facts, token);
    *slot(names, token) = names->order[names->count++] = binding;
    return binding;
}

static bool spelled(const Token *token) {
    return token && token->source && token->kind == NAME && token->end <= token->source->length &&
           token->start < token->end && token->length == token->end - token->start &&
           !memcmp(token->text, token->source->bytes + token->start, token->length);
}

static void field_entries(QFacts *facts, QFile *file, Record *r, const char *owner) {
    QTable *tables = facts->index->tables;
    for (int j = r->base ? r->base->count : 0; j < r->count; ++j) {
        Field field = r->fields[j];
        Token *token = field.name;
        if (!spelled(token) || token->source != &file->module->source) continue;
        Name *binding = insert(facts, NULL, token, r->tag_type ? "variant" : "field");
        if (!binding) continue;
        binding->symbol = format("%s::%s.%s:%s", file->path, owner, token->text, binding->kind);
        QLocation pos = binding->where;
        binding->shape = field.shape & SHAPE_VARIABLE ? 0 : field.shape;
        QValue type = q_text(field_label(r, &field));
        QValue offset = r->alignment ? q_int(field.byte_offset) : q_null();
        Q_ROW(&tables[QT_FIELDS], q_text(token->text), q_text(owner), type,
              q_text(binding->symbol), q_bool(private_name(token)), offset, Q_AT(pos));
        Q_ROW(&tables[QT_REFS], q_text(token->text), q_null(), q_text("declaration"), type,
              q_text(binding->symbol), q_text(pos.span), q_null(), q_null(), Q_AT(pos));
        if (r->tag_type) {
            Record *payload = record(field.type);
            if (payload && !payload->tag_type)
                field_entries(facts, file, payload, format("%s.%s", owner, token->text));
        }
    }
}

static void module_names(QFacts *facts, QFile *file) {
    for (Function *f = file->module->lemmas; f; f = f->next) {
        Name *binding = insert(facts, NULL, f->name, "lemma");
        if (!binding) continue;
        binding->symbol = format("%s::%s", file->path, f->name->text);
        QLocation where = binding->where;
        Q_ROW(&facts->index->tables[QT_REFS], q_text(f->name->text), q_null(), q_text("declaration"),
              q_text("lemma"), q_text(binding->symbol), q_text(where.span), q_null(), q_null(), Q_AT(where));
    }
    for (AtomicCell *cell = file->module->atomics; cell; cell = cell->next) {
        Name *binding = insert(facts, NULL, cell->name, "atomic");
        if (!binding) continue;
        binding->symbol = format("%s::%s", file->path, cell->name->text);
        QLocation where = binding->where;
        Q_ROW(&facts->index->tables[QT_REFS], q_text(cell->name->text), q_null(), q_text("declaration"),
              q_text(format("atomic %s", type_string(cell->type))), q_text(binding->symbol), q_text(where.span),
              q_null(), q_null(), Q_AT(where));
    }
    for (Record *r = file->module->records; r; r = r->next) {
        if (r->tuple || !spelled(r->name)) continue;
        Name *type = insert(facts, NULL, r->name, "type");
        if (!type) continue;
        type->symbol = format("%s::%s", file->path, r->name->text);
        QLocation where = type->where;
        Q_ROW(&facts->index->tables[QT_REFS], q_text(r->name->text), q_null(), q_text("declaration"),
              q_text(r->name->text), q_text(type->symbol), q_text(where.span), q_null(), q_null(), Q_AT(where));
        field_entries(facts, file, r, r->name->text);
    }
}

static void recorded_use(QFacts *facts, Token *site, Token *declaration, const char *type, const char *kind) {
    Name *binding = *slot(facts->names, declaration);
    if (!binding) return;
    QLocation where = q_location(facts, site);
    Q_ROW(&facts->index->tables[QT_REFS], q_text(declaration->text), q_null(), q_text(kind), q_text(type),
          q_text(binding->symbol), q_text(binding->where.span), q_null(), q_null(), Q_AT(where));
}

static void declared_uses(QFacts *facts, Module *module) {
    for (unsigned i = 0; i < module->tokens.count; ++i) {
        Token *t = module->tokens.data + i;
        if (!t->record_use) continue;
        Record *r = find_record(module, t);
        if (r) recorded_use(facts, t, r->name, r->name->text, "type");
    }
    for (Import *i = module->imports; i; i = i->next) {
        if (!i->module || i->qualified) continue;
        Function *lemma = public_lemma(i->module, i->alias);
        if (lemma) {
            recorded_use(facts, i->alias, lemma->name, "lemma", "import");
            continue;
        }
        Function *f = resolve_public(i->module, i->alias);
        if (f) {
            QFunction *info = q_find_function(facts, f);
            QLocation where = q_location(facts, i->alias);
            QLocation decl = q_location(facts, f->name);
            Q_ROW(&facts->index->tables[QT_REFS], q_text(info->name), q_null(), q_text("import"), q_text("function"),
                  q_text(info->symbol), q_text(decl.span), q_null(), q_null(), Q_AT(where));
            continue;
        }
        Record *r = find_record(i->module, i->alias);
        if (r && r->module == i->module) recorded_use(facts, i->alias, r->name, r->name->text, "import");
        int index;
        r = find_variant(i->module, i->alias, &index);
        if (r) recorded_use(facts, i->alias, r->fields[index].name, r->name->text, "import");
    }
}

static Interval expression_range(QFile *file, Node *node) {
    if (!node || !node->token) return (Interval){0};
    Token *first;
    unsigned end;
    q_expression_bounds(file, node, &first, &end);
    return (Interval){first->start, end};
}

static unsigned block_end(QFile *file, Node *body, unsigned fallback) {
    if (!body || body->kind != BLOCK || !body->token || !is(body->token, "{")) return fallback;
    Tokens *tokens = &file->module->tokens;
    unsigned i = q_token_index(tokens, body->token);
    return i < tokens->count && file->close[i] ? file->close[i] - 1 : fallback;
}

static void expose(QNames *names, Token *token, const char *kind, Interval span) {
    if (!token || span.first >= span.end) return;
    Name *binding = *slot(names, token);
    if (!binding || !binding->owner || span.end > token->source->length) return;
    binding->kind = kind;
    unsigned i = binding->ranges[0].end && binding->ranges[0].first != span.first;
    binding->ranges[i] = span;
}

static void pattern(QNames *names, Node *node, const char *kind, Interval span, unsigned depth) {
    if (depth > MAX_DEPTH * 4) fatal("query binding pattern too deep");
    for (Node *n = node; n; n = n->next) {
        expose(names, n->token, kind, span);
        expose(names, n->name, kind, span);
        if (n->a) pattern(names, n->a, kind, span, depth + 1);
        if (n->b) pattern(names, n->b, kind, span, depth + 1);
    }
}

static void labels(QNames *names, Node *block, unsigned start, unsigned end) {
    if (!block->mode) return;
    for (Node *n = block->a; n; n = n->next)
        if (n->kind == GOTO_LABEL) expose(names, n->token, "label", (Interval){start, end});
}

static void scopes(QNames *names, QFile *file, Node *node, unsigned outer, unsigned depth) {
    if (depth > MAX_DEPTH * 4) fatal("query binding scope too deep");
    for (Node *n = node; n; n = n->next) {
        unsigned end = outer;
        switch (n->kind) {
        case BLOCK:
            end = block_end(file, n, end);
            labels(names, n, n->token->end, end);
            break;
        case FOR:
            end = block_end(file, n->d, end);
            break;
        case EACH: {
            end = block_end(file, n->d, end);
            Interval span = {expression_range(file, n->b).end, end};
            expose(names, n->name, "iterator", span);
            if (n->a) expose(names, n->a->token, "iterator", span);
            break;
        }
        case ATOMIC_DECL: {
            unsigned from = n->a ? expression_range(file, n->a).end : n->name->end;
            expose(names, n->name, "atomic", (Interval){from, end});
            break;
        }
        case ASSIGN:
            pattern(names, n->a, "local", (Interval){expression_range(file, n->b).end, end}, 0);
            break;
        case PRECHECK:
            end = block_end(file, n->b, end);
            for (Node *part = n->a; part; part = part->next)
                expose(names, part->name, "precheck", (Interval){expression_range(file, part->a).end, end});
            break;
        case ARM: {
            Interval span = expression_range(file, n->a);
            if (n->c) span.first = expression_range(file, n->c).first;
            expose(names, n->name, "pattern", span);
            pattern(names, n->b, "pattern", span, 0);
            end = span.end;
            break;
        }
        case QUANTIFIER:
            expose(names, n->name, "quantifier", expression_range(file, n->a));
            break;
        case COMPREHENSION: case GENERATOR: {
            Interval body = expression_range(file, n->a), condition = expression_range(file, n->c);
            expose(names, n->name, "iterator", body);
            expose(names, n->name, "iterator", condition);
            for (Node *part = n->d; part; part = part->next) {
                expose(names, part->token, "iterator", body);
                expose(names, part->token, "iterator", condition);
            }
            break;
        }
        default:
            break;
        }
        Node *children[] = {n->a, n->b, n->c, n->d, n->bound, n->invariants};
        for (unsigned i = 0; i < sizeof(children) / sizeof(*children); ++i)
            if (children[i]) scopes(names, file, children[i], end, depth + 1);
    }
}

static bool label_name(const Name *name) {
    return !strcmp(name->kind, "label");
}

static bool same_name(const Name *a, const Name *b) {
    return !strcmp(a->token->text, b->token->text) && label_name(a) == label_name(b);
}

static int declaration_order(const void *left, const void *right) {
    const Name *a = *(Name *const *)left, *b = *(Name *const *)right;
    int order = strcmp(a->token->text, b->token->text);
    if (order) return order;
    if (label_name(a) != label_name(b)) return label_name(a) ? 1 : -1;
    return (a->token->start > b->token->start) - (a->token->start < b->token->start);
}

static int region_order(const void *left, const void *right) {
    const Region *a = left, *b = right;
    if (a->range.first != b->range.first) return a->range.first < b->range.first ? -1 : 1;
    return (a->range.end < b->range.end) - (a->range.end > b->range.end);
}

static void main_regions(Environment *env, QFile *file) {
    Module *module = file->module;
    unsigned count = 0;
    for (Function *f = module->functions; f; f = f->next) ++count;
    for (Record *r = module->records; r; r = r->next) ++count;
    Region *items = env->holes = allocate(count * sizeof(Region));
    count = 0;
    for (Function *f = module->functions; f; f = f->next)
        if (!f->implicit && f->start && f->end && f->start < f->end)
            items[count++].range = (Interval){f->start->start, f->end[-1].end};
    Tokens tokens = module->tokens;
    for (Record *r = module->records; r; r = r->next) {
        if (!spelled(r->name) || r->tuple || r->name->source != &module->source) continue;
        unsigned i = q_token_index(&tokens, r->name);
        if (!i || i >= tokens.count) continue;
        unsigned first = tokens.data[i - 1].start;
        while (i < tokens.count && !is(tokens.data + i, "{")) ++i;
        if (i < tokens.count && file->close[i]) items[count++].range = (Interval){first, file->close[i]};
    }
    qsort(items, count, sizeof(Region), region_order);
    for (unsigned i = 0; i < count; ++i) {
        Interval range = items[i].range;
        if (!env->count || items[env->count - 1].range.end < range.first)
            items[env->count++].range = range;
        else if (items[env->count - 1].range.end < range.end)
            items[env->count - 1].range.end = range.end;
    }
}

static void segment(Environment *env, Name *binding, unsigned first, unsigned end) {
    if (first >= end) return;
    if (++env->names->segments > Q_MAX_ROWS) fatal("too many query scope intervals");
    Slice *part = allocate(sizeof(Slice));
    part->span = format("%s@%u-%u", binding->where.file->path, first, end);
    if (binding->last) binding->last->next = part;
    else binding->scope = part;
    binding->last = part;
}

static void visible(Environment *env, Name *binding, unsigned first, unsigned end) {
    unsigned lo = 0, hi = env->count;
    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        if (env->holes[mid].range.end <= first) lo = mid + 1;
        else hi = mid;
    }
    for (unsigned i = lo; i < env->count && env->holes[i].range.first < end; ++i) {
        Interval gap = env->holes[i].range;
        segment(env, binding, first, gap.first);
        first = gap.end;
    }
    segment(env, binding, first, end);
}

static void publish(Environment *env, Name **bindings, unsigned count) {
    if (count == 1) {
        for (unsigned i = 0; i < 2; ++i) {
            Interval range = bindings[0]->ranges[i];
            if (range.end) visible(env, bindings[0], range.first, range.end);
        }
        return;
    }
    Region *regions = allocate(2 * count * sizeof(Region));
    unsigned n = 0;
    for (unsigned i = 0; i < count; ++i)
        for (unsigned j = 0; j < 2; ++j) {
            Interval range = bindings[i]->ranges[j];
            if (range.end) regions[n++] = (Region){bindings[i], range};
        }
    qsort(regions, n, sizeof(Region), region_order);
    unsigned depth = 0, cursor = 0;
    for (unsigned i = 0; i <= n; ++i) {
        unsigned next = i < n ? regions[i].range.first : UINT32_MAX;
        while (depth && regions[depth - 1].range.end <= next) {
            Region ended = regions[--depth];
            visible(env, ended.binding, cursor, ended.range.end);
            if (cursor < ended.range.end) cursor = ended.range.end;
        }
        if (i == n) break;
        if (depth) visible(env, regions[depth - 1].binding, cursor, next);
        regions[depth++] = regions[i];
        cursor = next;
    }
}

static void local_names(QFacts *facts, QFunction *info) {
    QNames *names = facts->names;
    Function *f = info->function;
    unsigned first = names->count;
    for (unsigned i = 0; i < info->count; ++i) {
        Instance *instance = facts->instances[info->first + i].instance;
        for (QueryFact *event = instance->query_facts; event; event = event->next)
            if (event->kind == Q_REFERENCE && event->site == event->declaration)
                insert(facts, info, event->site, "local");
    }
    if (names->count == first) return;
    unsigned end = (unsigned)info->file->module->source.length;
    if (!f->implicit) end = block_end(info->file, f->body, end);
    unsigned start = f->body && f->body->token ? f->body->token->end : f->name->end;
    Interval body = {start, end};
    for (int i = 0; i < f->count; ++i) {
        Param *p = f->params + i;
        expose(names, p->name, "parameter", body);
        if (p->shape || p->atomic) {
            Name *binding = *slot(names, p->name);
            if (binding) binding->parameter = (unsigned)i + 1;
        }
    }
    if (f->result_names) {
        Record *tuple = record(f->result);
        if (tuple && tuple->tuple)
            for (int i = 0; i < tuple->count; ++i) expose(names, f->result_names[i], "result", body);
    }
    if (f->implicit && f->body) labels(names, f->body, 0, end);
    scopes(names, info->file, f->implicit && f->body ? f->body->a : f->body, end, 0);
    scopes(names, info->file, f->contracts, end, 0);
    Environment env = {.names = names};
    if (f->implicit) main_regions(&env, info->file);
    qsort(names->order + first, names->count - first, sizeof(Name *), declaration_order);
    unsigned ordinal = 0;
    for (unsigned i = first; i < names->count; ++i) {
        Name *binding = names->order[i];
        const char *name = binding->token->text;
        if (i == first || !same_name(binding, names->order[i - 1])) ordinal = 0;
        if (label_name(binding)) name = format("%s:label", name);
        binding->symbol = ++ordinal == 1 ? format("%s::%s", info->symbol, name) :
                          format("%s::%s#%u", info->symbol, name, ordinal);
        if (i + 1 == names->count || !same_name(binding, names->order[i + 1]))
            publish(&env, names->order + i + 1 - ordinal, ordinal);
    }
}

void q_collect_bindings(QFacts *facts) {
    facts->names = allocate(sizeof(QNames));
    grow(facts->names);
    for (unsigned i = 0; i < facts->file_count; ++i) module_names(facts, facts->files + i);
    for (unsigned i = 0; i < facts->file_count; ++i) declared_uses(facts, facts->files[i].module);
    for (unsigned i = 0; i < facts->count; ++i) local_names(facts, facts->functions + i);
}

void q_add_reference(QFacts *facts, QFunction *info, QueryFact *event, QList *types, const char *type,
                     QValue key, QValue context) {
    Name *binding = *slot(facts->names, event->declaration);
    if (!binding || !spelled(event->site)) return;
    if (binding->parameter && binding->owner == info && binding->parameter <= types->count)
        type = types->items[binding->parameter - 1].data.text;
    else if (event->shape) type = fixed_label(event->type, event->shape);
    if (binding->shape) type = fixed_label(event->type, binding->shape);
    if (q_same(binding->kind, "atomic")) type = format("atomic %s", type);
    bool declaration = event->site == event->declaration;
    QTable *tables = facts->index->tables;
    QLocation where = declaration ? binding->where : q_location(facts, event->site);
    const char *role = declaration ? "declaration" : binding->owner ? "reference" : binding->kind;
    QValue name = q_text(event->declaration->text);
    QValue function = q_text(info->name);
    QValue symbol = q_text(binding->symbol);
    Q_ROW(&tables[QT_REFS], name, function, q_text(role), q_text(type), symbol,
          q_text(binding->where.span), key, context, Q_AT(where));
    if (declaration && binding->owner) {
        Slice *part = binding->scope;
        do {
            Q_ROW(&tables[QT_BINDINGS], name, function, q_text(binding->kind), q_text(type), symbol,
                  q_text(part ? part->span : NULL), key, context, Q_AT(where));
            if (part) part = part->next;
        } while (part);
    }
}
