#include "arguments.h"
#include "check.h"
#include "unit.h"
#include "context.h"
#include <string.h>

static Token *named(Token *site, char *name) {
    Token *token = allocate(sizeof(Token));
    *token = *site;
    token->text = name;
    token->length = (uint32_t)strlen(name);
    return token;
}

typedef struct TaskHandle {
    Instance *worker;
    Binding *scheduler, *region;
    ThreadGroup *owner;
    Record *type;
    struct TaskHandle *next;
} TaskHandle;

static Record *linear_handle(Token *site, Instance *entry, char *kind, char *consume) {
    Token *name = named(site, format("%s(%s)", kind, type_string(entry->result)));
    Record *handle = new_record(NULL, name);
    handle->defined = true;
    handle->slots = 1;
    handle->bytes = handle->alignment = sizeof(uintptr_t);
    handle->flat = allocate(sizeof(Type));
    *handle->flat = U64;
    handle->destroyers = allocate(sizeof(Destroyer));
    handle->destroyers->name = named(site, consume);
    return handle;
}

static bool stack_borrow(Instance *entry, Ref *values) {
    for (int i = 0; i < entry->function->count; ++i)
        if (values[i].stack_atomic) return true;
    return false;
}

static Type handle_type(Token *site, Instance *entry, bool scoped) {
    Record **slot = scoped ? &entry->scoped_thread : &entry->thread_handle;
    if (*slot) return (*slot)->type;
    Record *handle = linear_handle(site, entry, "Thread", "join");
    handle->worker = entry;
    handle->scoped_worker = scoped;
    *slot = handle;
    return handle->type;
}

static void transferable(Token *site, Type type) {
    if (table_type(type)) {
        transferable(site, table_key(type));
        if (table_item(type)) transferable(site, table_item(type));
        return;
    }
    Record *r = record(list_leaf(type));
    if (!r || r->transferable) return;
    if (r->view_of || r->interface || r->capability || r->destroyers)
        error(site, "cannot transfer borrowed, linear or scoped type '%s' to another thread", r->name->text);
    r->transferable = true;
    for (int i = 0; i < r->count; ++i) transferable(r->fields[i].name ? r->fields[i].name : site, r->fields[i].type);
}

static int settings(Check *s, Node *args, unsigned *reasons) {
    if (!args) return 0;
    Ref options[3] = {0};
    Token *site = args->token;
    for (Node *arg = args; arg; arg = arg->next) {
        Token *key = arg->name;
        if (!key || (!is(key, "name") && !is(key, "stack") && !is(key, "core")))
            error(arg->token, "worker arguments must precede thread options");
        int index = is(key, "name") ? 0 : is(key, "stack") ? 1 : 2;
        if (options[index].type) error(key, "thread option '%s' supplied twice", key->text);
        bool measured = index == 1 && arg->a->kind == LITERAL && quantity(arg->a->type);
        Ref v = value(s, arg->a, measured ? byte_size_type(s->program, key) : index ? I32 : STR);
        if (measured) v.type = I32;
        if (!index) *reasons |= (1u << E_LONG) | (1u << E_ENCODING);
        if (index == 1) {
            if (!v.known) error(key, "thread stack requires a constant size");
            size_t scale = arg->mode ? (unsigned)arg->mode : 1;
            if (!v.bits || v.bits > MAX_STACK / scale)
                error(key, "thread stack must fit in 1 to %u bytes", MAX_STACK);
            if (scale != 1) v = constant(s, key, I32, v.bits * scale);
        }
        if (index == 2 && v.known && v.bits >= THREAD_CORES)
            error(key, "thread core must be between 0 and %u", THREAD_CORES - 1);
        options[index] = snapshot(s, key, v, false);
    }
    if (!options[0].type) options[0] = text_value(s, site, STR, "", 0);
    if (!options[1].type) options[1] = constant(s, site, I32, 0);
    if (!options[2].type) options[2] = constant(s, site, U64, UINT64_C(1) << 32);
    int base = slots(s, site, 3);
    for (int j = 0; j < 3; ++j) emit(s, site, COPY, base + j, options[j].slot, 0, options[j].type);
    return base;
}

static void check_transfer(Token *site, Instance *worker) {
    if (!worker->result) error(site, "cannot start a worker with an unresolved result");
    for (int j = 0; j < worker->function->count; ++j)
        transferable(site, worker->args[j]);
    transferable(site, worker->result);
}

