#include "query_facts.h"
#include "context.h"
#include "context_db.h"
#include "effects.h"

typedef struct {
    QInstance **entries;
    unsigned mask;
} InstanceMap;

static QInstance **instance_slot(InstanceMap *map, Instance *instance) {
    unsigned pos = (unsigned)(((uintptr_t)instance >> 4) * 2654435761u) & map->mask;
    while (map->entries[pos] && map->entries[pos]->instance != instance) pos = (pos + 1) & map->mask;
    return map->entries + pos;
}

static InstanceMap instances(QFacts *facts) {
    for (unsigned i = 0; i < facts->count; ++i) {
        QFunction *fn = facts->functions + i;
        fn->first = facts->instance_count;
        for (Instance *inst = fn->function->specializations; inst; inst = inst->sibling) ++fn->count;
        facts->instance_count += fn->count;
    }
    unsigned size = 16;
    while (size < facts->instance_count * 2) size *= 2;
    InstanceMap map = {allocate(size * sizeof(QInstance *)), size - 1};
    facts->instances = allocate(facts->instance_count * sizeof(QInstance));
    for (unsigned i = 0; i < facts->count; ++i) {
        QFunction *fn = facts->functions + i;
        QInstance *item = facts->instances + fn->first;
        for (Instance *inst = fn->function->specializations; inst; inst = inst->sibling) {
            item->instance = inst;
            item->owner = fn;
            item->key = digest_hex(inst->key);
            item->context = context_key(inst);
            *instance_slot(&map, inst) = item++;
        }
    }
    return map;
}

static void add_call(QFacts *facts, QInstance *caller, QInstance *target, Token *site, bool dynamic, bool active) {
    if (!target) fatal("unresolved call target in query index");
    if (active) {
        QEdge *edge = allocate(sizeof(QEdge));
        edge->target = target;
        if (caller->last) caller->last->next = edge;
        else caller->edges = edge;
        caller->last = edge;
    }
    QLocation where = q_call_location(facts, site);
    Q_ROW(&facts->index->tables[QT_CALLS], q_text(caller->owner->name), q_text(target->owner->name),
          q_text(caller->owner->symbol), q_text(target->owner->symbol), q_bool(dynamic),
          q_text(caller->key), q_text(target->key), q_text(caller->context), q_text(target->context),
          q_bool(active), Q_AT(where));
}

static void test_covers(QFacts *facts, QInstance **queue) {
    QFunction **covered = allocate(facts->count * sizeof(QFunction *));
    for (unsigned i = 0; i < facts->count; ++i) {
        QFunction *test = facts->functions + i;
        if (!test->function->test) continue;
        unsigned marker = i + 1, count = 0, reached = 0;
        test->visited = marker;
        for (unsigned j = 0; j < test->count; ++j) {
            QInstance *item = facts->instances + test->first + j;
            item->visited = marker;
            queue[count++] = item;
        }
        for (unsigned j = 0; j < count; ++j) {
            for (QEdge *e = queue[j]->edges; e; e = e->next) {
                if (e->target->visited == marker) continue;
                e->target->visited = marker;
                queue[count++] = e->target;
                QFunction *target = e->target->owner;
                if (target->visited == marker) continue;
                target->visited = marker;
                target->tested = true;
                covered[reached++] = target;
            }
        }
        test->covers = q_array(reached);
        for (unsigned j = 0; j < reached; ++j) test->covers->items[j] = q_text(covered[j]->name);
    }
}

static bool database_effect(const QInstance *item) {
    return (item->instance->effects & ((1u << EFFECT_DB_READ) | (1u << EFFECT_DB_WRITE))) != 0;
}

typedef struct {
    QInstance *site, *transaction;
    unsigned parent, depth;
} Route;

typedef struct {
    Route *data;
    unsigned count, capacity, *ids;
} Routes;

static unsigned *route_slot(Routes *routes, QInstance *site, QInstance *transaction) {
    unsigned mask = routes->capacity * 2 - 1;
    unsigned hash = (unsigned)(((uintptr_t)site >> 4) * 2654435761u);
    unsigned pos = (hash ^ (unsigned)(((uintptr_t)transaction >> 4) * 2246822519u)) & mask;
    while (routes->ids[pos]) {
        Route *route = routes->data + routes->ids[pos] - 1;
        if (route->site == site && route->transaction == transaction) break;
        pos = (pos + 1) & mask;
    }
    return routes->ids + pos;
}

