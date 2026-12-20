#include "server_protocol.h"
#include "query_trace.h"
#include "members.h"
#include <stdlib.h>

typedef struct {
    const char *name, *detail;
    unsigned kind, priority;
} Candidate;

typedef struct {
    Candidate *data;
    unsigned count, capacity;
    bool incomplete;
} Candidates;

static void offer(Candidates *list, const char *name, const char *detail, unsigned kind, unsigned priority) {
    if (list->count == list->capacity) {
        if (list->capacity >= Q_MAX_ROWS) fatal("too many completion candidates");
        unsigned next = list->capacity ? list->capacity * 2 : 32;
        size_t bytes = list->capacity * sizeof(Candidate);
        list->data = resize_array(list->data, bytes, bytes, next * sizeof(Candidate));
        list->capacity = next;
    }
    list->data[list->count++] = (Candidate){name, detail, kind, priority};
}

static int candidate_order(const void *left, const void *right) {
    const Candidate *a = left, *b = right;
    int name = strcmp(a->name, b->name);
    if (name) return name;
    if (a->priority != b->priority) return a->priority < b->priority ? -1 : 1;
    if (a->kind != b->kind) return a->kind < b->kind ? -1 : 1;
    return strcmp(a->detail, b->detail);
}

static void output(Buffer *out, Candidates *list) {
    if (list->count > 1) qsort(list->data, list->count, sizeof(Candidate), candidate_order);
    q_write(out, list->incomplete ? "{\"isIncomplete\":true,\"items\":[" : "{\"isIncomplete\":false,\"items\":[");
    for (unsigned i = 0; i < list->count;) {
        const Candidate *item = list->data + i;
        if (i) append(out, ",", 1);
        q_write(out, "{\"label\":");
        json_quote(out, item->name);
        q_write(out, format(",\"kind\":%u,\"detail\":", item->kind));
        Buffer detail = {0};
        q_write(&detail, item->detail);
        for (++i; i < list->count && q_same(list->data[i].name, item->name); ++i) {
            const Candidate *next = list->data + i;
            if (next->priority == item->priority && next->kind == item->kind &&
                !q_same(next->detail, next[-1].detail)) {
                q_write(&detail, " | ");
                q_write(&detail, next->detail);
            }
        }
        json_quote(out, q_finish(&detail));
        append(out, "}", 1);
        if (out->size > MESSAGE_BYTES) fatal("completion response too large");
    }
    q_write(out, "]}");
}

static void locals(Candidates *list, const Analysis *analysis, const char *file, unsigned cursor, size_t length) {
    QTable *table = &analysis->index->tables[QT_BINDINGS];
    unsigned path = q_column(table, "file"), scope = q_column(table, "scope");
    unsigned name = q_column(table, "name"), type = q_column(table, "type");
    for (unsigned i = 0; i < table->count; ++i) {
        if (!q_same(q_get(table, i, path).data.text, file)) continue;
        const char *span = q_get(table, i, scope).data.text;
        size_t prefix;
        unsigned first, end;
        if (!span || !q_span_interval(span, &prefix, &first, &end)) continue;
        if (cursor >= first && (cursor < end || (cursor == end && end == length)))
            offer(list, q_get(table, i, name).data.text, q_get(table, i, type).data.text, 6, 0);
    }
}

static void declarations(Candidates *list, Module *module, bool external) {
    for (Function *f = module->functions; f; f = f->next) {
        if (f->test || f->implicit || f->receiver || (external && private_name(f->name))) continue;
        offer(list, f->name->text, "function", 3, 1);
    }
    for (Record *r = module->records; r; r = r->next) {
        if (r->tuple || !r->name || (external && private_name(r->name))) continue;
        offer(list, r->name->text, r->tag_type ? "union" : r->plain ? "struct" : "class", r->plain ? 22 : 7, 1);
        if (r->tag_type) {
            for (int j = 0; j < r->count; ++j) {
                Token *name = r->fields[j].name;
                if (!external || !private_name(name)) offer(list, name->text, r->name->text, 20, 1);
            }
        }
    }
    if (!external) {
        for (Import *i = module->imports; i; i = i->next)
            offer(list, i->alias->text, i->qualified ? "module" : "import", i->qualified ? 9 : 18, 2);
    }
}

static Token *receiver(Tokens tokens, unsigned cursor) {
    unsigned lo = 0, hi = (unsigned)tokens.count;
    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        if (tokens.data[mid].start < cursor) lo = mid + 1;
        else hi = mid;
    }
    if (lo && tokens.data[lo - 1].kind == NAME && cursor <= tokens.data[lo - 1].end) --lo;
    return lo >= 2 && is(tokens.data + lo - 1, ".") ? tokens.data + lo - 2 : NULL;
}

static void members(Candidates *list, const Analysis *analysis, Module *module, Token *site) {
    Record *owner = NULL;
    for (Instance *i = analysis->program->instances; i; i = i->next) {
        if (i->function->module != module) continue;
        for (QueryFact *event = i->query_facts; event; event = event->next) {
            if (event->kind != Q_REFERENCE || event->site != site) continue;
            Record *r = record(event->type);
            if (r && r->view_of) r = r->view_of;
            if (!r || (owner && owner != r)) {
                list->incomplete = true;
                return;
            }
            owner = r;
        }
    }
    if (!owner) {
        for (Import *i = module->imports; i; i = i->next) {
            if (i->module && i->qualified && is(site, i->alias->text)) {
                declarations(list, i->module, true);
                return;
            }
        }
        list->incomplete = true;
        return;
    }
    if (!owner->tag_type && !owner->capability) {
        for (int j = 0; j < owner->count; ++j) {
            Field field = owner->fields[j];
            if (!field.name || (!owner->tuple && field.scope != module && private_name(field.name))) continue;
            const char *type = field.type == UNION_SLOT ? "union payload" : access_type(field.type, TEXT_READ);
            offer(list, field.name->text, type, 5, 0);
        }
    }
    unsigned distance = 0;
    for (Record *r = owner; r && r->module; r = r->base, ++distance) {
        for (Function *f = r->module->functions; f; f = f->next) {
            if (f->receiver != r || is_constructor(f) || (r->module != module && private_name(f->name))) continue;
            if (accessor(f)) offer(list, f->member->source->text, "property", 10, distance);
            else offer(list, f->name->text, "method", 2, distance);
        }
    }
}

void editor_completion(Buffer *out, const Analysis *analysis, Module *module, const char *file, unsigned cursor) {
    Candidates list = {0};
    Token *site = receiver(module->tokens, cursor);
    if (site) members(&list, analysis, module, site);
    else {
        locals(&list, analysis, file, cursor, module->source.length);
        declarations(&list, module, false);
    }
    output(out, &list);
}
