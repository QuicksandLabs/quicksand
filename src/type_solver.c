#include "type_solver.h"
#include "check.h"
#include <string.h>

enum { SOLVER_TYPES = 256, SOLVER_EDGES = 4096, SOLVER_WORK = 1 << 20 };

typedef struct {
    TypeTerm term;
    unsigned incoming, outgoing;
    uint64_t seen[SOLVER_TYPES / 64];
} TypeSlot;

typedef struct {
    TypeTermId lower, upper;
    unsigned next_in, next_out;
    Token *site;
} Bound;

struct TypeSolver {
    TypeSlot *nodes;
    Bound *edges;
    TypeStore *stores, *last_store;
    unsigned store_count;
    unsigned node_count, node_capacity, edge_count, edge_capacity, variables, work;
};

static TypeTermId shape(TypeSolver *s, TypeTermKind kind, Token *site) {
    if (s->node_count == SOLVER_TYPES) error(site, "type solver term limit reached");
    if (s->node_count == s->node_capacity) {
        unsigned capacity = s->node_capacity * 2;
        if (capacity > SOLVER_TYPES) capacity = SOLVER_TYPES;
        TypeSlot *slots = allocate(sizeof(*slots) * capacity);
        if (s->node_count) memcpy(slots, s->nodes, sizeof(*slots) * s->node_count);
        s->nodes = slots;
        s->node_capacity = capacity;
    }
    unsigned id = s->node_count++;
    s->nodes[id].term.kind = kind;
    if (kind == VARIABLE_SHAPE) s->nodes[id].term.ordinal = s->variables++;
    return id;
}

void type_require_subtype(TypeSolver *s, TypeTermId lower, TypeTermId upper, Token *site) {
    if (++s->work > SOLVER_WORK) error(site, "type solver work limit reached");
    TypeSlot *a = &s->nodes[lower], *b = &s->nodes[upper];
    uint64_t mask = UINT64_C(1) << (upper % 64);
    if (lower == upper || (a->seen[upper / 64] & mask)) return;
    if (s->edge_count == SOLVER_EDGES) error(site, "type solver constraint limit reached");
    if (s->edge_count == s->edge_capacity) {
        unsigned capacity = s->edge_capacity * 2;
        if (capacity > SOLVER_EDGES) capacity = SOLVER_EDGES;
        Bound *edges = allocate(sizeof(*edges) * capacity);
        memcpy(edges, s->edges, sizeof(*edges) * s->edge_count);
        s->edges = edges;
        s->edge_capacity = capacity;
    }
    a->seen[upper / 64] |= mask;
    unsigned edge = s->edge_count++;
    s->edges[edge] = (Bound){lower, upper, b->incoming, a->outgoing, site};
    a->outgoing = b->incoming = edge;
}

void type_require_store(TypeSolver *s, TypeTermId value, TypeTermId storage, Token *site) {
    if (++s->work > SOLVER_WORK) error(site, "type solver work limit reached");
    if (s->store_count == SOLVER_EDGES) error(site, "type solver store limit reached");
    ++s->store_count;
    TypeStore *bound = allocate(sizeof(*bound));
    *bound = (TypeStore){.edge = {value, storage}, .site = site};
    if (s->last_store) s->last_store->next = bound;
    else s->stores = bound;
    s->last_store = bound;
}

const TypeStore *type_stores(const TypeSolver *s) {
    return s->stores;
}

void type_check_stores(TypeSolver *s, bool concrete) {
    for (const TypeStore *bound = s->stores; bound; bound = bound->next) {
        Type value = type_single_atom(s, bound->edge.lower);
        Type storage = type_single_atom(s, bound->edge.upper);
        /*
         * Storage was fixed by the initializer. Checking separately avoids
         * making a later store another lower bound on the initializer's type.
         */
        if (!value || !storage) {
            if (concrete) unsupported(bound->site, "unresolved mutable storage type in principal inference");
        } else if (!implicit(value, storage)) {
            error(bound->site, "incompatible store type in algebraic inference");
        }
    }
}

void type_solve(TypeSolver *s) {
    for (unsigned i = 1; i < s->edge_count; ++i) {
        Bound bound = s->edges[i];
        TypeSlot *a = &s->nodes[bound.lower], *b = &s->nodes[bound.upper];
        if (a->term.kind == VARIABLE_SHAPE) {
            for (unsigned edge = a->incoming; edge; edge = s->edges[edge].next_in)
                type_require_subtype(s, s->edges[edge].lower, bound.upper, bound.site);
        }
        if (b->term.kind == VARIABLE_SHAPE) {
            for (unsigned edge = b->outgoing; edge; edge = s->edges[edge].next_out)
                type_require_subtype(s, bound.lower, s->edges[edge].upper, bound.site);
        }
        if (a->term.kind == VARIABLE_SHAPE || b->term.kind == VARIABLE_SHAPE) continue;
        if (a->term.kind == FUNCTION_SHAPE && b->term.kind == FUNCTION_SHAPE && a->term.count == b->term.count) {
            for (unsigned j = 0; j < a->term.count; ++j)
                type_require_subtype(s, b->term.args[j], a->term.args[j], bound.site);
            type_require_subtype(s, a->term.result, b->term.result, bound.site);
        } else if (a->term.kind == FIELD_SHAPE && b->term.kind == FIELD_SHAPE &&
                   is(a->term.field, b->term.field->text)) {
            type_require_subtype(s, a->term.result, b->term.result, bound.site);
        } else if (a->term.kind == RECORD_SHAPE && b->term.kind == FIELD_SHAPE) {
            bool found = false;
            for (unsigned j = 0; j < a->term.count; ++j) {
                const TypeTerm *field = type_term(s, a->term.args[j]);
                if (!is(field->field, b->term.field->text)) continue;
                type_require_subtype(s, field->result, b->term.result, bound.site);
                found = true;
                break;
            }
            if (!found) error(bound.site, "algebraic inference requires field '%s'", b->term.field->text);
        } else if (a->term.kind != ATOM_SHAPE || b->term.kind != ATOM_SHAPE ||
                   a->term.atom != b->term.atom) {
            error(bound.site, "incompatible types in algebraic inference");
        }
    }
}