static void enqueue(Routes *routes, QInstance *site, unsigned parent) {
    QInstance *transaction = parent == UINT32_MAX ? NULL : routes->data[parent].transaction;
    if (site->owner->function->transaction) transaction = site;
    if (routes->count == routes->capacity) {
        if (routes->capacity == Q_MAX_ROWS) fatal("too many database routes");
        size_t bytes = routes->capacity * sizeof(Route);
        routes->capacity = routes->capacity ? routes->capacity * 2 : 16;
        routes->data = resize_array(routes->data, bytes, bytes, routes->capacity * sizeof(Route));
        routes->ids = allocate(routes->capacity * 2 * sizeof(unsigned));
        for (unsigned i = 0; i < routes->count; ++i) {
            Route *r = routes->data + i;
            *route_slot(routes, r->site, r->transaction) = i + 1;
        }
    }
    unsigned *id = route_slot(routes, site, transaction);
    if (*id) return;
    unsigned depth = parent == UINT32_MAX ? 0 : routes->data[parent].depth + 1;
    routes->data[routes->count] = (Route){site, transaction, parent, depth};
    *id = ++routes->count;
}

static void record_routes(QFacts *facts, const Routes *routes, unsigned index) {
    const Route *route = &routes->data[index];
    QInstance *origin = routes->data[0].site, *site = route->site;
    QList *path = NULL;
    for (QueryFact *event = site->instance->query_facts; event; event = event->next) {
        if (event->kind != Q_DB_READ && event->kind != Q_DB_WRITE) continue;
        if (event->operation->inactive) continue;
        if (!path) {
            path = q_array(route->depth + 1);
            for (unsigned i = index; i != UINT32_MAX; i = routes->data[i].parent)
                path->items[routes->data[i].depth] = q_text(routes->data[i].site->owner->name);
        }
        const char *target;
        Token *catalog = database_origin(event->type, &target);
        Token *row = database_row(event->type);
        if (!target && row) target = row->text;
        const char *owner = catalog ? format("memory:%s", q_call_location(facts, catalog).span) : NULL;
        const char *transaction = NULL;
        if (database_transaction(event->type))
            transaction = route->transaction ? route->transaction->owner->symbol : "borrowed";
        const char *kind = event->kind == Q_DB_READ ? "read" : "write";
        QLocation pos = q_expression_span(facts, event->expression);
        Q_ROW(&facts->index->tables[QT_DB_ROUTES], q_text(origin->owner->name), q_text(origin->key),
              q_text(origin->context), q_text(transaction), q_text(kind), q_text(target), q_text(owner),
              catalog ? q_int(1) : q_null(), q_list(path), q_text(origin->owner->symbol), Q_AT(pos));
    }
}

static void database_routes(QFacts *facts) {
    Routes routes = {0};
    for (unsigned i = 0; i < facts->instance_count; ++i) {
        QInstance *origin = facts->instances + i;
        if (!database_effect(origin)) continue;
        if (routes.capacity) memset(routes.ids, 0, routes.capacity * 2 * sizeof(unsigned));
        routes.count = 0;
        enqueue(&routes, origin, UINT32_MAX);
        for (unsigned j = 0; j < routes.count; ++j) {
            QInstance *item = routes.data[j].site;
            record_routes(facts, &routes, j);
            for (QEdge *edge = item->edges; edge; edge = edge->next) {
                if (database_effect(edge->target)) enqueue(&routes, edge->target, j);
            }
        }
    }
}

void q_collect_calls(QFacts *facts) {
    InstanceMap map = instances(facts);
    for (unsigned i = 0; i < facts->instance_count; ++i) {
        QInstance *item = facts->instances + i;
        for (Instruction *op = item->instance->first; op; op = op->next) {
            for (size_t j = 0; j < target_count(op); ++j) {
                QInstance *target = *instance_slot(&map, target_at(op, j));
                add_call(facts, item, target, op->token, op->dispatch != NULL, !op->inactive);
            }
        }
        for (Resource *r = item->instance->resources; r; r = r->next)
            if (r->cleanup) add_call(facts, item, *instance_slot(&map, r->cleanup), r->name, false, true);
    }
    QInstance **queue = allocate(facts->instance_count * sizeof(QInstance *));
    test_covers(facts, queue);
    database_routes(facts);
}
