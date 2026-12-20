#include "interleave.h"
#include "effects.h"
#include "numeric.h"
#include <inttypes.h>

_Noreturn void model_error(Model *m, Token *where, const char *message) {
    char history[1536] = {0};
    size_t used = 0;
    unsigned first = m->events > MODEL_TRACE ? m->events - MODEL_TRACE : 0;
    for (unsigned j = first; j < m->events; ++j) {
        ModelEvent *e = &m->trace[j % MODEL_TRACE];
        int n = snprintf(history + used, sizeof(history) - used, "\n  %u. thread %u %s 0x%" PRIx64 " at %u:%u",
                         j + 1, e->actor, e->action, e->bits, e->site->line, e->site->column);
        if (n < 0 || (size_t)n >= sizeof(history) - used) break;
        used += (size_t)n;
    }
    error(where, "--interleave %.128s schedule %u: %s%s%s", m->entry->text, m->explored + 1, message,
          first ? "\n  ..." : "", history);
}

static void trace_step(Model *m, ModelActor *a, Instruction *op, const char *name, uint64_t bits) {
    if (m->events >= MODEL_EVENTS) model_error(m, op->token, "atomic event limit reached, search incomplete");
    m->trace[m->events++ % MODEL_TRACE] = (ModelEvent){a->id, op->token, bits, name};
}

static void enqueue(Model *m, ModelActor *a, ModelValue *cell, Instruction *op, uint64_t bits) {
    unsigned id = ++m->stores;
    m->writes[id] = (ModelStore){op, cell, bits, 0, m->lifetime[cell - m->slots], m->events};
    if (a->back) m->writes[a->back].next = id;
    else a->front = id;
    a->back = id;
}

static void publish(Model *m, ModelActor *a) {
    ModelStore *w = &m->writes[a->front];
    trace_step(m, a, w->op, "publish", w->bits);
    if (w->lifetime == m->lifetime[w->cell - m->slots]) w->cell->bits = w->bits;
    a->front = w->next;
    if (!a->front) a->back = 0;
}

static uint64_t observe(Model *m, ModelActor *a, ModelValue *cell) {
    uint64_t v = cell->bits;
    for (unsigned j = a->front; j; j = m->writes[j].next) {
        if (++m->work > MODEL_WORK) model_error(m, m->entry, "work limit reached, search incomplete");
        if (m->writes[j].cell == cell && m->writes[j].lifetime == m->lifetime[cell - m->slots])
            v = m->writes[j].bits;
    }
    return v;
}

static void atomic_step(Model *m, ModelActor *a) {
    static const char *const names[] = {"load", "store", "add", "sub", "fetch_add", "fetch_sub", "swap", "cas"};
    ModelFrame *f = a->frame;
    Instruction *op = f->pc;
    f->pc = op->next;
    Type type = op->imm & 255;
    AtomicAction action = (op->imm >> 8) & 255;
    ModelValue *v = f->slots;
    ModelValue *cell = op->cell ? m->slots + op->cell->model_slot : v + op->c;
    if (op->imm & ATOMIC_INDIRECT) {
        uint64_t handle = v[op->c].bits;
        unsigned index = (unsigned)handle;
        if (!index || index >= m->used || !(handle >> 32) || m->lifetime[index] != handle >> 32)
            model_error(m, op->token, "invalid atomic reference");
        cell = m->slots + index;
    }
    uint64_t input = v[op->a].bits, result = cell->bits;
    switch (action) {
    case ATOM_LOAD:
        result = observe(m, a, cell);
        break;
    case ATOM_STORE: {
        bool delayed = delayed_store(op) && m->lifetime[cell - m->slots];
        trace_step(m, a, op, delayed ? "buffer" : "store", input);
        if (delayed) enqueue(m, a, cell, op, input);
        else cell->bits = input;
        return;
    }
    case ATOM_SWAP:
        cell->bits = input;
        break;
    case ATOM_CAS:
        result = result == input;
        if (result) cell->bits = v[op->b].bits;
        break;
    case ATOM_ADD: case ATOM_SUB: case ATOM_FETCH_ADD: case ATOM_FETCH_SUB: {
        bool subtract = action == ATOM_SUB || action == ATOM_FETCH_SUB;
        uint64_t next;
        if (calculate(type, subtract ? SUB : ADD, result, input, &next) != VALID) {
            trace_step(m, a, op, "overflow", result);
            model_outcome(m, a, op, P_OVERFLOW, op->token);
            return;
        }
        cell->bits = next;
        if (action == ATOM_ADD || action == ATOM_SUB) result = next;
        break;
    }
    default: model_error(m, op->token, "unknown atomic operation");
    }
    trace_step(m, a, op, names[action], result);
    v[op->dst] = (ModelValue){.bits = result};
}

static unsigned choose(Model *m, unsigned count) {
    if (count == 1) return 0;
    if (m->depth >= MODEL_EVENTS) model_error(m, m->entry, "scheduling limit reached, search incomplete");
    unsigned d = m->depth++;
    ModelChoice *choice = &m->choices[d];
    if (d >= m->prefix) *choice = (ModelChoice){.count = (uint16_t)count};
    if (choice->count != count || choice->selected >= count) fatal("inconsistent interleaving replay");
    return choice->selected;
}