TypeSolver *type_solver_reserved(unsigned terms, unsigned edges) {
    if (terms < 8) terms = 8;
    if (edges < 8) edges = 8;
    if (terms > SOLVER_TYPES || edges > SOLVER_EDGES) fatal("invalid type solver reservation");
    TypeSolver *s = allocate(sizeof(*s) + terms * sizeof(TypeSlot) + edges * sizeof(Bound));
    s->node_capacity = terms;
    s->edge_capacity = edges;
    s->nodes = (TypeSlot *)(s + 1);
    s->edges = (Bound *)(s->nodes + terms);
    s->edge_count = 1;
    type_atom(s, BOOL, NULL);
    return s;
}

TypeSolver *type_solver(void) {
    return type_solver_reserved(8, 8);
}

TypeTermId type_variable(TypeSolver *s, Token *site) {
    return shape(s, VARIABLE_SHAPE, site);
}

TypeTermId type_boolean(void) {
    return 0;
}

TypeTermId type_atom(TypeSolver *s, Type atom, Token *site) {
    for (TypeTermId id = 0; id < s->node_count; ++id)
        if (s->nodes[id].term.kind == ATOM_SHAPE && s->nodes[id].term.atom == atom) return id;
    TypeTermId id = shape(s, ATOM_SHAPE, site);
    s->nodes[id].term.atom = atom;
    return id;
}

TypeTermId type_function(TypeSolver *s, const TypeTermId *args, unsigned count, TypeTermId result, Token *site) {
    if (count > TYPE_SOLVER_ARGUMENTS) error(site, "type solver argument limit reached");
    TypeTermId id = shape(s, FUNCTION_SHAPE, site);
    TypeTerm *t = &s->nodes[id].term;
    t->count = count;
    t->result = result;
    for (unsigned j = 0; j < count; ++j) t->args[j] = args[j];
    return id;
}

TypeTermId type_field(TypeSolver *s, Token *name, TypeTermId result) {
    TypeTermId id = shape(s, FIELD_SHAPE, name);
    TypeTerm *t = &s->nodes[id].term;
    t->field = name;
    t->result = result;
    return id;
}

TypeTermId type_record(TypeSolver *s, const TypeTermId *fields, unsigned count, Token *site) {
    if (count > TYPE_SOLVER_ARGUMENTS) error(site, "type solver field limit reached");
    TypeTermId id = shape(s, RECORD_SHAPE, site);
    TypeTerm *term = &s->nodes[id].term;
    term->count = count;
    for (unsigned j = 0; j < count; ++j) term->args[j] = fields[j];
    return id;
}

TypeAtomSet type_atom_set(Type atom) {
    _Static_assert(F64 - BOOL < 32, "primitive type set fits its representation");
    return atom >= BOOL && atom <= F64 ? (TypeAtomSet)1 << (atom - BOOL) : 0;
}

Type type_atom_singleton(TypeAtomSet atoms) {
    if (!atoms || (atoms & (atoms - 1))) return UNKNOWN;
    return (Type)__builtin_ctz(atoms) + BOOL;
}

Type type_single_atom(const TypeSolver *s, TypeTermId id) {
    const TypeSlot *slot = &s->nodes[id];
    if (slot->term.kind == ATOM_SHAPE) return slot->term.atom;
    if (slot->term.kind != VARIABLE_SHAPE) return UNKNOWN;
    Type result = UNKNOWN;
    for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in) {
        const TypeTerm *lower = type_term(s, s->edges[edge].lower);
        if (lower->kind == VARIABLE_SHAPE) continue;
        if (lower->kind != ATOM_SHAPE || (result && result != lower->atom)) return UNKNOWN;
        result = lower->atom;
    }
    return result;
}

bool type_result_seeded(const TypeSolver *s, TypeTermId result, const TypeTermId *inputs, unsigned count) {
    const TypeSlot *slot = &s->nodes[result];
    if (slot->term.kind != VARIABLE_SHAPE) return true;
    for (unsigned j = 0; j < count; ++j) {
        if (inputs[j] == result ||
            (s->nodes[inputs[j]].seen[result / 64] & (UINT64_C(1) << (result % 64)))) return true;
    }
    for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in)
        if (s->nodes[s->edges[edge].lower].term.kind != VARIABLE_SHAPE) return true;
    return false;
}

const TypeTerm *type_term(const TypeSolver *s, TypeTermId id) {
    return &s->nodes[id].term;
}

unsigned type_edge_count(const TypeSolver *s) {
    return s->edge_count - 1;
}

TypeEdge type_edge(const TypeSolver *s, unsigned index) {
    const Bound *edge = &s->edges[index + 1];
    return (TypeEdge){edge->lower, edge->upper};
}
