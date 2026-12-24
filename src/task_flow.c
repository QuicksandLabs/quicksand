#include "context.h"
#include "outcomes.h"

typedef struct TaskFlow TaskFlow;
typedef struct TaskSite TaskSite;

struct TaskSite {
    Instruction *call;
    ThreadGroup *owner;
    TaskFlow *caller;
    TaskSite *next;
};

struct TaskFlow {
    ThreadGroup inherited;
    TaskSite *calls, *users;
    TaskFlow *next;
    unsigned sent;
    bool queued, scanned;
};

enum { TASK_ANALYSIS_LIMIT = 50000000 };

static TaskFlow *flow(Instance *i) {
    if (!i->tasks) i->tasks = allocate(sizeof(TaskFlow));
    return i->tasks;
}

ThreadGroup *inherited_tasks(Instance *i) {
    return &flow(i)->inherited;
}

bool has_pending_tasks(Instance *i) {
    return i->tasks && i->tasks->inherited.count;
}

void task_call_site(Instance *i, ThreadGroup *owner, Instruction *op) {
    if (!owner) return;
    TaskFlow *t = flow(i);
    TaskSite *site = allocate(sizeof(TaskSite));
    *site = (TaskSite){op, owner, t, t->calls};
    t->calls = site;
}

static void schedule(TaskFlow **work, TaskFlow *t) {
    if (t->queued || t->sent == t->inherited.count) return;
    t->next = *work;
    *work = t;
    t->queued = true;
}

static void route(TaskFlow *t) {
    for (TaskSite *site = t->calls; site; site = site->next) {
        Instruction *op = site->call;
        if (op->inactive || op->op != INVOKE) continue;
        for (size_t j = 0; j < target_count(op); ++j) {
            TaskFlow *callee = target_at(op, j)->tasks;
            if (!callee) continue;
            TaskSite *use = allocate(sizeof(TaskSite));
            *use = *site;
            use->next = callee->users;
            callee->users = use;
        }
    }
}

static void spend(size_t *budget, size_t cost, Token *site) {
    if (cost > *budget) error(site, "task analysis limit reached, split the scheduler");
    *budget -= cost;
}

static void merge(ThreadGroup *group, TaskFlow *t, unsigned first, Token *site, size_t *budget) {
    if (!t || group == &t->inherited) return;
    for (unsigned j = first; j < t->inherited.count; ++j) {
        spend(budget, 1 + (size_t)group->count, site);
        add_worker(group, t->inherited.entries[j]);
    }
}

static void distribute(TaskFlow *work, size_t *budget) {
    while (work) {
        TaskFlow *t = work;
        work = t->next;
        t->queued = false;
        for (TaskSite *use = t->users; use; use = use->next) {
            merge(use->owner, t, t->sent, use->call->token, budget);
            if (use->owner == &use->caller->inherited) schedule(&work, use->caller);
        }
        t->sent = t->inherited.count;
    }
}

static void complete(Instruction *op, size_t *budget) {
    if (op->op == TASK_AWAIT && has_pending_tasks(op->callee)) {
        op->group = allocate(sizeof(ThreadGroup));
        add_worker(op->group, op->callee);
    } else if (op->op != SCHED_CLOSE) return;
    ThreadGroup *group = op->group;
    if (group->active) return;
    group->active = true;
    for (unsigned j = 0; j < group->count; ++j)
        merge(group, group->entries[j]->tasks, 0, op->token, budget);
}

static bool receive(Arrivals *to, const Arrivals *from, unsigned families) {
    unsigned reasons = to->reasons | (from->reasons & families);
    size_t count = to->row.count;
    for (size_t j = 0; j < from->row.count; ++j) {
        OutcomeAlternative item = from->row.items[j];
        if (item.payload && (family_mask(item.family) & families)) add_outcome_alternative(&to->row, item);
    }
    bool grew = reasons != to->reasons || count != to->row.count;
    to->reasons = reasons;
    return grew;
}

/* A failure caught inside the scope leaves the callee's tasks to the scope's
 * normal end. Otherwise they are awaited while that failure is pending. */
static bool caught(const TaskSite *site) {
    for (Label *at = site->call->target; at && at != site->owner->outside; at = at->outer)
        if (!at->landing) return true;
    return false;
}

static bool receive_tasks(Arrivals *to, const ThreadGroup *group, unsigned families) {
    bool grew = false;
    for (unsigned j = 0; group && j < group->count; ++j)
        grew |= receive(to, &group->entries[j]->task_results->awaited, families);
    return grew;
}