static void worker_inputs(Instruction *op, Instance *worker, Ref *values) {
    op->callee = worker;
    for (int j = 0; j < worker->function->count; ++j) {
        if (!string(worker->args[j])) continue;
        if (!op->actual_access) op->actual_access = allocate((size_t)worker->function->count);
        op->actual_access[j] = values[j].access;
    }
}

Ref begin_thread(Check *s, Token *site, Instance *worker, int args, Node *options, Ref *values, StackUse *rest) {
    /* Real and simulated thread entry points have different native ABIs. */
    context_binding(s, SCHED_SLOT);
    if (worker->active) error(site, "cannot start a worker with an unresolved result");
    check_transfer(site, worker);
    Type type = handle_type(site, worker, stack_borrow(worker, values));
    int dst = slots(s, site, 1);
    unsigned reasons = (1u << E_MEMORY) | (1u << E_DENIED);
    int config = settings(s, options, &reasons);
    Instruction *op = emit(s, site, THREAD_START, dst, args, config, type);
    if (rest) rest->call = op;
    op->reasons = reasons;
    worker_inputs(op, worker, values);
    fallible(s, op, ERROR);
    return reference(dst, type);
}

static Ref join_thread(Check *s, Node *n, Token *site) {
    context_binding(s, SCHED_SLOT);
    if (!n->b || n->b->name || n->b->next) error(site, "join expects one thread handle");
    Ref handle = value(s, n->b->a, UNKNOWN);
    Record *r = record(handle.type);
    if (!r || !r->worker) error(site, "join requires a thread handle");
    move_resource(s, site, handle);
    int dst = slots(s, site, r->worker->results);
    Instruction *op = emit(s, site, THREAD_JOIN, dst, handle.slot, 0, r->worker->result);
    op->callee = r->worker;
    op->reasons = (1u << E_PANICKED) | (1u << E_MEMORY);
    fallible(s, op, ERROR);
    Ref result = reference(dst, r->worker->result);
    result.access = r->worker->function->result_access;
    return result;
}

Ref thread_call(Check *s, Node *n, Token *site) {
    if (pure_clause(s) || s->unevaluated || s->comptime_budget) error(site, "a contract cannot start or join a thread");
    if (is(site, "available")) {
        if (n->b) error(site, "thread.available takes no arguments");
        Binding *scheduler = context_binding(s, SCHED_SLOT);
        if (scheduler && scheduler->simulated_threads) return constant(s, site, I32, scheduler->simulated_threads);
        int dst = slots(s, site, 1);
        emit(s, site, THREAD_AVAILABLE, dst, 0, 0, I32);
        return reference(dst, I32);
    }
    if (restricted_thread(s)) error(site, "a thread cannot cross a scoped allocator, authority or work budget");
    if (stateful_handler(s)) unsupported(site, "a thread under a stateful handler");
    if (is(site, "join")) return join_thread(s, n, site);
    if (!is(site, "start")) unsupported(site, "thread member");
    Node *first = n->b;
    if (!first || first->name || first->a->kind != IDENT)
        error(site, "thread.start requires a named worker function");
    Token *name = first->a->token;
    Variable *local = lookup(s, name, false);
    Record *lambda = local ? record(local->ref.type) : NULL;
    Function *f = lambda && lambda->callable ? lambda->callable : local ? NULL : resolve(s->module, name);
    if (!f || f->test || f->receiver || operator_function(f))
        error(name, "expected a worker function or a lambda binding");
    Node call = *n, **tail = &call.b;
    Node *arg = first->next;
    for (; arg; arg = arg->next) {
        if (arg->name && (is(arg->name, "core") || is(arg->name, "name") || is(arg->name, "stack"))) break;
        *tail = allocate(sizeof(Node));
        **tail = *arg;
        tail = &(*tail)->next;
    }
    *tail = NULL;
    for (Node *option = arg; option; option = option->next)
        if (!option->name || (!is(option->name, "name") && !is(option->name, "stack") && !is(option->name, "core")))
            error(option->token, "worker arguments must precede thread options");
    call.token = site;
    Node config = {.next = arg};
    if (lambda && lambda->callable) {
        s->callee_value = lambda;
        s->callee_ref = value(s, first->a, UNKNOWN);
        s->callee_bound = local->bound;
    }
    return invoke_bound(s, &call, f, (Ref){0}, NULL, &config);
}

