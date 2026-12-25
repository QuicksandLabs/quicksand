#include "interleave.h"
#include "context.h"
#include "native_ops.h"
#include "numeric.h"
#include "trial.h"

static void charge(Model *m, unsigned units, Token *site) {
    if (units > MODEL_WORK - m->work) model_error(m, site, "work limit reached, search incomplete");
    m->work += units;
}

static void jump(Model *m, ModelFrame *f, Instruction *op) {
    ModelBody *map = &m->bodies[f->body->ordinal];
    if (!map->code) {
        for (Instruction *i = f->body->first; i; i = i->next) ++map->count;
        map->code = allocate((map->count + 1) * sizeof(*map->code));
        size_t pc = 0;
        for (Instruction *i = f->body->first; i; i = i->next) map->code[++pc] = i;
    }
    size_t offset = op->target ? op->target->position : 0;
    if (!offset || offset > map->count || map->code[offset]->op != LABEL ||
        map->code[offset]->target != op->target) model_error(m, op->token, "invalid branch destination");
    f->pc = map->code[offset];
}

static void enter(Model *m, ModelActor *a, Instance *i, Instruction *call, ModelValue *args) {
    Token *site = call ? call->token : m->entry;
    if (!i || !i->first || i->arguments < 0 || i->slots <= i->arguments || (i->arguments && !args))
        model_error(m, site, "cannot explore this call");
    if (m->entered == MODEL_FRAMES || (unsigned)i->slots > MODEL_SLOTS - m->used)
        model_error(m, site, "call storage limit reached, search incomplete");
    charge(m, (unsigned)i->slots, site);
    ModelFrame *f = &m->frames[m->entered++];
    *f = (ModelFrame){a->frame, i, i->first, call, &m->slots[m->used]};
    memset(m->lifetime + m->used, 0, (size_t)i->slots * sizeof(*m->lifetime));
    m->used += (unsigned)i->slots;
    memset(f->slots, 0, (size_t)i->slots * sizeof(*f->slots));
    if (i->arguments) memcpy(f->slots + 1, args, (size_t)i->arguments * sizeof(*args));
    a->frame = f;
}

void model_start(Model *m, Instance *root) {
    m->used = m->globals;
    m->entered = m->events = m->steps = m->depth = m->groups = m->stores = 0;
    m->workers = 1;
    charge(m, m->globals, m->entry);
    memcpy(m->slots, m->initial, m->globals * sizeof(*m->initial));
    m->actors[0] = (ModelActor){0};
    enter(m, &m->actors[0], root, NULL, NULL);
}

void model_outcome(Model *m, ModelActor *a, Instruction *op, Reason reason, Token *site) {
    if (!reason || reason >= R_COUNT) model_error(m, site, "invalid failure reason");
    a->reason = reason;
    a->failure = site;
    if (reason != P_CUSTOM && reason != E_CUSTOM) {
        const char *name = reason_name(reason);
        a->message = (ModelValue){strlen(name), name};
    }
    while (!op->target) {
        op = a->frame->call;
        a->frame = a->frame->parent;
        if (!a->frame) return;
    }
    jump(m, a->frame, op);
}

static void finish(Model *m, ModelActor *a, Instruction *op) {
    ModelFrame *f = a->frame;
    a->frame = f->parent;
    if (!op->a) return;
    unsigned count = (unsigned)f->body->results;
    if (count > (unsigned)(f->body->slots - op->a)) model_error(m, op->token, "invalid return width");
    ModelValue *v = f->slots + op->a;
    if (!a->frame) {
        a->result = v;
        a->results = count;
    } else if (f->call->dst) {
        if (count > (unsigned)(a->frame->body->slots - f->call->dst))
            model_error(m, op->token, "invalid destination width");
        memcpy(a->frame->slots + f->call->dst, v, count * sizeof(*v));
    }
}

static void spawn(Model *m, ModelActor *a, Instruction *op) {
    if (m->workers == MODEL_ACTORS) model_error(m, op->token, "worker limit reached, search incomplete");
    if (op->b) model_error(m, op->token, "thread settings are unsupported during exploration");
    unsigned id = m->workers++;
    ModelActor *child = &m->actors[id];
    bool task = op->op == TASK_SPAWN;
    unsigned group = task ? a->scheduler : 0;
    *child = (ModelActor){.id = id, .parent = a->id, .group = group, .scheduler = group, .task = task,
                          .lanes = task ? a->lanes : 0, .waiting = task && a->lanes == 1};
    ModelValue *v = a->frame->slots;
    enter(m, child, op->callee, op, v + op->a);
    v[op->dst] = (ModelValue){.bits = id};
}

static ModelActor *worker(Model *m, Instruction *op, uint64_t id) {
    if (!id || id >= m->workers || m->actors[id].joined) model_error(m, op->token, "invalid worker handle");
    return &m->actors[id];
}

