#include "check.h"
#include "query.h"
#include "sim_actions.h"
#include <stdlib.h>
#include <string.h>

static int by_name(const void *left, const void *right) {
    AtomicCell *const *a = left, *const *b = right;
    return strcmp((*a)->name->text, (*b)->name->text);
}

AtomicCell *global_atomic(Module *module, Token *name) {
    size_t first = 0, last = module->atomic_count;
    while (first < last) {
        size_t mid = first + (last - first) / 2;
        AtomicCell *cell = module->atomic_names[mid];
        int order = strcmp(name->text, cell->name->text);
        if (!order) return cell;
        if (order < 0) last = mid;
        else first = mid + 1;
    }
    return NULL;
}

void prepare_atomics(Program *program) {
    for (Module *m = program->modules; m; m = m->next) {
        if (!m->atomics) continue;
        m->atomic_count = 0;
        for (AtomicCell *cell = m->atomics; cell; cell = cell->next) ++m->atomic_count;
        m->atomic_names = allocate(m->atomic_count * sizeof(AtomicCell *));
        size_t index = 0;
        for (AtomicCell *cell = m->atomics; cell; cell = cell->next) {
            Token *name = cell->name;
            if (type_name(name->text) || find_record(m, name) || find_type_rule(m, name))
                error(name, "atomic name conflicts with a type");
            if (cell->value) {
                if (!literal(cell->value)) error(name, "a global atomic needs a literal initializer");
                Literal value = parse_literal(cell->value, cell->type, UNKNOWN);
                if (value.type != cell->type) error(name, "expected an initializer of type %s", type_string(cell->type));
                cell->initial = value.bits;
            }
            m->atomic_names[index++] = cell;
        }
        qsort(m->atomic_names, m->atomic_count, sizeof(AtomicCell *), by_name);
        for (size_t j = 1; j < m->atomic_count; ++j) {
            Token *name = m->atomic_names[j]->name;
            if (is(name, m->atomic_names[j - 1]->name->text)) error(name, "duplicate atomic '%s'", name->text);
        }
        for (Function *f = m->functions; f; f = f->next)
            if (!f->receiver && !f->test && global_atomic(m, f->name))
                error(f->name, "atomic name conflicts with a function");
        for (Import *i = m->imports; i; i = i->next)
            if (global_atomic(m, i->alias)) error(i->alias, "atomic name conflicts with an import");
    }
}

void layout_atomics(Program *program) {
    bool present = false;
    for (Module *m = program->modules; m && !present; m = m->next) present = m->atomics != NULL;
    if (!present) return;
    for (Instance *i = program->instances; i; i = i->next) {
        if (!i->retained && !i->used) continue;
        for (Instruction *op = i->first; op; op = op->next) {
            if ((op->op != ATOMIC_OP && op->op != ATOMIC_ADDRESS) || !op->cell) continue;
            op->cell->retained |= i->retained;
            op->cell->used |= i->used;
        }
    }
    unsigned size = 0;
    for (unsigned bytes = 8; bytes; bytes >>= 1) {
        for (Module *m = program->modules; m; m = m->next) {
            for (AtomicCell *cell = m->atomics; cell; cell = cell->next) {
                if ((cell->type == BOOL ? 1 : width(cell->type) / 8) != bytes) continue;
                if (!m->dependency && !program->library && !program->testing) cell->retained = true;
                if (!cell->retained) continue;
                if (program->library) unsupported(cell->name, "a library global atomic");
                if (size > (128u << 20) - bytes) error(cell->name, "global storage limit exceeded");
                cell->offset = size;
                size += bytes;
            }
        }
    }
    program->global_bytes = (size + 7) & ~7u;
}

void declare_atomic(Check *s, Node *n) {
    Ref init = n->a ? value(s, n->a, n->type) : constant(s, n->name, n->type, 0);
    int slot = slots(s, n->name, 1);
    Variable *v = declare(s, n->name, reference(slot, n->type), true);
    v->atomic = n->type;
    emit(s, n->name, COPY, slot, init.slot, 0, n->type);
    emit(s, n->name, WRITE_BINDING, slot, 0, 0, 0);
}

static void read_atomic(Check *s, Token *site, Variable *v) {
    v->used = true;
    if (s->program->querying) query_local(s->instance, site, v->name, v->ref.type, 0);
    emit(s, site, READ_BINDING, 0, v->ref.slot, 0, 0);
}

Ref atomic_argument(Check *s, Node *arg, Type type) {
    if (s->comptime_budget || s->unevaluated || pure_clause(s))
        error(arg->token, "an atomic borrow needs an executable body");
    bool address = arg->kind == ADDRESS_OF;
    if (address ? !arg->name : arg->kind != IDENT) error(arg->token, "expected an atomic address");
    Token *name = address ? arg->name : arg->token;
    Variable *v = lookup(s, name, false);
    AtomicCell *cell = v ? NULL : global_atomic(s->module, name);
    if (!cell && (!v || !v->atomic)) error(name, "expected an atomic address");
    bool indirect = v && v->ref.type == ATOMIC_REF;
    if (indirect == address)
        error(name, indirect ? "cannot take the address of an atomic pointer" : "use '&' to borrow an atomic");
    if ((v ? v->atomic : cell->type) != type)
        error(name, "expected a pointer to atomic %s", type_string(type));
    if (v) read_atomic(s, name, v);
    else query_reference(s->program, s->instance, name, cell->name, cell->type);
    if (indirect) return v->ref;
    int slot = slots(s, name, 1);
    Instruction *op = emit(s, name, ATOMIC_ADDRESS, slot, 0, 0, type);
    op->c = v ? v->ref.slot : 0;
    op->cell = cell;
    return (Ref){.slot = slot, .type = ATOMIC_REF, .stack_atomic = v != NULL};
}

