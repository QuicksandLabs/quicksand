#include "outcomes.h"
#include "arguments.h"
#include <string.h>

enum { MAX_CASES = 64 };

void add_outcome_alternative(OutcomeRow *row, OutcomeAlternative item) {
    uint16_t tag;
    if (outcome_row_tag(*row, item, &tag)) return;
    if (outcome_row_family_count(*row, item.family) >= OUTCOME_LIMIT)
        fatal("typed outcome row exceeds its tag range");
    OutcomeAlternative *items = allocate((row->count + 1) * sizeof(*items));
    if (row->count) memcpy(items, row->items, row->count * sizeof(*items));
    items[row->count] = item;
    *row = (OutcomeRow){items, row->count + 1};
}

static unsigned operation_reasons(Program *p, Instruction *op, bool *open);

static Type matching_pattern(const OutcomeHandler *handler, OutcomeAlternative item) {
    for (size_t j = 0; j < handler->patterns.count; ++j) {
        OutcomeAlternative pattern = handler->patterns.items[j];
        if (pattern.family == item.family && outcome_matches(pattern.payload, item.payload)) return pattern.payload;
    }
    return UNKNOWN;
}

void add_outcome_pattern(OutcomeHandler *handler, Token *site, OutcomeAlternative pattern) {
    Type prior = matching_pattern(handler, pattern);
    if (prior) error(site, "unreachable outcome pattern, '%s' already matches '%s'",
                     type_string(prior), type_string(pattern.payload));
    add_outcome_alternative(&handler->patterns, pattern);
}

static bool handles_outcome(const OutcomeHandler *handler, OutcomeAlternative item) {
    unsigned mask = family_mask(item.family);
    return (handler->families & mask) == mask || matching_pattern(handler, item);
}

Token *constructed_name(const Node *failure) {
    const Node *argument = failure->b, *made = argument ? argument->a : NULL;
    if (!made || argument->next || argument->name || argument->mode || made->kind != CALL || made->b ||
        made->a->kind != IDENT || made->a->type || is(made->a->token, "str")) return NULL;
    return made->a->token;
}

Type constructed_failure(Module *module, Token *name, unsigned family) {
    int variant;
    return resolve(module, name) || find_variant(module, name, &variant) ? UNKNOWN : built_in_failure(module, name, family);
}

void check_outcome_payload(Token *site, Type payload) {
    if (payload >= 256 && plain_outcome_payload(payload)) return;
    const OutcomeFields *fields = record(payload) ? record(payload)->outcome_fields : NULL;
    if (fields && fields->beyond)
        error(site, "text or a list in failure '%s' lies past its first %d bytes, move it to the front", type_string(payload),
              OUTCOME_CELL * OUTCOME_OWNED_CELLS);
    unsupported(site, "native outcome payload outside plain records");
}

bool note_typed_outcome(Check *s, Token *site, OutcomeAlternative item) {
    check_outcome_payload(site, item.payload);
    add_outcome_alternative(&s->instance->outcome_active, item);
    for (OutcomeHandler *handler = s->outcomes; handler; handler = handler->outer) {
        add_outcome_alternative(&handler->reaching, item);
        if (handles_outcome(handler, item)) return true;
    }
    uint16_t tag;
    Function *f = s->instance->function;
    if (outcome_row_family_count(f->outcome_row, item.family) &&
        !outcome_row_tag(f->outcome_row, item, &tag))
        error(site, "undeclared %s type %s", item.family == PANIC ? "panic" : "error", type_string(item.payload));
    add_outcome_alternative(&s->instance->outcome_result, item);
    s->instance->typed_return_mask |= typed_outcome_marker(item.family);
    return false;
}

static unsigned possible_reasons(Program *p, Instance *i, bool *open) {
    if (i->reasons_epoch == p->reasons_epoch + 1) return i->possible_reasons;
    if (i->active || i->reasons_visiting) {
        *open = true;
        return i->possible_reasons | (1u << P_STACK);
    }
    i->reasons_visiting = true;
    bool partial;
    unsigned before;
    do {
        partial = false;
        before = i->possible_reasons;
        for (Resource *r = i->resources; r; r = r->next)
            if (r->cleanup) i->possible_reasons |= possible_reasons(p, r->cleanup, &partial) & PANIC_MASK;
        for (Instruction *op = i->first; op; op = op->next)
            i->possible_reasons |= operation_reasons(p, op, &partial) & ~op->handled;
    } while (partial && before != i->possible_reasons);
    i->reasons_visiting = false;
    if (!partial) i->reasons_epoch = p->reasons_epoch + 1;
    *open |= partial;
    return i->possible_reasons;
}

