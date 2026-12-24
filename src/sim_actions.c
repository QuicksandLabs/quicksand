#include "sim_actions.h"
#include "unit.h"
#include "context.h"
#include "effects.h"

bool simulation_active(Check *s) {
    Binding *binding = context_binding(s, SCHED_SLOT);
    return binding && binding->simulated_threads;
}

static TrialSite *action(Check *s, Node *n, Token *name, TrialAction kind, Type type, int dst, int a, int b) {
    if (pure_clause(s)) error(n->token, "a simulation choice requires an effectful expression");
    TrialSite *site = allocate(sizeof(*site));
    *site = (TrialSite){.node = n, .name = name, .owner = s->instance, .type = type, .action = kind};
    Instruction *op = emit(s, n->token, TRIAL, dst, a, b, type);
    op->trial = site;
    return site;
}

void simulation_atomic(Check *s, Node *n) {
    Binding *b = context_binding(s, SCHED_SLOT);
    if (b && b->interleave_atomics) action(s, n, n->name, SIM_STEP, VOID, 0, 0, 0);
}

void output_part(Check *s, Token *site, Ref piece, bool end) {
    if (!simulation_active(s)) {
        uint64_t info = end ? STR | END_PRINT : piece.type;
        fallible(s, emit(s, site, PRINT, 0, piece.slot, 0, info), ERROR);
        return;
    }
    if (wide_string(piece.type)) piece = transcode(s, site, piece, UTF8 | (piece.type & TAINT));
    else if (!string(piece.type)) piece = format_value(s, site, piece);
    Node *n = allocate(sizeof(Node));
    n->token = site;
    action(s, n, site, SIM_OUTPUT, VOID, 0, piece.slot, 0)->flags = end;
}

Ref simulation_random(Check *s, Node *n) {
    int dst = slots(s, n->token, 2);
    Token *name = n->kind == METHOD ? n->name : n->a->token;
    TrialSite *site = action(s, n, name, DRAW_RANDOM, I32, dst, 0, 0);
    site->low = trial_order(I32, -negative_limit(I32));
    site->high = trial_order(I32, maximum(I32));
    return reference(dst, I32);
}

Token *simulation_fault_name(Node *n, uint64_t *threshold) {
    Node *argument = n->b;
    if (!argument || argument->name || argument->a->kind != LITERAL || argument->a->token->kind != STRING ||
        !argument->next || argument->next->name || argument->next->next)
        error(n->token, "expected chaos(\"name\", probability)");
    Token *name = argument->a->token;
    if (!name->length || name->length > 255) error(name, "a fault name requires 1 to 255 bytes");
    parse_literal(argument->a, UTF8, UNKNOWN);
    for (unsigned j = 0; j < name->length; ++j) {
        unsigned char c = (unsigned char)name->text[j];
        if (c < 32 || c == 127) error(name, "control byte in fault name");
    }
    Node *chance = argument->next->a;
    if (chance->kind != LITERAL || chance->name || (chance->token->kind != NUMBER && chance->token->kind != REAL))
        error(chance->token, "a fault requires a literal probability in [0, 1]");
    double p = real_bits(parse_literal(chance, F64, UNKNOWN).bits);
    if (!(p >= 0.0 && p <= 1.0)) error(chance->token, "a fault probability must be in [0, 1]");
    *threshold = (uint64_t)(p * 0x1p63);
    return name;
}

bool simulation_excluded(Check *s, Node *n) {
    if (n->kind != CALL || n->a->kind != IDENT || !is(n->a->token, "chaos") ||
        resolve(s->module, n->a->token) || simulation_active(s)) return false;
    for (Import *i = s->module->imports; i; i = i->next)
        if (!i->qualified && is(i->alias, "chaos")) return false;
    uint64_t threshold;
    simulation_fault_name(n, &threshold);
    return true;
}

Ref simulation_fault(Check *s, Node *n) {
    uint64_t threshold;
    Token *name = simulation_fault_name(n, &threshold);
    if (!simulation_active(s)) return constant(s, n->token, BOOL, 0);
    Digest d = digest(name->text, name->length);
    uint64_t hash;
    memcpy(&hash, d.bytes, sizeof(hash));
    int dst = slots(s, n->token, 2);
    Ref chance = constant(s, n->token, U64, threshold);
    Ref label = constant(s, n->token, U64, hash);
    TrialSite *site = action(s, n, name, DRAW_FAULT, BOOL, dst, chance.slot, label.slot);
    site->low = threshold;
    site->high = hash;
    return reference(dst, BOOL);
}

Ref time_call(Check *s, Node *n, Token *name) {
    bool delay = is(name, "sleep");
    if (pure_clause(s)) error(name, "a clock operation requires an effectful expression");
    if (delay ? !n->b || n->b->name || n->b->next : n->b != NULL)
        error(name, "%s", delay ? "sleep expects one duration" : "clock reading takes no arguments");
    if (!delay && !is(name, "now") && !is(name, "monotonic")) error(name, "unknown clock operation");
    bool simulated = simulation_active(s);
    int duration = delay ? value(s, n->b->a, duration_type(s->program, name)).slot : 0;
    int dst = delay ? 0 : slots(s, name, simulated ? 2 : 1);
    if (s->context) charge_work(s, n->token);
    if (simulated) {
        TrialAction kind = delay ? SIM_SLEEP : is(name, "now") ? SIM_NOW : SIM_MONOTONIC;
        action(s, n, name, kind, delay ? VOID : I64, dst, duration, 0);
        if (delay) {
            Instruction *op = s->instance->last;
            op->reasons = 1u << P_OVERFLOW;
            fallible(s, op, PANIC);
        }
    } else {
        unsigned kind = delay ? HOST_SLEEP : is(name, "now") ? HOST_NOW : HOST_MONOTONIC;
        Instruction *op = emit(s, n->token, TIME_SLOT, dst, duration, 0, kind);
        op->reasons = (1u << E_DENIED) | (1u << P_OVERFLOW);
        fallible(s, op, ERROR | PANIC);
    }
    return reference(dst, delay ? VOID : instant_type(s->program, name));
}

static unsigned local_effects(void) {
    return (1u << EFFECT_ALLOC) | (1u << EFFECT_PANIC) | (1u << EFFECT_ATOMIC);
}

static unsigned virtual_effects(void) {
    return (1u << EFFECT_RANDOM) | (1u << EFFECT_TIME) | (1u << EFFECT_SLEEP) |
           (1u << EFFECT_WRITE) | (1u << EFFECT_THREAD);
}

bool trial_isolated(Instance *i) {
    return !(i->effects & ~(local_effects() | (sim_threads(i) ? virtual_effects() : 0)));
}

void simulation_validate(Instance *i) {
    if (!sim_threads(i)) return;
    unsigned unsupported_effects = i->effects & ~(local_effects() | virtual_effects());
    if (unsupported_effects) {
        unsigned index = (unsigned)__builtin_ctz(unsupported_effects);
        error(i->function->name, "simulation has no model for effect '%s'", effect_name(index));
    }
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op == TIME_SLOT || op->op == RANDOM_VALUE)
            error(op->token, "simulation requires a virtual clock and seeded randomness");
        if (op->op == PRINT || op->op == DISPLAY) error(op->token, "simulation cannot write to the host output");
        if (op->op == PAR_FOR || (op->op == SCHED_OPEN && op->imm))
            error(op->token, "simulation has no model for parallel worker pools");
    }
}