static AtomicAction named_action(Token *t) {
    if (is(t, "load")) return ATOM_LOAD;
    if (is(t, "store")) return ATOM_STORE;
    if (is(t, "add")) return ATOM_ADD;
    if (is(t, "sub")) return ATOM_SUB;
    if (is(t, "fetch_add")) return ATOM_FETCH_ADD;
    if (is(t, "fetch_sub")) return ATOM_FETCH_SUB;
    if (is(t, "swap")) return ATOM_SWAP;
    if (is(t, "compare_swap") || is(t, "cas")) return ATOM_CAS;
    error(t, "unknown atomic operation '%s'", t->text);
}

static bool atomic_arithmetic(AtomicAction action) {
    return action >= ATOM_ADD && action <= ATOM_FETCH_SUB;
}

AtomicAction atomic_action(Token *name, Type type) {
    AtomicAction action = named_action(name);
    if (atomic_arithmetic(action) && type == BOOL) error(name, "atomic arithmetic needs an integer");
    return action;
}

unsigned atomic_arity(AtomicAction action) {
    return action == ATOM_LOAD ? 0 : action == ATOM_CAS ? 2 : 1;
}

Type atomic_result(AtomicAction action, Type type) {
    return action == ATOM_STORE ? VOID : action == ATOM_CAS ? BOOL : type;
}

bool atomic_can_overflow(AtomicAction action, Type type) {
    return atomic_arithmetic(action) && !(type & WRAP);
}

AtomicOrder atomic_order(Node *arg, AtomicAction op) {
    if (!arg) return SEQUENTIAL;
    Token *site = arg->token;
    if (arg->next || (arg->name && !is(arg->name, "order")) || arg->a->kind != IDENT)
        error(site, "expected one atomic memory order");
    Token *order = arg->a->token;
    if (is(order, "seq_cst")) return SEQUENTIAL;
    if (is(order, "relaxed")) return RELAXED;
    if (is(order, "acquire") && op != ATOM_STORE) return ACQUIRE_ORDER;
    if (is(order, "release") && op != ATOM_LOAD) return RELEASE_ORDER;
    if (is(order, "acq_rel") && op != ATOM_LOAD && op != ATOM_STORE) return ACQUIRE_RELEASE;
    error(order, "invalid memory order '%s' for this atomic operation", order->text);
}

void store_handler_state(Check *s, Token *site, AtomicCell *cell, Ref value) {
    if (s->comptime_budget || s->unevaluated || pure_clause(s))
        error(site, "installing handler state needs an executable body");
    value = convert(s, site, value, cell->type, false);
    Instruction *ins = emit(s, site, ATOMIC_OP, 0, value.slot, 0, cell->type | (ATOM_STORE << 8) | (RELAXED << 16));
    ins->cell = cell;
}

Ref atomic_method(Check *s, Node *n, Variable *v, AtomicCell *cell) {
    Token *site = n->name;
    if (s->comptime_budget || s->unevaluated || pure_clause(s))
        error(site, "an atomic operation needs an executable body");
    bool indirect = v && v->ref.type == ATOMIC_REF;
    if (indirect != is(n->token, "->"))
        error(site, indirect ? "use '->' on an atomic pointer" : "use '.' on an atomic cell");
    Type type = v ? v->atomic : cell->type;
    AtomicAction op = atomic_action(site, type);
    if (v) read_atomic(s, n->a->token, v);
    else query_reference(s->program, s->instance, n->a->token, cell->name, cell->type);
    unsigned arity = atomic_arity(op);
    Node *arg = n->b;
    Ref args[2] = {0};
    for (unsigned j = 0; j < arity; ++j) {
        if (!arg || arg->name) error(site, "'%s' expects %u positional values", site->text, arity);
        Ref item = value(s, arg->a, type);
        args[j] = j + 1 == arity ? item : snapshot(s, arg->token, item, false);
        arg = arg->next;
    }
    AtomicOrder order = atomic_order(arg, op);
    Type result = atomic_result(op, type);
    int dst = result == VOID ? 0 : slots(s, site, 1);
    simulation_atomic(s, n);
    Instruction *ins = emit(s, site, ATOMIC_OP, dst, args[0].slot, args[1].slot, type | (op << 8) | (order << 16));
    ins->c = v ? v->ref.slot : 0;
    ins->cell = cell;
    if (indirect) ins->imm |= ATOMIC_INDIRECT;
    if (atomic_can_overflow(op, type)) {
        ins->reasons = 1u << P_OVERFLOW;
        fallible(s, ins, PANIC);
    }
    return reference(dst, result);
}