static unsigned operation_reasons(Program *p, Instruction *op, bool *open) {
    const Arrivals *tasks = task_arrivals(op);
    unsigned reasons = op->reasons;
    if (op->callee || target_group(op) || tasks || (op->op == FAIL && typed_outcome_payload(op)))
        reasons &= ~OUTCOME_MARKERS;
    if (op->op == THREAD_START || op->op == TASK_SPAWN) return reasons;
    if (tasks) return reasons | tasks->reasons;
    unsigned joined = joins_workers(op) ? PANIC_MASK : 0;
    for (size_t j = 0; j < target_count(op); ++j)
        reasons |= possible_reasons(p, target_at(op, j), open) & ~joined;
    return reasons;
}

unsigned worker_reasons(Program *p, Instance *worker) {
    bool open = false;
    return possible_reasons(p, worker, &open);
}

void merge_outcomes(OutcomeRow *row, OutcomeRow added) {
    for (size_t j = 0; j < added.count; ++j) add_outcome_alternative(row, added.items[j]);
}

static OutcomeRow dispatch_outcomes(const Dispatch *d) {
    OutcomeRow row = {0};
    merge_outcomes(&row, d->contract->outcome_row);
    for (size_t j = 0; j < d->count; ++j) merge_outcomes(&row, outcome_result_row(d->targets[j]));
    return typed_outcome_row(row) ? row : (OutcomeRow){0};
}

OutcomeRow call_outcomes(Instruction *op) {
    if (op->dispatch) return dispatch_outcomes(op->dispatch);
    if (op->op == INVOKE)
        return typed_outcome_return(op->callee) ? outcome_result_row(op->callee) : (OutcomeRow){0};
    if (task_arrivals(op)) return task_arrivals(op)->row;
    OutcomeRow row = {0};
    for (size_t j = 0; outcome_edge(op) && j < target_count(op); ++j) {
        OutcomeRow worker = outcome_result_row(target_at(op, j));
        for (size_t k = 0; k < worker.count; ++k)
            if (delivers_outcome(op, worker.items[k])) add_outcome_alternative(&row, worker.items[k]);
    }
    return row;
}

unsigned call_text_failures(Instruction *op) {
    if (task_arrivals(op)) return task_arrivals(op)->reasons & OUTCOME_MARKERS;
    unsigned mask = 0;
    for (size_t j = 0; j < target_count(op); ++j) mask |= target_at(op, j)->legacy_custom_mask;
    return joins_workers(op) ? mask & ~PANIC_MASK : mask;
}

bool failures_exceed(const Function *contract, unsigned reasons, OutcomeRow row) {
    OutcomeRow limit = contract->outcome_row;
    for (unsigned family = ERROR; family <= PANIC; family *= 2)
        if (outcome_row_family_count(limit, family) && (reasons & family_mask(family) & ~contract->reason_mask))
            return true;
    for (size_t j = 0; j < row.count; ++j) {
        uint16_t tag;
        OutcomeAlternative item = row.items[j];
        if (item.payload && outcome_row_family_count(limit, item.family) && !outcome_row_tag(limit, item, &tag))
            return true;
    }
    return false;
}

static Dispatch *next_table(Program *p, Dispatch *d, bool *cpu) {
    if (d && d->next) return d->next;
    if (*cpu) return NULL;
    *cpu = true;
    return p->cpu_dispatches;
}

static void share_program_row(Program *p) {
    OutcomeRow *row = allocate(sizeof(*row));
    for (Instance *i = p->instances; i; i = i->next) {
        merge_outcomes(row, i->outcome_active);
        merge_outcomes(row, outcome_result_row(i));
    }
    if (!typed_outcome_row(*row)) return;
    for (Instance *i = p->instances; i; i = i->next) i->shared_outcomes = row;
}

typedef struct {
    Instance **members;
    size_t count;
    Dispatch *dispatch;
    OutcomeRow *row;
} RowGroup;

static void add_row_group(Buffer *groups, Instance **members, size_t count, Dispatch *dispatch) {
    RowGroup group = {.members = members, .count = count, .dispatch = dispatch};
    append(groups, &group, sizeof(group));
}

static void add_tail_groups(Program *p, Buffer *groups) {
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->tail_slots || !typed_outcome_return(i)) continue;
        ThreadGroup chain = {0};
        add_worker(&chain, i);
        for (Instruction *op = i->first; op; op = op->next)
            if (op->tail == TAIL_CALL && typed_outcome_return(op->callee)) add_worker(&chain, op->callee);
        add_row_group(groups, chain.entries, chain.count, NULL);
    }
}

/* One scope can join any of them, and the runtime moves a failure between
 * workers without knowing its row. */
