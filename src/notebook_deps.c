#include "notebook_plan.h"
#include "query_trace.h"

static unsigned owner(CellPlan *plan, Token *token) {
    if (!token || token->source != plan->source) return plan->count;
    NotebookCell *cell = notebook_cell(token->source, token->start);
    return cell ? (unsigned)(cell - plan->source->book->cells) : plan->count;
}

static void dependency(CellPlan *plan, unsigned user, unsigned prior) {
    if (user == prior || prior == plan->count || user == plan->count) return;
    if (prior > user) {
        plan->states[user].uncertain = true;
        return;
    }
    plan->edges[user * plan->words + prior / 64] |= UINT64_C(1) << (prior % 64);
}

static void bindings(CellPlan *plan, Instance *i) {
    unsigned *writers = allocate((size_t)i->slots * sizeof(unsigned));
    for (int j = 0; j < i->slots; ++j) writers[j] = plan->count;
    QueryFact *head = NULL, *next;
    for (QueryFact *fact = i->query_facts; fact; fact = next) {
        next = fact->next;
        fact->next = head;
        head = fact;
    }
    i->query_facts = head;
    for (QueryFact *fact = head; fact; fact = fact->next) {
        if (fact->kind == Q_EXPRESSION || fact->kind >= Q_END) continue;
        unsigned user = owner(plan, fact->site);
        if (user == plan->count) continue;
        if (fact->kind == Q_REFERENCE) {
            dependency(plan, user, owner(plan, fact->declaration));
            continue;
        }
        int from = fact->flow.from, to = fact->flow.to;
        if (from < 0 || from >= i->slots || to < 0 || to >= i->slots) fatal("invalid notebook binding slot");
        if (from) dependency(plan, user, writers[from]);
        if (to) {
            dependency(plan, user, writers[to]);
            writers[to] = user;
            ++plan->states[user].changes;
        }
    }
}

static void statements(CellPlan *plan, Instance *i) {
    bindings(plan, i);
    unsigned mapped = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        unsigned effects = direct_effect(op);
        for (size_t j = 0; j < target_count(op); ++j) effects |= target_at(op, j)->effects;
        if (!effects) continue;
        unsigned index = owner(plan, op->token);
        if (index == plan->count) continue;
        plan->states[index].effects |= effects;
        mapped |= effects;
    }
    unsigned unknown = i->effects & ~mapped;
    if (!unknown && !i->resources && !i->uses) return;
    for (unsigned j = 0; j < plan->count; ++j) {
        if (!plan->states[j].executes) continue;
        plan->states[j].effects |= unknown;
        plan->states[j].uncertain = true;
    }
}

#define EFFECT_BIT(k) (1u << EFFECT_##k)

static void conflicts(CellPlan *plan) {
    unsigned io = plan->count, random = plan->count, database = plan->count;
    bool uncertain = false;
    const unsigned db_write = EFFECT_BIT(DB_WRITE) | EFFECT_BIT(DB_APPEND) | EFFECT_BIT(DB_ENQUEUE);
    const unsigned db = db_write | EFFECT_BIT(DB_READ) | EFFECT_BIT(DB_VALIDATE);
    const unsigned known = db | EFFECT_BIT(ALLOC) | EFFECT_BIT(PANIC) | EFFECT_BIT(READ) |
                           EFFECT_BIT(WRITE) | EFFECT_BIT(RANDOM);
    for (unsigned j = 0; j < plan->count; ++j) {
        CellState *cell = plan->states + j;
        if (!cell->executes) continue;
        if (cell->effects & EFFECT_BIT(READ)) {
            dependency(plan, j, io);
            io = j;
        }
        if (cell->effects & EFFECT_BIT(RANDOM)) {
            dependency(plan, j, random);
            random = j;
        }
        if (cell->effects & db) dependency(plan, j, database);
        if (cell->effects & db_write) database = j;
        uncertain |= cell->uncertain || (cell->effects & ~known);
        if (uncertain) {
            cell->uncertain = true;
            for (unsigned k = 0; k < j; ++k)
                if (plan->states[k].executes) dependency(plan, j, k);
        }
    }
}

static void selection(CellPlan *plan) {
    unsigned index = plan->target ? (unsigned)(plan->target - plan->source->book->cells) : plan->count;
    if (plan->target) plan->selected[index] = 1;
    for (unsigned j = plan->count; j-- > 0;) {
        CellState *cell = plan->states + j;
        if (!plan->target) plan->selected[j] = cell->executes || cell->tests;
        if (!plan->selected[j]) continue;
        unsigned effects = cell->effects;
        if (!plan->target || index == j) effects |= cell->test_effects;
        plan->effects |= effects;
        plan->required |= effects & ~(EFFECT_BIT(ALLOC) | EFFECT_BIT(PANIC));
        if (!plan->target) continue;
        for (unsigned k = 0; k < j; ++k)
            if (notebook_depends(plan, j, k)) plan->selected[k] = 1;
    }
}

void notebook_dependencies(CellPlan *plan, Program *program) {
    plan->source = &program->root->source;
    plan->count = plan->source->book->count;
    plan->words = (plan->count + 63) / 64;
    plan->edges = allocate((size_t)plan->count * plan->words * sizeof(uint64_t));
    plan->states = allocate(plan->count * sizeof(CellState));
    plan->selected = allocate(plan->count);
    Function *main = program->main ? program->main->function : NULL;
    if (main && main->implicit) {
        for (Node *n = main->body->a; n; n = n->next) {
            unsigned index = owner(plan, n->token);
            if (index == plan->count) fatal("lost statement origin in notebook");
            plan->states[index].executes = true;
        }
    }
    for (Instance *i = program->instances; i; i = i->next) {
        Function *f = i->function;
        if (f->module != program->root) continue;
        if (f == main && f->implicit) {
            statements(plan, i);
            continue;
        }
        if (f != main && !f->test) continue;
        unsigned index = owner(plan, f->name);
        if (index == plan->count) fatal("lost entry origin in notebook");
        CellState *cell = plan->states + index;
        if (f->test) {
            cell->tests = true;
            cell->test_effects |= i->effects;
        } else {
            cell->executes = true;
            cell->effects |= i->effects;
        }
    }
    conflicts(plan);
    selection(plan);
}
