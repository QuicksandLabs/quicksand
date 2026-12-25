#include "compiler.h"
#include "context.h"
#include "effects.h"

typedef struct {
    Instance **items;
    bool *pending;
    unsigned head, tail, capacity;
} Worklist;

static void enqueue(Worklist *work, Instance *i) {
    if (work->pending[i->ordinal]) return;
    work->pending[i->ordinal] = true;
    work->items[work->tail] = i;
    if (++work->tail == work->capacity) work->tail = 0;
}

static Instance *pop(Worklist *work) {
    Instance *i = work->items[work->head];
    work->pending[i->ordinal] = false;
    if (++work->head == work->capacity) work->head = 0;
    return i;
}

static void add_caller(Instance *child, Instance *parent, Instruction *op, Resource *resource) {
    child->callers[child->caller_count++] = (Caller){parent, op, resource};
}

static void follow(Worklist *work, Instance *caller, Instance *target, bool active) {
    bool live = caller->reachable && active;
    if ((!live || target->reachable) && (!caller->retained || target->retained) &&
        (!caller->used || target->used)) return;
    target->reachable |= live;
    target->retained |= caller->retained;
    target->used |= caller->used;
    if (!target->no_calls || target->resources) enqueue(work, target);
}

static void reachability(Program *p, Worklist *work) {
    for (Instance *i = p->instances; i; i = i->next)
        if ((!i->no_calls || i->resources) && (i->reachable || i->retained || i->used)) enqueue(work, i);
    while (work->head != work->tail) {
        Instance *caller = pop(work);
        for (Resource *r = caller->resources; r; r = r->next) {
            if (r->cleanup) follow(work, caller, r->cleanup, true);
            else if (r->dead_cleanup) follow(work, caller, r->dead_cleanup, false);
        }
        for (Instruction *op = caller->first; op; op = op->next) {
            if (joins_workers(op) || op->op == SCHED_CLOSE || op->op == TASK_AWAIT) continue;
            for (size_t j = 0; j < target_count(op); ++j) follow(work, caller, target_at(op, j), !op->inactive);
        }
    }
}

static void propagate(Worklist *work, Instance *callee, Caller via) {
    Instance *i = via.instance;
    bool unwinds = via.op && via.op->op == SCHED_OPEN;
    unsigned reasons = unwinds ? callee->reason_mask & PANIC_MASK : call_reasons(via.op, callee);
    if (via.op) reasons &= ~via.op->handled;
    else if (!i->reason_mask) reasons = 0;
    unsigned effects = unwinds || joins_workers(via.op) ? 0 : callee->effects & ~(1u << EFFECT_PANIC);
    if (!(reasons & ~i->reason_mask) && !(effects & ~i->effects)) return;
    if (!i->reason_mask && reasons) {
        for (Resource *r = i->resources; r; r = r->next)
            if (r->cleanup) reasons |= r->cleanup->reason_mask;
    }
    i->reason_mask |= reasons;
    if (reasons & PANIC_MASK) effects |= 1u << EFFECT_PANIC;
    i->effects |= effects;
    enqueue(work, i);
}

static void requirements(Program *p, Worklist *work) {
    for (Instance *i = p->instances; i; i = i->next)
        if (i->context && i->uses) enqueue(work, i);
    while (work->head != work->tail) {
        Instance *i = pop(work);
        if (!update_requirements(i)) continue;
        for (unsigned j = 0; j < i->caller_count; ++j) {
            Instance *caller = i->callers[j].instance;
            if (caller->context && caller->uses) enqueue(work, caller);
        }
    }
}

typedef struct CleanupPanicEdge {
    Caller caller;
    struct CleanupPanicEdge *next;
} CleanupPanicEdge;

/* Scope drains that are reachable only by unwinding still report a worker
 * panic. Keep these edges in the outcome graph, not the argument, stack,
 * or native calling convention graphs. */
