#include "effects.h"
#include "context.h"
#include "trial.h"
#include <string.h>

static const char *const names[] = {
    "alloc", "panic", "io.read", "io.write", "rand", "db.read", "db.write",
    "fs.read", "fs.write", "fs.create", "fs.delete", "net.connect", "net.listen",
    "net.resolve", "ipc.connect", "ipc.listen", "ipc.share", "remote.connect",
    "remote.listen", "proc.spawn", "proc.exit", "env.read", "time.read",
    "time.sleep", "thread.spawn", "ffi", "asm", "unsafe", "db.validate",
    "db.append", "db.enqueue", "thread.atomic"
};

_Static_assert(EFFECT_COUNT == sizeof(names) / sizeof(*names) && EFFECT_COUNT <= 32, "effect table");

const char *effect_name(unsigned index) {
    return index < EFFECT_COUNT ? names[index] : NULL;
}

unsigned effect_mask(Token *family, Token *member) {
    if (!member && is(family, "none")) return 0;
    unsigned mask = 0;
    for (unsigned i = 0; i < EFFECT_COUNT; ++i) {
        const char *name = names[i];
        if (!member && is(family, name)) return 1u << i;
        if (!member || strncmp(name, family->text, family->length) || name[family->length] != '.') continue;
        if (is(member, "*") || is(member, name + family->length + 1)) mask |= 1u << i;
    }
    if (!mask) error(family, "unknown effect '%s%s%s'", family->text, member ? "." : "", member ? member->text : "");
    return mask;
}

unsigned direct_effect(Instruction *op) {
    if (op->op == INVOKE) return 0;
    unsigned effect = 0;
    if (op->op == THREAD_START || op->op == PAR_FOR || (op->op == SCHED_OPEN && op->imm))
        effect |= 1u << EFFECT_THREAD;
    if (op->op == PRINT || op->op == DISPLAY) effect |= 1u << EFFECT_WRITE;
    if (op->op == INPUT || op->op == INPUT_INT) effect |= 1u << EFFECT_READ;
    if (op->op == DB_READ || op->op == DB_OPEN) effect |= 1u << EFFECT_DB_READ;
    if (op->op == DB_PROTECT) effect |= 1u << EFFECT_DB_VALIDATE;
    if (op->op == DB_WRITE || op->op == DB_COMMIT) effect |= 1u << EFFECT_DB_WRITE;
    if (op->op == ATOMIC_OP) effect |= 1u << EFFECT_ATOMIC;
    if (op->op == RANDOM_VALUE) effect |= 1u << EFFECT_RANDOM;
    if (op->op == TIME_SLOT) effect |= 1u << (op->imm == HOST_SLEEP ? EFFECT_SLEEP : EFFECT_TIME);
    if (op->op == TRIAL) {
        TrialAction action = op->trial->action;
        if (action == DRAW_RANDOM || action == DRAW_FAULT) effect |= 1u << EFFECT_RANDOM;
        if (action == SIM_NOW || action == SIM_MONOTONIC) effect |= 1u << EFFECT_TIME;
        if (action == SIM_SLEEP) effect |= 1u << EFFECT_SLEEP;
        if (action == SIM_OUTPUT) effect |= 1u << EFFECT_WRITE;
    }
    if (op->op != FAIL && (op->reasons & (1u << E_MEMORY))) effect |= 1u << EFFECT_ALLOC;
    if (op->reasons & PANIC_MASK & ~op->handled) effect |= 1u << EFFECT_PANIC;
    return effect;
}

static _Noreturn void discarded(Token *site, Token *name) {
    error(site, "unused result of effect-free call '%s', use '_ =' to discard it", name->text);
}

void record_discard(Node *call, Instruction *first) {
    Token *name = call->kind == METHOD ? call->name : call->a->token;
    Instruction *candidate = NULL;
    for (Instruction *op = first; op; op = op->next) {
        if (op->token != call->token && op->token != name) continue;
        unsigned effects = direct_effect(op);
        if (op->op == POP || op->op == REMOVE || op->op == TABLE_CLEAR || op->writes_receiver ||
            (op->op == INVOKE && op->callee->pointers && op->callee->pointers->writes) ||
            (effects & ~(1u << EFFECT_PANIC))) return;
        if (op->op == INVOKE || effects) candidate = op;
    }
    if (!candidate) discarded(name, name);
    candidate->discarded = true;
}

static void check_discards(Instance *i) {
    for (Instruction *op = i->first; op; op = op->next) {
        if (!op->discarded) continue;
        unsigned effects = direct_effect(op);
        for (size_t j = 0; j < target_count(op); ++j) effects |= target_at(op, j)->effects;
        if (!effects) discarded(op->token, op->callee ? op->callee->function->name : op->token);
    }
}

static void check_bound(Instance *i, Function *f) {
    Constraint *bound = f->constraint;
    if (!bound || !bound->effects) return;
    Unhandled *u = i->unhandled;
    if (u && u->via)
        error(u->site, "operation '%s' via '%s' is not handled inside '%s' and exceeds its declared bound",
              u->operation->text, u->via->name->text, f->name->text);
    if (u) error(u->site, "operation '%s' is not handled inside '%s' and exceeds its declared bound",
                 u->operation->text, f->name->text);
    if (!bound->allowed && i->pointers && i->pointers->writes)
        error(f->name, "write through a pointer parameter exceeds the pure bound of '%s'", f->name->text);
    unsigned illegal = i->effects & ~bound->allowed;
    if (!illegal) return;
    for (Instruction *op = i->first; op; op = op->next) {
        unsigned direct = direct_effect(op) & illegal;
        if (direct) error(op->token, "effect '%s' exceeds the declared bound of '%s'",
                          effect_name((unsigned)__builtin_ctz(direct)), f->name->text);
        for (size_t j = 0; j < target_count(op); ++j) {
            Instance *child = target_at(op, j);
            unsigned indirect = child->effects & illegal;
            if (indirect) error(op->token, "effect '%s' via '%s' exceeds the declared bound of '%s'",
                                effect_name((unsigned)__builtin_ctz(indirect)),
                                child->function->name->text, f->name->text);
        }
    }
    error(i->function->name, "effect '%s' exceeds the declared bound of '%s'",
          effect_name((unsigned)__builtin_ctz(illegal)), f->name->text);
}

void check_effects(Program *p) {
    for (Instance *i = p->instances; i; i = i->next) check_bound(i, i->function);
    for (Dispatch *d = p->dispatches; d; d = d->next)
        for (size_t j = 0; j < d->count; ++j) check_bound(d->targets[j], d->contract);
    for (Instance *i = p->instances; i; i = i->next) check_discards(i);
}
