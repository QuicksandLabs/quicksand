#include "check.h"
#include "context.h"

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
    bool queued;
};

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

static void merge(ThreadGroup *group, TaskFlow *t, unsigned first, Token *site, size_t *budget) {
    if (!t || group == &t->inherited) return;
    for (unsigned j = first; j < t->inherited.count; ++j) {
        size_t cost = 1 + (size_t)group->count;
        if (cost > *budget) error(site, "task analysis limit reached, split the scheduler");
        *budget -= cost;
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
    } else if (op->op != SCHED_CLOSE && op->op != SCHED_OPEN) return;
    ThreadGroup *group = op->group;
    if (op->op == SCHED_CLOSE && !op->inactive) group->closes_normally = true;
    if (group->active) return;
    group->active = true;
    for (unsigned j = 0; j < group->count; ++j)
        merge(group, group->entries[j]->tasks, 0, op->token, budget);
}

void connect_tasks(Program *program) {
    TaskFlow *work = NULL;
    size_t budget = 50000000;
    for (Instance *i = program->instances; i; i = i->next) {
        collect_orphans(i);
        if (!i->tasks) continue;
        route(i->tasks);
        schedule(&work, i->tasks);
    }
    distribute(work, &budget);
    for (Instance *i = program->instances; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next) complete(op, &budget);
}