static Binding *task_region(Check *s, Token *site) {
    if (stateful_handler(s)) unsupported(site, "a task under a stateful handler");
    Binding *alloc = context_binding(s, ALLOC_SLOT);
    bool scoped = alloc && alloc->region && !placed_scope(alloc->region);
    if ((!scoped && restricted_task(s)) || context_binding(s, AUTHORITY_SLOT) ||
        (context_binding(s, BUDGET_SLOT) && scoped))
        error(site, "a task cannot cross a scoped allocator, authority or work budget");
    return scoped ? alloc : NULL;
}

static Type task_type(Binding *scheduler, Binding *region, ThreadGroup *owner, Token *site, Instance *worker) {
    for (TaskHandle *h = scheduler->handles; h; h = h->next)
        if (h->worker == worker && h->region == region && h->owner == owner) return h->type->type;
    Record *type = linear_handle(site, worker, "Task", "await");
    TaskHandle *handle = allocate(sizeof(TaskHandle));
    *handle = (TaskHandle){worker, scheduler, region, owner, type, scheduler->handles};
    scheduler->handles = type->task = handle;
    return type->type;
}

Ref begin_task(Check *s, Token *site, Instance *worker, int args, Ref *values) {
    check_transfer(site, worker);
    if (stack_borrow(worker, values) && !local_scheduler(s))
        error(site, "a task borrowing a stack atomic needs a local scheduler");
    Binding *region = task_region(s, site);
    Type type = task_type(context_binding(s, SCHED_SLOT), region, task_owner(s), site, worker);
    int dst = slots(s, site, 1);
    Instruction *op = emit(s, site, TASK_SPAWN, dst, args, 0, type);
    op->reasons = (1u << E_MEMORY) | (1u << E_DENIED);
    worker_inputs(op, worker, values);
    fallible(s, op, ERROR);
    return reference(dst, type);
}

void defer_task(Check *s, Token *site, Ref handle) {
    move_resource(s, site, handle);
    defer_orphan(record(handle.type));
}

ThreadGroup *task_group(Type type) {
    return record(type)->task->owner;
}

void defer_orphan(Record *type) {
    TaskHandle *task = type->task;
    add_worker(task->owner, task->worker);
}

static Ref await_task(Check *s, Node *n, Binding *scheduler) {
    Ref handle = value(s, n->a, UNKNOWN);
    Record *type = record(handle.type);
    if (!type || !type->task) error(n->token, "await expects a task");
    if (type->task->scheduler != scheduler || type->task->owner != task_owner(s))
        error(n->token, "a task must be awaited in its own scheduler");
    if (type->task->region != task_region(s, n->token))
        error(n->token, "a task cannot cross a scoped allocator");
    move_resource(s, n->token, handle);
    Instance *worker = type->task->worker;
    int dst = slots(s, n->token, value_slots(worker->result));
    Instruction *op = emit(s, n->token, TASK_AWAIT, dst, handle.slot, 0, worker->result);
    op->callee = worker;
    op->region_boundary = region_boundary(s);
    op->reasons = await_reasons(s->context);
    fallible(s, op, 0);
    Ref result = reference(dst, worker->result);
    result.access = worker->function->result_access;
    return result;
}

Ref task_expression(Check *s, Node *n) {
    Token *site = n->token;
    if (pure_clause(s) || s->unevaluated || s->comptime_budget)
        error(site, "a task needs an executable body");
    Binding *scheduler = context_binding(s, SCHED_SLOT);
    if (!scheduler) error(site, "%s requires a scheduler", site->text);
    if (n->kind == AWAIT) return await_task(s, n, scheduler);
    Node call = *n->a;
    Function *f = NULL;
    Variable *local = call.kind == CALL && call.a->kind == IDENT ? lookup(s, call.a->token, false) : NULL;
    Record *lambda = local ? record(local->ref.type) : NULL;
    if (lambda && lambda->callable) {
        s->callee_value = lambda;
        s->callee_ref = value(s, call.a, UNKNOWN);
        s->callee_bound = local->bound;
        call.token = site;
        return invoke_bound(s, &call, lambda->callable, (Ref){0}, NULL, n);
    }
    if (local) error(site, "spawn requires a named function call or a lambda binding");
    if (call.kind == CALL && call.a->kind == IDENT) f = resolve(s->module, call.a->token);
    else if (call.kind == METHOD && call.a->kind == IDENT) {
        for (Import *i = s->module->imports; i; i = i->next) {
            if (!i->qualified || !i->module || !is(i->alias, call.a->token->text)) continue;
            i->used = true;
            f = resolve_public(i->module, call.name);
            break;
        }
    }
    if (!f || f->test || f->receiver || operator_function(f)) error(site, "spawn requires a named function call");
    call.token = site;
    return invoke_bound(s, &call, f, (Ref){0}, NULL, n);
}