static void add_worker_group(Program *p, Buffer *groups) {
    ThreadGroup workers = {0};
    Instance *typed = p->instances;
    while (typed && !typed_outcome_return(typed)) typed = typed->next;
    for (Instance *i = typed ? p->instances : NULL; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next)
            if ((op->op == THREAD_START && typed_outcome_return(op->callee)) ||
                (op->op == TASK_SPAWN && typed_task(op->callee))) add_worker(&workers, op->callee);
    if (workers.count) add_row_group(groups, workers.entries, workers.count, NULL);
}

/* Functions that return through one another's callers, or whose caller is
 * chosen at run time, must give each alternative the same row-local tag. */
void share_outcomes(Program *p) {
    if (p->arch != ARCH_AMD64) {
        share_program_row(p);
        return;
    }
    Buffer list = {0};
    bool cpu = !p->dispatches;
    for (Dispatch *d = p->dispatches ? p->dispatches : p->cpu_dispatches; d; d = next_table(p, d, &cpu))
        add_row_group(&list, d->targets, d->count, d);
    add_tail_groups(p, &list);
    add_worker_group(p, &list);
    if (!list.size) return;
    RowGroup *groups = (RowGroup *)(void *)list.data;
    size_t count = list.size / sizeof(*groups);
    OutcomeRow *rows = allocate(count * sizeof(OutcomeRow));
    for (size_t j = 0; j < count; ++j) groups[j].row = rows + j;
    bool changed;
    do {
        changed = false;
        for (RowGroup *g = groups; g < groups + count; ++g)
            for (size_t j = 0; j < g->count; ++j) {
                Instance *member = g->members[j];
                if (member->shared_outcomes == g->row) continue;
                if (member->shared_outcomes && member->shared_outcomes < g->row) g->row = member->shared_outcomes;
                else member->shared_outcomes = g->row;
                changed = true;
            }
    } while (changed);
    for (RowGroup *g = groups; g < groups + count; ++g) {
        if (g->dispatch) merge_outcomes(g->row, dispatch_outcomes(g->dispatch));
        else for (size_t j = 0; j < g->count; ++j) merge_outcomes(g->row, outcome_result_row(g->members[j]));
    }
    for (RowGroup *g = groups; g < groups + count; ++g) {
        bool typed = typed_outcome_row(*g->row);
        if (g->dispatch) g->dispatch->outcomes = typed ? g->row : NULL;
        for (size_t j = 0; !typed && j < g->count; ++j) g->members[j]->shared_outcomes = NULL;
    }
}

uint8_t seen_reasons(unsigned text_failures) {
    return (uint8_t)((text_failures & (1u << E_CUSTOM) ? SEEN_ERROR_TEXT : 0) |
                     (text_failures & (1u << P_CUSTOM) ? SEEN_PANIC_TEXT : 0));
}

static uint8_t seen_families(unsigned reasons) {
    return (uint8_t)((reasons & ERROR_MASK ? SEEN_ERRORS : 0) | (reasons & PANIC_MASK ? SEEN_PANICS : 0));
}

bool outcomes_changed(Program *p, const Instance *i, Instruction *op) {
    const Instance *held = held_worker(op);
    if (held) return op->seen_outcomes != typed_outcome_return(held);
    if (op->op == SCHED_OPEN) return unwinds_tasks(op->group) && !op->group->landing;
    if (!outcome_edge(op)) return false;
    const Arrivals *tasks = task_arrivals(op);
    if (op->op == UNWIND_DUTIES && (tasks->reasons & ~op->reasons)) return true;
    if (op->seen_reasons & SEEN_OPEN) {
        bool open = false;
        if (seen_families(operation_reasons(p, op, &open)) & ~op->seen_reasons) return true;
    }
    size_t count = call_outcomes(op).count;
    if (!count && !tasks && !typed_outcome_body(i)) return false;
    return op->seen_outcomes != count ||
           (op->seen_reasons & (SEEN_ERROR_TEXT | SEEN_PANIC_TEXT)) != seen_reasons(call_text_failures(op));
}

void open_handler(Check *s, OutcomeHandler *handler, Label *dispatch, unsigned catches) {
    dispatch->outer = s->handler;
    dispatch->catches = catches;
    if (handler) {
        handler->outer = s->outcomes;
        handler->families = catches;
        s->outcomes = handler;
    }
    s->handler = dispatch;
    s->handled |= catches;
}

static unsigned arriving(const Label *from, const Label *dispatch, unsigned reasons) {
    const Label *at = from;
    while (at && at != dispatch) {
        reasons &= ~at->catches;
        at = at->outer;
    }
    return at ? reasons : 0;
}