static CleanupPanicEdge **unwinding_schedulers(Program *p) {
    CleanupPanicEdge **edges = NULL;
    size_t budget = 50000000;
    if (!p->has_tasks) return NULL;
    for (Instance *i = p->instances; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->op != SCHED_OPEN || op->inactive || op->group->closes_normally || !op->group->count) continue;
            if (!edges) edges = allocate(((size_t)p->instance_count + 1) * sizeof(*edges));
            if (op->group->count > budget) error(op->token, "scheduler cleanup analysis limit reached");
            budget -= op->group->count;
            for (unsigned j = 0; j < op->group->count; ++j) {
                unsigned ordinal = op->group->entries[j]->ordinal;
                CleanupPanicEdge *edge = allocate(sizeof(*edge));
                *edge = (CleanupPanicEdge){.caller = {i, op, NULL}, .next = edges[ordinal]};
                edges[ordinal] = edge;
            }
        }
    return edges;
}

void solve_graph(Program *p) {
    Worklist work = {.capacity = (unsigned)p->instance_count + 1};
    work.items = allocate(work.capacity * sizeof(*work.items));
    work.pending = allocate(work.capacity * sizeof(*work.pending));
    if (p->contexts) requirements(p, &work);
    reachability(p, &work);
    bool shared_export = false, uses_heap = false;
    p->native_thread_words = true;
    p->typed_thread_results = false;
    for (Instance *i = p->instances; i; i = i->next) {
        if (i->exported && !i->function->single_thread) shared_export = true;
        unsigned direct = 0;
        for (Instruction *op = i->first; op; op = op->next) {
            direct |= direct_effect(op);
            if (op->op == THREAD_START || op->op == PAR_FOR) check_worker_context(op->callee, op->token);
            if (!op->inactive && i->reachable) {
                if (op->op == THREAD_START) {
                    if (!op->callee->thread_word_packet) p->native_thread_words = false;
                    else if (!sim_threads(i)) p->typed_thread_results |= native_thread_owned_result(op->callee);
                }
                if (op->op == THREAD_START || op->op == PAR_FOR || (op->op == SCHED_OPEN && op->imm))
                    p->spawns = true;
                if (op->op == INPUT || op->op == INPUT_INT) p->reads_input = true;
                if (op->op == ENTER_SCOPE && placed_scope((unsigned)op->imm)) p->placement = true;
                if (op->op != FAIL && op->op != INVOKE && (op->reasons & (1u << E_MEMORY))) uses_heap = true;
            }
        }
        // Native expansion can select an owning scalar window at its
        // formation. Account for that actual allocation in the effect
        // graph, even if no original source instruction owned the view.
        if (i->lowered && i->lowered->body.has_scalar_slices)
            for (Instruction *op=i->lowered->body.first;op;op=op->next)
                if (op->slice_plan==SLICE_COPY) {
                    direct|=direct_effect(op);
                    if (!op->inactive && i->reachable && (op->reasons & (1u<<E_MEMORY))) uses_heap=true;
                }
        if (i->reachable && i->allocator_mode) {
            if (p->allocator_mode && !is(p->allocator_mode, i->allocator_mode->text))
                error(i->allocator_mode, "conflicting lwmalloc threading settings");
            p->allocator_mode = i->allocator_mode;
        }
        i->direct_effects = direct;
        i->effects = direct | (i->reason_mask & PANIC_MASK ? 1u << EFFECT_PANIC : 0);
        if (i->reason_mask || i->effects) enqueue(&work, i);
    }
    p->numa = p->placement || (p->numa_target && uses_heap);
    p->threaded = shared_export || p->spawns;
    if (p->allocator_mode) {
        if (is(p->allocator_mode, "false") && p->threaded)
            error(p->allocator_mode, "lwmalloc(threaded=false) conflicts with %s",
                  p->spawns ? "reachable thread.spawn" : "multithreaded C exports");
        p->threaded = is(p->allocator_mode, "true");
    }
    if (p->spawns) {
        for (Instance *i = p->instances; i; i = i->next)
            i->thread_entry = i->reachable && (i->function->test || (p->main && i->function == p->main->function));
    }
    CleanupPanicEdge **unwinds = unwinding_schedulers(p);
    while (work.head != work.tail) {
        Instance *i = pop(&work);
        for (unsigned j = 0; j < i->caller_count; ++j) propagate(&work, i, i->callers[j]);
        for (CleanupPanicEdge *edge = unwinds ? unwinds[i->ordinal] : NULL; edge; edge = edge->next)
            propagate(&work, i, edge->caller);
    }
}