static void join(Model *m, ModelActor *a, Instruction *op, ModelActor *child, bool grouped) {
    child->joined = true;
    if (child->reason) {
        Reason r = child->reason;
        if (!child->task && (families(1u << r) & PANIC)) r = E_PANICKED;
        a->message = child->message;
        model_outcome(m, a, op, r, child->failure);
    } else if (!grouped && child->results && op->dst) {
        if (child->results > (unsigned)(a->frame->body->slots - op->dst))
            model_error(m, op->token, "invalid join width");
        memcpy(a->frame->slots + op->dst, child->result, child->results * sizeof(*child->result));
    }
}

static bool drain(Model *m, ModelActor *a, Instruction *op, unsigned group) {
    ModelActor *failed = NULL, *panicked = NULL;
    if (!group) model_error(m, op->token, "invalid worker group");
    charge(m, m->workers, op->token);
    for (unsigned j = 1; j < m->workers; ++j) {
        ModelActor *child = &m->actors[j];
        if (child->joined || child->group != group || (child->task && child->parent != a->id)) continue;
        if (child->waiting) child->waiting = false;
        if (!model_done(child)) return false;
        if (!failed && child->reason) failed = child;
        if (!panicked && child->task && (families(1u << child->reason) & PANIC)) panicked = child;
    }
    for (unsigned j = 1; j < m->workers; ++j) {
        ModelActor *child = &m->actors[j];
        if (child->group == group && (!child->task || child->parent == a->id)) child->joined = true;
    }
    if (op->op == UNWIND_DUTIES) {
        if (!panicked || (families(1u << a->reason) & PANIC)) return true;
        a->reason = panicked->reason;
        a->failure = panicked->failure;
        a->message = panicked->message;
    } else if (failed) join(m, a, op, failed, true);
    return true;
}

static Reason arithmetic(Fault fault) {
    switch (fault) {
    case OVERFLOW: return P_OVERFLOW;
    case ZERO_DIVISOR: return P_ZERO;
    case SHIFT_RANGE: return P_SHIFT;
    case CAST_RANGE: return P_CAST;
    default: return R_OK;
    }
}

static bool compare(Model *m, Instruction *op, ModelValue *v) {
    ModelValue x = v[op->a], y = v[op->b];
    Operator action = (op->imm >> 8) & 255;
    Type type = instruction_type(op->imm);
    int order;
    if (action < EQ || action > GE) model_error(m, op->token, "unsupported comparison");
    if (integer(type) || floating(type) || unqualified(type) == BOOL) {
        order = compare_numbers(type, x.bits, y.bits);
    } else if (byte_string(type) && x.text && y.text) {
        uint64_t n = x.bits < y.bits ? x.bits : y.bits;
        if (n > MODEL_WORK) model_error(m, op->token, "comparison limit reached, search incomplete");
        charge(m, (unsigned)n, op->token);
        int sign = memcmp(x.text, y.text, n);
        order = sign ? (sign > 0 ? 1 : -1) : (x.bits > y.bits) - (x.bits < y.bits);
    } else model_error(m, op->token, "unsupported comparison type");
    return relation(action, order);
}

static void call(Model *m, ModelActor *a, Instruction *op) {
    if (!op->callee || op->dispatch || op->writes_receiver)
        model_error(m, op->token, "unsupported call during exploration");
    enter(m, a, op->callee, op, a->frame->slots + op->a);
}

