#ifndef QS_CONTEXT_H
#define QS_CONTEXT_H

#include "compiler.h"

enum { RANDOM_SLOT, ALLOC_SLOT, IO_SLOT, BUDGET_SLOT, AUTHORITY_SLOT, CPU_SLOT, SCHED_SLOT, SLOT_COUNT };
enum { HANDLER_SLOT = SLOT_COUNT };

typedef struct Binding Binding;
typedef struct Mock Mock;
typedef const char *(*ContextPosition)(void *, Binding *, Token *);

struct Binding {
    Token *slot, *module, *scope;
    Scope *target;
    Node *expression;
    Function *provider;
    Record *handler;
    Scope *exit;
    Module *source;
    unsigned kind, region, capacity, cpu, simulated_threads;
    Token *threaded;
    struct TaskHandle *handles;
    bool concurrent, runtime, interleave_atomics;
    struct Label *abort;
    struct Instance *abort_instance;
    struct Guard *abort_guards;
    struct Variable *abort_vars;
    struct Context *inner;
    struct Context *inners[64];
    unsigned inner_count;
    Binding *next;
};

struct Scope {
    Module *module;
    Token *name, *token;
    Binding *bindings, *exit;
    bool test;
    int index;
};

struct Mock {
    Function *original, *replacement;
    Mock *next;
};

struct Constraint {
    Token *effects, *instances;
    unsigned allowed, limit;
    Scope *settings;
    Mock *mocks;
    Function *mock_original;
};

Constraint *constraint(Program *p, Function *f);
Scope *new_scope(Program *p, Module *module, Token *t);
unsigned slot_index(Token *name);
bool builtin_slot(Token *name);
typedef struct {
    Context *context;
    void *path;
    Binding *binding;
} HandlerExit;

Function *perform_arm(Check *s, Node *n, HandlerExit *saved);
void leave_handler_arm(Check *s, HandlerExit saved);
void enter_handler_binding(Check *s, Binding *b, Token *operation, HandlerExit *saved);
bool stateful_handler(Check *s);
Function *keeping_arm(Check *s, Token *operation);
Binding *continuation_binding(Check *s, Record *handler);
bool binding_active(Check *s, Binding *b);
Context *continuation_context(Check *s, Token *site);
bool step_fits(Check *s, Function *f, Context *context);
void depend_on_handlers(Check *s);
void prepare_contexts(Program *p);
void check_mocks(Program *p, Instance *test);
Instance *mock_contract(Program *p, Function *f, Type *args, int depth, Context *context, unsigned profile);
Context *function_context(Program *p, Function *f, Context *incoming);
bool context_has_mocks(Context *context);
bool context_matches(Program *p, Instance *i, Context *context);
const char *context_key(Instance *i);
const char *context_label(Instance *i, ContextPosition position, void *data);
Function *context_function(Check *s, Function *f);
void remember_call(Check *s, Function *original, Instance *resolved);
void remember_view_call(Check *s, Dispatch *table);
void resolve_view_calls(Program *p);
Binding *context_binding(Check *s, unsigned slot);
const Binding *context_principal_binding(Context *context, unsigned slot);
Function *context_principal_arm(Program *program, Context *context, Token *operation, Context **outer);
Context *context_principal_scope(Program *program, Context *context, Scope *scope);
bool apply_context(Check *s, Node *n);
bool thread_scope(Check *s, Node *n);
bool local_scheduler(Check *s);
unsigned sim_threads(Instance *i);
bool sim_atomics(Instance *i);
bool restricted_thread(Check *s);
bool restricted_task(Check *s);
void enter_context(Check *s);
void leave_context(Check *s, Token *t, bool loop);
void leave_guards(Check *s, Token *t, struct Guard *stop);
bool aborting_operation(Check *s, Token *operation);
bool aborts_here(Check *s);
Binding *active_abort(Check *s, Token *site, Token *operation);
void charge_work(Check *s, Token *t);
bool work_allowance_constructor(Module *module, Node *expr);
Node *work_allowance_input(Node *expr);
Scope *context_scope(Program *p, Node *n);
Context *bind_scope(Program *p, Context *base, Scope *scope);
Binding *scope_scheduler(Context *inside, Scope *scope);
unsigned scope_reasons(Context *inside, Scope *scope);
unsigned entry_reasons(Program *p, Function *f, Context *context, bool known);
unsigned await_reasons(Context *context);
bool simulated_context(Context *context);
bool simulated_program(Program *p);
Function *slot_provider(Context *context, unsigned slot, Token *name);
bool slot_provided(Program *p, unsigned slot);
bool bind_fuel(Check *s, Node *n);
bool metered(Check *s);
void check_escape(Check *s, Token *site, Type type, int slot);
int region_boundary(Check *s);
int region_owner(Check *s);
void check_region_write(Check *s, Token *site, Type type, int slot);
void context_bounds(Instance *i);
void enforce_instances(Function *f, Type *args, Context *context, unsigned count);
bool update_requirements(Instance *i);
void check_worker_context(Instance *i, Token *site);
ThreadGroup *task_owner(Check *s);
ThreadGroup *inherited_tasks(Instance *i);
void task_call_site(Instance *i, ThreadGroup *owner, Instruction *op);

#endif