static void list_results(Program *p) {
    Worklist queue = {.capacity = (unsigned)p->instance_count + 1};
    for (Instance *i = p->instances; i; i = i->next) {
        if (!(i->result & LIST) || !i->caller_count) continue;
        if (!queue.items) {
            queue.items = allocate(queue.capacity * sizeof(*queue.items));
            queue.pending = allocate(queue.capacity * sizeof(*queue.pending));
        }
        enqueue(&queue, i);
    }
    size_t budget = 16000000;
    while (queue.head != queue.tail) {
        Instance *i = pop(&queue);
        if ((size_t)i->slots > budget) break;
        budget -= (size_t)i->slots;
        bool packed = i->packed_result;
        inherit_layout(i);
        if (packed || !i->packed_result) continue;
        for (unsigned j = 0; j < i->caller_count; ++j) {
            Caller caller = i->callers[j];
            if (caller.op && !caller.op->dispatch) enqueue(&queue, caller.instance);
        }
    }
}

static void text_requirements(Program *p) {
    Worklist work = {.capacity = (unsigned)p->instance_count + 1};
    work.items = allocate(work.capacity * sizeof(*work.items));
    work.pending = allocate(work.capacity * sizeof(*work.pending));
    for (Instance *i = p->instances; i; i = i->next)
        if (i->text_access) enqueue(&work, i);
    while (work.head != work.tail) {
        Instance *callee = pop(&work);
        Function *f = callee->function;
        for (unsigned j = 0; j < callee->caller_count; ++j) {
            Caller via = callee->callers[j];
            if (!via.op || joins_workers(via.op) || via.op->op == TASK_AWAIT || via.op->op == SCHED_CLOSE) continue;
            for (int k = 0; k < f->count; ++k) {
                uint8_t need = callee->text_access[k];
                if (!need) continue;
                uint8_t access = via.op->actual_access ? via.op->actual_access[k] : TEXT_READ;
                if (access < need)
                    error(via.op->token, "parameter '%s' of '%s' requires a %s string",
                          f->params[k].name->text, f->name->text, need == TEXT_GROW ? "growable" : "mutable");
                if (access < TEXT_FORWARD) continue;
                uint8_t *inherited = via.instance->text_access + (access - TEXT_FORWARD);
                if (*inherited < need) {
                    *inherited = need;
                    enqueue(&work, via.instance);
                }
            }
        }
    }
}

void index_callers(Program *p) {
    size_t total = 0;
    for (int n = 0; n < p->instance_count; ++n) {
        Instance *i = p->ordered[n];
        i->ordinal = (unsigned)n;
        if (i->no_calls) continue;
        for (Resource *r = i->resources; r; r = r->next) {
            if (!r->cleanup) continue;
            ++r->cleanup->caller_count;
            ++total;
        }
        for (Instruction *op = i->first; op; op = op->next) {
            total += target_count(op);
            if (total > (512u << 20) / sizeof(Caller)) error(op->token, "call graph is too large");
            for (size_t j = 0; j < target_count(op); ++j) ++target_at(op, j)->caller_count;
        }
    }
    if (!total) return;
    Caller *next = allocate(total * sizeof(Caller));
    for (Instance *i = p->instances; i; i = i->next) {
        i->callers = next;
        next += i->caller_count;
        i->caller_count = 0;
    }
    for (Instance *i = p->instances; i; i = i->next) {
        if (i->no_calls) continue;
        for (Resource *r = i->resources; r; r = r->next)
            if (r->cleanup) add_caller(r->cleanup, i, NULL, r);
        for (Instruction *op = i->first; op; op = op->next)
            for (size_t j = 0; j < target_count(op); ++j) add_caller(target_at(op, j), i, op, NULL);
    }
    list_results(p);
    text_requirements(p);
}