static unsigned general_reasons(Program *p, Instruction *first, const Label *dispatch) {
    unsigned result = 0;
    for (Instruction *op = first; op; op = op->next) {
        if (!arriving(op->target, dispatch, ~0u)) continue;
        bool open = p->has_tasks; // What tasks report is only known once every body is lowered.
        unsigned reasons = operation_reasons(p, op, &open);
        if (open) op->seen_reasons |= SEEN_OPEN | seen_families(reasons);
        result |= arriving(op->target, dispatch, reasons);
    }
    return result;
}

static void release_reasons(Check *s, Instruction *first, StackUse *packs, const Label *dispatch, unsigned released) {
    for (Instruction *op = first; op; op = op->next) {
        unsigned arrived = arriving(op->target, dispatch, released);
        if (!arrived) continue;
        op->handled &= ~arrived;
        s->instance->reason_mask |= op->reasons & ~op->handled;
    }
    for (StackUse *use = s->instance->stack_args; use != packs; use = use->next)
        use->handled &= ~arriving(use->target, dispatch, released);
}

void check_catch_all(Node *n, const OutcomeHandler *handler, Instruction *first,
                     const Label *dispatch, unsigned covered) {
    for (size_t j = 0; j < handler->reaching.count; ++j) {
        OutcomeAlternative item = handler->reaching.items[j];
        if (item.family == PANIC && !handles_outcome(handler, item))
            error(n->token, "catch-all requires a separate panic arm for '%s'", type_string(item.payload));
    }
    for (Instruction *op = first; op; op = op->next) {
        if (op->target != dispatch) continue;
        op->required = (PANIC_MASK | ABSENT_MASK) & ~covered;
        bool typed = op->op == FAIL && typed_outcome_payload(op);
        if (outcome_edge(op))
            typed = call_outcomes(op).count && !(call_text_failures(op) & (1u << P_CUSTOM));
        if (typed) op->required &= ~(1u << P_CUSTOM);
    }
}

OutcomeCases outcome_cases(Check *s, Node *n, const OutcomeHandler *handler, Instruction *first,
                           StackUse *packs, const Label *dispatch, Label **entries) {
    size_t arms = 0;
    unsigned named = 0;
    bool closed = false;
    for (Node *arm = n->b; arm; arm = arm->next, ++arms) {
        if (arm->type && arm->type < 256) named |= 1u << arm->type;
        closed |= arm->mode == OTHERWISE;
    }
    OutcomeCases cases = {allocate((arms + handler->reaching.count) * sizeof(OutcomeCase)), 0};
    size_t index = 0;
    for (Node *arm = n->b; arm; arm = arm->next) {
        OutcomeCase general = {arm, entries[index++], arm->type >= 256 ? arm->type : UNKNOWN, false};
        size_t typed = 0;
        bool family = !arm->type && (arm->mode == ERROR || arm->mode == PANIC);
        for (size_t j = 0; family && j < handler->reaching.count; ++j) {
            OutcomeAlternative item = handler->reaching.items[j];
            if (item.family != (unsigned)arm->mode || matching_pattern(handler, item)) continue;
            if (arm->unread || is(arm->name, "_")) {
                general.discard = true;
                break;
            }
            if (++typed > MAX_CASES)
                error(arm->name, "more than %d failure types reach '%s', name the types", MAX_CASES, arm->name->text);
            cases.items[cases.count++] = (OutcomeCase){arm, label(), item.payload, false};
        }
        unsigned builtin = family_mask(arm->mode) & ~named;
        if (typed && !(general_reasons(s->program, first, dispatch) & builtin)) {
            builtin &= ~typed_outcome_marker((unsigned)arm->mode);
            if (!closed || arm->mode == PANIC) release_reasons(s, first, packs, dispatch, builtin);
            continue;
        }
        cases.items[cases.count++] = general;
    }
    return cases;
}

static void typed_test(Check *s, Token *site, OutcomeAlternative item, Label *entry) {
    emit(s, site, IF_REASON, 0, item.family == PANIC ? P_CUSTOM : E_CUSTOM, 0,
         ((uint64_t)item.payload << 32) | item.family)->target = entry;
}

void test_typed_case(Check *s, const OutcomeHandler *handler, const OutcomeCase *item) {
    Node *arm = item->arm;
    bool found = false;
    for (size_t j = 0; arm->type && j < handler->reaching.count; ++j) {
        OutcomeAlternative reached = handler->reaching.items[j];
        if (reached.family != (unsigned)arm->mode || matching_pattern(handler, reached) != arm->type) continue;
        typed_test(s, arm->token, reached, item->entry);
        found = true;
    }
    if (found) return;
    OutcomeAlternative exact = {.payload = item->payload, .family = (unsigned)arm->mode};
    add_outcome_alternative(&s->instance->outcome_active, exact);
    typed_test(s, arm->token, exact, item->entry);
}