enum { TASK_MAY_SUSPEND = 1, TASK_IMMEDIATE };

static bool immediate(Instance *worker, unsigned depth) {
    if (worker->suspension) return worker->suspension == TASK_IMMEDIATE;
    if (depth == MAX_DEPTH) return false;
    worker->suspension = TASK_MAY_SUSPEND;
    if (worker->resources) return false;
    for (Instruction *op = worker->first; op; op = op->next) {
        if (op->op == TASK_SPAWN || op->op == TASK_AWAIT || op->op == SCHED_OPEN) return false;
        for (size_t i = 0; i < target_count(op); ++i)
            if (!immediate(target_at(op, i), depth + 1)) return false;
    }
    worker->suspension = TASK_IMMEDIATE;
    return true;
}

static Instruction *immediate_await(Instruction *start) {
    int handle = start->dst;
    for (Instruction *op = start->next; op; op = op->next) {
        switch (op->op) {
        case ACQUIRE: case CONSUME: case READ_BINDING: case WRITE_BINDING: case MOVE_BINDING: case SAVE_DUTIES:
            break;
        case COPY:
            if (op->a != handle || op->imm != start->imm) return NULL;
            handle = op->dst;
            break;
        case TASK_AWAIT:
            return op->a==handle && op->callee==start->callee && op->profile==start->profile ? op : NULL;
        default: return NULL;
        }
    }
    return NULL;
}

static Instruction **direct_task(Instruction **link, Instruction *finish) {
    Instruction *start = *link;
    *link = start->next;
    while (*link != finish) {
        if ((*link)->op == COPY) *link = (*link)->next;
        else link = &(*link)->next;
    }
    finish->op = INVOKE;
    finish->a = start->a;
    finish->actual_access = start->actual_access;
    finish->reasons = 0;
    return &finish->next;
}

void resolve_tasks(Program *program) {
    for (Instance *i = program->instances; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next)
            if (op->op == TASK_SPAWN) immediate(op->callee, 0);
    for (Instance *i=program->instances;i;i=i->next) i->compact_visit=0;
    for (Instance *i=program->instances;i;i=i->next)
        for (Instruction *op=i->first;op;op=op->next) if (op->op==TASK_SPAWN) {
            TaskHandle *task=record(op->imm)->task;
            if ((task->scheduler->concurrent && !task->region) ||
                op->callee->suspension!=TASK_IMMEDIATE || !immediate_await(op))
                op->callee->compact_visit=1;
        }
    for (Instance *i = program->instances; i; i = i->next) {
        Instruction **link = &i->first;
        while (*link) {
            Instruction *op = *link;
            if (op->op == TASK_SPAWN) {
                TaskHandle *task = record(op->imm)->task;
                Binding *b = task->scheduler;
                Type result=op->callee->result;
                bool shared_managed_worker=op->callee->compact_visit &&
                    (string(result) || native_outcome_list_payload(result) || managed_outcome_payload(result));
                if ((!b->concurrent || task->region) && op->callee->suspension == TASK_IMMEDIATE &&
                    (!shared_managed_worker || task->region)) {
                    Instruction *finish = immediate_await(op);
                    if (finish) {
                        link = direct_task(link, finish);
                        continue;
                    }
                }
                if (task->region)
                    error(op->token, "a task cannot cross a scoped allocator from line %u, await it immediately or move the allocator into the task",
                          task->region->slot->line);
                b->runtime = true;
            }
            link = &op->next;
        }
    }
    for (Instance *i = program->instances; i; i = i->next) {
        i->compact_visit=0;
        unsigned reasons = 0;
        Instruction **link = &i->first;
        i->last = NULL;
        while (*link) {
            Instruction *op = *link;
            bool scheduler = op->op == SCHED_OPEN || op->op == SCHED_CLOSE ||
                             (duty_checkpoint(op) && op->group && op->group->needed);
            if (scheduler && !*op->group->needed) {
                *link = op->next;
                continue;
            }
            reasons |= op->reasons & ~op->handled;
            i->last = op;
            link = &op->next;
        }
        i->reason_mask &= reasons | ~((1u << E_MEMORY) | (1u << E_DENIED));
    }
}