static bool advance(Model *m) {
    while (m->depth) {
        ModelChoice *choice = &m->choices[m->depth - 1];
        if (++choice->selected < choice->count) {
            m->prefix = m->depth;
            return true;
        }
        --m->depth;
    }
    return false;
}

static void execute(Model *m, Instance *root) {
    model_start(m, root);
    unsigned next = 0;
    for (;;) {
        bool ready[MODEL_ACTORS];
        unsigned previous;
        do {
            previous = m->steps;
            for (unsigned j = 0; j < m->workers; ++j) {
                if (++m->work > MODEL_WORK) model_error(m, m->entry, "work limit reached, search incomplete");
                ready[j] = model_ready(m, &m->actors[j]);
            }
        } while (previous != m->steps);
        ModelActor *main = &m->actors[0];
        if (model_done(main)) {
            if (main->reason) {
                const char *name = main->reason == R_ABSENT ? "uncaught none" : reason_name(main->reason);
                if (main->reason == P_CUSTOM || main->reason == E_CUSTOM) {
                    char reason[257];
                    size_t n = main->message.bits;
                    if (n > sizeof(reason) - 1) n = sizeof(reason) - 1;
                    if (!main->message.text || !n) model_error(m, main->failure, "uncaught failure");
                    for (size_t k = 0; k < n; ++k) {
                        unsigned char c = (unsigned char)main->message.text[k];
                        reason[k] = c < 32 || c == 127 ? '?' : (char)c;
                    }
                    reason[n] = 0;
                    model_error(m, main->failure, reason);
                }
                model_error(m, main->failure, name);
            }
            for (unsigned j = 1; j < m->workers; ++j)
                if (!m->actors[j].joined) model_error(m, m->entry, "unfinished worker, search incomplete");
            return;
        }
        unsigned options[2 * MODEL_ACTORS], count = 0;
        for (unsigned j = 0; j < m->workers; ++j) {
            unsigned id = (j + next) % m->workers;
            if (ready[id]) options[count++] = id;
        }
        unsigned oldest = 0, age = 0;
        for (unsigned j = 0; j < m->workers; ++j) {
            unsigned front = m->actors[j].front;
            if (!front) continue;
            unsigned elapsed = m->events - m->writes[front].issued;
            if (elapsed > age) {
                age = elapsed;
                oldest = count;
            }
            options[count++] = j + MODEL_ACTORS;
        }
        if (age >= 2 * m->workers) {
            unsigned first = options[0];
            options[0] = options[oldest];
            options[oldest] = first;
        }
        if (!count) model_error(m, m->entry, "deadlock, all workers are waiting");
        unsigned selection = options[choose(m, count)];
        ModelActor *actor = &m->actors[selection % MODEL_ACTORS];
        if (selection >= MODEL_ACTORS) publish(m, actor);
        else atomic_step(m, actor);
        next = actor->id + 1;
    }
}

static void prepare_globals(Model *m, Program *program) {
    m->globals = 1;
    for (Module *mod = program->modules; mod; mod = mod->next) {
        for (AtomicCell *c = mod->atomics; c; c = c->next) {
            if (m->globals >= MODEL_SLOTS) error(c->name, "--interleave global variable limit reached");
            c->model_slot = m->globals++;
            m->lifetime[c->model_slot] = 1;
        }
    }
    m->initial = allocate(m->globals * sizeof(*m->initial));
    for (Module *mod = program->modules; mod; mod = mod->next)
        for (AtomicCell *c = mod->atomics; c; c = c->next) m->initial[c->model_slot].bits = c->initial;
}

void explore_atomics(Program *program, unsigned schedules) {
    Model *m = allocate(sizeof(*m));
    m->bodies = allocate((size_t)program->instance_count * sizeof(*m->bodies));
    m->frames = allocate(MODEL_FRAMES * sizeof(*m->frames));
    m->slots = allocate(MODEL_SLOTS * sizeof(*m->slots));
    m->writes = allocate((MODEL_EVENTS + 1) * sizeof(*m->writes));
    prepare_globals(m, program);
    bool any = false;
    for (int j = 0; j < program->instance_count; ++j) {
        Instance *i = program->ordered[j];
        Function *f = i->function;
        if (i != program->main && (!f->test || f->example || f->module->dependency)) continue;
        if (!(i->effects & (1u << EFFECT_ATOMIC))) continue;
        any = true;
        m->entry = f->name;
        m->explored = m->prefix = 0;
        bool more;
        do {
            execute(m, i);
            ++m->explored;
            more = advance(m);
        } while (more && m->explored < schedules);
        printf("%s: %u schedule%s explored (x86-64 TSO, %s)\n", f->name->text, m->explored,
               m->explored == 1 ? "" : "s", more ? "limit reached, search incomplete" : "search exhausted");
    }
    if (!any) fatal("--interleave found no main or test with reachable atomic operations");
}