static void evaluate(Model *m, ModelActor *a, ModelFrame *f, Instruction *op) {
    if (typed_outcome_payload(op) || (op->op == INVOKE && typed_outcome_return(op->callee)))
        error(op->token, "interleaving model does not yet model typed outcome payloads");
    ModelValue *v = f->slots;
    Type type = instruction_type(op->imm);
    uint64_t value = 0;
    Fault fault = VALID;
    switch (op->op) {
    case LABEL: case KEEP_ALIVE: case READ_BINDING: case WRITE_BINDING: case MUTATE_BINDING:
    case MOVE_BINDING: case END_BINDING: case ACQUIRE: case CONSUME: case PROOF_SITE:
    case COV_MATCH: case PIN: case UNPIN: case DROP: case PRINT:
        return;
    case TRIAL:
        switch (op->trial->action) {
        case SIM_STEP: case SIM_OUTPUT: case TRIAL_EVENT: case TRIAL_NOTE:
            return;
        default:
            model_error(m, op->token, "unsupported simulation input during exploration");
        }
    case TEXT: case TEXT16:
        v[op->dst] = (ModelValue){op->imm, op->text};
        return;
    case LENGTH:
        if (!v[op->a].text) model_error(m, op->token, "unsupported length operand");
        value = v[op->a].bits;
        break;
    case CONSTANT:
        value = op->imm;
        break;
    case COPY:
        m->lifetime[v + op->dst - m->slots] = 0;
        v[op->dst] = v[op->a];
        return;
    case ATOMIC_ADDRESS:
        value = op->cell ? op->cell->model_slot : (uint64_t)(v + op->c - m->slots);
        if (!m->lifetime[value]) m->lifetime[value] = m->steps + 1;
        value |= (uint64_t)m->lifetime[value] << 32;
        break;
    case CONVERT:
        fault = convert_bits(type, (Type)(op->imm >> 8), v[op->a].bits, &value);
        break;
    case MATH:
        fault = calculate(type, (Operator)(op->imm >> 8), v[op->a].bits, v[op->b].bits, &value);
        break;
    case INTRINSIC: case POWER_MOD: {
        Reason r = scalar_intrinsic((Intrinsic)(op->imm >> 8), type, v[op->a].bits,
                                    v[op->b].bits, v[op->c].bits, &value);
        if (r) {
            model_outcome(m, a, op, r, op->token);
            return;
        }
        break;
    }
    case COMPARE:
        value = compare(m, op, v);
        break;
    case IF_COMPARE:
        if (compare(m, op, v)) jump(m, f, op);
        return;
    case IF_FALSE: case IF_TRUE:
        if ((op->op == IF_TRUE) == (v[op->a].bits != 0)) jump(m, f, op);
        return;
    case IF_TAG:
        if (families(1u << a->reason) == (unsigned)op->a) jump(m, f, op);
        return;
    case IF_REASON:
        if (a->reason == (unsigned)op->a) jump(m, f, op);
        return;
    case FAIL:
        if (op->a) a->message = v[op->a];
        model_outcome(m, a, op, (Reason)op->imm, op->token);
        return;
    case PROPAGATE:
        model_outcome(m, a, op, a->reason, a->failure);
        return;
    case CATCH:
        if (op->dst) v[op->dst] = a->message;
        a->reason = R_OK;
        a->failure = NULL;
        a->message = (ModelValue){0};
        return;
    case JUMP:
        jump(m, f, op);
        return;
    case INVOKE:
        call(m, a, op);
        return;
    case THREAD_START: case TASK_SPAWN:
        spawn(m, a, op);
        return;
    case SAVE_DUTIES: return;
    case GROUP_ENTER:
        value = ++m->groups;
        break;
    case GROUP_ADD:
        worker(m, op, v[op->a].bits)->group = (unsigned)v[op->dst].bits;
        return;
    case SCHED_OPEN: {
        uint64_t lanes = op->a ? v[op->a].bits : 0;
        if (!lanes || lanes > THREAD_CORES) model_error(m, op->token, "an explicit scheduler size is required");
        v[op->b] = (ModelValue){.bits = (uint64_t)a->lanes << 32 | a->scheduler};
        if (op->trial || !sim_threads(f->body)) a->lanes = (unsigned)lanes;
        a->scheduler = ++m->groups;
        value = a->scheduler;
        break;
    }
    case FINISH:
        finish(m, a, op);
        return;
    default:
        model_error(m, op->token, "unsupported operation during exploration");
    }
    if (fault != VALID) model_outcome(m, a, op, arithmetic(fault), op->token);
    else v[op->dst] = (ModelValue){.bits = value};
}

bool model_ready(Model *m, ModelActor *a) {
    if (a->waiting) return false;
    while (a->frame) {
        ModelFrame *f = a->frame;
        Instruction *op = f->pc;
        if (!op) model_error(m, f->body->function->name, "missing function exit");
        if (op->inactive) model_error(m, op->token, "execution reached an inactive instruction");
        if (op->op == ATOMIC_OP)
            return !a->front || ((op->imm >> 8) & 255) == ATOM_LOAD || delayed_store(op);
        if (a->front && (op->op == THREAD_START || op->op == TASK_SPAWN || op->op == SCHED_OPEN ||
                         op->op == THREAD_JOIN || op->op == TASK_AWAIT || op->op == GROUP_EXIT ||
                         op->op == SCHED_CLOSE || op->op == UNWIND_DUTIES)) return false;
        ModelValue *v = f->slots;
        f->pc = op->next;
        if (op->op == THREAD_JOIN || op->op == TASK_AWAIT) {
            ModelActor *child = worker(m, op, v[op->a].bits);
            child->waiting = false;
            if (!model_done(child)) {
                f->pc = op;
                return false;
            }
            join(m, a, op, child, false);
        } else if (op->op == GROUP_EXIT || op->op == SCHED_CLOSE || op->op == UNWIND_DUTIES) {
            bool unwinds = op->op == UNWIND_DUTIES;
            if (!drain(m, a, op, (unsigned)v[unwinds ? op->a : op->dst].bits)) {
                f->pc = op;
                return false;
            }
            if (op->op == SCHED_CLOSE || (unwinds && op->group->needed)) {
                uint64_t outer = v[unwinds ? op->b : op->a].bits;
                a->lanes = (unsigned)(outer >> 32);
                a->scheduler = (unsigned)outer;
            }
        } else {
            if (op->op == FINISH && !f->parent && a->task) {
                if (!drain(m, a, op, a->scheduler)) {
                    f->pc = op;
                    return false;
                }
                if (!a->frame) return false;
            }
            evaluate(m, a, f, op);
        }
        charge(m, 1, op->token);
        if (++m->steps > MODEL_STEPS)
            model_error(m, op->token, "instruction limit reached, search incomplete");
    }
    return false;
}
