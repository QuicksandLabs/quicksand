#include "check.h"
#include "usage.h"
#include "trial.h"
#include <stdlib.h>

typedef enum {
    UNUSED_VARIABLE, UNCHANGED, UNUSED_FUNCTION, UNUSED_METHOD, UNUSED_GLOBAL, UNUSED_IMPORT, EXCESS_OUTCOME, PANIC_ARM,
    UTF8_SLICE
} Issue;

typedef struct {
    Token *site;
    Issue issue;
    bool reachable;
} Diagnostic;

void local_notice(Instance *i, Token *name, bool unchanged) {
    LocalNotice *n = allocate(sizeof(LocalNotice));
    *n = (LocalNotice){name, unchanged, i->locals};
    i->locals = n;
}

void use_import(Check *s, Import *item) {
    Instance *i = s->usage;
    if (s->module != i->function->module) i->external_imports = true;
    if (i->function->lemma || i->external_imports || !s->program->cache || s->program->has_context) {
        item->used = true;
        return;
    }
    if (!i->import_uses) i->import_uses = allocate(import_bytes(s->module));
    i->import_uses[item->index / 8] |= 1u << (item->index % 8);
}

static Token *method_token(Token *name) {
    Token *t = allocate(sizeof(Token));
    *t = *name;
    t->text = strchr(name->text, '.') + 1;
    t->length = (uint32_t)strlen(t->text);
    return t;
}

static int order(const void *x, const void *y) {
    const Diagnostic *a = x, *b = y;
    int path = strcmp(a->site->source->path, b->site->source->path);
    if (path) return path;
    if (a->site->start != b->site->start) return a->site->start < b->site->start ? -1 : 1;
    return (int)a->issue - (int)b->issue;
}

static void add(Buffer *list, Token *site, Issue issue) {
    Diagnostic d = {site, issue, false};
    append(list, &d, sizeof(d));
}

static void panic_arms(Buffer *list, Instance *i, Buffer *scratch) {
    size_t last = 0;
    for (Instruction *op = i->first; op; op = op->next)
        if (op->op == LABEL) last = op->target->position;
    size_t bytes = (last + 1) * sizeof(unsigned);
    if (bytes > scratch->capacity) {
        size_t capacity = bytes * 2;
        scratch->data = resize_array(scratch->data, 0, scratch->capacity, capacity);
        scratch->capacity = capacity;
    }
    unsigned *arrivals = (unsigned *)scratch->data;
    memset(arrivals, 0, bytes);
    unsigned pending = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op == LABEL) pending = arrivals[op->target->position];
        else if (op->op == IF_TAG || op->op == IF_REASON) {
            unsigned mask = op->op == IF_TAG ? family_mask(op->a) : 1u << op->a;
            if (!(mask & PANIC_MASK)) continue;
            Diagnostic d = {op->token, PANIC_ARM, (pending & mask) != 0};
            append(list, &d, sizeof(d));
            if (!typed_outcome_payload(op)) pending &= ~mask;
        } else if (op->target) {
            unsigned reasons = op->op == PROPAGATE ? pending : op->reasons;
            arrivals[op->target->position] |= reasons & PANIC_MASK;
        }
    }
}

static void report(Program *p, Diagnostic d) {
    Token *t = d.site;
    switch (d.issue) {
    case UNUSED_VARIABLE: warning(p, t, "unused variable '%s'", t->text); break;
    case UNCHANGED: warning(p, t, "mutable binding '%s' is never reassigned", t->text); break;
    case UNUSED_FUNCTION: warning(p, t, "unused function '%s'", t->text); break;
    case UNUSED_METHOD: warning(p, t, "unused method '%s'", t->text); break;
    case UNUSED_GLOBAL: warning(p, t, "unused global '%s'", t->text); break;
    case UNUSED_IMPORT: warning(p, t, "unused import '%s'", t->text); break;
    case EXCESS_OUTCOME: warning(p, t, "declared outcome cannot occur"); break;
    case PANIC_ARM: warning(p, t, "panic arm can never run"); break;
    case UTF8_SLICE: warning(p, t, "negative literal on a utf8 string counts bytes and may cut a character"); break;
    }
}

void report_usage(Program *p) {
    Buffer list = {0}, scratch = {0};
    for (Instance *i = p->instances; i; i = i->next) {
        if (i->function->module->dependency) continue;
        if (p->conformance && i == p->main) continue;
        for (LocalNotice *n = i->locals; n; n = n->next)
            add(&list, n->name, n->unchanged ? UNCHANGED : UNUSED_VARIABLE);
        if (i->has_handlers) panic_arms(&list, i, &scratch);
        for (Instruction *op = i->first; op; op = op->next)
            if (op->op == VIEW && unqualified(instruction_type(op->imm)) == UTF8 &&
                (op->imm & (RELATIVE | REL_END)))
                add(&list, op->token, UTF8_SLICE);
    }
    for (Module *m = p->modules; m; m = m->next) {
        if (m->dependency) continue;
        for (AtomicCell *cell = m->atomics; cell; cell = cell->next)
            if (!cell->used) add(&list, cell->name, UNUSED_GLOBAL);
        size_t bytes = import_bytes(m);
        unsigned char *imports = NULL;
        for (Function *f = m->functions; f; f = f->next) {
            bool used = false;
            unsigned outcomes = 0;
            for (Instance *i = f->specializations; i; i = i->sibling) {
                used |= i->used;
                outcomes |= i->outcomes;
                if (i->exported && (f->reason_mask & (1u << E_BAD_VALUE))) outcomes |= ERROR;
                if (!i->import_uses) continue;
                if (!imports) imports = allocate(bytes);
                for (size_t k = 0; k < bytes; ++k) imports[k] |= i->import_uses[k];
            }
            if (!f->test && !trial_generator(f) && !f->implicit && !used && !f->driven)
                add(&list, f->helper_of ? method_token(f->name) : f->name,
                    f->receiver || f->helper_of ? UNUSED_METHOD : UNUSED_FUNCTION);
            if (f->specializations && explicit_result(f) && !f->keeps && (f->outcomes & ~outcomes))
                add(&list, f->name, EXCESS_OUTCOME);
        }
        for (Import *item = m->imports; item; item = item->next) {
            if (item->used || (imports && (imports[item->index / 8] & (1u << (item->index % 8))))) continue;
            add(&list, item->alias, UNUSED_IMPORT);
        }
    }
    if (!list.size) return;
    Diagnostic *items = (Diagnostic *)list.data;
    size_t count = list.size / sizeof(*items);
    qsort(items, count, sizeof(*items), order);
    for (size_t j = 0; j < count;) {
        Diagnostic d = items[j++];
        while (j < count && !order(&d, &items[j])) d.reachable |= items[j++].reachable;
        if (!d.reachable) report(p, d);
    }
}