/* What the tasks left to owner report at its normal end, and what they can
 * still report while a failure ends it. */
static bool left_behind(Instance *i, const ThreadGroup *owner, Arrivals *normal, Arrivals *failing,
                        unsigned families, size_t *budget) {
    bool grew = receive_tasks(normal, owner, ~0u);
    for (TaskSite *site = i->tasks ? i->tasks->calls : NULL; site; site = site->next) {
        Instruction *op = site->call;
        if (site->owner != owner || op->inactive || op->op != INVOKE) continue;
        spend(budget, 1 + target_count(op), op->token);
        for (size_t j = 0; j < target_count(op); ++j) {
            const TaskResults *callee = target_at(op, j)->task_results;
            if (!callee) continue;
            grew |= receive(normal, caught(site) ? &callee->pending : &callee->deferred, ~0u);
            grew |= receive(failing, &callee->pending, families);
        }
    }
    grew |= receive_tasks(failing, owner->orphans, families);
    return receive(failing, normal, families) || grew;
}

static bool update_tasks(Program *p, Instance *i, size_t *budget) {
    bool grew = false;
    for (Instruction *op = i->schedulers ? i->first : NULL; op; op = op->next)
        if (op->op == SCHED_OPEN)
            grew |= left_behind(i, op->group, &op->group->tasks->closing, &op->group->tasks->unwinding,
                                PANIC_MASK, budget);
    TaskResults *task = i->task_results;
    if (!task) return grew;
    if (i->tasks) grew |= left_behind(i, &i->tasks->inherited, &task->deferred, &task->pending, ~0u, budget);
    Arrivals own = {outcome_result_row(i), worker_reasons(p, i)};
    grew |= receive(&task->awaited, &own, ~0u);
    grew |= receive(&task->awaited, &task->deferred, ~0u);
    return receive(&task->awaited, &task->pending, PANIC_MASK) || grew;
}

static void prepare_tasks(Instance *i) {
    for (Instruction *op = i->first; op; op = op->next)
        if (op->op == TASK_SPAWN && !op->callee->task_results) op->callee->task_results = allocate(sizeof(TaskResults));
    if (i->tasks && !i->task_results) i->task_results = allocate(sizeof(TaskResults));
    bool held = false;
    for (Resource *r = i->resources; r; r = r->next) held |= r->record->task != NULL;
    if (!held || flow(i)->scanned) return;
    collect_orphans(i);
    i->tasks->scanned = true;
}

/* Nothing closes a scope that only ends by failure, so connect_tasks cannot
 * attach there what its tasks panic with. */
static bool only_unwinds(Instance *i) {
    for (Instruction *open = i->schedulers ? i->first : NULL; open; open = open->next) {
        if (open->op != SCHED_OPEN) continue;
        Instruction *close = open->next;
        while (close && (close->op != SCHED_CLOSE || close->group != open->group)) close = close->next;
        if (!close) return true;
    }
    return false;
}

/* A program without typed failures needs only the reasons connect_tasks adds.
 * Otherwise an await or a scheduler's scope must know the exact types before
 * its handlers are final, so bodies are lowered again until this settles. */
bool update_task_results(Program *program) {
    Instance *exact = program->instances;
    while (exact && !typed_outcome_body(exact) && !only_unwinds(exact)) exact = exact->next;
    if (!exact) return false;
    for (Instance *i = program->instances; i; i = i->next) prepare_tasks(i);
    size_t budget = TASK_ANALYSIS_LIMIT;
    bool changed = false, grew;
    do {
        grew = false;
        for (Instance *i = program->instances; i; i = i->next) grew |= update_tasks(program, i, &budget);
        if (grew) ++program->reasons_epoch;
        changed |= grew;
    } while (grew);
    return changed;
}

static void adopt_orphans(Instance *i) {
    collect_orphans(i);
    for (Resource *r = i->resources; r; r = r->next) {
        ThreadGroup *owner = r->record->task ? task_group(r->record->type) : NULL;
        for (unsigned j = 0; owner && owner->orphans && j < owner->orphans->count; ++j)
            add_worker(owner, owner->orphans->entries[j]);
    }
}

void connect_tasks(Program *program) {
    TaskFlow *work = NULL;
    size_t budget = TASK_ANALYSIS_LIMIT;
    for (Instance *i = program->instances; i; i = i->next) {
        adopt_orphans(i);
        if (!i->tasks) continue;
        route(i->tasks);
        schedule(&work, i->tasks);
    }
    distribute(work, &budget);
    for (Instance *i = program->instances; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next) complete(op, &budget);
}
