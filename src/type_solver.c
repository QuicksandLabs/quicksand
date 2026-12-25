#include "type_solver.h"
#include "rows.h"
#include "context_db.h"
#include "native_ops.h"
#include "type_relation_bits.h"
#include "type_relation_sparse.h"
#include "principal_effects.h"
#include "principal.h"
#include "principal_spread.h"
#include "sample_layout.h"
#include "check.h"
#include "effects.h"
#include "quantity.h"
#include "links.h"
#include "numeric.h"
#include <string.h>
#include <stdlib.h>

// The inline relation remains small; only large graphs acquire a sparse
// edge index. Keep an explicit resource ceiling rather than a 512-term
// accidental language subset.
enum { SOLVER_TYPES = 32768, SOLVER_EDGES = 131072, SOLVER_WORK = 1 << 22 };

typedef struct {
    TypeTerm term;
    const TypeOperation *producer;
    unsigned incoming, outgoing;
    uint64_t seen[TYPE_RELATION_WORDS];
} TypeSlot;

typedef struct {
    TypeTermId lower, upper;
    unsigned next_in, next_out;
    Token *site;
} Bound;

typedef struct EffectFlow {
    EffectRowId into;
    unsigned handled, replaced, replacement;
    PrincipalRoute route;
    OutcomeRow handled_payloads;
    struct EffectFlow *next;
} EffectFlow;

typedef struct {
    TypeOutcomeTerm *alternatives;
    OutcomeRow allowed, caught;
} TypedEffect;

typedef struct {
    EffectFlow *uses;
    Token *limit, *reason_limit;
    TypedEffect *typed;
    PrincipalReasons reasons;
    unsigned mask, allowed, allowed_reasons;
    bool open, signature_bound;
} EffectRow;

typedef struct TypeDefault {
    TypeTermId term;
    Type atom;
    bool resolved;
    struct TypeDefault *next;
} TypeDefault;

typedef struct TextCapacityGuard {
    TypeTermId actual, expected;
    EffectRowId effects;
    Token *site;
    bool literal;
    struct TextCapacityGuard *next;
} TextCapacityGuard;

typedef struct DeferredApplication {
    Bound bound;
    struct DeferredApplication *next;
} DeferredApplication;

typedef struct PayloadBinding {
    EffectRowId row;
    TypeTermId term;
    unsigned family, named;
    OutcomeRow patterns;
    Token *site;
    unsigned hidden;
    bool typed, text;
    struct PayloadBinding *next;
} PayloadBinding;

typedef struct CallableEffect {
    TypeTermId callee;
    EffectRowId row;
    struct CallableEffect *next;
} CallableEffect;

struct TypeSolver {
    TypeSlot *nodes;
    Bound *edges;
    uint64_t *sparse_edges;
    unsigned sparse_count, sparse_capacity;
    EffectRow *rows;
    CallableEffect *call_effects;
    PayloadBinding *payload_bindings;
    DeferredApplication *deferred_applications;
    unsigned row_count, row_capacity;
    TypeStore *stores, *last_store;
    TypeValueRequirement *value_requirements, *last_value_requirement;
    TypeEquality *same;
    TypeDefault *defaults;
    TextCapacityGuard *text_guards;
    ComputedSize *dimensions;
    unsigned store_count, operation_count, same_count;
    TypeOperation *operations, *last_operation;
    TypeOverloadInference overload_inference;
    void *overload_context;
    TypeCallableInference callable_inference;
    void *callable_context;
    TypeProjectionInference projection_inference;
    void *projection_context;
    TypeKeywordFallbackInference keyword_fallback_inference;
    void *keyword_fallback_context;
    TypeDatabaseInference database_inference;
    void *database_context;
    unsigned node_count, node_capacity, edge_count, edge_capacity, variables, work;
};

bool type_concrete_subtype(Type from, Type to) {
    if (pointer_type(from) && pointer_type(to))
        return pointee(from) == pointee(to) && !(from & ~to & (CONST_POINTER | OPTIONAL_POINTER));
    if ((from & TAINT) && !(to & TAINT)) return false;
    from = unqualified(from);
    to = unqualified(to);
    if (from == to || from == NEVER) return true;
    // Upcasting an already borrowed dynamic packet preserves its
    // receiver and original dispatch identity. This is not a new
    // receiver borrow or covariance of mutable collection storage.
    Record *source = record(from), *target = record(to);
    if (source && target) {
        if (source->view_of && target->view_of) return derives(source->view_of, target->view_of);
        return derives(source, target) || unnamed_tuple_target(source, target);
    }
    if (byte_string(from) && byte_string(to)) return from < to;
    if (from == F32 && to == F64) return true;
    if (!integer(from)) return false;
    if (floating(to)) return !(from & WRAP) && width(from) <= (to == F32 ? 24u : 53u);
    if (!integer(to) || ((from ^ to) & WRAP)) return false;
    if (!unsigned_type(from) && unsigned_type(to)) return false;
    return width(from) < width(to);
}

/*
 * Materialize the least concrete representation supported by the language.
 * Keep the language's order-sensitive conversion and diagnostic policy here:
 * a symbolic union may exist even when this ABI boundary has no representation.
 */
Type type_concrete_join(Type a, Type b, Token *where) {
    if (pointer_type(a) && pointer_type(b) && ((a ^ b) & INDEX_POINTER))
        error(where, "cannot combine indexed and direct pointer results");
    if (!a || a == NEVER) return b;
    if (!b || b == NEVER) return a;
    if ((a | b) & TAINT) return type_concrete_join(a & ~TAINT, b & ~TAINT, where) | TAINT;
    if (string(a) && string(b) && (text_view_type(a) || text_view_type(b))) {
        Type common = type_concrete_join(whole_text_type(a), whole_text_type(b), where);
        return immutable_text_type(common);
    }
    if (type_concrete_subtype(a, b)) return b;
    if (type_concrete_subtype(b, a)) return a;
    if (record(a) && record(a)->refinement) return type_concrete_join(record(a)->fields[0].type, b, where);
    if (record(b) && record(b)->refinement) return type_concrete_join(a, record(b)->fields[0].type, where);
    if (integer(a) && integer(b)) {
        for (Type t = I8; t <= U64; ++t) {
            Type candidate = t | (a & WRAP);
            if (type_concrete_subtype(a, candidate) && type_concrete_subtype(b, candidate)) return candidate;
        }
    }
    if ((floating(a) || floating(b)) && type_concrete_subtype(a, F64) && type_concrete_subtype(b, F64)) return F64;
    if (record(a) && record(b) && record(a)->callable && record(b)->callable)
        error(where, "choosing between function values at run time needs a declared function type, "
                     "such as fn(int) -> int f = a if c else b");
    if (record(a) && record(b) && record(a)->worker && record(b)->worker)
        error(where, "thread handles belong to different worker specializations");
    error(where, "incompatible types %s and %s, use an explicit cast", type_string(a), type_string(b));
}

Type type_scalar_result(Operator op, Type operands) {
    bool boolean = unqualified(operands) == BOOL;
    bool numeric = integer(operands) || floating(operands);
    if (op >= EQ && op <= GE)
        return numeric || (boolean && (op == EQ || op == NE)) ? BOOL | (operands & TAINT) : UNKNOWN;
    if (op == NOT) return boolean ? operands : UNKNOWN;
    if (!numeric || (floating(operands) && ((op >= LEFT && op <= BIT_XOR) || op == INVERT)))
        return UNKNOWN;
    if (op == DIV && integer(operands)) return (width(operands) <= 16 ? F32 : F64) | (operands & TAINT);
    return operands;
}

void type_add_lower_bound(TypeBounds *bounds, Type lower, Token *site) {
    bounds->representation = type_concrete_join(bounds->representation, lower, site);
}

/* A successfully solved principal result is the representation choice,
 * not another candidate for the lowering pass to join. Validate each
 * lowered return against that choice. Only physical indexed-pointer
 * addressing is resolved from the checked borrow origins. */
Type type_validate_principal_return(Type principal, Type actual, Type previous, Token *site) {
    if (pointer_type(principal) && pointer_type(actual)) {
        if (previous && ((previous ^ actual) & INDEX_POINTER))
            error(site, "cannot combine indexed and direct pointer results");
        principal = (principal & ~INDEX_POINTER) | (actual & INDEX_POINTER);
    }
    Record *refined = record(actual);
    if (refined && refined->refinement && record(principal) != refined)
        actual = refined->fields[0].type | (actual & TAINT);
    bool fits;
    if (string(principal) && string(actual)) {
        fits = (!text_view_type(actual) || text_view_type(principal)) &&
               type_concrete_subtype(whole_text_type(actual), whole_text_type(principal));
    } else fits = type_concrete_subtype(actual, principal);
    if (!fits)
        error(site, "lowered return %s does not fit the algebraic result %s",
              type_string(actual), type_string(principal));
    return principal;
}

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

static bool solver_relation_seen(const TypeSolver *s, TypeTermId lower, TypeTermId upper) {
    if (upper < TYPE_RELATION_TERMS)
        return type_relation_seen(s->nodes[lower].seen, upper);
    if (!s->sparse_capacity) return false;
    uint64_t key = type_relation_key(lower, upper);
    size_t at = type_relation_sparse_slot(s->sparse_edges, s->sparse_capacity, key);
    return at < s->sparse_capacity && s->sparse_edges[at] == key;
}

static void solver_relation_mark(TypeSolver *s, TypeTermId lower, TypeTermId upper) {
    if (upper < TYPE_RELATION_TERMS) {
        type_relation_mark(s->nodes[lower].seen, upper);
        return;
    }
    if (!s->sparse_capacity || s->sparse_count >= s->sparse_capacity / 2) {
        unsigned capacity = s->sparse_capacity ? s->sparse_capacity * 2 : 1024;
        uint64_t *keys = allocate((size_t)capacity * sizeof(*keys));
        for (unsigned j = 0; j < s->sparse_capacity; ++j) {
            uint64_t key = s->sparse_edges[j];
            if (!key) continue;
            size_t at = type_relation_sparse_slot(keys, capacity, key);
            if (at >= capacity) fatal("invalid sparse type relation growth");
            keys[at] = key;
        }
        s->sparse_edges = keys;
        s->sparse_capacity = capacity;
    }
    uint64_t key = type_relation_key(lower, upper);
    size_t at = type_relation_sparse_slot(s->sparse_edges, s->sparse_capacity, key);
    if (at >= s->sparse_capacity) fatal("invalid sparse type relation insertion");
    if (!s->sparse_edges[at]) {
        s->sparse_edges[at] = key;
        ++s->sparse_count;
    }
}

void type_require_subtype(TypeSolver *s, TypeTermId lower, TypeTermId upper, Token *site) {
    if (++s->work > SOLVER_WORK) error(site, "type solver work limit reached");
    TypeSlot *a = &s->nodes[lower], *b = &s->nodes[upper];
    if (lower == upper || solver_relation_seen(s, lower, upper)) return;
    if (s->edge_count == SOLVER_EDGES) error(site, "type solver constraint limit reached");
    if (s->edge_count == s->edge_capacity) {
        unsigned capacity = s->edge_capacity * 2;
        if (capacity > SOLVER_EDGES) capacity = SOLVER_EDGES;
        Bound *edges = allocate(sizeof(*edges) * capacity);
        memcpy(edges, s->edges, sizeof(*edges) * s->edge_count);
        s->edges = edges;
        s->edge_capacity = capacity;
    }
    solver_relation_mark(s, lower, upper);
    unsigned edge = s->edge_count++;
    s->edges[edge] = (Bound){lower, upper, b->incoming, a->outgoing, site};
    a->outgoing = b->incoming = edge;
}

void type_require_same(TypeSolver *s, TypeTermId left, TypeTermId right, Token *site) {
    if (left == right) return;
    if (++s->work > SOLVER_WORK || s->same_count == SOLVER_EDGES)
        error(site, "type solver equality limit reached");
    ++s->same_count;
    TypeEquality *bound = allocate(sizeof(*bound));
    *bound = (TypeEquality){.edge = {left, right}, .site = site, .next = s->same};
    s->same = bound;
    type_require_subtype(s, left, right, site);
    type_require_subtype(s, right, left, site);
}

/* A literal supplies a representation only if surrounding constraints
   have not supplied one. Keep this out of the lower-bound relation until
   those constraints have propagated; otherwise a default could widen a
   contextually typed generic argument. */
void type_default_atom(TypeSolver *s, TypeTermId term, Type atom) {
    TypeDefault *entry = allocate(sizeof(*entry));
    *entry = (TypeDefault){.term = term, .atom = atom, .next = s->defaults};
    s->defaults = entry;
}

void type_require_type_list(TypeSolver *s, TypeTermId value, const TypeRule *rule, Token *site) {
    TypeTermId expected = shape(s, TYPE_LIST_SHAPE, site);
    s->nodes[expected].term.rule = rule;
    type_require_subtype(s, value, expected, site);
}

void type_require_nominal_interface(TypeSolver *s, TypeTermId value, const TypeRule *rule, Token *site) {
    if (rule->kind != EXPLICIT_INTERFACE && rule->kind != SEALED_INTERFACE)
        fatal("nominal interface constraint requires a nominal rule");
    TypeTermId expected = shape(s, NOMINAL_INTERFACE_SHAPE, site);
    s->nodes[expected].term.rule = rule;
    type_require_subtype(s, value, expected, site);
}

void type_check_rules(TypeSolver *s, bool concrete) {
    for (unsigned i = 1; i < s->edge_count; ++i) {
        const Bound *bound = &s->edges[i];
        const TypeTerm *expected = type_term(s, bound->upper);
        bool nominal = expected->kind == NOMINAL_INTERFACE_SHAPE;
        if (!nominal && expected->kind != TYPE_LIST_SHAPE) continue;
        Type type = type_single_atom(s, bound->lower);
        if (!type) {
            if (concrete) unsupported(bound->site, nominal ?
                "an unresolved nominal interface bound in principal inference" :
                "an unresolved type-list bound in principal inference");
        } else if (type != NEVER) {
            if (nominal) {
                Record *r = record(type);
                if (r && (r->capability || r->view_of)) error(bound->site, "cannot inspect an opaque or borrowed value");
                if (!declares_interface(r, expected->rule))
                    error(bound->site, "%s must declare implements %s", type_string(type), expected->rule->name->text);
            } else if (!type_list_accepts(expected->rule, type)) {
                error(bound->site, "%s is not accepted by type list %s", type_string(type),
                      expected->rule->name->text);
            }
        }
    }
}

void type_require_storage(TypeSolver *s, TypeTermId value, TypeTermId storage, Token *site, TypeStoreKind kind) {
    if (++s->work > SOLVER_WORK) error(site, "type solver work limit reached");
    if (s->store_count == SOLVER_EDGES) error(site, "type solver store limit reached");
    ++s->store_count;
    TypeStore *bound = allocate(sizeof(*bound));
    *bound = (TypeStore){.edge = {value, storage}, .site = site, .kind = kind};
    if (s->last_store) s->last_store->next = bound;
    else s->stores = bound;
    s->last_store = bound;
}

void type_require_store(TypeSolver *s, TypeTermId value, TypeTermId storage, Token *site) {
    type_require_storage(s, value, storage, site, STORE_CONVERTIBLE);
}

static void require_index_key(TypeSolver *s, TypeTermId key, TypeTermId storage, EffectRowId effects, Token *site) {
    type_require_store(s, key, storage, site);
    s->last_store->latent_row_plus_one = effects + 1;
}

const TypeStore *type_stores(const TypeSolver *s) {
    return s->stores;
}

/* These observations constrain the operand without supplying a new
 * representation. A discard excludes linear owners, while a row layout
 * requires an ordinary record/tuple list rather than a scalar collection. */
void type_require_value(TypeSolver *s, TypeTermId value, TypeValueRequirementKind kind, Token *site) {
    if (++s->work > SOLVER_WORK) error(site, "type solver work limit reached");
    TypeValueRequirement *entry = allocate(sizeof(*entry));
    *entry = (TypeValueRequirement){.value = value, .site = site, .kind = kind};
    if (s->last_value_requirement) s->last_value_requirement->next = entry;
    else s->value_requirements = entry;
    s->last_value_requirement = entry;
}

const TypeValueRequirement *type_value_requirements(const TypeSolver *s) {
    return s->value_requirements;
}

static unsigned observation_fields(Type type, bool key, Token *site, unsigned depth) {
    if (depth >= MAX_DEPTH) error(site, "observation tuple nesting limit reached");
    type = unqualified(type);
    Record *r = record(type);
    if (r && r->tuple) {
        unsigned count = 0;
        for (int j = 0; j < r->count && count <= SAMPLE_FIELDS; ++j)
            count += observation_fields(r->fields[j].type, key, site, depth + 1);
        return count;
    }
    if (sequence(type) || table_type(type)) {
        if (key) error(site, "use an explicit scalar projection for a collection grouping key");
        return 1;
    }
    if ((r && r->tag_type) || type == BOOL || integer(type) || floating(type)) return 1;
    error(site, "cannot observe %s without an explicit projection", type_string(type));
}

static void check_value_bound(TypeSolver *s, TypeTermId value, const TypeValueRequirement *entry) {
    const TypeTerm *term = type_term(s, value);
    Type concrete = type_single_atom(s, value);
    if (entry->kind == VALUE_DISCARDABLE) {
        if (term->kind == TASK_SHAPE || term->kind == THREAD_SHAPE || (concrete && linear(concrete)))
            error(entry->site, "cannot discard a linear value");
    } else if (entry->kind == VALUE_ROW_LAYOUT) {
        if ((concrete && concrete != NEVER && !row_record(concrete)) ||
            (!concrete && (term->kind == TASK_SHAPE || term->kind == THREAD_SHAPE ||
                           term->kind == GENERATOR_SHAPE || term->kind == TABLE_SHAPE ||
                           term->kind == FUNCTION_SHAPE || term->kind == RECORD_SHAPE ||
                           term->kind == TUPLE_SHAPE)))
            error(entry->site, "a layout annotation requires a list of records or tuples");
    } else if (entry->kind == VALUE_OBJECTIVE) {
        if (concrete && concrete != NEVER && !integer(unqualified(concrete)) && !floating(unqualified(concrete)))
            error(entry->site, "target expects a numeric expression");
    } else if (entry->kind == VALUE_OBSERVABLE || entry->kind == VALUE_OBSERVATION_KEY) {
        bool key = entry->kind == VALUE_OBSERVATION_KEY;
        if (concrete && concrete != NEVER) {
            unsigned count = observation_fields(concrete, key, entry->site, 0);
            if (count > SAMPLE_FIELDS - (unsigned)key)
                error(entry->site, "an observation supports at most %u fields", SAMPLE_FIELDS);
        } else if (key && (term->kind == LIST_SHAPE || term->kind == TABLE_SHAPE))
            error(entry->site, "use an explicit scalar projection for a collection grouping key");
        else if (term->kind == THREAD_SHAPE || term->kind == TASK_SHAPE ||
                 term->kind == GENERATOR_SHAPE || term->kind == FUNCTION_SHAPE)
            error(entry->site, "cannot observe this value without an explicit projection");
    }
}

void type_check_value_requirements(TypeSolver *s) {
    for (const TypeValueRequirement *entry = s->value_requirements; entry; entry = entry->next) {
        check_value_bound(s, entry->value, entry);
        const TypeSlot *slot = &s->nodes[entry->value];
        if (slot->term.kind != VARIABLE_SHAPE) continue;
        for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in) {
            if (++s->work > SOLVER_WORK) error(entry->site, "type solver work limit reached");
            TypeTermId lower = s->edges[edge].lower;
            if (s->nodes[lower].term.kind != VARIABLE_SHAPE) check_value_bound(s, lower, entry);
        }
    }
}

static bool principal_subtype(Type from, Type to, Token *site) {
    if (from == NEVER) return true;
    if (quantity(from) || quantity(to)) return quantity_principal_convertible(site, from, to, false);
    if (record(to) && record(to)->refinement)
        return unqualified(from) == unqualified(to) && !(from & ~to & TAINT);
    return type_concrete_subtype(refined_value((Ref){.type = from}).type, to);
}

/* Only contextual parsing can discharge a literal whose magnitude has no
   signed default. The provisional U64 atom alone is never such evidence. */
static Literal contextual_literal(const TypeSolver *s, TypeTermId id, Type expected, Type adjacent) {
    Literal parsed = parse_literal(s->nodes[id].term.literal, expected, adjacent);
    if (s->nodes[id].term.atom == U64 && (expected || adjacent))
        s->nodes[id].term.literal_context = true;
    return parsed;
}

void type_check_literals(TypeSolver *s, bool concrete) {
    if (!concrete) return; // a symbolic scheme can still receive a context at application
    for (TypeTermId id = 0; id < s->node_count; ++id) {
        TypeSlot *slot = &s->nodes[id];
        if (slot->term.kind == LITERAL_SHAPE && slot->term.atom == U64 && !slot->term.literal_context)
            (void)parse_literal(slot->term.literal, UNKNOWN, UNKNOWN);
    }
}

static bool latent_effect_flow(const TypeSolver *s, EffectRowId from, EffectRowId into,
                               unsigned char *memo, unsigned depth) {
    if (!memo || from >= s->row_count || into >= s->row_count) return false;
    if (from == into) return true;
    if (memo[from]) return memo[from] == 2;
    if (depth >= MAX_DEPTH || !s->rows[from].uses) return false;
    memo[from] = 1;
    for (const EffectFlow *edge = s->rows[from].uses; edge; edge = edge->next)
        if (!latent_effect_flow(s, edge->into, into, memo, depth + 1)) {
            memo[from] = 3;
            return false;
        }
    memo[from] = 2;
    return true;
}

static unsigned char *latent_effect_memo(const TypeSolver *s, bool latent) {
    if (!latent) return NULL;
    unsigned char *memo = allocate(s->row_count);
    memset(memo, 0, s->row_count);
    return memo;
}

static Record *view_list_base(Type type) {
    if (list_depth(type) != 1 || table_type(type) || pointer_type(type)) return NULL;
    Record *item = record(element(type));
    return item ? item->view_of : NULL;
}

/* A mutable field can have a structurally typed callable layout. Its
 * receiver projection supplies the arrow as a lower bound; adding the
 * replacement as another lower bound would widen the storage rather than
 * checking it. Resolve only one established arrow, and revalidate it
 * after saturation so a late conflicting projection cannot be ignored. */
static TypeTermId callable_storage_target(const TypeSolver *s, TypeTermId storage) {
    const TypeSlot *slot = &s->nodes[storage];
    if (slot->term.kind == FUNCTION_SHAPE) return storage + 1;
    if (slot->term.kind != VARIABLE_SHAPE) return 0;
    TypeTermId target = 0;
    for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in) {
        TypeTermId lower = s->edges[edge].lower;
        const TypeTerm *term = &s->nodes[lower].term;
        if (term->kind == VARIABLE_SHAPE || (term->kind == ATOM_SHAPE && term->atom == NEVER)) continue;
        if (term->kind != FUNCTION_SHAPE || (target && target != lower + 1)) return 0;
        target = lower + 1;
    }
    return target;
}

static bool solve_callable_stores(TypeSolver *s) {
    bool changed = false;
    for (TypeStore *bound = s->stores; bound; bound = bound->next) {
        if (bound->callable_target_plus_one || bound->kind != STORE_ELEMENT) continue;
        TypeTermId target = callable_storage_target(s, bound->edge.upper);
        if (!target) continue;
        bound->callable_target_plus_one = target;
        type_require_subtype(s, bound->edge.lower, target - 1, bound->site);
        changed = true;
    }
    return changed;
}

void type_check_stores(TypeSolver *s, bool concrete, bool latent, EffectRowId row) {
    unsigned char *memo = latent_effect_memo(s, latent);
    for (const TypeStore *bound = s->stores; bound; bound = bound->next) {
        if (bound->callable_target_plus_one) {
            if (callable_storage_target(s, bound->edge.upper) != bound->callable_target_plus_one)
                unsupported(bound->site, "an unstable callable storage layout in principal inference");
            continue;
        }
        Type value = type_single_atom(s, bound->edge.lower);
        Type storage = type_single_atom(s, bound->edge.upper);
        const TypeTerm *source = type_term(s, bound->edge.lower);
        if (storage && source->kind == LITERAL_SHAPE && !(record(storage) && record(storage)->refinement))
            value = contextual_literal(s, bound->edge.lower, storage, UNKNOWN).type;
        /*
         * Storage was fixed by the initializer. Checking separately avoids
         * making a later store another lower bound on the initializer's type.
         */
        if (!value || !storage) {
            if (concrete && !(bound->latent_row_plus_one &&
                latent_effect_flow(s, bound->latent_row_plus_one - 1, row, memo, 0)))
                unsupported(bound->site, "unresolved mutable storage type in principal inference");
        } else if (bound->kind == STORE_VIEW_LIST_BORROW) {
            // A view-list parameter is read-only in the concrete
            // checker. Borrowing its packet at an ancestor contract is
            // different from covariantly assigning mutable list storage.
            Record *from = view_list_base(value), *to = view_list_base(storage);
            if (value != NEVER && (!from || !to || !derives(from, to)))
                error(bound->site, "cannot borrow this dynamic view list as the requested ancestor view list");
        } else if (bound->kind == STORE_DYNAMIC_BORROW) {
            // An ordinary object can supply a nominal ancestor view at
            // the call boundary, without becoming an ABI-identical view
            // subtype. The concrete borrow checker proves its lifetime.
            Record *from = record(value), *to = record(storage);
            if (from && from->view_of) from = from->view_of;
            if (value != NEVER && (!from || !to || !to->view_of || to->view_of->interface ||
                (value & TAINT) || !derives(from, to->view_of)))
                error(bound->site, "cannot borrow %s as %s in principal inference", type_string(value), type_string(storage));
        } else if (bound->kind == STORE_INTERFACE_BORROW) {
            Record *from = record(value), *to = record(storage);
            // A borrowed interface packet is constructed only from a
            // nominal receiver or a compatible existing view. Its
            // structural/nominal method constraints are separate edges.
            if (value != NEVER && (!from || from->type != unqualified(value) ||
                pointer_type(value) || (value & LIST) || from->capability || !to || !to->view_of ||
                !to->view_of->interface || (value & TAINT) ||
                (from->view_of && !derives(from->view_of,to->view_of))))
                error(bound->site,"cannot borrow %s as %s in principal inference",type_string(value),type_string(storage));
        } else if (bound->kind != STORE_CONVERTIBLE && text_view_type(value) && string(storage) &&
                   !text_view_type(storage)) {
            const char *message = bound->kind == STORE_REASON ? "a string failure requires whole text" :
                                  bound->kind == STORE_ASSIGN ? "string view cannot replace a whole string binding" :
                                  bound->kind == STORE_INITIALIZE ? "string view cannot initialize a whole string binding" :
                                  "string view cannot be stored in whole string storage";
            error(bound->site, "%s; string views are immutable; use copy(view)", message);
        } else if (!principal_subtype(value, storage, bound->site)) {
            error(bound->site, "incompatible store type in algebraic inference");
        }
    }
}

EffectRowId type_effect_row(TypeSolver *s, Token *site) {
    if (s->row_count >= SOLVER_TYPES) error(site, "type solver effect row limit reached");
    if (s->row_count == s->row_capacity) {
        unsigned capacity = s->row_capacity ? s->row_capacity * 2 : 8;
        EffectRow *rows = allocate(capacity * sizeof(*rows));
        if (s->rows) memcpy(rows, s->rows, s->row_count * sizeof(*rows));
        s->rows = rows;
        s->row_capacity = capacity;
    }
    return s->row_count++;
}

void type_effect_add(TypeSolver *s, EffectRowId row, unsigned mask, bool open) {
    s->rows[row].mask |= mask;
    if (open) type_effect_open(s, row, ~0u);
}

void type_effect_open(TypeSolver *s, EffectRowId row, unsigned hidden) {
    s->rows[row].open = true;
    s->rows[row].reasons.hidden |= hidden;
    if (!(~hidden & (TYPED_FAILURES | ERROR_MASK | PANIC_MASK))) type_tasks_open(s, row);
}

PrincipalReasons type_effect_arrivals(const TypeSolver *s, EffectRowId row, bool *open) {
    *open = s->rows[row].open;
    return s->rows[row].reasons;
}

void type_effect_restore(TypeSolver *s, EffectRowId row, unsigned mask, bool open, PrincipalReasons arrivals) {
    EffectRow *target = &s->rows[row];
    target->mask |= mask;
    target->open |= open;
    (void)principal_merge(&target->reasons, arrivals);
}

unsigned type_hidden_reasons(const TypeSolver *s, EffectRowId row) {
    return s->rows[row].reasons.hidden;
}

unsigned type_left_reasons(const TypeSolver *s, EffectRowId row) {
    return s->rows[row].reasons.left;
}

void type_defer_callable_effect(TypeSolver *s, TypeTermId callee, EffectRowId row) {
    CallableEffect *call = allocate(sizeof(*call));
    *call = (CallableEffect){callee, row, s->call_effects};
    s->call_effects = call;
}

static void effect_flow(TypeSolver *s, EffectRowId from, EffectFlow flow, Token *site) {
    if (from == flow.into) return;
    if (++s->work > SOLVER_WORK) error(site, "type solver work limit reached");
    flow.next = s->rows[from].uses;
    s->rows[from].uses = allocate(sizeof(flow));
    *s->rows[from].uses = flow;
}

void type_handle_reasons(TypeSolver *s, EffectRowId from, EffectRowId into, unsigned handled, Token *site) {
    effect_flow(s, from, (EffectFlow){.into = into, .handled = handled}, site);
}

void type_replace_reasons(TypeSolver *s, EffectRowId from, EffectRowId into,
                          unsigned replaced, unsigned replacement, Token *site) {
    effect_flow(s, from, (EffectFlow){.into = into, .handled = replaced, .replaced = replaced,
                                      .replacement = replacement}, site);
}

void type_route_reasons(TypeSolver *s, EffectRowId from, EffectRowId into, unsigned handled,
                        PrincipalRoute route, Token *site) {
    effect_flow(s, from, (EffectFlow){.into = into, .handled = handled, .route = route}, site);
}

void type_effect_include(TypeSolver *s, EffectRowId from, EffectRowId into, Token *site) {
    type_handle_reasons(s, from, into, 0, site);
}

static TypedEffect *typed_effect(EffectRow *row) {
    if (!row->typed) row->typed = allocate(sizeof(*row->typed));
    return row->typed;
}

const TypeOutcomeTerm *type_payloads(const TypeSolver *s, EffectRowId row) {
    return s->rows[row].typed ? s->rows[row].typed->alternatives : NULL;
}

unsigned type_payload_families(const TypeSolver *s, EffectRowId row) {
    unsigned families = 0;
    for (const TypeOutcomeTerm *a = type_payloads(s, row); a; a = a->next)
        if (a->arrival.known) families |= a->family;
    return families;
}

static bool add_payload(TypeSolver *s, EffectRow *row, TypeOutcomeTerm item) {
    TypedEffect *typed = typed_effect(row);
    for (TypeOutcomeTerm *a = typed->alternatives; a; a = a->next)
        if (a->family == item.family && a->payload == item.payload) return principal_merge(&a->arrival, item.arrival);
    if (++s->work > SOLVER_WORK) error(item.site, "typed outcome row work limit reached");
    item.next = typed->alternatives;
    typed->alternatives = allocate(sizeof(item));
    *typed->alternatives = item;
    return true;
}

void type_payload_add(TypeSolver *s, EffectRowId row, unsigned family, TypeTermId payload, Token *site) {
    if (family != ERROR && family != PANIC) fatal("invalid symbolic outcome family");
    add_payload(s, &s->rows[row], (TypeOutcomeTerm){.payload = payload, .family = family, .arrival.known = true, .site = site});
}

void type_payload_limit(TypeSolver *s, EffectRowId row, OutcomeRow allowed) {
    for (size_t j = 0; j < allowed.count; ++j) {
        if (allowed.items[j].builtin == R_OK) {
            typed_effect(&s->rows[row])->allowed = allowed;
            break;
        }
    }
}

void type_payload_patterns(TypeSolver *s, EffectRowId row, OutcomeRow caught) {
    if (caught.count) typed_effect(&s->rows[row])->caught = caught;
}

TypeTermId type_payload_binding(TypeSolver *s, EffectRowId row, unsigned family, unsigned named,
                                OutcomeRow patterns, Token *site) {
    PayloadBinding *binding = allocate(sizeof(*binding));
    *binding = (PayloadBinding){.row = row, .term = type_variable(s, site), .family = family, .named = named,
                                .patterns = patterns, .site = site, .next = s->payload_bindings};
    s->payload_bindings = binding;
    return binding->term;
}

void type_handle_payloads(TypeSolver *s, EffectRowId from, EffectRowId into, unsigned handled,
                          OutcomeRow payloads, Token *site) {
    effect_flow(s, from, (EffectFlow){.into = into, .handled = handled, .handled_payloads = payloads}, site);
}

void type_reason_add(TypeSolver *s, EffectRowId row, unsigned reasons) {
    s->rows[row].reasons.known |= reasons;
}

void type_reason_leave(TypeSolver *s, EffectRowId row, unsigned reasons) {
    s->rows[row].reasons.left |= reasons;
}

/* The code behind this row may leave tasks to its caller's scheduler. */
void type_tasks_open(TypeSolver *s, EffectRowId row) {
    s->rows[row].open = true;
    s->rows[row].reasons.maybe_left |= ~0u;
}

void type_reason_limit(TypeSolver *s, EffectRowId row, unsigned allowed, Token *site) {
    s->rows[row].allowed_reasons = allowed;
    s->rows[row].reason_limit = site;
}

void type_signature_outcomes(TypeSolver *s, EffectRowId row, unsigned allowed,
                             OutcomeRow payloads, Token *site) {
    type_reason_limit(s, row, allowed, site);
    type_payload_limit(s, row, payloads);
    s->rows[row].signature_bound = true;
}


unsigned type_reasons(const TypeSolver *s, EffectRowId row) {
    return s->rows[row].reasons.known;
}

/* Guard-related outcomes depend on later value/resource proofs. Keep them
   separate from established reasons, including when a handler forwards them. */
void type_reason_defer(TypeSolver *s, EffectRowId row, unsigned reasons) {
    s->rows[row].reasons.deferred |= reasons;
}

unsigned type_deferred_reasons(const TypeSolver *s, EffectRowId row) {
    return s->rows[row].reasons.deferred & ~s->rows[row].reasons.known;
}

void type_effect_limit(TypeSolver *s, EffectRowId row, unsigned allowed, Token *site) {
    s->rows[row].allowed = allowed;
    s->rows[row].limit = site;
}

unsigned type_effects(const TypeSolver *s, EffectRowId row, bool *open) {
    *open = s->rows[row].open || type_deferred_reasons(s, row);
    const EffectRow *r = &s->rows[row];
    return r->mask | ((r->reasons.known & PANIC_MASK) || (type_payload_families(s, row) & PANIC) ? 1u << EFFECT_PANIC : 0);
}

// A variable-edge saturated graph includes every lower alternative, even
// those forwarded through other untyped parameters. Only close the call's
// unknown effect tail if every such parameter is grounded in arrow bounds.
static void solve_callable_effects(TypeSolver *s) {
    if (!s->call_effects) return;
    bool local[TYPE_RELATION_TERMS] = {0};
    bool *grounded = s->node_count <= TYPE_RELATION_TERMS ? local : allocate(s->node_count * sizeof(*grounded));
    for (unsigned e = 1; e < s->edge_count; ++e) {
        Bound edge = s->edges[e];
        if (s->nodes[edge.lower].term.kind == FUNCTION_SHAPE &&
            s->nodes[edge.upper].term.kind == VARIABLE_SHAPE) grounded[edge.upper] = true;
    }
    for (CallableEffect *call = s->call_effects; call; call = call->next) {
        const TypeSlot *callee = &s->nodes[call->callee];
        if (callee->term.kind == FUNCTION_SHAPE) continue;
        bool open = !grounded[call->callee];
        for (unsigned e = callee->incoming; e && !open; e = s->edges[e].next_in) {
            TypeTermId lower = s->edges[e].lower;
            open |= s->nodes[lower].term.kind == VARIABLE_SHAPE && !grounded[lower];
        }
        if (open) type_effect_add(s, call->row, 0, true);
    }
}

static bool payload_matches(OutcomeRow row, unsigned family, Type payload) {
    if (!payload) return false;
    uint16_t tag;
    return outcome_row_tag(row, (OutcomeAlternative){.payload = payload, .family = family}, &tag);
}

static bool payload_caught(OutcomeRow patterns, unsigned family, Type payload) {
    for (size_t j = 0; j < patterns.count; ++j)
        if (patterns.items[j].family == family && outcome_matches(patterns.items[j].payload, payload)) return true;
    return false;
}

static bool add_text(EffectRow *into, PrincipalReasons arrival, unsigned reasons) {
    return principal_merge(&into->reasons, (PrincipalReasons){
        arrival.known ? reasons : 0, arrival.deferred ? reasons : 0, arrival.hidden ? reasons : 0,
        arrival.left ? reasons : 0, arrival.maybe_left ? reasons : 0});
}

static bool forward_payload(TypeSolver *s, EffectRow *into, const EffectFlow *flow, TypeOutcomeTerm item) {
    unsigned mask = family_mask(item.family);
    bool handled = (flow->handled & mask) == mask, grew = false;
    Type exact = type_single_atom(s, item.payload);
    if (handled || (exact && payload_caught(flow->handled_payloads, item.family, exact))) {
        PrincipalReasons met = principal_handle(item.arrival, ~0u, 0, 0);
        if (handled && (flow->replaced & mask) == mask) {
            PrincipalReasons caught = {item.arrival.known, item.arrival.deferred, item.arrival.hidden, 0, 0};
            grew = add_text(into, principal_route(caught, flow->route), flow->replacement);
        }
        item.arrival = met;
    }
    item.arrival = principal_route(item.arrival, flow->route);
    return (principal_any(item.arrival) && add_payload(s, into, item)) || grew;
}

static bool forward_text(EffectRow *into, const EffectFlow *flow, PrincipalReasons reasons) {
    reasons = principal_handle(reasons, flow->handled, flow->replaced, flow->replacement);
    if (!(~flow->handled & (ERROR_MASK | PANIC_MASK))) reasons.hidden &= ~TYPED_FAILURES;
    return principal_merge(&into->reasons, principal_route(reasons, flow->route));
}

static bool payload_allowed(const EffectRow *row, unsigned family, Type payload) {
    unsigned mask = family_mask(family);
    if ((row->allowed_reasons & mask) == mask) return true;
    if (!row->typed) return false;
    if (payload) return payload_matches(row->typed->allowed, family, payload) || payload_caught(row->typed->caught, family, payload);
    // A principal scheme may retain an unresolved payload variable. The
    // concrete instantiation must prove membership in the declared family.
    return outcome_row_family_count(row->typed->allowed, family) || outcome_row_family_count(row->typed->caught, family);
}

static void check_payload_limit(TypeSolver *s, const EffectRow *row, const TypeOutcomeTerm *item) {
    Type exact = type_single_atom(s, item->payload);
    if (exact && exact != NEVER && (exact < 256 || !record(exact)))
        error(item->site, "a typed outcome payload must be a record type");
    if (!row->reason_limit || exact == NEVER) return;
    if (!exact && s->nodes[item->payload].term.kind == VARIABLE_SHAPE) {
        // The saturated relation preserves all concrete lower alternatives,
        // even when their join has no single representable nominal type.
        const TypeSlot *slot = &s->nodes[item->payload];
        for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in) {
            TypeTermId lower = s->edges[edge].lower;
            Type candidate = type_single_atom(s, lower);
            if (candidate && candidate != NEVER && !payload_allowed(row, item->family, candidate))
                error(row->reason_limit, "an outcome exceeds the principal outcome bound: %s(%s)",
                      item->family == PANIC ? "panic" : "err", type_string(candidate));
        }
    }
    if (!payload_allowed(row, item->family, exact))
        error(row->reason_limit, "an outcome exceeds the principal outcome bound: %s(%s)",
              item->family == PANIC ? "panic" : "err", exact ? type_string(exact) : "unresolved payload");
}

static void resolve_payload(TypeSolver *s, EffectRow *row, TypeOutcomeTerm item, TypeTermId term) {
    Type exact = type_single_atom(s, term);
    if (exact == NEVER) return;
    if (string(exact)) {
        // Preserve the existing native diagnostic string variant. The
        // semantic custom-record row does not conflate it with a Type id.
        if (text_view_type(exact)) error(item.site, "a string failure requires whole text; use copy(view)");
        add_text(row, item.arrival, 1u << (item.family == PANIC ? P_CUSTOM : E_CUSTOM));
        return;
    }
    item.payload = term;
    add_payload(s, row, item);
}

static void resolve_payload_rows(TypeSolver *s) {
    for (EffectRowId id = 0; id < s->row_count; ++id) {
        EffectRow *row = &s->rows[id];
        if (!row->typed) continue;
        TypeOutcomeTerm *items = row->typed->alternatives;
        row->typed->alternatives = NULL;
        for (const TypeOutcomeTerm *item = items; item; item = item->next) {
            TypeTermId term = item->payload;
            Type exact = type_single_atom(s, term);
            if (exact || s->nodes[term].term.kind != VARIABLE_SHAPE) {
                resolve_payload(s, row, *item, term);
                continue;
            }
            // Multiple concrete lower alternatives are separate effects,
            // not an artificially joined storage representation.
            bool concrete = false, residual = false;
            const TypeSlot *slot = &s->nodes[term];
            for (unsigned e = slot->incoming; e; e = s->edges[e].next_in) {
                TypeTermId lower = s->edges[e].lower;
                if (s->nodes[lower].term.kind == VARIABLE_SHAPE) continue;
                Type candidate = type_single_atom(s, lower);
                if (!candidate) residual = true;
                else {
                    concrete = true;
                    resolve_payload(s, row, *item, lower);
                }
            }
            if (!concrete || residual) resolve_payload(s, row, *item, term);
        }
    }
}

static void propagate_effect_rows(TypeSolver *s) {
    if (!s->row_count) return;
    /* Inclusion only adds known labels, deferred reason labels or an open tail. Cycles converge without
       treating an unbound callback as pure or executing any of its code. */
    EffectRowId local_queue[TYPE_RELATION_TERMS];
    bool local_pending[TYPE_RELATION_TERMS] = {0};
    unsigned capacity = s->row_count ? s->row_count : 1;
    EffectRowId *queue = capacity <= TYPE_RELATION_TERMS ? local_queue : allocate((size_t)capacity * sizeof(*queue));
    bool *pending = capacity <= TYPE_RELATION_TERMS ? local_pending : allocate((size_t)capacity * sizeof(*pending));
    unsigned head = 0, length = 0;
    for (EffectRowId id = 0; id < s->row_count; ++id) {
        if (!s->rows[id].mask && !principal_any(s->rows[id].reasons) && !s->rows[id].open && !type_payloads(s, id)) continue;
        queue[length++] = id;
        pending[id] = true;
    }
    while (length) {
        EffectRowId id = queue[head];
        head = (head + 1) % capacity;
        --length;
        pending[id] = false;
        const EffectRow *from = &s->rows[id];
        for (const EffectFlow *flow = from->uses; flow; flow = flow->next) {
            EffectRow *into = &s->rows[flow->into];
            bool grew = (from->mask & ~into->mask) || (from->open && !into->open);
            PrincipalReasons reasons = from->reasons;
            if (from->signature_bound) {
                // An unresolved implementation effect is bounded by its
                // declared immediate outcome row. Preserve the open
                // effect tail and postponed task failures; only narrow
                // the unknown *immediate* alternatives.
                bool records = (reasons.hidden & TYPED_FAILURES) != 0;
                reasons.hidden &= from->allowed_reasons;
                bool errors_open = (from->allowed_reasons & ERROR_MASK) == ERROR_MASK;
                bool panics_open = (from->allowed_reasons & PANIC_MASK) == PANIC_MASK;
                if (records && (errors_open || panics_open)) reasons.hidden |= TYPED_FAILURES;
                if (records && from->typed)
                    for (size_t j = 0; j < from->typed->allowed.count; ++j) {
                        OutcomeAlternative item = from->typed->allowed.items[j];
                        if (!item.payload || (item.family == ERROR ? errors_open : panics_open)) continue;
                        TypeOutcomeTerm possible = {.family = item.family,
                            .payload = type_atom(s, item.payload, from->reason_limit),
                            .arrival.deferred = true, .site = from->reason_limit};
                        grew |= forward_payload(s, into, flow, possible);
                    }
            }
            for (const TypeOutcomeTerm *item = type_payloads(s, id); item; item = item->next) {
                TypeOutcomeTerm outgoing = *item;
                if (from->signature_bound &&
                    (from->allowed_reasons & family_mask(item->family)) != family_mask(item->family))
                    outgoing.arrival.hidden = 0;
                grew |= forward_payload(s, into, flow, outgoing);
            }
            grew |= forward_text(into, flow, reasons);
            into->mask |= from->mask;
            into->open |= from->open;
            if (!grew || pending[flow->into]) continue;
            pending[flow->into] = true;
            queue[(head + length++) % capacity] = flow->into;
        }
    }
}

static bool builtin_operand(Type type) {
    return !type || integer(type) || floating(type) || unqualified(type) == BOOL || type == VOID || type == NEVER ||
           string(type) || quantity(type) || vector_type(type) || pointer_type(type);
}

static unsigned lowered_failures(const TypeSolver *s, const TypeOperation *op) {
    if (!op->solved) return ~0u;
    if (op->selected || op->structural_method) return PANIC_MASK;
    Type left = type_single_atom(s, op->left);
    Type right = op->binary ? type_single_atom(s, op->right) : UNKNOWN;
    if (!left || (op->binary && !right)) return ~0u;
    left = refined_value((Ref){.type = left}).type;
    right = refined_value((Ref){.type = right}).type;
    if (op->formatting) return TEXT_FAILURES;
    if (op->method && !op->requirement && (builtin_operand(left) || type_plain_list(left) || table_type(left)))
        return PANIC_MASK | (string(left) ? 0 : 1u << E_ENCODING);
    if (!builtin_operand(left) || !builtin_operand(right)) return ~0u;
    return string(left) || string(right) || string(op->cast_target) ? TEXT_FAILURES : PANIC_MASK;
}

static void open_unresolved_effects(TypeSolver *s) {
    solve_callable_effects(s);
    for (const TypeOperation *op = s->operations; op; op = op->next)
        if (op->lowered) type_effect_open(s, op->evaluation, lowered_failures(s, op));
    for (TypeTermId id = 0; id < s->node_count; ++id) {
        const TypeTerm *term = &s->nodes[id].term;
        if (term->indexed) continue;
        if (term->kind == COPY_EFFECT_SHAPE) type_effect_open(s, term->effects, TEXT_FAILURES);
        else if (term->kind == KEYWORD_FIELD_SHAPE) type_effect_open(s, term->effects, ~0u);
        else if (term->kind == INDEX_SHAPE && s->rows[term->effects].open) type_effect_open(s, term->effects, ~0u);
    }
    resolve_payload_rows(s);
    propagate_effect_rows(s);
}

static bool established(TypeSolver *s, const TypeOutcomeTerm *payloads, const TypeOutcomeTerm *item) {
    Type exact = type_single_atom(s, item->payload);
    for (const TypeOutcomeTerm *a = payloads; a; a = a->next)
        if (a->family == item->family && (a->arrival.known || a->arrival.deferred) &&
            (a == item || (exact && type_single_atom(s, a->payload) == exact))) return true;
    return false;
}

static void bind_payload(TypeSolver *s, PayloadBinding *binding) {
    const PrincipalReasons *reasons = &s->rows[binding->row].reasons;
    const TypeOutcomeTerm *payloads = type_payloads(s, binding->row);
    binding->hidden = reasons->hidden & (TYPED_FAILURES | (family_mask(binding->family) & ~binding->named));
    for (const TypeOutcomeTerm *item = payloads; item; item = item->next) {
        if (item->family != binding->family) continue;
        Type exact = type_single_atom(s, item->payload);
        if (exact == NEVER || (exact && payload_caught(binding->patterns, item->family, exact))) continue;
        if (!established(s, payloads, item)) {
            if (item->arrival.hidden) binding->hidden |= TYPED_FAILURES;
            continue;
        }
        binding->typed = true;
        type_require_subtype(s, item->payload, binding->term, item->site);
    }
    if ((reasons->known | reasons->deferred) & family_mask(binding->family) & ~binding->named) binding->text = true;
    if (binding->text) type_require_subtype(s, type_atom(s, STR, binding->site), binding->term, binding->site);
}

static bool solve_payload_bindings(TypeSolver *s) {
    if (!s->payload_bindings) return false;
    unsigned before = s->edge_count;
    EffectRow *rows = allocate(s->row_count * sizeof(*rows));
    TypedEffect *typed = allocate(s->row_count * sizeof(*typed));
    memcpy(rows, s->rows, s->row_count * sizeof(*rows));
    for (EffectRowId id = 0; id < s->row_count; ++id)
        if (rows[id].typed) typed[id] = *rows[id].typed;
    open_unresolved_effects(s);
    for (PayloadBinding *binding = s->payload_bindings; binding; binding = binding->next) bind_payload(s, binding);
    memcpy(s->rows, rows, s->row_count * sizeof(*rows));
    for (EffectRowId id = 0; id < s->row_count; ++id)
        if (rows[id].typed) *rows[id].typed = typed[id];
    if (s->edge_count != before) return true;
    for (PayloadBinding *binding = s->payload_bindings; binding; binding = binding->next) {
        if (binding->typed || binding->text) continue;
        binding->text = true;
        type_require_subtype(s, type_atom(s, STR, binding->site), binding->term, binding->site);
    }
    return s->edge_count != before;
}

/* An unresolved family can still be safely observed or discarded if it
 * cannot select a representation. Every concrete alternative is checked
 * in the specialized arm by native lowering; its open effect row stays
 * open. Do not infer a representation from an unknown field, operator,
 * store, function argument, or returned aggregate. */
static bool payload_observation_only(const TypeSolver *s, TypeTermId id, TypeTermId result) {
    // A match expression introduces only algebraic lower bounds on a
    // nominal join variable. Follow those joins if the entire joined
    // value is observed by print/format or discarded, not stored,
    // returned, passed to an operation or used to select a layout.
    // One representation-sensitive use of any reachable join rejects
    // the observation proof, including a use on another branch.
    bool *observed = allocate(s->node_count * sizeof(*observed));
    TypeTermId *queue = allocate(s->node_count * sizeof(*queue));
    size_t head = 0, tail = 0;
    observed[id] = true;
    queue[tail++] = id;
    while (head < tail) {
        TypeTermId at = queue[head++];
        if (at == result) return false;
        const TypeSlot *slot = &s->nodes[at];
        for (unsigned e = slot->outgoing; e; e = s->edges[e].next_out) {
            TypeTermId upper = s->edges[e].upper;
            const TypeTerm *term = &s->nodes[upper].term;
            if (term->kind == PRINTABLE_SHAPE || observed[upper]) continue;
            if (term->kind != VARIABLE_SHAPE || !term->nominal_join) return false;
            observed[upper] = true;
            queue[tail++] = upper;
        }
    }
    for (const TypeOperation *op = s->operations; op; op = op->next) {
        /* Every permitted nominal failure record and legacy reason
         * formats as whole str. Concrete arm specialization checks
         * printable fields and encoding before lowering the operation. */
        if (observed[op->left] && op->formatting && !op->binary &&
            (!op->cast_target || op->cast_target == STR)) continue;
        if (observed[op->left] || (op->binary && observed[op->right])) return false;
        for (unsigned j = 0; op->arguments && j < op->count; ++j)
            if (observed[op->arguments[j]]) return false;
    }
    for (const TypeStore *store = s->stores; store; store = store->next)
        if (observed[store->edge.lower] || observed[store->edge.upper]) return false;
    for (const TypeValueRequirement *requirement = s->value_requirements; requirement; requirement = requirement->next)
        if (observed[requirement->value] && requirement->kind != VALUE_DISCARDABLE &&
            requirement->kind != VALUE_OBSERVABLE) return false;
    for (TypeTermId i = 0; i < s->node_count; ++i) {
        const TypeTerm *term = &s->nodes[i].term;
        if (observed[term->result]) return false;
        for (unsigned j = 0; j < term->count; ++j)
            if (observed[type_arguments_of(term)[j]]) return false;
    }
    return true;
}

void type_close_payload_bindings(const TypeSolver *s, TypeTermId result) {
    for (const PayloadBinding *binding = s->payload_bindings; binding; binding = binding->next)
        if (((binding->hidden & TYPED_FAILURES) || (binding->typed && !binding->text && binding->hidden)) &&
            !payload_observation_only(s, binding->term, result))
            unsupported(binding->site, "a failure binding over unresolved outcomes in principal inference");
}

static void check_effect_rows(TypeSolver *s) {
    for (EffectRowId id = 0; id < s->row_count; ++id) {
        const EffectRow *row = &s->rows[id];
        bool open;
        unsigned violation = type_effects(s, id, &open) & ~row->allowed;
        if (row->limit && violation)
            error(row->limit, "effect '%s' exceeds the principal effect bound",
                  effect_name((unsigned)__builtin_ctz(violation)));
        for (const TypeOutcomeTerm *item = type_payloads(s, id); item; item = item->next)
            if (item->arrival.known) check_payload_limit(s, row, item);
        unsigned unhandled = row->reasons.known & ~row->allowed_reasons;
        if (row->reason_limit && unhandled) {
            Reason reason = (Reason)__builtin_ctz(unhandled);
            const char *family = reason < P_COUNT ? "panic" : reason < R_ABSENT ? "err" : "none";
            if (reason == R_ABSENT) error(row->reason_limit, "an outcome exceeds the principal outcome bound: none");
            error(row->reason_limit, "an outcome exceeds the principal outcome bound: %s(%s)",
                  family, reason_name(reason));
        }
    }
}

TypeTermId type_operator(TypeSolver *s, Operator op, TypeTermId left, TypeTermId right,
                         bool binary, Module *module, Token *site) {
    if (s->operation_count == SOLVER_EDGES) error(site, "type solver operation limit reached");
    ++s->operation_count;
    TypeOperation *operation = allocate(sizeof(*operation));
    *operation = (TypeOperation){.left = left, .right = right, .op = op, .site = site, .module = module,
                                 .binary = binary, .result = type_variable(s, site)};
    if (s->last_operation) s->last_operation->next = operation;
    else s->operations = operation;
    s->last_operation = operation;
    s->nodes[operation->result].producer = operation;
    return operation->result;
}

void type_goto_selector(TypeSolver *s, TypeTermId selector, unsigned labels, EffectRowId effects,
                        Module *module, Token *site) {
    if (!labels) fatal("empty goto selector constraint");
    (void)type_operator(s, POS, selector, 0, false, module, site);
    s->last_operation->label_count = labels;
    type_operator_effect_row(s, effects);
}

TypeTermId type_intrinsic_operation(TypeSolver *s, unsigned kind, const TypeTermId *args, unsigned count,
                                    Module *module, Token *site) {
    if (!count || count > 3) fatal("invalid intrinsic argument count");
    TypeTermId result = type_operator(s, POS, args[0], count > 1 ? args[1] : 0, count > 1, module, site);
    TypeTermId *operands = allocate(count * sizeof(*operands));
    memcpy(operands, args, count * sizeof(*operands));
    s->last_operation->arguments = operands;
    s->last_operation->count = count;
    s->last_operation->intrinsic_call = true;
    s->last_operation->unit_mode = (uint8_t)kind;
    return result;
}

TypeTermId type_vector_operation(TypeSolver *s, Type vector, const TypeTermId *args, unsigned count,
                                 Module *module, Token *site) {
    if (!vector_type(vector) || count != (unsigned)vector_lanes(vector)) fatal("invalid vector construction");
    TypeTermId result = type_operator(s, POS, args[0], 0, false, module, site);
    TypeTermId *operands = allocate(count * sizeof(*operands));
    memcpy(operands, args, count * sizeof(*operands));
    s->last_operation->arguments = operands;
    s->last_operation->count = count;
    s->last_operation->cast_target = vector;
    s->last_operation->vector_build = true;
    return result;
}

TypeTermId type_quantity_to(TypeSolver *s, TypeTermId receiver, Unit *unit, unsigned mode, Module *module, Token *site) {
    TypeTermId result = type_operator(s, POS, receiver, 0, false, module, site);
    s->last_operation->quantity_conversion = true;
    s->last_operation->quantity_unit = unit;
    s->last_operation->unit_mode = (uint8_t)mode;
    return result;
}

/* A none in an explicitly typed storage context is a nullable linked
 * pointer value only when that context is a nullable linked pointer.
 * Otherwise it is an absent outcome, not a zero pointer. */
TypeTermId type_nullable_choice(TypeSolver *s, TypeTermId success, TypeTermId expected,
                                EffectRowId effects, Module *module, Token *site) {
    TypeTermId result = type_operator(s, POS, success, expected, true, module, site);
    s->last_operation->nullable_choice = true;
    type_operator_effect_row(s, effects);
    return result;
}

/* Conversion to a nonnullable linked-node parameter is subject to the
 * concrete branch/presence proof. It is not a general optional-to-required
 * subtype and does not generate an implicit runtime check. */
TypeTermId type_link_presence(TypeSolver *s, TypeTermId pointer, TypeTermId expected,
                               Module *module, Token *site) {
    TypeTermId result = type_operator(s, POS, pointer, expected, true, module, site);
    s->last_operation->link_presence = true;
    return result;
}

TypeTermId type_contextual_join(TypeSolver *s, TypeTermId left, TypeTermId right, Module *module, Token *site) {
    TypeTermId result = type_operator(s, POS, left, right, true, module, site);
    s->last_operation->contextual_join = true;
    return result;
}

/* A conditional expression's value is computed using the predicate.
 * Keep its integrity qualifier on the selected value without narrowing a
 * tainted boolean to a clean one. Literal contexts still belong to the
 * same join, rather than an unrelated conversion after selection. */
TypeTermId type_conditional_join(TypeSolver *s, TypeTermId predicate, TypeTermId left,
                                TypeTermId right, Module *module, Token *site) {
    TypeTermId result = type_contextual_join(s, left, right, module, site);
    s->last_operation->join_predicate = predicate + 1;
    // Do not obscure the structural join under an unresolved qualifier.
    // Both nonliteral arms impose lower bounds, so requirements (e.g. a
    // callable signature) still flow backward to each arm even before
    // the predicate or the concrete layout has been instantiated.
    if (type_term(s, left)->kind != LITERAL_SHAPE && type_term(s, right)->kind != LITERAL_SHAPE) {
        s->nodes[result].term.nominal_join = true;
        type_require_subtype(s, left, result, site);
        type_require_subtype(s, right, result, site);
    }
    return result;
}

/* All match arms contribute before any direct literal chooses its width.
   In particular, a typed arm after several literal arms is just as much
   of a context as one appearing first. Nonliteral joins retain the
   ordinary algebraic structural lower bounds. */
TypeTermId type_match_join(TypeSolver *s, const TypeTermId *arms, unsigned count, Module *module, Token *site) {
    bool literal_arm = false;
    for (unsigned j = 0; j < count; ++j)
        literal_arm |= s->nodes[arms[j]].term.kind == LITERAL_SHAPE;
    if (!literal_arm) {
        TypeTermId result = type_join_variable(s, site);
        for (unsigned j = 0; j < count; ++j)
            type_require_subtype(s, arms[j], result, site);
        return result;
    }
    TypeTermId result = type_operator(s, POS, arms[0], count > 1 ? arms[1] : 0, count > 1, module, site);
    TypeTermId *copy = allocate(count * sizeof(*copy));
    memcpy(copy, arms, count * sizeof(*copy));
    s->last_operation->arguments = copy;
    s->last_operation->count = count;
    s->last_operation->contextual_join = true;
    return result;
}

void type_expect_join(TypeSolver *s, TypeTermId result, TypeTermId expected) {
    for (TypeOperation *op = s->operations; op; op = op->next)
        if (op->result == result && op->contextual_join) {
            op->expected_join = expected + 1;
            return;
        }
}

TypeTermId type_predicate_join(TypeSolver *s, TypeTermId left, TypeTermId right, Module *module, Token *site) {
    TypeTermId allowed = type_atom(s, BOOL | TAINT, site);
    type_require_subtype(s, left, allowed, site);
    type_require_subtype(s, right, allowed, site);
    if (left == right || right == type_boolean()) return left;
    if (left == type_boolean()) return right;
    TypeTermId result = type_operator(s, POS, left, right, true, module, site);
    s->last_operation->predicate_join = true;
    type_require_subtype(s, result, allowed, site);
    return result;
}

TypeTermId type_method_operation(TypeSolver *s, TypeTermId receiver, const TypeTermId *args,
                                 unsigned count, Module *module, Token *method, Token *site) {
    TypeTermId result = type_operator(s, ADD, receiver, 0, false, module, site);
    TypeOperation *op = s->last_operation;
    op->method = method;
    op->count = count;
    if (count) {
        TypeTermId *copy = allocate(count * sizeof(*copy));
        memcpy(copy, args, count * sizeof(*copy));
        op->arguments = copy;
    }
    return result;
}

TypeTermId type_method_requirement(TypeSolver *s, TypeTermId receiver, const TypeTermId *args,
                                   unsigned count, Module *module, const Function *signature, Token *site) {
    TypeTermId result = type_method_operation(s, receiver, args, count, module, signature->name, site);
    s->last_operation->requirement = signature;
    return result;
}


TypeTermId type_cast_operation(TypeSolver *s, TypeTermId value, Type target, Module *module, Token *site) {
    TypeTermId result = type_operator(s, POS, value, 0, false, module, site);
    s->last_operation->cast_target = target;
    return result;
}

TypeTermId type_dependent_cast_operation(TypeSolver *s, TypeTermId value, TypeTermId target, Module *module, Token *site) {
    TypeTermId result = type_operator(s, POS, value, target, true, module, site);
    s->last_operation->dependent_cast = true;
    return result;
}

TypeTermId type_generator_sum(TypeSolver *s, TypeTermId item, EffectRowId effects, Module *module, Token *site) {
    TypeTermId result = type_operator(s, ADD, item, 0, false, module, site);
    s->last_operation->generator_sum = true;
    type_operator_effect_row(s, effects);
    return result;
}

TypeTermId type_list_sum_operation(TypeSolver *s, TypeTermId list, TypeTermId split, bool has_split,
                                       bool reassociate, EffectRowId effects, Module *module, Token *site) {
    TypeTermId result = type_operator(s, ADD, list, split, has_split, module, site);
    s->last_operation->list_sum = true;
    s->last_operation->reassociate = reassociate;
    type_operator_effect_row(s, effects);
    return result;
}

TypeTermId type_disjoint_operation(TypeSolver *s, TypeTermId first, TypeTermId second, Module *module, Token *site) {
    TypeTermId result = type_operator(s, POS, first, second, true, module, site);
    s->last_operation->disjoint = true;
    type_require_subtype(s, result, type_boolean(), site);
    return result;
}

TypeTermId type_stream_operation(TypeSolver *s, TypeTermId base, Module *module, Token *site) {
    TypeTermId result = type_operator(s, POS, base, 0, false, module, site);
    s->last_operation->stream_store = true;
    return result;
}

TypeTermId type_iteration_write_operation(TypeSolver *s, TypeTermId base, EffectRowId effects, Module *module, Token *site) {
    TypeTermId result = type_operator(s, POS, base, 0, false, module, site);
    s->last_operation->iteration_write = true;
    type_operator_effect_row(s, effects);
    return result;
}

TypeTermId type_prefetch_operation(TypeSolver *s, TypeTermId base, TypeTermId index, bool indexed,
                                      TypeTermId locality, bool has_locality, EffectRowId effects,
                                      Module *module, Token *site) {
    TypeTermId result = type_operator(s, ADD, base, index, indexed, module, site);
    s->last_operation->prefetch = true;
    if (has_locality) {
        TypeTermId *arg = allocate(sizeof(*arg));
        *arg = locality;
        s->last_operation->arguments = arg;
        s->last_operation->count = 1;
    }
    type_operator_effect_row(s, effects);
    return result;
}

TypeTermId type_range_operation(TypeSolver *s, TypeTermId left, TypeTermId right, Module *module, Token *site) {
    TypeTermId result = type_operator(s, ADD, left, right, true, module, site);
    s->last_operation->range = true;
    return result;
}

TypeTermId type_format_operation(TypeSolver *s, TypeTermId value, Type target, Module *module, Token *site) {
    type_require_printable(s, value, module, site);
    TypeTermId result = type_operator(s, POS, value, 0, false, module, site);
    s->last_operation->formatting = true;
    s->last_operation->cast_target = target;
    return result;
}

TypeTermId type_text_conversion(TypeSolver *s, TypeTermId value, Type target, Module *module, Token *site) {
    TypeTermId result = type_operator(s, POS, value, 0, false, module, site);
    s->last_operation->text_conversion = true;
    s->last_operation->cast_target = target;
    return result;
}

TypeTermId type_address_operation(TypeSolver *s, TypeTermId value, bool read_only, Module *module, Token *site) {
    return type_project_address(s, value, 0, false, read_only, module, site);
}

TypeTermId type_project_address(TypeSolver *s, TypeTermId value, TypeTermId pointer, bool indexed,
                                bool read_only, Module *module, Token *site) {
    TypeTermId result = type_operator(s, POS, value, pointer, pointer != 0, module, site);
    s->last_operation->address = true;
    s->last_operation->read_only = read_only;
    s->last_operation->indexed_address = indexed;
    return result;
}

void type_operator_effect_row(TypeSolver *s, EffectRowId row) {
    s->last_operation->evaluation = row;
    s->last_operation->has_evaluation = true;
}

void type_operator_lowered(TypeSolver *s, EffectRowId row) {
    type_operator_effect_row(s, row);
    s->last_operation->lowered = true;
    s->rows[row].open = true;
}



void type_method_read_only(TypeSolver *s, bool read_only) {
    if (!s->last_operation || !s->last_operation->method) fatal("invalid method constraint");
    s->last_operation->read_only = read_only;
}

void type_method_reverse_option(TypeSolver *s) {
    if (!s->last_operation || !s->last_operation->method) fatal("invalid reverse option constraint");
    s->last_operation->reverse_option = true;
}

void type_method_key_option(TypeSolver *s) {
    if (!s->last_operation || !s->last_operation->method || s->last_operation->count != 1)
        fatal("invalid key option constraint");
    s->last_operation->key_option = true;
}

void type_infer_overloads(TypeSolver *s, TypeOverloadInference inference, void *context) {
    s->overload_inference = inference;
    s->overload_context = context;
}

void type_infer_callables(TypeSolver *s, TypeCallableInference inference, void *context) {
    s->callable_inference = inference;
    s->callable_context = context;
}

void type_infer_projections(TypeSolver *s, TypeProjectionInference inference, void *context) {
    s->projection_inference = inference;
    s->projection_context = context;
}

static TypeTermId projected_type(TypeSolver *s, Type type, Module *scope, Token *site) {
    if (s->projection_inference && callable_view_rule(list_leaf(type)))
        return s->projection_inference(s->projection_context, type, scope, site);
    return type_atom(s, type, site);
}

void type_infer_keyword_fallbacks(TypeSolver *s, TypeKeywordFallbackInference inference, void *context) {
    s->keyword_fallback_inference = inference;
    s->keyword_fallback_context = context;
}

const TypeOperation *type_operations(const TypeSolver *s) {
    return s->operations;
}

void type_check_operators(TypeSolver *s, bool latent, EffectRowId row) {
    unsigned char *memo = latent_effect_memo(s, latent);
    for (const TypeOperation *operation = s->operations; operation; operation = operation->next)
        if (!operation->solved && !(operation->has_evaluation && latent_effect_flow(s, operation->evaluation, row, memo, 0))) unsupported(operation->site, operation->intrinsic_call ?
            "this unresolved math intrinsic in principal inference" : operation->index_read ?
            "this unresolved get operator [] in principal inference" : operation->index_write ?
            "this unresolved set operator [] in principal inference" : operation->method ?
            "this unresolved method in principal inference" : (operation->cast_target || operation->dependent_cast) ?
            "this unresolved cast in principal inference" : operation->formatting ?
            "this unresolved text interpolation in principal inference" : operation->label_count ?
            "this unresolved goto selector in principal inference" : "this unresolved operator in principal inference");
}

static bool waits_for_operator(const TypeSolver *s, TypeTermId value) {
    // Each operation has its own fresh result term. Saturation already
    // records direct lower edges into value; inspect just those producers
    // instead of scanning every operator or indexing a small bitset with
    // an arbitrary high term ID.
    const TypeSlot *slot = &s->nodes[value];
    if (slot->producer && !slot->producer->solved) return true;
    for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in) {
        const TypeOperation *producer = s->nodes[s->edges[edge].lower].producer;
        if (producer && !producer->solved) return true;
    }
    return false;
}

static bool principal_record_item(Type type);

/* A dependent method on a concrete generic record borrows exactly that
 * record application's type/size arguments. Its own signature is
 * instantiated with these bindings; no independent method specialization
 * or guessed size is introduced. */
static bool applied_method_scheme(const Function *f, Type receiver) {
    Record *r = record(receiver);
    return f->scheme && f->scheme->dependent && !f->scheme->dimensions &&
           generic_record(f->receiver) && r && r->application && !r->application->open &&
           record_model(r) == f->receiver && r->application->count == f->scheme->count;
}

static Type method_parameter(const TypeOperation *op, const Function *f, Type receiver,
                             unsigned offset, unsigned arg) {
    Type type = f->params[offset + arg].type;
    if (applied_method_scheme(f, receiver)) {
        TypePattern pattern = f->scheme->parameters[offset + arg];
        Type open = pattern.variable ? pattern.variable : pattern.application;
        if (open) type = instantiate_type(op->site, open, (TypeBindings){f->scheme, record(receiver)->application->arguments});
    }
    return type || !op->requirement ? type : op->requirement->params[arg].type;
}

static Function *method_signature(const TypeOperation *op, Type receiver, unsigned *offset) {
    if (!receiver || pointer_type(receiver) || (receiver & LIST) || table_type(receiver)) return NULL;
    const Record *outer = record(receiver);
    if (!outer || outer->tag_type || outer->capability || outer->callable) return NULL;
    Record *base = outer->view_of ? outer->view_of : record(receiver);
    *offset = 0;
    Function *f = NULL;
    if (outer->view_of && base->interface) {
        if (base->interface->kind == CALLABLE) return NULL;
        for (TypeMember *m = base->interface->members; m; m = m->next) {
            if (m->method && is(op->method, m->signature->name->text)) {
                f = m->signature;
                break;
            }
        }
    } else {
        f = find_method(base, op->method);
        if (f && f->receiver) *offset = 1;
    }
    if (!f || operator_function(f) || (f->scheme && !applied_method_scheme(f, receiver)) ||
        f->result_names || (updates_receiver(f) && (op->requirement || op->read_only || outer->view_of)) ||
        ((outer->view_of || f->module != op->module) && private_name(f->name)) ||
        (unsigned)f->count < *offset + op->count) return NULL;
    if (op->requirement) {
        if ((unsigned)f->count != *offset + op->count) return NULL;
        for (const Node *clause = f->contracts; clause; clause = clause->next)
            if (is(clause->token, "requires")) return NULL;
    }
    for (unsigned j = *offset; j < (unsigned)f->count; ++j) {
        const Param *a = &f->params[j];
        unsigned at = j - *offset;
        Type type = method_parameter(op, f, receiver, *offset, at);
        if (!type_atom_set(unqualified(type)) && !string(type) && !type_plain_list(type) &&
            !principal_record_item(unqualified(type))) return NULL;
        if ((f->scheme && f->scheme->parameters[j].rule) || a->rest || a->reference || a->atomic || a->shape || (j >= *offset + op->count && !a->value))
            return NULL;
        if (op->requirement) {
            const Param *formal = &op->requirement->params[at];
            if (type != formal->type || !is(a->name, formal->name->text) || a->copy != formal->copy ||
                a->text_access > formal->text_access) return NULL;
        }
    }
    return f;
}

/* Dynamic callers use the selected contract's defaults, not those
 * declared by an override. Literal defaults have no latent evaluation
 * effects; parse them in the declared parameter representation. */
static bool method_literal_default(const TypeOperation *op, Function *method, Type receiver, unsigned offset, unsigned position) {
    Node *value = method->params[offset + position].value;
    if (!value || !literal(value) || is(value->token, "none")) return false;
    Type target = method_parameter(op, method, receiver, offset, position);
    Literal parsed = parse_literal(value, target, UNKNOWN);
    if (!principal_subtype(parsed.type, target, value->token))
        error(value->token, "incompatible method default in principal inference");
    return true;
}

static Type text_method_representation(TypeSolver *s, const TypeOperation *op, Type receiver, bool constrain) {
    bool edge = is(op->method, "startswith") || is(op->method, "endswith");
    bool trim = is(op->method, "strip") || is(op->method, "lstrip") || is(op->method, "rstrip");
    bool case_mapping = is(op->method, "upper") || is(op->method, "lower") || is(op->method, "reversed");
    bool replace = is(op->method, "replace"), split = is(op->method, "split"), lines = is(op->method, "lines");
    if (replace || split || lines) {
        if ((replace && op->count != 2) || (split && (op->count < 1 || op->count > 2)) ||
            (lines && op->count))
            error(op->site, "invalid arguments to '%s'", op->method->text);
        if (constrain) {
            TypeTermId text = type_atom(s, receiver, op->site);
            if (!lines) type_require_subtype(s, op->arguments[0], text, op->site);
            if (replace) type_require_subtype(s, op->arguments[1], text, op->site);
            else if (split && op->count == 2)
                type_require_subtype(s, op->arguments[1], type_atom(s, I32, op->site), op->site);
            if (op->has_evaluation) {
                type_reason_add(s, op->evaluation, (1u << E_MEMORY) | (lines ? 0 : 1u << E_SEPARATOR));
                type_effect_add(s, op->evaluation, 1u << EFFECT_ALLOC, false);
            }
        }
        return replace ? whole_text_type(receiver) : LIST | immutable_text_type(receiver);
    }
    if (!edge && !trim && !case_mapping) return UNKNOWN;
    if (edge && op->count != 1) error(op->site, "expected one positional argument");
    if (trim && op->count > 1) error(op->site, "expected at most one positional argument");
    if (case_mapping && op->count) error(op->site, "expected no arguments");
    if (constrain && op->count) {
        TypeTermId expected = type_atom(s, receiver, op->site);
        type_require_subtype(s, op->arguments[0], expected, op->site);
    }
    if (case_mapping && constrain && op->has_evaluation) {
        type_reason_add(s, op->evaluation, 1u << E_MEMORY);
        type_effect_add(s, op->evaluation, 1u << EFFECT_ALLOC, false);
    }
    return edge ? BOOL | (receiver & TAINT) : trim ? immutable_text_type(receiver) : whole_text_type(receiver);
}

static Type list_mutation_representation(TypeSolver *s, const TypeOperation *op, Type receiver, bool constrain) {
    bool append = is(op->method, "append"), extend = is(op->method, "extend");
    bool insert = is(op->method, "insert"), remove = is(op->method, "remove"), pop = is(op->method, "pop");
    bool clear = is(op->method, "clear"), reverse = is(op->method, "reverse"), sort = is(op->method, "sort");
    if (!append && !extend && !insert && !remove && !pop && !clear && !reverse && !sort) return UNKNOWN;
    if (op->read_only) error(op->site, "cannot change immutable list storage in principal inference");
    unsigned expected = insert ? 2 : append || extend || remove || (pop && op->count) ? 1 : 0;
    if (op->count != expected) error(op->site, "%s expects %u arguments", op->method->text, expected);
    Type item = element(receiver);
    if (sort && (list_depth(receiver) != 1 || (!integer(item) && !floating(item) && !string(item) && unqualified(item)!=BOOL)))
        return UNKNOWN;
    bool indexed = insert || remove || (pop && op->count);
    if (indexed) {
        Type index = type_single_atom(s, op->arguments[0]);
        if (!index) return UNKNOWN;
        if (!integer(index) || (index & WRAP))
            error(op->site, "index must be an integer with checked arithmetic in principal inference");
    }
    if (constrain) {
        if (append || insert) {
            TypeTermId target = type_atom(s, item, op->site);
            type_require_storage(s, op->arguments[insert ? 1 : 0], target, op->site, STORE_ELEMENT);
        } else if (extend) {
            TypeTermId target = type_atom(s, receiver, op->site);
            type_require_store(s, op->arguments[0], target, op->site);
        }
        if (op->has_evaluation && !clear) {
            bool length_only = pop && !indexed && list_depth(receiver) == 1 &&
                               (integer(item) || floating(item) || unqualified(item) == BOOL);
            type_reason_add(s, op->evaluation, (length_only ? 0 : 1u << E_MEMORY) |
                                             (indexed || pop ? 1u << P_INDEX : 0));
            // A path through a containing collection can still need
            // independent parent storage. The concrete place checker
            // supplies that effect; a direct scalar pop has none.
            if (length_only) type_reason_defer(s, op->evaluation, 1u << E_MEMORY);
            else type_effect_add(s, op->evaluation, 1u << EFFECT_ALLOC, false);
        }
    }
    return remove || pop ? item : VOID;
}

/* Mutating and combining homogeneous tables use their established layout;
   do not infer new key or item types from a mutation of existing storage. */
typedef enum {
    NO_TABLE_METHOD, TABLE_CLEAR_METHOD, TABLE_UPDATE_METHOD, SET_ADD_METHOD,
    SET_REMOVE_METHOD, SET_DISCARD_METHOD, DICT_POP_METHOD, SET_COMBINE_METHOD
} PrincipalTableMethod;

static PrincipalTableMethod principal_table_method(const TypeOperation *op, bool dict) {
    if (is(op->method, "clear")) return TABLE_CLEAR_METHOD;
    if (is(op->method, "update")) return TABLE_UPDATE_METHOD;
    if (dict) return is(op->method, "pop") ? DICT_POP_METHOD : NO_TABLE_METHOD;
    if (is(op->method, "add")) return SET_ADD_METHOD;
    if (is(op->method, "remove")) return SET_REMOVE_METHOD;
    if (is(op->method, "discard")) return SET_DISCARD_METHOD;
    if (is(op->method, "union") || is(op->method, "intersection") || is(op->method, "difference"))
        return SET_COMBINE_METHOD;
    return NO_TABLE_METHOD;
}

static void table_method_constraints(TypeSolver *s, const TypeOperation *op, PrincipalTableMethod method,
                                     TypeTermId receiver, TypeTermId key, bool constrain) {
    if (method != SET_COMBINE_METHOD && op->read_only)
        error(op->site, "cannot change immutable table storage in principal inference");
    unsigned count = method == TABLE_CLEAR_METHOD ? 0 : 1;
    if (op->count != count) error(op->site, "%s expects %u arguments", op->method->text, count);
    if (!constrain) return;
    if (count) type_require_store(s, op->arguments[0],
                                  method == TABLE_UPDATE_METHOD || method == SET_COMBINE_METHOD ? receiver : key, op->site);
    if (op->has_evaluation && method != TABLE_CLEAR_METHOD) {
        unsigned reasons = 1u << E_MEMORY;
        if (method == TABLE_UPDATE_METHOD || method == SET_COMBINE_METHOD || method == SET_ADD_METHOD)
            reasons |= 1u << E_RANDOM;
        if (method == SET_REMOVE_METHOD || method == DICT_POP_METHOD) reasons |= ABSENT_MASK;
        type_reason_add(s, op->evaluation, reasons);
        type_effect_add(s, op->evaluation, 1u << EFFECT_ALLOC, false);
    }
}

static Type table_method_representation(TypeSolver *s, const TypeOperation *op, Type receiver, bool constrain) {
    PrincipalTableMethod method = principal_table_method(op, table_item(receiver) != UNKNOWN);
    if (!method) return UNKNOWN;
    TypeTermId layout = constrain ? type_atom(s, receiver, op->site) : 0;
    TypeTermId key = constrain ? type_atom(s, table_key(receiver), op->site) : 0;
    table_method_constraints(s, op, method, layout, key, constrain);
    return method == SET_COMBINE_METHOD ? receiver :
           method == DICT_POP_METHOD ? table_item(receiver) | table_taint(receiver) : VOID;
}

/* Text expressions can carry distinct concrete lower bounds (for example
 * ASCII interpolation literals and an arbitrary str fragment). A method
 * on their materialized text join is not unresolved merely because those
 * bounds are not identical. Other representation families retain the
 * ordinary exact receiver requirement. */
static Type text_lower_join(const TypeSolver *s, TypeTermId id, Token *site) {
    Type receiver = UNKNOWN;
    const TypeSlot *slot = &s->nodes[id];
    if (slot->term.kind != VARIABLE_SHAPE) return UNKNOWN;
    for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in) {
        TypeTermId lower = s->edges[edge].lower;
        if (s->nodes[lower].term.kind == VARIABLE_SHAPE) continue;
        Type type = refined_value((Ref){.type = type_single_atom(s, lower)}).type;
        if (type == NEVER) continue;
        if (!string(type) || (receiver && wide_string(receiver) != wide_string(type))) return UNKNOWN;
        receiver = type_concrete_join(receiver, type, site);
    }
    return receiver;
}

/* A control-flow union may have one physical representation but
 * differing taint qualifiers. Preserve every lower bound and compute
 * the tainted join only at a read/operation boundary. Invariant mutable
 * storage must still have an exact type. */
static Type qualifier_lower_join(const TypeSolver *s, TypeTermId id) {
    const TypeSlot *slot = &s->nodes[id];
    if (slot->term.kind != VARIABLE_SHAPE) return UNKNOWN;
    Type result = UNKNOWN;
    for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in) {
        TypeTermId lower = s->edges[edge].lower;
        if (s->nodes[lower].term.kind == VARIABLE_SHAPE) continue;
        Type actual = type_single_atom(s, lower);
        if (actual == NEVER) continue;
        if (!actual || (result && ((result ^ actual) & ~TAINT))) return UNKNOWN;
        result |= actual;
    }
    return result;
}

/* Formatting consumes each alternative independently. Joining the
 * formatted results does not require one concrete payload layout. */
static Type format_representation(Type input, Type target) {
    Type left = refined_value((Ref){.type = input}).type;
    Type formatted = UNKNOWN;
    if (string(left)) formatted = left;
    else if (integer(left) || floating(left) || unqualified(left) == BOOL || quantity(left))
        formatted = ASCII | (left & TAINT);
    else if (type_plain_list(left) || table_type(left) || record(list_leaf(left)))
        formatted = STR | (left & TAINT);
    if (!formatted || !target) return formatted;
    Type result = target | (left & TAINT);
    return text_view_type(left) && text_width(left) == text_width(result) ? immutable_text_type(result) : result;
}

static Type format_lower_join(const TypeSolver *s, const TypeOperation *op) {
    const TypeSlot *slot = &s->nodes[op->left];
    if (slot->term.kind != VARIABLE_SHAPE) return UNKNOWN;
    Type result = UNKNOWN;
    for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in) {
        TypeTermId lower = s->edges[edge].lower;
        if (s->nodes[lower].term.kind == VARIABLE_SHAPE) continue;
        Type actual = type_single_atom(s, lower);
        if (actual == NEVER) continue;
        Type formatted = format_representation(actual, op->cast_target);
        if (!formatted) return UNKNOWN;
        result = type_concrete_join(result, formatted, op->site);
    }
    return result;
}

static Type method_representation(TypeSolver *s, const TypeOperation *op, bool constrain) {
    Type receiver = refined_value((Ref){.type = type_single_atom(s, op->left)}).type;
    if (!receiver && !op->requirement) {
        receiver = text_lower_join(s, op->left, op->site);
        // len() and join() observe collection storage without modifying
        // or selecting an element's invariant write representation.
        if (!receiver && (is(op->method, "len") || is(op->method, "join"))) {
            Type joined = qualifier_lower_join(s, op->left);
            if ((joined & LIST) && text_view_type(element(joined))) receiver = joined;
        }
    }
    Function *generator = receiver ? generator_of(receiver) : NULL;
    if (!op->requirement && generator && is(op->method, "next")) {
        if (op->count) error(op->site, "a stored generator only supports .next() without arguments");
        if (!generator->yield_typed) return UNKNOWN;
        if (constrain && op->has_evaluation) {
            type_effect_add(s, op->evaluation, 0, true);
            type_reason_add(s, op->evaluation, ABSENT_MASK);
        }
        return generator->yield_type;
    }
    Record *tagged = record(receiver);
    if (!op->requirement && tagged && tagged->capability) {
        unsigned rights;
        Type row;
        bool protected_source;
        if (database_principal_layout(receiver, &rights, &row, &protected_source)) {
            if (rights == DB_HANDLE) {
                if (!is(op->method, "open") || op->count)
                    error(op->site, "a protected handle only accepts open() without arguments");
                if (constrain && op->has_evaluation) {
                    type_effect_add(s, op->evaluation, 1u << EFFECT_DB_READ, false);
                    type_reason_add(s, op->evaluation, (1u << E_DENIED) | (1u << E_REVOKED));
                }
                return database_principal_open(receiver);
            }
            if (rights == DB_ROWS && is(op->method, "get") && op->count == 1) {
                if (constrain) type_require_subtype(s, op->arguments[0], type_atom(s, I32, op->site), op->site);
                return database_principal_protected_handle(receiver);
            }
        }
    }
    if (!op->requirement && tagged && tagged->tag_type && !op->count && is(op->method, "tag"))
        return tagged->tag_type | (receiver & TAINT);
    if (op->reverse_option && (!type_plain_list(receiver) || op->requirement)) return UNKNOWN;
    if (vector_type(receiver) && !op->requirement) {
        bool mask = mask_type(receiver);
        if (is(op->method, "dot") && !mask) {
            if (op->count != 1) error(op->site, "dot requires one vector");
            Type other = type_single_atom(s, op->arguments[0]);
            if (!other) return UNKNOWN;
            if (!vector_type(other) || unqualified(other) != unqualified(receiver))
                error(op->site, "dot requires compatible vector types");
            return vector_scalar(receiver) | ((receiver | other) & TAINT);
        }
        if (op->count) error(op->site, "%s takes no arguments", op->method->text);
        if (mask && (is(op->method, "any") || is(op->method, "all"))) return BOOL | (receiver & TAINT);
        if (is(op->method, "sum")) return (mask ? I32 : vector_scalar(receiver)) | (receiver & TAINT);
        return UNKNOWN;
    }
    if (receiver && is(op->method, "len") && !op->count) {
        if (table_type(receiver) && !op->requirement) return I32 | table_taint(receiver);
        if (sequence(receiver)) return I32 | (receiver & TAINT);
        Record *r = record(receiver);
        if (r && r->tuple) return I32;
    }
    if (!op->requirement && is(op->method, "join") &&
        (((receiver & LIST) && !pointer_type(receiver)) || table_type(receiver))) {
        Type item;
        if (table_type(receiver)) {
            item = table_item(receiver);
            if (!item) item = table_key(receiver);
            item |= table_taint(receiver);
        } else item = element(receiver);
        if (!string(item)) error(op->site, "join requires a collection of strings");
        if (op->count > 1) error(op->site, "expected at most one positional argument");
        Type result = whole_text_type(item);
        if (constrain && op->count)
            type_require_subtype(s, op->arguments[0], type_atom(s, result, op->site), op->site);
        if (constrain && op->has_evaluation) {
            type_reason_add(s, op->evaluation, 1u << E_MEMORY);
            type_effect_add(s, op->evaluation, 1u << EFFECT_ALLOC, false);
        }
        return result;
    }
    if (!op->requirement && string(receiver)) {
        Type text = text_method_representation(s, op, receiver, constrain);
        if (text) return text;
    }
    bool index = is(op->method, "index");
    if (!op->requirement && (index || is(op->method, "count")) &&
        (string(receiver) || (type_plain_list(receiver) && list_depth(receiver) == 1))) {
        if (op->count != 1) error(op->site, "expected one positional argument");
        if (constrain) {
            Type needle = byte_string(receiver) ? STR | (receiver & TAINT) :
                          wide_string(receiver) ? receiver : element(receiver);
            TypeTermId expected = type_atom(s, needle, op->site);
            type_require_subtype(s, op->arguments[0], expected, op->site);
            if (index && op->has_evaluation) type_reason_add(s, op->evaluation, ABSENT_MASK);
        }
        return I32 | (receiver & TAINT);
    }
    if (!op->requirement && table_type(receiver)) {
        Type changed = table_method_representation(s, op, receiver, constrain);
        if (changed) return changed;
    }
    if (!op->requirement && table_type(receiver) && table_item(receiver)) {
        if (is(op->method, "get")) {
            if (op->count != 1) error(op->site, "expected one positional argument");
            if (constrain) {
                TypeTermId key = type_atom(s, table_key(receiver), op->site);
                type_require_store(s, op->arguments[0], key, op->site);
                if (op->has_evaluation) type_reason_add(s, op->evaluation, ABSENT_MASK);
            }
            Type key = type_single_atom(s, op->arguments[0]);
            return table_item(receiver) | table_taint(receiver) | (key & TAINT);
        }
        if (is(op->method, "keys") || is(op->method, "values")) {
            if (op->count) error(op->site, "expected no arguments");
            Type item = is(op->method, "values") ? table_item(receiver) : table_key(receiver);
            if (constrain && op->has_evaluation) {
                type_reason_add(s, op->evaluation, 1u << E_MEMORY);
                type_effect_add(s, op->evaluation, 1u << EFFECT_ALLOC, false);
            }
            return list_type(op->site, item) | table_taint(receiver);
        }
    }
    if (!op->requirement && type_plain_list(receiver)) {
        if (is(op->method, "reversed")) {
            if (op->count) error(op->site, "expected no arguments");
            if (constrain && op->has_evaluation) {
                type_reason_add(s, op->evaluation, 1u << E_MEMORY);
                type_effect_add(s, op->evaluation, 1u << EFFECT_ALLOC, false);
            }
            return receiver;
        }
        Type changed = list_mutation_representation(s, op, receiver, constrain);
        if (changed) return changed;
    }
    if (!op->requirement && type_plain_list(receiver) && !op->count &&
        (is(op->method, "sum") || is(op->method, "min") || is(op->method, "max"))) {
        Type item = element(receiver);
        bool sum = is(op->method, "sum");
        if (integer(item) || floating(item) || (!sum && string(item))) {
            if (constrain && op->has_evaluation) {
                unsigned reason = !sum ? ABSENT_MASK : integer(item) && !(item & WRAP) ? 1u << P_OVERFLOW : 0;
                type_reason_add(s, op->evaluation, reason);
            }
            return item;
        }
    }
    if (!op->requirement && type_plain_list(receiver) && list_depth(receiver) == 1 &&
        !op->count && is(op->method, "sorted")) {
        Type item = element(receiver);
        if (integer(item) || floating(item) || string(item) || unqualified(item)==BOOL) {
            if (constrain && op->has_evaluation) {
                type_reason_add(s, op->evaluation, 1u << E_MEMORY);
                type_effect_add(s, op->evaluation, 1u << EFFECT_ALLOC, false);
            }
            return receiver;
        }
    }
    unsigned offset;
    Function *f = method_signature(op, receiver, &offset);
    if (!f) return UNKNOWN;
    if (constrain) {
        for (unsigned j = 0; j < op->count; ++j) {
            TypeTermId target = type_atom(s, method_parameter(op, f, receiver, offset, j), op->site);
            type_require_subtype(s, op->arguments[j], target, op->site);
        }
        for (unsigned j = op->count; j + offset < (unsigned)f->count; ++j)
            (void)method_literal_default(op, f, receiver, offset, j);
    }
    if (applied_method_scheme(f, receiver) && f->scheme->result)
        return instantiate_type(op->site, f->scheme->result, (TypeBindings){f->scheme, record(receiver)->application->arguments});
    return f->result;
}

static Ref quantity_operand(const TypeSolver *s, TypeTermId term, Type type, Type adjacent) {
    const TypeTerm *shape = type_term(s, term);
    Ref value = {.type = type};
    if (shape->kind == LITERAL_SHAPE) {
        Literal parsed = contextual_literal(s, term, UNKNOWN, adjacent);
        Node *literal = shape->literal;
        value = (Ref){.type = parsed.type, .known = true, .bits = parsed.bits,
                      .unit_literal = quantity(parsed.type) != NULL,
                      .zero_literal = literal->kind == LITERAL && !literal->name &&
                                      literal->token->kind == NUMBER && !parsed.bits};
    }
    return value;
}

static bool principal_vector_operand(const TypeSolver *s, TypeTermId id, Type expected, Token *site, Type *qualifier) {
    Type actual = type_single_atom(s, id);
    if (!actual) return false;
    if (vector_type(actual)) {
        if (unqualified(actual) != unqualified(expected))
            error(site, "incompatible vector types");
    } else {
        Type lane = vector_scalar(expected) | TAINT;
        const TypeTerm *term = type_term(s, id);
        if (term->kind == LITERAL_SHAPE) actual = contextual_literal(s, id, vector_scalar(expected), UNKNOWN).type;
        if (!principal_subtype(actual, lane, site)) error(site, "incompatible vector lane type");
    }
    *qualifier |= actual & TAINT;
    return true;
}

static Type intrinsic_representation(const TypeSolver *s, const TypeOperation *op, Type *operand_type) {
    Intrinsic kind = (Intrinsic)op->unit_mode;
    unsigned first = kind == SELECT_VALUE;
    Type condition = first ? type_single_atom(s, op->arguments[0]) : UNKNOWN;
    Type vector = UNKNOWN, qualifier = 0;
    for (unsigned j = first; j < op->count; ++j) {
        Type actual = type_single_atom(s, op->arguments[j]);
        if (!actual) return UNKNOWN;
        if (vector_type(actual)) vector = actual;
    }
    if (vector || mask_type(condition)) {
        if (!vector) error(op->site, "a vector mask requires vector alternatives");
        if (kind != SELECT_VALUE && ((kind != SQUARE_ROOT && kind != FUSED_MULTIPLY_ADD) || !floating(vector_scalar(vector))))
            return UNKNOWN;
        if (first && !principal_vector_operand(s, op->arguments[0], vector_mask(vector), op->site, &qualifier))
            return UNKNOWN;
        for (unsigned j = first; j < op->count; ++j)
            if (!principal_vector_operand(s, op->arguments[j], vector, op->site, &qualifier)) return UNKNOWN;
        if (operand_type) *operand_type = vector | qualifier;
        return vector | qualifier;
    }
    if (first && !condition) return UNKNOWN;
    Type type = UNKNOWN;
    bool real = kind == SQUARE_ROOT || kind == FUSED_MULTIPLY_ADD;
    for (unsigned j = first; j < op->count; ++j) {
        const TypeTerm *term = type_term(s, op->arguments[j]);
        if (term->kind == LITERAL_SHAPE) continue;
        Type actual = type_single_atom(s, op->arguments[j]);
        if (!actual || vector_type(actual) || mask_type(actual)) return UNKNOWN;
        if (actual == NEVER) return NEVER;
        type = type_concrete_join(type, actual, op->site);
    }
    for (unsigned j = first; j < op->count; ++j) {
        const TypeTerm *term = type_term(s, op->arguments[j]);
        if (term->kind != LITERAL_SHAPE) continue;
        Type context = type ? type : real ? F64 : UNKNOWN;
        Node *literal = term->literal;
        Token *number = literal->kind == UNARY ? literal->a->token : literal->token;
        if (number->kind == REAL && integer(context)) context = UNKNOWN;
        Type actual = contextual_literal(s, op->arguments[j], context, UNKNOWN).type;
        type = type_concrete_join(type, actual, op->site);
    }
    if (!type) return UNKNOWN;
    if (operand_type) *operand_type = type;
    return math_scalar_type(op->site, kind, type, condition);
}

static Type operator_representation(const TypeSolver *s, const TypeOperation *op) {
    if (op->intrinsic_call) return intrinsic_representation(s, op, NULL);
    if (op->vector_build) {
        Type qualifier = op->cast_target & TAINT;
        Type lane = vector_scalar(op->cast_target) | TAINT;
        for (unsigned j = 0; j < op->count; ++j) {
            Type actual = type_single_atom(s, op->arguments[j]);
            if (!actual) return UNKNOWN;
            const TypeTerm *term = type_term(s, op->arguments[j]);
            if (term->kind == LITERAL_SHAPE) actual = contextual_literal(s, op->arguments[j], vector_scalar(op->cast_target), UNKNOWN).type;
            if (!principal_subtype(actual, lane, op->site)) error(op->site, "incompatible vector lane type");
            qualifier |= actual & TAINT;
        }
        return op->cast_target | qualifier;
    }
    if (op->contextual_join) {
        TypeTermId pair[] = {op->left, op->right};
        const TypeTermId *arms = op->count ? op->arguments : pair;
        unsigned count = op->count ? op->count : 2;
        Type expected = op->expected_join ? type_single_atom(s, op->expected_join - 1) : UNKNOWN;
        if (op->expected_join && !expected) return UNKNOWN;
        Type predicate = op->join_predicate ? type_single_atom(s, op->join_predicate - 1) : BOOL;
        if (!predicate) return UNKNOWN;
        Type context = NEVER;
        for (unsigned j = 0; j < count; ++j) {
            TypeTermId arm = arms[j];
            if (type_term(s, arm)->kind == LITERAL_SHAPE) continue;
            Type actual = type_result_representation(s, arm, op->site);
            if (!actual) return UNKNOWN;
            context = type_concrete_join(context, actual, op->site);
        }
        Type result = context;
        for (unsigned j = 0; j < count; ++j) {
            TypeTermId arm = arms[j];
            if (type_term(s, arm)->kind != LITERAL_SHAPE) continue;
            Type actual = contextual_literal(s, arm, expected, context == NEVER ? UNKNOWN : context).type;
            result = type_concrete_join(result, actual, op->site);
        }
        return result != NEVER && result != VOID ? result | (predicate & TAINT) : result;
    }
    Type left = type_single_atom(s, op->left);
    Type right = op->binary ? type_single_atom(s, op->right) : UNKNOWN;
    if ((op->binary && (op->op == ADD || (op->op >= EQ && op->op <= GE))) ||
        op->formatting || op->text_conversion) {
        if (!left) left = text_lower_join(s, op->left, op->site);
        if (op->binary && !right) right = text_lower_join(s, op->right, op->site);
    }
    if (!left && op->formatting) return format_lower_join(s, op);
    if (!left || (op->binary && !right)) return UNKNOWN;
    if (op->link_presence) {
        if (left == NEVER) return NEVER;
        if (!linked_pointer(left) || !linked_pointer(right) || (right & OPTIONAL_POINTER) ||
            !type_concrete_subtype(left & ~OPTIONAL_POINTER, right))
            error(op->site, "incompatible linked node pointer in principal inference");
        return right;
    }
    if (op->nullable_choice) {
        if (!linked_pointer(right)) return left;
        if (!(right & OPTIONAL_POINTER)) error(op->site, "none requires a nullable node pointer");
        if (left != NEVER && !type_concrete_subtype(left, right))
            error(op->site, "incompatible nullable node pointer in principal inference");
        return right;
    }
    if (op->label_count) {
        if (left == NEVER) return NEVER;
        Record *r = record(left);
        if (r && r->tag_type) {
            if (op->label_count != (unsigned)r->count)
                error(op->site, "goto requires one label per variant of %s", type_string(left));
            for (int j = 0; j < r->count; ++j) {
                Record *variant = record(r->fields[j].type);
                if (!variant || variant->count) error(op->site, "goto index variants cannot have payloads");
                if (op->module != r->module && (private_name(r->name) || private_name(r->fields[j].name)))
                    error(op->site, "goto cannot dispatch private variants");
            }
        } else if (!integer(left) || (left & WRAP))
            error(op->site, "goto requires a checked integer index or a payload-free union");
        return BOOL; // validates a selector, not a value in the source language
    }
    if (op->quantity_conversion)
        return quantity_principal_to(op->site, quantity_operand(s, op->left, left, UNKNOWN), op->quantity_unit, op->unit_mode);
    if (op->predicate_join) {
        if (unqualified(left) != BOOL || unqualified(right) != BOOL)
            error(op->site, "a composed predicate requires boolean operands");
        return BOOL | ((left | right) & TAINT);
    }
    if (op->disjoint) {
        if (!pointer_type(left) || !pointer_type(right)) error(op->site, "disjoint expects two pointers");
        if (linked_pointer(left) || linked_pointer(right)) unsupported(op->site, "disjoint on linked graphs");
        return BOOL;
    }
    if (op->iteration_write) {
        if (string(left) && !text_view_type(left)) return VOID;
        if (!type_plain_list(left) || text_view_type(element(left)) || linear(element(left)))
            error(op->site, "iteration write requires mutable ordinary list or whole-string elements in principal inference");
        return VOID;
    }
    if (op->stream_store) {
        if (!stream_type(left))
            error(op->site, "stream requires a list of 32-bit or 64-bit integers or floats");
        return VOID;
    }
    if (op->prefetch) {
        if (!sequence(left) || row_record(left))
            error(op->site, "prefetch requires a list or string with a native element layout");
        if (op->binary && (!integer(right) || (right & WRAP)))
            error(op->site, "expected a checked integer index");
        if (op->count) {
            TypeTermId locality = op->arguments[0];
            Type type = type_single_atom(s, locality);
            if (!type) return UNKNOWN;
            if (!integer(type))
                error(op->site, "prefetch locality must be a constant integer from 0 to 3");
            if (type_term(s, locality)->kind == LITERAL_SHAPE &&
                parse_literal(type_term(s, locality)->literal, UNKNOWN, UNKNOWN).bits > 3)
                error(op->site, "prefetch locality must be a constant integer from 0 to 3");
        }
        return VOID;
    }
    if (op->list_sum) {
        if (!sequence(left) || string(left)) error(op->site, "sum requires a list");
        Type item = element(left);
        if (!integer(item) && !floating(item))
            error(op->site, "sum requires a numeric list");
        if (op->binary) {
            if (!integer(right) || (right & TAINT)) error(op->site, "split requires a constant integer");
            if (type_term(s, op->right)->kind == LITERAL_SHAPE) {
                uint64_t bits = parse_literal(type_term(s, op->right)->literal, UNKNOWN, UNKNOWN).bits;
                if (!bits || bits > MAX_SPLIT) error(op->site, "split requires a constant integer from 1 to %u", MAX_SPLIT);
            }
            if (floating(item) && !op->reassociate)
                error(op->site, "a split floating reduction requires reassociate");
        }
        return item;
    }
    if (op->generator_sum) {
        Type item = refined_value((Ref){.type = left}).type;
        if (!integer(item) && !floating(item)) error(op->site, "sum over a generator requires numeric values");
        return item;
    }
    if (op->address) {
        if (pointer_type(left) || list_depth(left) ||
            (!plain_target(left) && !(pool_layout(left) && !op->binary && !op->indexed_address)))
            error(op->site, "expected a pointer to a scalar or plain record");
        if (op->binary && (!pointer_type(right) || (right & OPTIONAL_POINTER) ||
                           pool_pointer(right) || linked_pointer(right)))
            error(op->site, "expected a safe borrowed pointer");
        return borrow_pointer_type(left, op->binary ? right : 0, op->indexed_address, op->read_only);
    }
    if (op->range) {
        if (!integer(left) || !integer(right) || ((left | right) & TAINT))
            error(op->site, "range endpoints must be untainted integers");
        return type_concrete_join(left, right, op->site);
    }
    if (op->text_conversion) {
        if (!string(left)) error(op->site, "expected a string");
        Type result = op->cast_target | (left & TAINT);
        return text_view_type(left) && text_width(left) == text_width(result) ?
               immutable_text_type(result) : result;
    }
    if (op->formatting) return format_representation(left, op->cast_target);
    if (op->cast_target || op->dependent_cast) {
        Type target = (op->dependent_cast ? right : op->cast_target) | (left & TAINT);
        if (op->dependent_cast && (pointer_type(target) || pointer_type(left)))
            error(op->site, "pointer casts require unsafe");
        Type a = refined_value((Ref){.type = left}).type;
        Type b = refined_value((Ref){.type = target}).type;
        if (quantity(target) && type_term(s, op->left)->kind == LITERAL_SHAPE) {
            Literal parsed = contextual_literal(s, op->left, target, UNKNOWN);
            if (quantity_principal_convertible(op->site, parsed.type, target, true)) return target;
        }
        if (((integer(a) || floating(a)) && (integer(b) || floating(b))) ||
            ((quantity(left) || quantity(target)) && quantity_principal_convertible(op->site, left, target, true)) ||
            (record(target) && record(target)->refinement && principal_subtype(a, b, op->site)) ||
            principal_subtype(left, target, op->site))
            return target;
        return UNKNOWN;
    }
    if (vector_type(left) || vector_type(right)) {
        Type vector = (vector_type(left) ? left : right) | ((left | right) & TAINT);
        TypeTermId terms[] = {op->left, op->right};
        Type values[] = {left, right};
        for (unsigned j = 0; j < (op->binary ? 2u : 1u); ++j) {
            Type value = values[j];
            if (vector_type(value)) {
                if (unqualified(value) != unqualified(vector))
                    error(op->site, "incompatible vector types");
            } else {
                const TypeTerm *term = type_term(s, terms[j]);
                Type lane = vector_scalar(vector) | (vector & TAINT);
                if (term->kind == LITERAL_SHAPE) value = contextual_literal(s, terms[j], lane, UNKNOWN).type;
                if (!principal_subtype(value, lane, op->site))
                    error(op->site, "incompatible vector lane type");
            }
        }
        return vector_operator_type(op->site, op->op, vector);
    }
    left = refined_value((Ref){.type = left}).type;
    right = refined_value((Ref){.type = right}).type;
    if (op->op == CONTAINS && string(right)) {
        if (string(left)) {
            if (wide_string(left) != wide_string(right))
                error(op->site, "mixing utf16 and byte strings requires an explicit conversion");
        } else {
            Type target = element(right) | (left & TAINT);
            const TypeTerm *needle = type_term(s, op->left);
            if (needle->kind == LITERAL_SHAPE) left = contextual_literal(s, op->left, target, UNKNOWN).type;
            if (!principal_subtype(left, target, op->site)) error(op->site, "incompatible string membership element");
        }
        return BOOL | ((left | right) & TAINT);
    }
    if (quantity(left) || quantity(right)) {
        bool left_literal = type_term(s, op->left)->kind == LITERAL_SHAPE;
        bool right_literal = op->binary && type_term(s, op->right)->kind == LITERAL_SHAPE;
        Ref a = quantity_operand(s, op->left, left, right_literal ? UNKNOWN : right);
        Ref b = op->binary ? quantity_operand(s, op->right, right, left_literal ? UNKNOWN : left) : (Ref){0};
        return quantity_principal_operation(op->site, op->op, a, b);
    }
    if (op->binary && op->op == MUL && (string(left) || string(right))) {
        Type text = string(left) ? left : right;
        Type count = string(left) ? right : left;
        if (!integer(count)) error(op->site, "string repetition requires an integer count");
        return text | (count & TAINT);
    }
    if (op->binary && (op->op == EQ || op->op == NE)) {
        if (type_plain_list(left) && type_plain_list(right)) {
            Type comparable = type_concrete_join(left, right, op->site);
            return BOOL | (comparable & TAINT);
        }
        if (table_type(left) && table_type(right)) {
            if ((unqualified(left) & ~FLAT_TABLE) != (unqualified(right) & ~FLAT_TABLE))
                error(op->site, "incompatible table comparison");
            return BOOL | table_taint(left) | table_taint(right);
        }
        if (pointer_type(left) && pointer_type(right)) {
            if (pointee(left) != pointee(right)) error(op->site, "incompatible pointer comparison");
            return BOOL;
        }
    }
    bool left_scalar = integer(left) || floating(left) || unqualified(left) == BOOL;
    bool right_scalar = integer(right) || floating(right) || unqualified(right) == BOOL;
    if (!left_scalar || (op->binary && !right_scalar)) {
        if (op->binary && string(left) && string(right)) {
            // String literals have an adjacent encoding context just as
            // numeric literals have an adjacent scalar type. Do not infer
            // a conversion between two already typed strings.
            const TypeTerm *a = type_term(s, op->left), *b = type_term(s, op->right);
            if (a->kind == LITERAL_SHAPE && b->kind != LITERAL_SHAPE)
                left = contextual_literal(s, op->left, UNKNOWN, right).type;
            else if (b->kind == LITERAL_SHAPE && a->kind != LITERAL_SHAPE)
                right = contextual_literal(s, op->right, UNKNOWN, left).type;
            if (op->op == ADD) return whole_text_type(type_concrete_join(left, right, op->site));
            if (op->op >= EQ && op->op <= GE) {
                Type comparable = type_concrete_join(left, right, op->site);
                return BOOL | (comparable & TAINT);
            }
        }
        if (!record(left) && !record(right)) return UNKNOWN;
        Check lookup = {.module = op->module};
        if (op->binary && type_term(s, op->left)->kind == LITERAL_SHAPE) {
            Type hint = operation_hint(&lookup, op->op, right, true);
            if (hint) left = contextual_literal(s, op->left, UNKNOWN, hint).type;
        } else if (op->binary && type_term(s, op->right)->kind == LITERAL_SHAPE) {
            Type hint = operation_hint(&lookup, op->op, left, false);
            if (hint) right = contextual_literal(s, op->right, UNKNOWN, hint).type;
        }
        return declared_operator_result(op->module, op->site, op->op, left, op->binary ? right : UNKNOWN);
    }
    if (op->binary) {
        const TypeTerm *a = type_term(s, op->left), *b = type_term(s, op->right);
        if (a->kind == LITERAL_SHAPE && b->kind != LITERAL_SHAPE)
            left = contextual_literal(s, op->left, UNKNOWN, right).type;
        else if (b->kind == LITERAL_SHAPE && a->kind != LITERAL_SHAPE)
            right = contextual_literal(s, op->right, UNKNOWN, left).type;
        else if (a->kind == LITERAL_SHAPE && b->kind == LITERAL_SHAPE) {
            if (left == U64) left = contextual_literal(s, op->left, UNKNOWN, UNKNOWN).type;
            if (right == U64) right = contextual_literal(s, op->right, UNKNOWN, UNKNOWN).type;
        }
    }
    Type operand = op->binary ? type_concrete_join(left, right, op->site) : left;
    Type result = type_scalar_result(op->op, operand);
    if (!result) error(op->site, "operator '%s' is not defined for %s", op->site->text, type_string(operand));
    return result;
}

static Function *body_operator_candidate(const TypeSolver *s, const TypeOperation *op, Type *arguments) {
    if (op->method || op->index_read || op->index_write || op->cast_target || op->dependent_cast || op->formatting || op->range || op->address || op->predicate_join || op->generator_sum || op->list_sum || op->prefetch || op->stream_store || op->iteration_write || op->disjoint || op->label_count || op->nullable_choice || op->link_presence || op->quantity_conversion || op->contextual_join || op->intrinsic_call) return NULL;
    Type left = type_single_atom(s, op->left);
    Type right = op->binary ? type_single_atom(s, op->right) : UNKNOWN;
    left = refined_value((Ref){.type = left}).type;
    right = refined_value((Ref){.type = right}).type;
    if (!left || (op->binary && !right) || (!record(left) && !record(right))) return NULL;
    Check lookup = {.module = op->module};
    if (op->binary && type_term(s, op->left)->kind == LITERAL_SHAPE) {
        Type hint = operation_hint(&lookup, op->op, right, true);
        if (hint) left = contextual_literal(s, op->left, UNKNOWN, hint).type;
    } else if (op->binary && type_term(s, op->right)->kind == LITERAL_SHAPE) {
        Type hint = operation_hint(&lookup, op->op, left, false);
        if (hint) right = contextual_literal(s, op->right, UNKNOWN, hint).type;
    }
    Function *f = typed_operator_candidate(op->module, op->site, op->op, left, right, arguments);
    return f && !f->result && !f->scheme && !f->result_names && !f->targets && !f->implicit && !f->owner ? f : NULL;
}

static Function *body_operation_candidate(const TypeSolver *s, const TypeOperation *op, Type *args,
                                          unsigned *count) {
    if (op->reverse_option) return NULL;
    if (op->index_read || op->index_write) {
        Type receiver = type_single_atom(s, op->left), indices[MAX_ARGS];
        Node *literals[MAX_ARGS] = {0};
        if (!receiver || !record(receiver) || op->count >= MAX_ARGS) return NULL;
        for (unsigned j = 0; j < op->count; ++j) {
            const TypeTerm *arg = type_term(s, op->arguments[j]);
            indices[j] = type_single_atom(s, op->arguments[j]);
            if (arg->kind == LITERAL_SHAPE) literals[j] = arg->literal;
            else if (!indices[j]) return NULL;
        }
        Function *f = typed_index_candidate(op->module, op->site, receiver, indices, literals, op->count, op->index_write, args);
        *count = op->count + 1;
        return f && !f->scheme && !f->result_names && !f->targets && !f->implicit && !f->owner ? f : NULL;
    }
    if (op->method) {
        unsigned offset;
        Type receiver = type_single_atom(s, op->left);
        Function *method = method_signature(op, receiver, &offset);
        if (!method || method->result || method->implicit || !offset ||
            (unsigned)method->count < offset + op->count || method->count > MAX_ARGS) return NULL;
        args[0] = receiver;
        for (unsigned j = 0; j < op->count; ++j) {
            const TypeTerm *arg = type_term(s, op->arguments[j]);
            Type actual = type_single_atom(s, op->arguments[j]);
            Type target = method_parameter(op, method, receiver, offset, j);
            if (arg->kind == LITERAL_SHAPE) actual = contextual_literal(s, op->arguments[j], target, UNKNOWN).type;
            if (!actual || !principal_subtype(actual, target, op->site)) return NULL;
            args[offset + j] = target;
        }
        for (unsigned j = op->count; j + offset < (unsigned)method->count; ++j) {
            if (!method_literal_default(op, method, receiver, offset, j)) return NULL;
            args[offset + j] = method_parameter(op, method, receiver, offset, j);
        }
        *count = (unsigned)method->count;
        return method;
    }
    *count = op->binary ? 2u : 1u;
    return body_operator_candidate(s, op, args);
}

static bool solve_operator_body(TypeSolver *s, TypeOperation *op) {
    if (!s->overload_inference) return false;
    Type args[MAX_ARGS];
    unsigned count = 0;
    Function *f = body_operation_candidate(s, op, args, &count);
    if (!f) return false;
    TypeTermId arrow = s->overload_inference(s->overload_context, f, args, count, op->site);
    const TypeTerm *shape = type_term(s, arrow);
    type_require_subtype(s, shape->result, op->result, op->site);
    if (op->has_evaluation) type_effect_include(s, shape->effects, op->evaluation, op->site);
    if (!op->method && op->op >= EQ && op->op <= GE)
        type_require_subtype(s, op->result, type_boolean(), op->site);
    op->selected = f;
    Type *copy = allocate(count * sizeof(*copy));
    memcpy(copy, args, count * sizeof(*copy));
    op->selected_args = copy;
    op->selected_count = count;
    op->solved = true;
    return true;
}

/* A declared homogeneous function-view list already has its item layout
   constrained structurally. Do not wait for the runtime's nominal view ID to
   infer ordinary list operations. Scalar/record storage keeps the existing
   representation-based checks, including contextual literal stores. */
static bool solve_callable_list_method(TypeSolver *s, TypeOperation *op) {
    if (!op->method || op->requirement) return false;
    const TypeTerm *receiver = type_term(s, op->left);
    if (receiver->kind != LIST_SHAPE) return false;
    TypeTermId item = receiver->result;
    if (type_term(s, item)->kind != FUNCTION_SHAPE) return false;
    bool length = is(op->method, "len"), append = is(op->method, "append"), extend = is(op->method, "extend");
    bool insert = is(op->method, "insert"), remove = is(op->method, "remove"), pop = is(op->method, "pop");
    bool clear = is(op->method, "clear"), reverse = is(op->method, "reverse");
    if (!length && !append && !extend && !insert && !remove && !pop && !clear && !reverse) return false;
    if (!length && op->read_only) error(op->site, "cannot change immutable list storage in principal inference");
    if (receiver->count && !length && !reverse) error(op->site, "a fixed collection cannot change size");
    unsigned expected = insert ? 2 : append || extend || remove || (pop && op->count) ? 1 : 0;
    if (op->count != expected) error(op->site, "%s expects %u arguments", op->method->text, expected);
    bool indexed = insert || remove || (pop && op->count);
    if (indexed) {
        Type index = type_single_atom(s, op->arguments[0]);
        if (!index) return false;
        if (!integer(index) || (index & WRAP)) error(op->site, "index must be an integer with checked arithmetic in principal inference");
    }
    if (append || insert) type_require_subtype(s, op->arguments[insert ? 1 : 0], item, op->site);
    else if (extend) type_require_subtype(s, op->arguments[0], op->left, op->site);
    if (op->has_evaluation && !length && !clear) {
        type_reason_add(s, op->evaluation, (1u << E_MEMORY) | (indexed || pop ? 1u << P_INDEX : 0));
        type_effect_add(s, op->evaluation, 1u << EFFECT_ALLOC, false);
    }
    TypeTermId result = remove || pop ? item : type_atom(s, length ? I32 : VOID, op->site);
    type_require_subtype(s, result, op->result, op->site);
    op->structural_method = op->solved = true;
    return true;
}

/* Closure has already propagated each non-variable lower bound. Accept a
   single established table layout, including one returned by an earlier
   structural operation. Do not silently pick one arm of a joined receiver. */
static TypeTermId structural_table_layout(const TypeSolver *s, TypeTermId receiver) {
    const TypeSlot *slot = &s->nodes[receiver];
    if (slot->term.kind == TABLE_SHAPE && !slot->term.fresh) return receiver;
    if (slot->term.kind != VARIABLE_SHAPE) return 0;
    TypeTermId result = 0;
    for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in) {
        TypeTermId lower = s->edges[edge].lower;
        const TypeTerm *term = &s->nodes[lower].term;
        if (term->kind == VARIABLE_SHAPE || (term->kind == ATOM_SHAPE && term->atom == NEVER)) continue;
        if (term->kind != TABLE_SHAPE || term->fresh || (result && result != lower)) return 0;
        result = lower;
    }
    return result;
}

/* Operations returning void or the same table layout do not need to know
   the concrete key or item atom. Keep their store constraints and outcome
   rows in the symbolic generic contract. Pop continues through the concrete
   path so its result includes taint from both table columns. */
static bool solve_structural_table_method(TypeSolver *s, TypeOperation *op) {
    if (!op->method || op->requirement) return false;
    TypeTermId layout = structural_table_layout(s, op->left);
    if (!layout) return false;
    const TypeTerm *receiver = type_term(s, layout);
    PrincipalTableMethod method = principal_table_method(op, receiver->dictionary);
    if (!method || method == DICT_POP_METHOD) return false;
    TypeTermId key = type_arguments_of(receiver)[0];
    table_method_constraints(s, op, method, layout, key, true);
    TypeTermId result = method == SET_COMBINE_METHOD ? layout : type_atom(s, VOID, op->site);
    type_require_subtype(s, result, op->result, op->site);
    op->structural_layout = layout;
    op->structural_method = op->solved = true;
    return true;
}

static bool solve_callable_field_method(TypeSolver *s, TypeOperation *op) {
    if (!op->method || op->requirement || op->reverse_option || !s->projection_inference) return false;
    Type receiver = type_single_atom(s, op->left);
    if (!receiver || pointer_type(receiver) || list_depth(receiver) || table_type(receiver)) return false;
    Record *r = record(receiver);
    if (!r || r->view_of || r->tag_type || r->capability || r->callable || find_method(r, op->method)) return false;
    int index = lookup_field(r, op->method);
    if (index < 0) return false;
    Field *field = &r->fields[index];
    TypeRule *view = callable_view_rule(field->type);
    if (!view || view->open) return false;
    if (field->name && field->scope != op->module && private_name(field->name))
        error(op->site, "cannot access a private field in principal inference");
    TypeTermId signature = projected_type(s, field->type, field->scope, op->site);
    const TypeTerm *arrow = type_term(s, signature);
    if (arrow->kind != FUNCTION_SHAPE) return false;
    if (arrow->count != op->count) error(op->site, "function field '%s' expects %u arguments", op->method->text, arrow->count);
    EffectRowId effects = type_effect_row(s, op->site);
    TypeTermId required = type_function(s, op->arguments, op->count, op->result, effects, op->site);
    type_require_subtype(s, signature, required, op->site);
    if (op->has_evaluation) type_effect_include(s, effects, op->evaluation, op->site);
    op->structural_method = op->solved = true;
    return true;
}

/* Keyed ordering applies the callback to the established element type,
 * including nominal row records. It returns the original collection
 * layout (or void for in-place sort) and carries callback effects plus
 * the order buffer allocation. The comparison is an ordinary operator
 * obligation; unresolved key representations cannot certify the call. */
static bool solve_keyed_list_order(TypeSolver *s, TypeOperation *op) {
    if (!op->key_option || op->requirement) return false;
    Type receiver = type_single_atom(s,op->left);
    if (!receiver || !type_plain_list(receiver)) return false;
    bool change = is(op->method,"sort");
    if (change && op->read_only) error(op->site,"cannot change immutable list storage in principal inference");
    if (!change && !is(op->method,"sorted")) return false;
    TypeTermId item = projected_type(s,element(receiver),op->module,op->site);
    TypeTermId key = type_variable(s,op->site);
    EffectRowId effects = type_effect_row(s,op->site);
    TypeTermId callback = type_function(s,&item,1,key,effects,op->site);
    type_require_subtype(s,op->arguments[0],callback,op->site);
    TypeTermId ordered = type_operator(s,LT,key,key,true,op->module,op->site);
    type_operator_effect_row(s,effects);
    type_require_subtype(s,ordered,type_atom(s,BOOL | TAINT,op->site),op->site);
    if (op->has_evaluation) {
        type_effect_include(s,effects,op->evaluation,op->site);
        type_reason_add(s,op->evaluation,1u << E_MEMORY);
        type_effect_add(s,op->evaluation,1u << EFFECT_ALLOC,false);
    }
    type_require_subtype(s,type_atom(s,change ? VOID : receiver,op->site),op->result,op->site);
    op->representation = receiver;
    op->structural_method = op->solved = true;
    return true;
}

/* For an ordinary nominal product or tagged sum with no matching user
 * equality operator, the concrete checker compares only corresponding
 * fields (and the active variant tag). Preserve the same field-level
 * operator constraints, including nested products and tainted fields. */
static Type nominal_equality_type(TypeSolver *s, const TypeOperation *op) {
    if (op->method || !op->binary || (op->op != EQ && op->op != NE)) return UNKNOWN;
    Type left = type_single_atom(s,op->left), right = type_single_atom(s,op->right);
    if (!left || !right || unqualified(left) != unqualified(right) || pointer_type(left) ||
        list_depth(left) || table_type(left) || vector_type(left) || quantity(left)) return UNKNOWN;
    Record *r = record(unqualified(left));
    if (!r || r->type != unqualified(left) || r->view_of || r->capability || r->callable || r->refinement ||
        r->active || r->links || r->pool || r->destroyers ||
        (r->application && (r->application->open || record_model(r)->count != r->count))) return UNKNOWN;
    Type args[2];
    if (typed_operator_candidate(op->module,op->site,op->op,left,right,args)) return UNKNOWN;
    return unqualified(left) | ((left | right) & TAINT);
}

static bool solve_nominal_equality(TypeSolver *s, TypeOperation *op) {
    Type type = nominal_equality_type(s,op);
    if (!type) return false;
    Record *r = record(unqualified(type));
    type_require_subtype(s,type_atom(s,BOOL | (type & TAINT),op->site),op->result,op->site);
    for (int j = 0; j < r->count; ++j) {
        Type field = r->fields[j].type | (type & TAINT);
        if (unqualified(field) == VOID) continue;
        TypeTermId part = projected_type(s,field,r->fields[j].scope,op->site);
        TypeTermId equal = type_operator(s,op->op,part,part,true,op->module,op->site);
        if (op->has_evaluation) type_operator_effect_row(s,op->evaluation);
        type_require_subtype(s,equal,type_atom(s,BOOL | TAINT,op->site),op->site);
        type_require_subtype(s,equal,op->result,op->site);
    }
    op->representation = type;
    op->structural_method = op->solved = true;
    return true;
}

static bool solve_operations(TypeSolver *s, bool provisional) {
    for (TypeOperation *op = s->operations; op; op = op->next) {
        if (op->solved) continue;
        if (++s->work > SOLVER_WORK) error(op->site, "type solver work limit reached");
        if (!provisional && (waits_for_operator(s, op->left) ||
            (op->binary && waits_for_operator(s, op->right)) ||
            (op->join_predicate && waits_for_operator(s, op->join_predicate - 1)))) continue;
        if (!provisional && op->contextual_join && op->count) {
            bool waiting = false;
            for (unsigned j = 2; j < op->count; ++j)
                waiting |= waits_for_operator(s, op->arguments[j]);
            if (waiting) continue;
        }
        if (op->index_read || op->index_write) {
            if (solve_operator_body(s, op)) return true;
            continue;
        }
        if (op->key_option) {
            if (solve_keyed_list_order(s,op)) return true;
            continue;
        }
        if (solve_nominal_equality(s,op) || solve_callable_field_method(s, op) || solve_callable_list_method(s, op) || solve_structural_table_method(s, op)) return true;
        Type result = op->method ? method_representation(s, op, true) : operator_representation(s, op);
        if (!result) {
            if (solve_operator_body(s, op)) return true;
            continue;
        }
        if (op->iteration_write && op->has_evaluation) {
            Type source = type_single_atom(s, op->left);
            if (string(source) && unqualified(source) != STR)
                type_reason_defer(s, op->evaluation, 1u << E_ENCODING);
        }
        if (op->intrinsic_call && op->has_evaluation && result != NEVER) {
            Type operands = UNKNOWN;
            (void)intrinsic_representation(s, op, &operands);
            type_reason_defer(s, op->evaluation, math_scalar_reasons((Intrinsic)op->unit_mode, operands));
        }
        if ((op->generator_sum || op->list_sum) && integer(result) && !(result & WRAP))
            type_reason_add(s, op->evaluation, 1u << P_OVERFLOW);
        if (op->nullable_choice && op->has_evaluation && !linked_pointer(type_single_atom(s, op->right)))
            type_reason_add(s, op->evaluation, ABSENT_MASK);
        if (op->label_count && op->has_evaluation && integer(type_single_atom(s, op->left)))
            type_reason_defer(s, op->evaluation, 1u << P_INDEX);
        if (op->prefetch && op->binary) {
            Type index = type_single_atom(s, op->right);
            type_reason_defer(s, op->evaluation, (1u << P_INDEX) |
                              (unqualified(index) == U64 ? 1u << P_CAST : 0));
        }
        if ((op->cast_target || op->dependent_cast) && !op->text_conversion && !op->formatting &&
            op->has_evaluation && record(result) && record(result)->refinement)
            type_reason_defer(s, op->evaluation, 1u << P_INVARIANT);
        if (op->text_conversion && op->has_evaluation) {
            Type source = type_single_atom(s, op->left);
            if (!source) source = text_lower_join(s, op->left, op->site);
            if (!string(source)) fatal("invalid solved text-conversion operand");
            if (text_width(source) != text_width(result)) {
                unsigned reasons = 1u << E_MEMORY;
                if (unqualified(result) == ASCII || unqualified(source) == STR) reasons |= 1u << E_ENCODING;
                type_reason_defer(s, op->evaluation, reasons);
                type_effect_add(s, op->evaluation, 0, true);
            } else if (!type_concrete_subtype(source, result)) {
                type_reason_defer(s, op->evaluation, 1u << E_ENCODING);
            }
        }
        if (op->binary && op->op == MUL && string(result) && op->has_evaluation)
            type_reason_defer(s, op->evaluation, 1u << E_MEMORY);
        TypeTermId bound = type_atom(s, result, op->site);
        type_require_subtype(s, bound, op->result, op->site);
        op->representation = result;
        op->solved = true;
        // Establish all transitive uses before choosing any other operand representation.
        return true;
    }
    return false;
}

static int shape_variant(Record *r, Token *name) {
    if (r && r->tag_type)
        for (int j = 0; j < r->count; ++j)
            if (is(name, r->fields[j].name->text)) return j;
    return -1;
}

static void solve_variant(TypeSolver *s, TypeTermId value, const TypeTerm *pattern, Token *site) {
    Type type = type_term(s, value)->atom;
    Record *r = record(type);
    int variant = shape_variant(r, pattern->field);
    if (pattern->kind == PATTERN_BIND_SHAPE) {
        if (variant >= 0) unsupported(site, "this nested bare variant in principal inference; spell its payload explicitly");
        type_require_subtype(s, value, pattern->result, site);
        return;
    }
    if (variant < 0) error(site, "unknown variant '%s' for %s", pattern->field->text, type_string(type));
    const Field *arm = &r->fields[variant];
    if (pattern->scope != r->module && (private_name(r->name) || private_name(arm->name)))
        error(site, "private variant '%s'", pattern->field->text);
    Record *payload = record(arm->type);
    if (!payload || (unsigned)payload->count != pattern->count)
        error(site, "variant '%s' needs %d fields", arm->name->text, payload ? payload->count : 0);
    const TypeTermId *items = type_arguments_of(pattern);
    Module *scope = pattern->scope;
    const TypeTerm *application = type_term(s, value);
    TypeTermId projected = UINT32_MAX;
    if (application->kind == APPLICATION_SHAPE) {
        const TypeTerm *variants = type_term(s, application->result);
        if (variants->kind != TUPLE_SHAPE || variants->count != (unsigned)r->count)
            fatal("invalid generic union projection");
        projected = type_arguments_of(variants)[variant];
        const TypeTerm *fields = type_term(s, projected);
        if (fields->kind != RECORD_SHAPE || fields->count != (unsigned)payload->count)
            fatal("invalid generic union payload projection");
    }
    for (unsigned j = 0; j < (unsigned)payload->count; ++j) {
        const Field *field = &payload->fields[j];
        if (items[j] == UINT32_MAX) continue; // A discarded payload does not grant access.
        if (scope != r->module && private_name(field->name)) error(site, "cannot read a private field");
        TypeTermId actual = projected == UINT32_MAX ? type_atom(s, field->type | (type & TAINT), site) :
            type_term(s, type_arguments_of(type_term(s, projected))[j])->result;
        type_require_subtype(s, actual, items[j], site);
    }
}

static Record *tuple_atom(const TypeTerm *term) {
    if (term->kind != ATOM_SHAPE) return NULL;
    Record *record_type = record(term->atom);
    return record_type && record_type->type == term->atom && record_type->tuple ? record_type : NULL;
}

static Token *tuple_label(const TypeTerm *term, const Record *tuple, unsigned position) {
    return tuple ? tuple->fields[position].name : term->tuple_names ? term->tuple_names[position] : NULL;
}

static void solve_tuple(TypeSolver *s, const TypeTerm *lower, const TypeTerm *upper, Token *site) {
    Record *a = tuple_atom(lower), *b = tuple_atom(upper);
    unsigned left_count = a ? (unsigned)a->count : lower->count;
    unsigned right_count = b ? (unsigned)b->count : upper->count;
    if (left_count != right_count) error(site, "tuple shapes have different arities");
    const TypeTermId *left = type_arguments_of(lower), *right = type_arguments_of(upper);
    for (unsigned j = 0; j < left_count; ++j) {
        Token *source_name = tuple_label(lower, a, j), *target_name = tuple_label(upper, b, j);
        if (target_name && ((!source_name && (b || !upper->member)) ||
                            (source_name && !is(source_name, target_name->text))))
            error(site, "tuple field names differ in principal inference");
        if (!b && upper->call_application && source_name)
            unsupported(site, "a named tuple spread whose labels are not yet resolved in principal inference");
        unsigned from = a ? projected_type(s, a->fields[j].type, a->fields[j].scope, site) : left[j];
        unsigned to = b ? projected_type(s, b->fields[j].type, b->fields[j].scope, site) : right[j];
        type_require_subtype(s, from, to, site);
    }
}

static bool solve_tuple_access(TypeSolver *s, const TypeTerm *from, TypeTermId target_id, Token *site) {
    const TypeTerm *to = type_term(s, target_id);
    Record *tuple = tuple_atom(from);
    bool optional = to->kind == KEYWORD_FIELD_SHAPE;
    if ((!optional && to->kind != FIELD_SHAPE) || (!tuple && from->kind != TUPLE_SHAPE)) return false;
    const Token *field = to->field;
    unsigned count = tuple ? (unsigned)tuple->count : from->count;
    unsigned long position = count;
    if (field->kind != NUMBER) {
        if ((!count && !optional) || (count && !tuple_label(from, tuple, 0)))
            error(site, "an unnamed tuple requires a positional field");
        for (unsigned j = 0; j < count; ++j)
            if (is(field, tuple_label(from, tuple, j)->text)) {
                position = j;
                break;
            }
        if (position == count) {
            if (!optional) error(site, "tuple requires field '%s'", field->text);
            if (!s->keyword_fallback_inference) unsupported(site, "a keyword fallback without an inference context");
            s->nodes[target_id].term.indexed = true;
            s->keyword_fallback_inference(s->keyword_fallback_context, target_id, site);
            return true;
        }
    } else {
        char *end;
        position = strtoul(field->text, &end, 10);
        if (*end || position >= count) error(site, "tuple position out of range");
    }
    unsigned target = to->result;
    if (optional) s->nodes[target_id].term.indexed = true;
    unsigned element = tuple ? projected_type(s, tuple->fields[position].type, tuple->fields[position].scope, site) : type_arguments_of(from)[position];
    type_require_subtype(s, element, target, site);
    return true;
}

static bool table_term(const TypeTerm *t) {
    return t->kind == TABLE_SHAPE || (t->kind == ATOM_SHAPE && table_type(t->atom));
}

typedef struct {
    TypeTermId key, item;
    bool dictionary, flat, fresh;
} TableBounds;

static TableBounds table_bounds(TypeSolver *s, const TypeTerm *term, Token *site) {
    if (term->kind == TABLE_SHAPE)
        return (TableBounds){type_arguments_of(term)[0], term->result, term->dictionary, term->flat, term->fresh};
    Type layout = term->atom;
    Type item = table_item(layout);
    return (TableBounds){type_atom(s, table_key(layout), site),
                         item ? type_atom(s, item | table_taint(layout), site) : 0,
                         item != UNKNOWN, (layout & FLAT_TABLE) != 0, false};
}

static void solve_table(TypeSolver *s, const TypeTerm *lower, const TypeTerm *upper, Token *site) {
    TableBounds src = table_bounds(s, lower, site), dst = table_bounds(s, upper, site);
    if (src.dictionary != dst.dictionary || (src.flat != dst.flat && !(src.fresh && !src.flat)))
        error(site, "incompatible table layouts in principal inference");
    type_require_subtype(s, src.key, dst.key, site);
    if (!src.fresh) type_require_subtype(s, dst.key, src.key, site);
    if (src.dictionary) {
        type_require_subtype(s, src.item, dst.item, site);
        if (!src.fresh) type_require_subtype(s, dst.item, src.item, site);
    }
}

static bool solve_index(TypeSolver *s, const TypeTerm *receiver, TypeTermId id, Token *site) {
    TypeTerm *index = &s->nodes[id].term;
    TypeTermId key = type_arguments_of(index)[0], result = index->result;
    bool member = index->member, writable = index->writable, write_value = index->write_value;
    EffectRowId effects = index->effects;
    if (index->borrow_index) {
        Type layout = receiver->atom;
        if (receiver->kind != LIST_SHAPE && (receiver->kind != ATOM_SHAPE || list_depth(layout) != 1 ||
                table_type(layout) || view_list(layout) || pointer_type(layout)))
            error(site, "a borrowed element requires a flat list or array");
        index->indexed = index->integer_index = true;
        type_reason_defer(s,effects,1u<<P_INDEX);
        TypeTermId item = receiver->kind == LIST_SHAPE ? receiver->result :
                          type_atom(s, element(layout) | (layout & TAINT), site);
        type_require_subtype(s, item, result, site);
        return true;
    }
    if (index->scope && !member && (!writable || write_value) && receiver->atom && record(receiver->atom)) {
        TypeTerm request = *index;
        TypeTermId base = type_atom(s, receiver->atom, site);
        TypeTermId value = type_method_operation(s, base, type_arguments_of(&request), request.count,
                                                 request.scope, NULL, site);
        s->last_operation->index_read = !request.write_value;
        s->last_operation->index_write = request.write_value;
        s->last_operation->has_evaluation = true;
        s->last_operation->evaluation = request.effects;
        s->nodes[id].term.indexed = true;
        type_require_subtype(s, value, result, site);
        return true;
    }
    unsigned keys = index->count - write_value;
    if (keys != 1) error(site, "built-in indexing requires exactly one index");
    if (member && index->scope && receiver->kind == ATOM_SHAPE && !(receiver->atom & LIST) &&
        !pointer_type(receiver->atom) && !table_type(receiver->atom)) {
        Record *r = record(receiver->atom);
        if (r && !r->view_of && !r->capability && !r->callable) {
            Token *name = allocate(sizeof(*name));
            *name = *site;
            name->text = "contains";
            name->length = 8;
            Function *f = find_method(r, name);
            if (f && !operator_function(f) && !updates_receiver(f) && f->count == 2 &&
                (f->module == index->scope || !private_name(f->name))) {
                Module *scope = index->scope;
                Type base = receiver->atom;
                TypeTermId value = type_method_operation(s, type_atom(s, base, site), &key, 1, scope, name, site);
                type_operator_effect_row(s, effects);
                s->nodes[id].term.indexed = true;
                type_require_subtype(s, value, result, site);
                if ((base | type_single_atom(s, key)) & TAINT)
                    type_require_subtype(s, type_atom(s, BOOL | TAINT, site), result, site);
                return true;
            }
        }
    }
    TypeTermId input = write_value ? type_arguments_of(index)[keys] : 0;
    if (table_term(receiver)) {
        index->indexed = true;
        TableBounds table = table_bounds(s, receiver, site);
        if (!table.dictionary && !member) error(site, "sets have no indexed values; use membership");
        require_index_key(s, key, table.key, effects, site);
        if (!member && !writable) type_reason_add(s, effects, ABSENT_MASK);
        TypeTermId item = member ? type_boolean() : table.item;
        if (member) type_effect_open(s, effects, TEXT_FAILURES);
        if (write_value) type_require_storage(s, input, item, site, STORE_ELEMENT);
        type_require_subtype(s, item, result, site);
        return true;
    }
    if (member && (receiver->kind == ATOM_SHAPE || receiver->kind == LITERAL_SHAPE) && string(receiver->atom)) {
        Type base = receiver->atom;
        Module *scope = index->scope;
        TypeTermId text = type_atom(s, base, site);
        TypeTermId predicate = type_operator(s, CONTAINS, key, text, true, scope, site);
        type_operator_lowered(s, effects);
        s->nodes[id].term.indexed = true;
        type_require_subtype(s, predicate, result, site);
        return true;
    }
    if (!member && (receiver->kind == ATOM_SHAPE || receiver->kind == LITERAL_SHAPE) && string(receiver->atom)) {
        index->indexed = index->integer_index = true;
        type_reason_defer(s,effects,1u<<P_INDEX);
        TypeTermId item = type_atom(s, element(receiver->atom), site);
        if (write_value) type_require_storage(s, input, item, site, STORE_ELEMENT);
        type_require_subtype(s, item, result, site);
        return true;
    }
    if (!member && !writable && receiver->kind == ATOM_SHAPE && view_list(receiver->atom)) {
        index->indexed = index->integer_index = true;
        type_reason_defer(s,effects,1u<<P_INDEX);
        TypeTermId item = type_atom(s, element(receiver->atom), site);
        type_require_subtype(s, item, result, site);
        return true;
    }
    if (receiver->kind == LIST_SHAPE || (receiver->kind == ATOM_SHAPE && type_plain_list(receiver->atom))) {
        index->indexed = true;
        index->integer_index |= !member;
        TypeTermId item = receiver->kind == LIST_SHAPE ? receiver->result :
                          type_atom(s, element(receiver->atom) | (receiver->atom & TAINT), site);
        if (member) {
            // Comparing records can call an operator with failures of its own.
            Type exact = type_single_atom(s, item);
            type_effect_open(s, effects, exact && builtin_operand(exact) ? TEXT_FAILURES : ~0u);
            require_index_key(s, key, item, effects, site);
            type_require_subtype(s, type_boolean(), result, site);
        } else {
            type_reason_defer(s,effects,1u<<P_INDEX);
            if (write_value) type_require_storage(s, input, item, site, STORE_ELEMENT);
            type_require_subtype(s, item, result, site);
        }
        return true;
    }
    return false;
}

static void solve_table_items(TypeSolver *s, TypeTermId source, TypeTermId target, Token *site) {
    const TypeTerm *receiver = type_term(s, source);
    if (!table_term(receiver)) error(site, "items() iteration requires a dictionary");
    TableBounds table = table_bounds(s, receiver, site);
    if (!table.dictionary) error(site, "items() iteration requires a dictionary");
    TypeTermId key = table.key;
    Type type = type_term(s, source)->atom;
    if (table_type(type) && table_taint(type))
        key = type_atom(s, table_key(type) | table_taint(type), site);
    TypeTermId columns[] = {key, table.item};
    TypeTermId result = type_term(s, target)->result;
    s->nodes[target].term.indexed = true;
    TypeTermId pair = type_tuple_shape(s, columns, 2, site);
    type_require_subtype(s, pair, result, site);
}

static void solve_slice(TypeSolver *s, TypeTermId source, TypeTermId target, Token *site) {
    TypeTerm *slice = &s->nodes[target].term;
    const TypeTerm *receiver = type_term(s, source);
    Type type = receiver->kind == ATOM_SHAPE || receiver->kind == LITERAL_SHAPE ? receiver->atom : UNKNOWN;
    if (receiver->kind != LIST_SHAPE && !type_plain_list(type) && !string(type))
        unsupported(site, "this sliced sequence in principal inference");
    TypeTermId result = slice->result;
    slice->indexed = true;
    TypeTermId storage;
    if (string(type)) storage=type_atom(s,immutable_text_type(type),site);
    else if (receiver->kind==LIST_SHAPE && receiver->count) {
        // A slice of fixed storage is still an ordinary list. Its
        // element layout is invariant, but neither the source extent nor
        // a fixed-size witness survives slicing. A separate fixed target
        // has its own extent guard, which may fail at run time.
        TypeTermId item=receiver->result;
        (void)type_freeze_shape(s,source,site);
        storage=type_list_shape(s,item,site);
        s->nodes[storage].term.fresh=false;
    } else storage=type_freeze_shape(s,source,site);
    type_require_subtype(s, storage, result, site);
}

static bool solve_pointer_access(TypeSolver *s, const TypeTerm *from, TypeTermId target, Token *site) {
    TypeTerm *request = &s->nodes[target].term;
    Type type = (from->kind == ATOM_SHAPE || from->kind == POINTER_PATTERN_SHAPE) ? from->atom : UNKNOWN;
    if (!pointer_type(type) || (type & OPTIONAL_POINTER) ||
        (from->kind == ATOM_SHAPE && (pool_pointer(type) || linked_pointer(type))))
        return false;
    if (request->writable && (type & CONST_POINTER))
        error(site, "cannot write through a const pointer in principal inference");
    request->indexed = true;
    unsigned result = request->result;
    unsigned item = from->kind == POINTER_PATTERN_SHAPE ? from->result : type_atom(s, pointee(type), site);
    type_require_subtype(s, item, result, site);
    return true;
}

/* A source member read may be a property invocation, unlike a
 * structural field requirement or an addressable writable field. Use
 * exactly the shared concrete accessor lookup, then the ordinary
 * method constraints, including dispatch effects and typed results. */
static bool solve_property_read(TypeSolver *s, const TypeTerm *from, const TypeTerm *request, Token *site) {
    if (!request->member || request->writable ||
        (from->kind != ATOM_SHAPE && from->kind != RECORD_SHAPE)) return false;
    Type receiver = from->atom;
    if (!receiver || pointer_type(receiver) || (receiver & LIST) || table_type(receiver)) return false;
    Record *r = record(receiver);
    if (!r) return false;
    Record *base = r->view_of ? r->view_of : r;
    Function *getter = find_property_declaration(base, request->field, PROPERTY_GET);
    if (!getter) {
        if (find_property_declaration(base, request->field, PROPERTY_SET))
            error(site, "write-only property '%s'", request->field->text);
        return false;
    }
    Module *scope = request->scope;
    TypeTermId result = request->result;
    EffectRowId effects = request->effects;
    if (private_name(getter->name) && (r->view_of || getter->module != scope))
        error(site, "private property '%s'", request->field->text);
    TypeTermId source = type_atom(s, receiver, site), unused = 0;
    TypeTermId value = type_method_operation(s, source, &unused, 0, scope, getter->name, site);
    type_method_read_only(s, true);
    type_operator_effect_row(s, effects);
    type_effect_add(s, effects, 0, true);
    type_require_subtype(s, value, result, site);
    return true;
}

/* A source-level simple member assignment may invoke a setter. It
 * accepts the setter parameter's representation, not the getter's
 * result or an addressable field layout. The concrete member checker
 * still performs the transactional receiver update and its outcomes. */
static bool solve_property_write(TypeSolver *s, const TypeTerm *from, const TypeTerm *request, Token *site) {
    if (!request->member || !request->writable ||
        (from->kind != ATOM_SHAPE && from->kind != RECORD_SHAPE)) return false;
    Type receiver=from->atom;
    if (!receiver || pointer_type(receiver) || (receiver & LIST) || table_type(receiver)) return false;
    Record *r=record(receiver);
    if (!r || r->view_of || r->capability) return false;
    Function *setter=find_property_declaration(r,request->field,PROPERTY_SET);
    if (!setter) {
        if (find_property_declaration(r,request->field,PROPERTY_GET))
            error(site,"read-only property '%s'",request->field->text);
        return false;
    }
    if (private_name(setter->name) && setter->module != request->scope)
        error(site,"private property '%s'",request->field->text);
    TypeOperation lookup={.site=site};
    if (setter->count != 2 || (setter->scheme && !applied_method_scheme(setter,receiver)))
        unsupported(site,"this property setter signature in principal inference");
    Type expected=method_parameter(&lookup,setter,receiver,1,0);
    if (!expected) unsupported(site,"this inferred property setter parameter in principal inference");
    TypeTermId formal=projected_type(s,expected,setter->module,site);
    type_require_subtype(s,formal,request->result,site);
    type_effect_add(s,request->effects,0,true);
    return true;
}

static bool solve_nominal_field(TypeSolver *s, const TypeTerm *from, const TypeTerm *request, Token *site) {
    Record *opaque = (from->kind == ATOM_SHAPE || from->kind == RECORD_SHAPE) ? record(from->atom) : NULL;
    if (opaque && opaque->capability) error(site, "opaque capability has no public fields");
    if (solve_property_read(s, from, request, site) || solve_property_write(s, from, request, site)) return true;
    if (from->kind != ATOM_SHAPE) return false;
    Record *r = record(from->atom);
    if (!r || (r->type != from->atom && !(vector_type(from->atom) && r->type == unqualified(from->atom))) ||
        r->tag_type || r->capability || r->view_of || r->links || (r->pool && !r->pool->owner) ||
        (r->destroyers && request->writable) ||
        (r->application && (record_model(r) == r || r->application->open || r->active))) return false;
    // A nominal invariant does not change the declared field's storage
    // type or access rights. Mutation/observation boundaries still run
    // the ordinary invariant proof or emit its typed failure. Reading a
    // linear receiver's field likewise preserves its declared type; the
    // borrow checker still enforces the receiver's live ownership.
    int index = lookup_field(r, request->field);
    if (index < 0 && (r->properties || r->dynamic || r->base)) return false;
    if (index < 0) error(site, "algebraic inference requires field '%s'", request->field->text);
    const Field *field = &r->fields[index];
    if (pool_layout(field->type)) error(site, "a pool field can only be used for allocation");
    if (field->name && field->scope != request->scope && private_name(field->name))
        error(site, "cannot access a private field in principal inference");
    if (request->writable && field->name && constant_name(field->name))
        error(site, "cannot modify a constant field in principal inference");
    if (field->merged || (field->shape && !type_plain_list(field->type) && !string(field->type))) return false;
    unsigned upper = request->result;
    Type projected = field->type | (vector_type(from->atom) ? from->atom & TAINT : 0);
    unsigned lower = projected_type(s, projected, field->scope, site);
    if (field->shape) {
        TypeTermId dimension = type_size(s, field->shape, site);
        lower = string(field->type) ? type_fixed_text(s, field->type, dimension, site) :
            type_fixed_record_list(s, lower, dimension, site);
    }
    type_require_subtype(s, lower, upper, site);
    return true;
}

static void solve_pointer_field(TypeSolver *s, TypeTermId source, TypeTermId target, Token *site) {
    TypeTerm request = *type_term(s, target);
    const TypeTerm *from = type_term(s, source);
    Type pointer = (from->kind == ATOM_SHAPE || from->kind == POINTER_PATTERN_SHAPE) ? from->atom : UNKNOWN;
    if (from->kind == POINTER_PATTERN_SHAPE) {
        if (request.writable && (pointer & CONST_POINTER))
            error(site, "cannot write through a const pointer in principal inference");
        TypeTermId item = from->result;
        TypeTermId field = type_field(s, request.field, request.scope, request.result, request.writable);
        type_require_subtype(s, item, field, site);
        s->nodes[target].term.indexed = true;
        return;
    }
    Record *node = linked_pointer(pointer);
    if (!node) {
        // Ordinary borrowed pointers project the pointee directly into the
        // existing nominal field constraint without a second intermediate
        // dereference variable. A pool-owner head field is likewise a
        // statically typed nullable node pointer, not a movable pool value.
        if (!pointer_type(pointer) || (pointer & OPTIONAL_POINTER) ||
            (pool_pointer(pointer) && !pool_pointer(pointer)->owner))
            unsupported(site, "this borrowed pointer in principal inference");
        if (request.writable && (pointer & CONST_POINTER))
            error(site, "cannot write through a const pointer in principal inference");
        TypeTermId item = type_atom(s, pointee(pointer), site);
        TypeTermId field = type_field(s, request.field, request.scope, request.result, request.writable);
        type_require_subtype(s, item, field, site);
    } else {
        // A linked node is not a first-class record value. Its individual
        // field has a static layout, and nullable access requires the
        // concrete control-flow proof of presence and a live loan.
        if (request.writable && (pointer & CONST_POINTER))
            error(site, "cannot write through a const pointer in principal inference");
        int index = lookup_field(node, request.field);
        if (index < 0) error(site, "unknown node field '%s'", request.field->text);
        Field field = node->fields[index];
        Type type = field.type;
        if (pointer_type(type) && !request.writable) type |= pointer & CONST_POINTER;
        TypeTermId layout = projected_type(s, type, field.scope, site);
        type_require_subtype(s, layout, request.result, site);
    }
    s->nodes[target].term.indexed = true;
}

static void solve_application(TypeSolver *s, const TypeTerm *lower, const TypeTerm *upper, Token *site) {
    const TypeTerm *application = upper->kind == APPLICATION_SHAPE ? upper : lower;
    const TypeTerm *other = application == upper ? lower : upper;
    const TypeTermId *args = type_arguments_of(application);
    if (other->kind == APPLICATION_SHAPE) {
        if (other->atom != application->atom || other->count != application->count)
            error(site, "incompatible generic record applications in principal inference");
        const TypeTermId *actual = type_arguments_of(other);
        for (unsigned j = 0; j < application->count; ++j) {
            type_require_subtype(s, actual[j], args[j], site);
            type_require_subtype(s, args[j], actual[j], site);
        }
        return;
    }
    const Record *r = record(other->atom);
    const RecordApplication *actual = r && r->type == other->atom ? r->application : NULL;
    if ((other->kind != ATOM_SHAPE && other->kind != RECORD_SHAPE) || !actual || actual->open ||
        actual->model->type != application->atom || actual->count != application->count)
        error(site, "incompatible generic record applications in principal inference");
    for (unsigned j = 0; j < application->count; ++j) {
        Type arg = actual->arguments[j];
        TypeTermId term = arg & SIZE_ARGUMENT ? type_size(s, arg & ~SIZE_ARGUMENT, site) : type_atom(s, arg, site);
        type_require_subtype(s, term, args[j], site);
        type_require_subtype(s, args[j], term, site);
    }
}

static void solve_rest_spread(TypeSolver *s, TypeTermId source, const TypeTerm *target, Token *site) {
    const TypeTerm *from = type_term(s, source);
    TypeTermId item = target->result, list = type_arguments_of(target)[0];
    bool exact = target->writable;
    Record *tuple = tuple_atom(from);
    if (tuple || from->kind == TUPLE_SHAPE) {
        unsigned count = tuple ? (unsigned)tuple->count : from->count;
        TypeTermId fields[MAX_ARGS];
        if (count > MAX_ARGS) error(site, "too many spread arguments");
        if (!tuple) for (unsigned j = 0; j < count; ++j) fields[j] = type_arguments_of(from)[j];
        for (unsigned j = 0; j < count; ++j) {
            if (tuple_label(from, tuple, j)) error(site, "a named spread needs named parameters");
            TypeTermId value = tuple ? type_atom(s, tuple->fields[j].type, site) : fields[j];
            if (exact) type_require_same(s, value, item, site);
            else type_require_subtype(s, value, item, site);
        }
        return;
    }
    if (from->kind == LIST_SHAPE || (from->kind == ATOM_SHAPE && type_plain_list(from->atom))) {
        type_require_subtype(s, source, list, site);
        return;
    }
    error(site, "a rest spread requires a tuple, list or slice");
}

/* A constant-size input can be guarded at the call boundary. A statically
   known fixed array must still match exactly; only an ordinary list needs
   a dynamic length check. The effect belongs to the caller, not the callee. */
static uint32_t literal_text_units(const TypeTerm *term, Type target, Token *site) {
    if (term->kind != LITERAL_SHAPE || !string(term->atom))
        error(site, "expected a string literal in principal inference");
    Node *literal = term->literal;
    (void)parse_literal(literal, target, UNKNOWN);
    Token *token = literal->token;
    size_t length = token->length;
    if (wide_string(target)) {
        length = 0;
        for (size_t at = 0; at < token->length;) {
            size_t bytes = scalar_width((const unsigned char *)token->text + at, token->length - at);
            if (!bytes) error(site, "invalid UTF-16 literal encoding in principal inference");
            length += bytes == 4 ? 2 : 1;
            at += bytes;
        }
    }
    if (length > MAX_LENGTH) error(site, "string literal too long");
    return (uint32_t)length;
}

static void defer_text_capacity_guard(TypeSolver *s, TypeTermId actual, TypeTermId expected,
                                      EffectRowId effects, Token *site, bool literal) {
    TextCapacityGuard *guard = allocate(sizeof(*guard));
    *guard = (TextCapacityGuard){actual, expected, effects, site, literal, s->text_guards};
    s->text_guards = guard;
}

static void solve_text_capacity_guards(TypeSolver *s) {
    for (const TextCapacityGuard *guard = s->text_guards; guard; guard = guard->next) {
        Type a = type_single_atom(s, guard->actual), b = type_single_atom(s, guard->expected);
        bool known = (a & SIZE_ARGUMENT) && (b & SIZE_ARGUMENT);
        bool too_large = known && (a & ~SIZE_ARGUMENT) > (b & ~SIZE_ARGUMENT);
        if (guard->literal) {
            if (too_large) error(guard->site, "string literal exceeds fixed capacity in principal inference");
        } else if (!known || too_large) type_reason_add(s, guard->effects, 1u << P_INDEX);
    }
}

static void guard_text_length(TypeSolver *s, TypeTermId source, Type type, TypeTermId expected,
                              EffectRowId effects, Token *site) {
    const TypeTerm *from = type_term(s, source);
    if (from->kind == TEXT_CAPACITY_SHAPE) {
        TypeTermId actual = type_arguments_of(from)[0];
        defer_text_capacity_guard(s, actual, expected, effects, site, false);
    } else if (from->kind == LITERAL_SHAPE && string(from->atom)) {
        uint32_t units = literal_text_units(from, type, site);
        if (units) {
            TypeTermId actual = type_size(s, units, site);
            defer_text_capacity_guard(s, actual, expected, effects, site, true);
        }
    } else if (from->kind == ATOM_SHAPE && string(from->atom))
        type_reason_add(s, effects, 1u << P_INDEX);
    else error(site, "a fixed string parameter requires a string in principal inference");
}

static void solve_fixed_guard(TypeSolver *s, TypeTermId source, const TypeTerm *guard, Token *site) {
    const TypeTerm *from = type_term(s, source), *formal = type_term(s, guard->result);
    TypeTermId target = guard->result;
    EffectRowId effects = guard->effects;
    if (formal->kind == TEXT_CAPACITY_SHAPE) {
        Type type = formal->atom;
        TypeTermId expected = type_arguments_of(formal)[0];
        TypeTermId base = type_atom(s, type, site);
        guard_text_length(s, source, type, expected, effects, site);
        type_require_subtype(s, source, base, site);
        return;
    }
    if (formal->kind != LIST_SHAPE || !formal->count) fatal("invalid fixed parameter guard");
    if (guard->fresh && (from->kind == TEXT_CAPACITY_SHAPE || from->kind == LITERAL_SHAPE ||
                         from->kind == ATOM_SHAPE) && byte_string(from->atom)) {
        Type item = type_single_atom(s, formal->result);
        if (unqualified(item) != U8 || ((from->atom & TAINT) && !(item & TAINT)))
            error(site, "a byte string initializes only a compatible fixed byte array");
        guard_text_length(s, source, STR, type_arguments_of(formal)[0], effects, site);
        return;
    }

    if (from->kind == LIST_SHAPE && from->count) {
        type_require_subtype(s, source, target, site);
        return;
    }
    if (from->kind != LIST_SHAPE && !(from->kind == ATOM_SHAPE && type_plain_list(from->atom)))
        error(site, "a fixed array parameter requires a list in principal inference");
    TypeTermId plain = type_list_shape(s, formal->result, site);
    s->nodes[plain].term.fresh = false;
    type_require_subtype(s, source, plain, site);
    type_reason_add(s, effects, 1u << P_INDEX);
}

/* Implicit conversion to a non-distinct refinement is a proof
 * obligation at the call boundary, not an unconditional subtype edge.
 * The ordinary range/refinement verifier discharges the predicate. */
static void solve_refinement_guard(TypeSolver *s, TypeTermId source, const TypeTerm *guard, Token *site) {
    Type target = type_single_atom(s, guard->result);
    Record *r = record(target);
    if (!r || !r->refinement || r->distinct) fatal("invalid implicit refinement guard");
    const TypeTerm *from = type_term(s, source);
    if (from->kind == ATOM_SHAPE && unqualified(from->atom) == unqualified(target)) {
        type_require_subtype(s, source, guard->result, site);
        return;
    }
    Type base = r->fields[0].type | (target & TAINT);
    type_require_subtype(s, source, type_atom(s, base, site), site);
    // The predicate's proof depends on control-flow facts outside this
    // type constraint; do not certify a closed effect row from it.
    type_effect_add(s, guard->effects, 0, true);
}

static bool application_has_spread(const TypeTerm *term) {
    if (!term->call_arguments) return false;
    for (unsigned j = 0; j < term->count; ++j)
        if (term->call_arguments[j].spread) return true;
    return false;
}

bool type_tuple_lower(TypeSolver *s, TypeTermId id, TypeTermId *tuple) {
    const TypeSlot *slot = &s->nodes[id];
    if (slot->term.kind == TUPLE_SHAPE) {
        *tuple = id;
        return true;
    }
    if (slot->term.kind != VARIABLE_SHAPE) return false;
    bool found = false;
    for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in) {
        if (++s->work > SOLVER_WORK) error(s->edges[edge].site, "type solver work limit reached");
        TypeTermId lower = s->edges[edge].lower;
        const TypeTerm *term = &s->nodes[lower].term;
        if (term->kind == VARIABLE_SHAPE || (term->kind == ATOM_SHAPE && term->atom == NEVER)) continue;
        if (term->kind != TUPLE_SHAPE || (found && lower != *tuple)) return false;
        *tuple = lower;
        found = true;
    }
    return found;
}

static bool spread_application_grounded(TypeSolver *s, const TypeTerm *term) {
    for (unsigned j = 0; j < term->count; ++j) {
        if (!term->call_arguments[j].spread) continue;
        TypeTermId id = type_arguments_of(term)[j];
        const TypeTerm *value = type_term(s, id);
        TypeTermId tuple;
        if (value->kind != LIST_SHAPE && !type_tuple_lower(s, id, &tuple) && !type_single_atom(s, id))
            return false;
    }
    return true;
}

static bool solve_deferred_application(TypeSolver *s, bool force) {
    for (DeferredApplication **link = &s->deferred_applications; *link; link = &(*link)->next) {
        DeferredApplication *entry = *link;
        if (++s->work > SOLVER_WORK) error(entry->bound.site, "type solver work limit reached");
        Bound bound = entry->bound;
        if (!force && !spread_application_grounded(s, type_term(s, bound.upper))) continue;
        *link = entry->next;
        if (!s->callable_inference(s->callable_context, bound.lower, bound.upper, bound.site))
            unsupported(bound.site, "an argument spread without a resolved callable signature in principal inference");
        return true;
    }
    return false;
}

static void solve_copy_effect(TypeSolver *s, TypeTermId source, TypeTermId target, Token *site) {
    TypeTerm value = *type_term(s, source);
    EffectRowId effects = type_term(s, target)->effects;
    s->nodes[target].term.indexed = true;
    if (s->nodes[target].term.exact_result) {
        TypeTermId result = s->nodes[target].term.result;
        TypeTermId actual = (value.kind == ATOM_SHAPE || value.kind == LITERAL_SHAPE) && text_view_type(value.atom)
                            ? type_atom(s, whole_text_type(value.atom), site) : type_freeze_shape(s, source, site);
        type_require_subtype(s, actual, result, site);
    }
    if (value.kind == TUPLE_SHAPE) {
        for (unsigned j = 0; j < value.count; ++j)
            type_require_copy(s, type_arguments_of(&value)[j], effects, site);
        return;
    }
    Type type = value.kind == ATOM_SHAPE || value.kind == LITERAL_SHAPE || value.kind == RECORD_SHAPE
        ? value.atom : UNKNOWN;
    if (type) {
        if (type == VOID) error(site, "void has no value to copy");
        Record *r = record(type);
        if (r && r->capability) error(site, "cannot clone an opaque capability");
        if (linear(type)) error(site, "cannot copy a linear value");
        if (pointer_type(type) || quantity(type) || plain_target(type)) return;
    }
    type_effect_add(s, effects, 0, true);
}

static void solve_printable(TypeSolver *s, TypeTermId source, TypeTermId target, Token *site) {
    const TypeTerm value = *type_term(s, source);
    Module *module = type_term(s, target)->scope;
    if (value.kind == TUPLE_SHAPE) {
        for (unsigned j = 0; j < value.count; ++j)
            type_require_printable(s, type_arguments_of(&value)[j], module, site);
        return;
    }
    if (value.kind == LIST_SHAPE) {
        type_require_printable(s, value.result, module, site);
        return;
    }
    if (value.kind == TABLE_SHAPE) {
        type_require_printable(s, type_arguments_of(&value)[0], module, site);
        if (value.dictionary) type_require_printable(s, value.result, module, site);
        return;
    }
    if (value.kind == APPLICATION_SHAPE) {
        Record *model = record(value.atom);
        for (int j = 0; model && j < model->count; ++j) {
            const Field *field = &model->fields[j];
            if (field->name && field->scope != module && private_name(field->name))
                error(site, "cannot print a private field");
        }
        type_require_printable(s, value.result, module, site);
        return;
    }
    if (value.kind == FUNCTION_SHAPE) error(site, "cannot print a function value");
    if (value.kind == TASK_SHAPE || value.kind == THREAD_SHAPE || value.kind == GENERATOR_SHAPE)
        error(site, "print a field instead of a linear value");
    if (value.kind == RECORD_SHAPE && !value.atom) {
        for (unsigned j = 0; j < value.count; ++j) {
            const TypeTerm *field = type_term(s, type_arguments_of(&value)[j]);
            if (field->field && private_name(field->field) && field->scope != module)
                error(site, "cannot print a private field");
            type_require_printable(s, field->result, module, site);
        }
        return;
    }
    Type type = value.atom;
    if (!type) unsupported(site, "this printable representation in principal inference");
    // Unit and refinement wrappers carry scalar semantics, not public
    // record fields to disclose in a printed value.
    if (quantity(type)) return;
    type = refined_value((Ref){.type = type}).type;
    if (type == VOID) error(site, "operation produces no value");
    if (pointer_type(type)) error(site, "cannot print a safe pointer, dereference it first");
    if (linear(type)) error(site, "print a field instead of a linear value");
    Record *leaf = record(list_leaf(type));
    if (leaf && leaf->callable) error(site, "cannot print a function value");
    Record *r = record(type);
    if (!r) return;
    if (r->capability) error(site, "cannot print an opaque capability");
    if (r->application && r->count != r->application->model->count)
        unsupported(site, "this unresolved printable generic layout in principal inference");
    for (int j = 0; j < r->count; ++j) {
        const Field *field = &r->fields[j];
        if (!r->tuple && field->name && field->scope != module && private_name(field->name))
            error(site, "cannot print a private field");
        if (r->tag_type && r->module != module &&
            ((r->name && private_name(r->name)) || (field->name && private_name(field->name))))
            error(site, "cannot print a private variant");
        if (field->type != VOID)
            type_require_printable(s, type_atom(s, field->type, site), module, site);
    }
}

/* An empty or partial variant has unsupplied invariant arguments, not
 * a distinct nominal union layout. In a value join, another alternative
 * of the same sum can supply the missing context. Do not equate two fully
 * specified applications (they may be incompatible or have distinct
 * algebraic lower bounds), nor applications from different families. */
static Type join_union_model(const TypeTerm *term) {
    if (term->kind != ATOM_SHAPE && term->kind != RECORD_SHAPE && term->kind != APPLICATION_SHAPE) return UNKNOWN;
    Record *r = record(term->atom);
    if (!r || !r->application) return UNKNOWN;
    Record *model = r->application->model;
    return model && model->tag_type ? model->type : UNKNOWN;
}

static void join_partial_variants(TypeSolver *s, Bound bound) {
    const TypeTerm *lower = type_term(s, bound.lower);
    Type family = join_union_model(lower);
    if (!family) return;
    bool partial = lower->partial_application;
    for (unsigned edge = s->nodes[bound.upper].incoming; edge; edge = s->edges[edge].next_in) {
        TypeTermId other = s->edges[edge].lower;
        if (other == bound.lower) continue;
        const TypeTerm *term = type_term(s, other);
        if ((!partial && !term->partial_application) || join_union_model(term) != family) continue;
        type_require_subtype(s, bound.lower, other, bound.site);
        type_require_subtype(s, other, bound.lower, bound.site);
    }
}

static unsigned solve_type_edges(TypeSolver *s, unsigned i) {
    for (; i < s->edge_count; ++i) {
        Bound bound = s->edges[i];
        TypeSlot *a = &s->nodes[bound.lower], *b = &s->nodes[bound.upper];
        if (a->term.kind == VARIABLE_SHAPE) {
            for (unsigned edge = a->incoming; edge; edge = s->edges[edge].next_in)
                type_require_subtype(s, s->edges[edge].lower, bound.upper, bound.site);
        }
        if (b->term.kind == VARIABLE_SHAPE) {
            if (b->term.nominal_join) join_partial_variants(s, bound);
            for (unsigned edge = b->outgoing; edge; edge = s->edges[edge].next_out)
                type_require_subtype(s, bound.lower, s->edges[edge].upper, bound.site);
        }
        if (a->term.kind == VARIABLE_SHAPE || b->term.kind == VARIABLE_SHAPE ||
            (b->term.kind == TYPE_LIST_SHAPE || b->term.kind == NOMINAL_INTERFACE_SHAPE) || (a->term.kind == ATOM_SHAPE && a->term.atom == NEVER)) continue;
        if (b->term.kind == COPY_EFFECT_SHAPE) {
            solve_copy_effect(s, bound.lower, bound.upper, bound.site);
            continue;
        }
        if (b->term.kind == PRINTABLE_SHAPE) {
            solve_printable(s, bound.lower, bound.upper, bound.site);
            continue;
        }
        if (b->term.kind == CAPTURE_WRITE_SHAPE) {
            const TypeTerm *term = &a->term;
            Type type = term->atom;
            bool scalar = integer(type) || floating(type) || unqualified(type) == BOOL;
            bool plain = !scalar && record(type) && !pointer_type(type) && plain_target(type);
            if (!scalar && !plain)
                error(bound.site, "changing a captured value requires a scalar or plain record in principal inference");
            b->term.indexed = true;
            continue;
        }
        if (b->term.kind == LAYOUT_SHAPE) {
            const TypeTerm *term = &a->term;
            Record *r = (term->kind == ATOM_SHAPE || term->kind == RECORD_SHAPE ||
                         term->kind == APPLICATION_SHAPE) ? record(term->atom) : NULL;
            if (term->kind == ATOM_SHAPE && term->atom == VOID)
                error(bound.site, "void has no value layout");
            if (r && r->capability) error(bound.site, "opaque capability has no public layout");
            if (term->kind == SIZE_SHAPE) error(bound.site, "a generic size is not a value type");
            b->term.indexed = true;
            continue;
        }
        if (a->term.kind == SIZE_SHAPE || b->term.kind == SIZE_SHAPE) {
            if (a->term.kind != SIZE_SHAPE || b->term.kind != SIZE_SHAPE || a->term.atom != b->term.atom)
                error(bound.site, "incompatible generic sizes in principal inference");
            continue;
        }
        if (b->term.kind == FIXED_GUARD_SHAPE) {
            solve_fixed_guard(s, bound.lower, &b->term, bound.site);
            continue;
        }
        if (b->term.kind == REFINEMENT_GUARD_SHAPE) {
            solve_refinement_guard(s, bound.lower, &b->term, bound.site);
            continue;
        }
        if (b->term.kind == TEXT_CAPACITY_SHAPE) {
            Type type = b->term.atom;
            TypeTermId expected = type_arguments_of(&b->term)[0], actual;
            if (a->term.kind == TEXT_CAPACITY_SHAPE) actual = type_arguments_of(&a->term)[0];
            else if (a->term.kind == LITERAL_SHAPE && string(a->term.atom))
                actual = type_size(s, literal_text_units(&a->term, type, bound.site), bound.site);
            else error(bound.site, "generic size requires a fixed string or literal in principal inference");
            TypeTermId base = type_atom(s, type, bound.site);
            type_require_subtype(s, bound.lower, base, bound.site);
            type_require_subtype(s, actual, expected, bound.site);
            type_require_subtype(s, expected, actual, bound.site);
            continue;
        }
        if (a->term.kind == TEXT_CAPACITY_SHAPE) {
            TypeTermId base = type_atom(s, a->term.atom, bound.site);
            type_require_subtype(s, base, bound.upper, bound.site);
            continue;
        }
        if (b->term.kind == REST_SPREAD_SHAPE) {
            solve_rest_spread(s, bound.lower, &b->term, bound.site);
            continue;
        }
        if (b->term.kind == POINTER_PATTERN_SHAPE) {
            Type pointer = a->term.atom, expected = b->term.atom;
            if ((a->term.kind != ATOM_SHAPE && a->term.kind != POINTER_PATTERN_SHAPE) ||
                !pointer_type(pointer) || (pointer & OPTIONAL_POINTER) ||
                (a->term.kind == ATOM_SHAPE && (pool_pointer(pointer) || linked_pointer(pointer))))
                error(bound.site, "expected an ordinary borrowed pointer in principal inference");
            if (pointer & ~expected & CONST_POINTER)
                error(bound.site, "cannot use a const pointer as a writable pointer in principal inference");
            TypeTermId target = b->term.result;
            TypeTermId item = a->term.kind == POINTER_PATTERN_SHAPE ? a->term.result :
                type_atom(s, pointee(pointer), bound.site);
            type_require_same(s, item, target, bound.site);
            continue;
        }
        if (a->term.kind == POINTER_PATTERN_SHAPE && b->term.kind == ATOM_SHAPE && pointer_type(b->term.atom)) {
            Type expected = b->term.atom;
            if (a->term.atom & ~expected & CONST_POINTER || pool_pointer(expected) || linked_pointer(expected))
                error(bound.site, "incompatible borrowed pointer rights in principal inference");
            TypeTermId item = a->term.result;
            TypeTermId target = type_atom(s, pointee(expected), bound.site);
            type_require_same(s, item, target, bound.site);
            continue;
        }
        if (b->term.kind == THREAD_SHAPE) {
            if (a->term.kind != THREAD_SHAPE)
                error(bound.site, "join expects a thread handle in principal inference");
            if (a->term.atom && b->term.atom && a->term.atom != b->term.atom)
                error(bound.site, "thread handles belong to different worker specializations");
            if (b->term.thread_worker) {
                if (!a->term.thread_worker) unsupported(bound.site, "this unresolved nominal thread worker in principal inference");
                if (a->term.thread_worker != b->term.thread_worker || a->term.count != b->term.count)
                    error(bound.site, "thread handles belong to different workers");
                for (unsigned j = 0; j < a->term.count; ++j)
                    type_require_same(s, type_arguments_of(&a->term)[j], type_arguments_of(&b->term)[j], bound.site);
            }
            EffectRowId outcomes = a->term.effects, expected = b->term.effects;
            type_require_subtype(s, a->term.result, b->term.result, bound.site);
            type_effect_include(s, outcomes, expected, bound.site);
            continue;
        }
        if (b->term.kind == TASK_SHAPE) {
            if (a->term.kind != TASK_SHAPE)
                error(bound.site, "await expects a task in principal inference");
            TypeTermId lower_result = a->term.result, upper_result = b->term.result;
            EffectRowId lower_effects = a->term.effects, upper_effects = b->term.effects;
            bool exact_result = b->term.exact_result;
            type_require_subtype(s, lower_result, upper_result, bound.site);
            if (exact_result) {
                TypeTermId actual = type_freeze_shape(s, lower_result, bound.site);
                const TypeTerm *result = type_term(s, actual);
                if (result->kind != ATOM_SHAPE || result->atom != NEVER) {
                    type_require_subtype(s, actual, upper_result, bound.site);
                    type_require_subtype(s, upper_result, actual, bound.site);
                }
            }
            type_effect_include(s, lower_effects, upper_effects, bound.site);
            continue;
        }
        if (b->term.kind == ITERABLE_SHAPE) {
            TypeTermId item = b->term.result;
            if (a->term.kind == LIST_SHAPE || a->term.kind == GENERATOR_SHAPE) {
                type_require_subtype(s, a->term.result, item, bound.site);
                if (a->term.kind == GENERATOR_SHAPE)
                    type_effect_include(s, a->term.effects, b->term.effects, bound.site);
                continue;
            }
            if (a->term.kind == TABLE_SHAPE) {
                type_require_subtype(s, type_arguments_of(&a->term)[0], item, bound.site);
                continue;
            }
            Type source = a->term.kind == ATOM_SHAPE ? a->term.atom : UNKNOWN;
            Function *paused = source ? generator_of(source) : NULL;
            Type element_type = type_plain_list(source) || view_list(source) || string(source) ? element(source) :
                                table_type(source) ? table_key(source) | table_taint(source) :
                                paused && paused->yield_typed ? paused->yield_type : UNKNOWN;
            if (!element_type) unsupported(bound.site, "this iterable shape in principal inference");
            TypeTermId concrete = type_atom(s, element_type, bound.site);
            type_require_subtype(s, concrete, item, bound.site);
            continue;
        }
        if (b->term.kind == REST_TUPLE_SHAPE) {
            Record *tuple = tuple_atom(&a->term);
            if (!tuple && a->term.kind != TUPLE_SHAPE)
                error(bound.site, "a rest argument requires a tuple in principal inference");
            unsigned count = tuple ? (unsigned)tuple->count : a->term.count;
            bool names = count && tuple_label(&a->term, tuple, 0);
            if (!rest_tuple_accepts(count, names, b->term.member))
                error(bound.site, b->term.member ? "a keyword rest requires a named tuple" :
                                                   "a positional rest requires an unnamed tuple");
            continue;
        }
        if (solve_tuple_access(s, &a->term, bound.upper, bound.site)) continue;
        if ((a->term.kind == TUPLE_SHAPE || tuple_atom(&a->term)) &&
            (b->term.kind == TUPLE_SHAPE || tuple_atom(&b->term))) {
            solve_tuple(s, &a->term, &b->term, bound.site);
            continue;
        }
        if (b->term.kind == VARIANT_SHAPE || b->term.kind == PATTERN_BIND_SHAPE) {
            solve_variant(s, bound.lower, &b->term, bound.site);
            continue;
        }
        if (a->term.kind == FUNCTION_SHAPE && b->term.kind == FUNCTION_SHAPE &&
            (b->term.call_application || b->term.view_contract) && s->callable_inference) {
            if (application_has_spread(&b->term)) {
                DeferredApplication *entry = allocate(sizeof(*entry));
                *entry = (DeferredApplication){bound, s->deferred_applications};
                s->deferred_applications = entry;
                continue;
            }
            if (s->callable_inference(s->callable_context, bound.lower, bound.upper, bound.site)) continue;
        }
        // A named application is not a positional function subtyping
        // relation. Only a resolved lexical callable can associate names
        // with formals; never silently treat an unknown label as a position.
        if (a->term.kind == FUNCTION_SHAPE && b->term.kind == FUNCTION_SHAPE &&
            b->term.call_application && b->term.call_arguments) {
            for (unsigned j = 0; j < b->term.count; ++j)
                if (b->term.call_arguments[j].name || b->term.call_arguments[j].spread)
                    unsupported(bound.site, "named or spread arguments without a resolved callable signature in principal inference");
        }
        if (a->term.kind == FUNCTION_SHAPE && b->term.kind == FUNCTION_SHAPE && a->term.count == b->term.count) {
            for (unsigned j = 0; j < a->term.count; ++j)
                type_require_subtype(s, type_arguments_of(&b->term)[j], type_arguments_of(&a->term)[j], bound.site);
            type_require_subtype(s, a->term.result, b->term.result, bound.site);
            type_effect_include(s, a->term.effects, b->term.effects, bound.site);
        } else if (a->term.kind == FIELD_SHAPE && b->term.kind == FIELD_SHAPE &&
                   is(a->term.field, b->term.field->text)) {
            if (b->term.writable && !a->term.writable)
                error(bound.site, "writable field constraint requires writable storage");
            type_require_subtype(s, a->term.result, b->term.result, bound.site);
            if (b->term.writable) type_require_subtype(s, b->term.result, a->term.result, bound.site);
        } else if ((a->term.kind == RECORD_SHAPE || a->term.kind == ATOM_SHAPE) &&
                   (b->term.kind == RECORD_SHAPE || b->term.kind == ATOM_SHAPE) &&
                   (a->term.kind == RECORD_SHAPE || b->term.kind == RECORD_SHAPE) &&
                   a->term.atom && a->term.atom == b->term.atom) {
            // A rigid generic binding can require an already known nominal layout.
            continue;
        } else if (a->term.kind == APPLICATION_SHAPE && b->term.kind == FIELD_SHAPE) {
            Record *model = record(a->term.atom);
            if (model && model->tag_type) error(bound.site, "match a union variant to access its payload");
            type_require_subtype(s, a->term.result, bound.upper, bound.site);
        } else if (a->term.kind == APPLICATION_SHAPE || b->term.kind == APPLICATION_SHAPE) {
            solve_application(s, &a->term, &b->term, bound.site);
        } else if (b->term.kind == DATABASE_OP_SHAPE) {
            if (!s->database_inference || (a->term.kind != DATABASE_MEMORY_SHAPE && !type_single_atom(s,bound.lower)))
                unsupported(bound.site, "this database receiver in principal inference");
            s->database_inference(s->database_context,bound.lower,bound.upper,bound.site);
            s->nodes[bound.upper].term.indexed = true;
        } else if (b->term.kind == DATABASE_ROW_SHAPE) {
            Type row = type_single_atom(s, bound.lower);
            if (!row) error(bound.site, "expected a flat database row");
            database_principal_row(bound.site, row);
            s->nodes[bound.upper].term.indexed = true;
        } else if (b->term.kind == POINTER_FIELD_SHAPE) {
            solve_pointer_field(s, bound.lower, bound.upper, bound.site);
        } else if (b->term.kind == POOL_ANCHOR_SHAPE) {
            Type type = a->term.kind == ATOM_SHAPE ? a->term.atom : UNKNOWN;
            Type owner = b->term.writable && pointer_type(type) ? pointee(type) : type;
            if (record(owner)) value_slots(owner);
            PoolLayout *layout = b->term.writable ? pool_pointer(type) : pool_layout(type);
            if (!layout || (b->term.writable && (type & OPTIONAL_POINTER)))
                error(bound.site, "expected a typed pool or arena");
            if (b->term.writable && (type & CONST_POINTER))
                error(bound.site, "cannot write through a const pool pointer");
            if (layout->owner) {
                if (!b->term.count) error(bound.site, "select a pool field of the owner");
                int field = lookup_field(layout->record, b->term.field);
                if (field < 0) error(bound.site, "unknown pool field");
                Field selected = layout->record->fields[field];
                if (private_name(selected.name) && selected.scope != b->term.scope)
                    error(bound.site, "cannot access a private pool field");
                layout = pool_layout(selected.type);
                if (!layout) error(bound.site, "expected a pool field");
            } else if (b->term.count) error(bound.site, "a standalone pool has no fields");
            if (layout->node && layout->node->type != b->term.atom)
                error(bound.site, "node type does not match its pool");
            b->term.indexed = true;
        } else if (b->term.kind == LINK_POINTER_SHAPE) {
            Type type = a->term.kind == ATOM_SHAPE ? a->term.atom : UNKNOWN;
            if (!linked_pointer(type))
                error(bound.site, "expected a linked node pointer in principal inference");
            if (b->term.writable && (type & CONST_POINTER))
                error(bound.site, "cannot change a node through a const pointer in principal inference");
            b->term.indexed = true;
        } else if (b->term.kind == DEREF_SHAPE) {
            if (!solve_pointer_access(s, &a->term, bound.upper, bound.site))
                unsupported(bound.site, "this borrowed pointer in principal inference");
        } else if (b->term.kind == FIELD_SHAPE && solve_nominal_field(s, &a->term, &b->term, bound.site)) {
            continue;
        } else if (table_term(&a->term) && table_term(&b->term)) {
            solve_table(s, &a->term, &b->term, bound.site);
        } else if (b->term.kind == TABLE_ITEMS_SHAPE) {
            solve_table_items(s, bound.lower, bound.upper, bound.site);
        } else if (b->term.kind == SLICE_SHAPE) {
            solve_slice(s, bound.lower, bound.upper, bound.site);
        } else if (b->term.kind == INDEX_SHAPE) {
            if (!solve_index(s, &a->term, bound.upper, bound.site))
                unsupported(bound.site, "this indexed storage in principal inference");
        } else if (a->term.kind == LIST_SHAPE && b->term.kind == LIST_SHAPE) {
            if (b->term.count) {
                if (!a->term.count) error(bound.site, "generic size requires a fixed array in principal inference");
                TypeTermId actual = type_arguments_of(&a->term)[0], expected = type_arguments_of(&b->term)[0];
                type_require_subtype(s, actual, expected, bound.site);
                type_require_subtype(s, expected, actual, bound.site);
            }
            type_require_subtype(s, a->term.result, b->term.result, bound.site);
            if (!a->term.fresh) type_require_subtype(s, b->term.result, a->term.result, bound.site);
        } else if (a->term.kind == LIST_SHAPE && b->term.kind == ATOM_SHAPE && type_plain_list(b->term.atom)) {
            TypeTermId item = a->term.result;
            bool fresh = a->term.fresh;
            TypeTermId target = type_atom(s, element(b->term.atom), bound.site);
            type_require_subtype(s, item, target, bound.site);
            if (!fresh) type_require_subtype(s, target, item, bound.site);
        } else if (a->term.kind == ATOM_SHAPE && type_plain_list(a->term.atom) && b->term.kind == LIST_SHAPE) {
            if (b->term.count) error(bound.site, "generic size requires a fixed array in principal inference");
            TypeTermId item = b->term.result;
            TypeTermId source = type_atom(s, element(a->term.atom), bound.site);
            type_require_subtype(s, source, item, bound.site);
            type_require_subtype(s, item, source, bound.site);
        } else if (a->term.kind == RECORD_SHAPE && b->term.kind == FIELD_SHAPE) {
            bool found = false;
            for (unsigned j = 0; j < a->term.count; ++j) {
                const TypeTerm *field = type_term(s, type_arguments_of(&a->term)[j]);
                if (!is(field->field, b->term.field->text)) continue;
                if ((b->term.scope != field->scope && private_name(field->field)) ||
                    (b->term.writable && !field->writable)) error(bound.site, "field is not accessible with the required rights");
                type_require_subtype(s, field->result, b->term.result, bound.site);
                found = true;
                break;
            }
            if (!found) error(bound.site, "algebraic inference requires field '%s'", b->term.field->text);
        } else {
            unsigned lower_kind = a->term.kind;
            Type source = a->term.atom;
            if (lower_kind == LITERAL_SHAPE && b->term.kind == ATOM_SHAPE &&
                !(record(b->term.atom) && record(b->term.atom)->refinement))
                source = contextual_literal(s, bound.lower, b->term.atom, UNKNOWN).type;
            if ((lower_kind != ATOM_SHAPE && lower_kind != LITERAL_SHAPE) || b->term.kind != ATOM_SHAPE ||
                !principal_subtype(source, b->term.atom, bound.site))
                error(bound.site, "incompatible types in algebraic inference");
        }
    }
    return i;
}

static bool dimension_value(TypeSolver *s, const DimensionExpression *expression, uint64_t *value) {
    if (expression->kind == DIMENSION_LITERAL) {
        *value = expression->bits;
        return true;
    }
    if (expression->kind == DIMENSION_FORMAL) {
        Type size = type_single_atom(s, expression->formal);
        if (!size) return false;
        if (!(size & SIZE_ARGUMENT)) error(expression->site, "expected a generic size");
        *value = size & ~SIZE_ARGUMENT;
        return true;
    }
    uint64_t left, right = 0;
    if (!dimension_value(s, expression->left, &left)) return false;
    if (expression->kind == DIMENSION_BINARY && !dimension_value(s, expression->right, &right)) return false;
    if (calculate(I32, expression->op, left, right, value) != VALID)
        error(expression->site, "invalid checked integer arithmetic in fixed size");
    return true;
}

static bool solve_dimensions(TypeSolver *s) {
    bool changed = false;
    for (ComputedSize *entry = s->dimensions; entry; entry = entry->next) {
        if (entry->solved) continue;
        uint64_t value;
        if (!dimension_value(s, entry->expression, &value)) continue;
        if (!value || value > MAX_LENGTH) error(entry->site, "a fixed size requires a positive constant integer");
        TypeTermId term = type_size(s, (uint32_t)value, entry->site);
        type_require_subtype(s, term, entry->output, entry->site);
        type_require_subtype(s, entry->output, term, entry->site);
        entry->solved = changed = true;
    }
    return changed;
}

static unsigned solve_types(TypeSolver *s, unsigned next) {
    bool defaulted;
    do {
        do {
            next = solve_type_edges(s, next);
        } while (solve_dimensions(s) || solve_callable_stores(s) || solve_operations(s, false) || solve_operations(s, true) ||
                 solve_deferred_application(s, false));
        defaulted = false;
        for (TypeDefault *entry = s->defaults; entry; entry = entry->next) {
            TypeSlot *slot = &s->nodes[entry->term];
            // Invariant/contextual constraints have an incoming edge.
            // A literal must not default a general contextual argument.
            // The exception is a closed equality component of fresh
            // union arguments: a missing variant argument supplies no
            // representation and must not suppress the other defaults.
            if (entry->resolved || slot->term.kind != VARIABLE_SHAPE) continue;
            bool context = false, joined = slot->incoming != 0;
            if (joined) {
                if (!slot->term.union_argument) continue;
                for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in) {
                    TypeTermId peer = s->edges[edge].lower;
                    const TypeTerm *term = type_term(s, peer);
                    if (term->kind != VARIABLE_SHAPE || !term->union_argument ||
                        !solver_relation_seen(s, entry->term, peer)) { context = true; break; }
                }
            }
            for (unsigned edge = slot->outgoing; edge; edge = s->edges[edge].next_out) {
                TypeTermKind kind = s->nodes[s->edges[edge].upper].term.kind;
                context |= kind != VARIABLE_SHAPE && kind != PRINTABLE_SHAPE;
            }
            if (context) continue;
            Type atom_default = entry->atom;
            entry->resolved = true;
            if (joined) {
                // All literal hints for this invariant position must be
                // considered before any one variant chooses its width.
                for (TypeDefault *peer = s->defaults; peer; peer = peer->next) {
                    if (peer != entry && !peer->resolved &&
                        solver_relation_seen(s, entry->term, peer->term) &&
                        solver_relation_seen(s, peer->term, entry->term)) {
                        atom_default = type_concrete_join(atom_default, peer->atom, slot->term.field);
                        peer->resolved = true;
                    }
                }
            }
            if (!slot->outgoing) {
                slot->term.kind = ATOM_SHAPE;
                slot->term.atom = atom_default;
            } else {
                Token *site = slot->term.field;
                TypeTermId atom = type_atom(s, atom_default, site);
                type_require_subtype(s, atom, entry->term, site);
                type_require_subtype(s, entry->term, atom, site);
            }
            defaulted = true;
        }
        if (!defaulted) defaulted = solve_deferred_application(s, true);
    } while (defaulted);
    return next;
}

void type_solve(TypeSolver *s) {
    unsigned next = 1;
    do next = solve_types(s, next);
    while (solve_payload_bindings(s));
    // A known input can seed a monomorphic cycle, but further bounds must not
    // change the representation assumed when its operators were discharged.
    for (const TypeOperation *op = s->operations; op; op = op->next) {
        if (!op->solved) {
            if (op->intrinsic_call && op->has_evaluation)
                type_effect_add(s, op->evaluation, 0, true);
            Type receiver = op->method && op->requirement ? type_single_atom(s, op->left) : UNKNOWN;
            if (receiver && receiver != NEVER)
                error(op->site, "%s does not satisfy the method bound '%s'", type_string(receiver), op->method->text);
            continue;
        }
        if (op->structural_method) {
            if (!op->method) {
                if (nominal_equality_type(s,op) != op->representation)
                    error(op->site,"nominal equality layout is not stable under recursive principal inference");
            } else if (op->key_option) {
                if (type_single_atom(s,op->left) != op->representation)
                    error(op->site,"keyed list layout is not stable under recursive principal inference");
            } else if (op->structural_layout && structural_table_layout(s, op->left) != op->structural_layout)
                error(op->site, "table layout is not stable under recursive principal inference");
            continue;
        }
        if (op->selected) {
            Type actual[MAX_ARGS];
            unsigned count = 0;
            if (body_operation_candidate(s, op, actual, &count) == op->selected && count == op->selected_count &&
                !memcmp(op->selected_args, actual, count * sizeof(*actual))) continue;
        } else if ((op->method ? method_representation(s, op, false) : operator_representation(s, op)) ==
                   op->representation) continue;
        error(op->site, "operator result is not stable under recursive principal inference");
    }
    solve_text_capacity_guards(s);
    open_unresolved_effects(s);
    check_effect_rows(s);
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

/* Small monomorphic instantiations need no retained graph allocation.
 * The stack workspace also seeds the effect rows; all storage grows via
 * the ordinary graph allocator when a larger scheme needs it. The action
 * must return a materialized Type, never a graph term or pointer. */
Type type_solver_with_local(TypeSolverLocalAction action, void *context) {
    TypeSlot nodes[8] = {0};
    Bound edges[8] = {0};
    EffectRow rows[4] = {0};
    TypeSolver solver = {.nodes = nodes, .edges = edges, .rows = rows,
        .node_capacity = 8, .edge_capacity = 8, .edge_count = 1, .row_capacity = 4};
    type_atom(&solver, BOOL, NULL);
    return action(&solver, context);
}

TypeSolver *type_solver(void) {
    return type_solver_reserved(8, 8);
}

TypeTermId type_variable(TypeSolver *s, Token *site) {
    return shape(s, VARIABLE_SHAPE, site);
}

TypeTermId type_join_variable(TypeSolver *s, Token *site) {
    TypeTermId id = type_variable(s, site);
    s->nodes[id].term.nominal_join = true;
    return id;
}

TypeTermId type_union_argument(TypeSolver *s, Token *site) {
    TypeTermId id = type_variable(s, site);
    s->nodes[id].term.union_argument = true;
    return id;
}

void type_partial_application(TypeSolver *s, TypeTermId application) {
    if (s->nodes[application].term.kind != APPLICATION_SHAPE) fatal("invalid partial application");
    s->nodes[application].term.partial_application = true;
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

TypeTermId type_literal(TypeSolver *s, Node *literal) {
    TypeTermId id = shape(s, LITERAL_SHAPE, literal->token);
    s->nodes[id].term.literal = literal;
    s->nodes[id].term.atom = parse_literal_seed(literal).type;
    return id;
}

static void shape_arguments(TypeTerm *term, const TypeTermId *args, unsigned count) {
    term->count = count;
    if (count > TYPE_INLINE_ARGUMENTS) {
        TypeTermId *copy = allocate(count * sizeof(*copy));
        memcpy(copy, args, count * sizeof(*copy));
        term->extra_args = copy;
    } else if (count) {
        memcpy(term->inline_args, args, count * sizeof(*args));
    }
}

TypeTermId type_function(TypeSolver *s, const TypeTermId *args, unsigned count, TypeTermId result,
                         EffectRowId effects, Token *site) {
    if (count > MAX_ARGS) error(site, "type solver argument limit reached");
    TypeTermId id = shape(s, FUNCTION_SHAPE, site);
    TypeTerm *t = &s->nodes[id].term;
    t->result = result;
    t->effects = effects;
    shape_arguments(t, args, count);
    return id;
}

void type_function_contract(TypeSolver *s, TypeTermId id, bool exact_result) {
    if (s->nodes[id].term.kind != FUNCTION_SHAPE) fatal("function contract requires an arrow");
    s->nodes[id].term.view_contract = true;
    s->nodes[id].term.exact_result = exact_result;
}

void type_function_nominal(TypeSolver *s, TypeTermId id, Type nominal) {
    if (s->nodes[id].term.kind != FUNCTION_SHAPE) fatal("function nominal layout requires an arrow");
    s->nodes[id].term.atom = nominal;
}

TypeTermId type_function_application(TypeSolver *s, const TypeTermId *args, const TypeCallArgument *metadata,
                                     unsigned count, TypeTermId result, EffectRowId effects, Token *site) {
    TypeTermId id = type_function(s, args, count, result, effects, site);
    TypeTerm *term = &s->nodes[id].term;
    term->call_application = true;
    // Keep ordinary positional constraints as compact as before. Labelled
    // applications share the field-name union already reserved in every term.
    if (metadata) for (unsigned j = 0; j < count; ++j) {
        if (!metadata[j].name && !metadata[j].named_spread && !metadata[j].spread) continue;
        TypeCallArgument *copy = allocate(count * sizeof(*copy));
        memcpy(copy, metadata, count * sizeof(*copy));
        term->call_arguments = copy;
        break;
    }
    return id;
}

TypeTermId type_keyword_field(TypeSolver *s, Token *name, TypeTermId result, EffectRowId effects) {
    TypeTermId id = shape(s, KEYWORD_FIELD_SHAPE, name);
    TypeTerm *term = &s->nodes[id].term;
    term->field = name;
    term->result = result;
    term->effects = effects;
    return id;
}

TypeTermId type_field(TypeSolver *s, Token *name, Module *scope, TypeTermId result, bool write) {
    TypeTermId id = shape(s, FIELD_SHAPE, name);
    TypeTerm *t = &s->nodes[id].term;
    t->field = name;
    t->scope = scope;
    t->writable = write;
    t->result = result;
    return id;
}

TypeTermId type_member_read(TypeSolver *s, Token *name, Module *scope, TypeTermId result, EffectRowId effects) {
    TypeTermId id = type_field(s, name, scope, result, false);
    s->nodes[id].term.member = true;
    s->nodes[id].term.effects = effects;
    return id;
}

TypeTermId type_member_write(TypeSolver *s, Token *name, Module *scope, TypeTermId value, EffectRowId effects) {
    TypeTermId id=type_field(s,name,scope,value,true);
    s->nodes[id].term.member=true;
    s->nodes[id].term.effects=effects;
    return id;
}

static bool principal_record_item(Type type) {
    Record *r = record(type);
    return r && r->type == type && !r->view_of && !r->capability &&
           !r->callable && !r->borrows && !r->destroyers && !r->links && !r->pool &&
           !r->view_capture && !(r->application && r->application->open);
}

bool type_plain_list(Type type) {
    if (!(type & LIST) || pointer_type(type) || table_type(type) || view_list(type))
        return false;
    Type leaf = unqualified(list_leaf(type));
    return type_atom_set(leaf) || string(leaf) || integer(leaf) || principal_record_item(leaf);
}

TypeTermId type_variant_shape(TypeSolver *s, Token *variant, Module *scope, const TypeTermId *fields,
                              unsigned count) {
    if (count > MAX_ARGS) error(variant, "too many variant fields");
    TypeTermId id = shape(s, VARIANT_SHAPE, variant);
    TypeTerm *t = &s->nodes[id].term;
    t->field = variant;
    t->scope = scope;
    shape_arguments(t, fields, count);
    return id;
}

TypeTermId type_pattern_binding(TypeSolver *s, Token *name, TypeTermId result) {
    TypeTermId id = shape(s, PATTERN_BIND_SHAPE, name);
    TypeTerm *t = &s->nodes[id].term;
    t->field = name;
    t->result = result;
    return id;
}

TypeTermId type_rest_spread(TypeSolver *s, TypeTermId list, TypeTermId item, bool exact, Token *site) {
    TypeTermId id = shape(s, REST_SPREAD_SHAPE, site);
    TypeTerm *term = &s->nodes[id].term;
    term->result = item;
    term->writable = exact;
    shape_arguments(term, &list, 1);
    return id;
}

TypeTermId type_named_tuple_shape(TypeSolver *s, const TypeTermId *fields, Token *const *names, unsigned count, Token *site) {
    if (count > MAX_ARGS) error(site, "too many tuple fields");
    TypeTermId id = shape(s, TUPLE_SHAPE, site);
    TypeTerm *term = &s->nodes[id].term;
    shape_arguments(term, fields, count);
    term->field = site;
    if (names && count) {
        for (unsigned j = 0; j < count; ++j) {
            if (!!names[j] != !!names[0]) error(site, "tuple elements must all be named or all positional");
            for (unsigned k = 0; names[j] && k < j; ++k)
                if (is(names[j], names[k]->text)) error(names[j], "duplicate tuple field");
        }
        if (names[0]) {
            Token **labels = allocate((size_t)count * sizeof(*labels));
            memcpy(labels, names, (size_t)count * sizeof(*labels));
            term->tuple_names = labels;
        }
    }
    return id;
}

TypeTermId type_rest_tuple(TypeSolver *s, bool keywords, Token *site) {
    for (TypeTermId id = 0; id < s->node_count; ++id) {
        const TypeTerm *term = type_term(s, id);
        if (term->kind == REST_TUPLE_SHAPE && term->member == keywords) return id;
    }
    TypeTermId id = shape(s, REST_TUPLE_SHAPE, site);
    s->nodes[id].term.member = keywords;
    return id;
}

TypeTermId type_tuple_shape(TypeSolver *s, const TypeTermId *fields, unsigned count, Token *site) {
    return type_named_tuple_shape(s, fields, NULL, count, site);
}

TypeTermId type_output_tuple_shape(TypeSolver *s, const TypeTermId *fields, Token *const *names, unsigned count, Token *site) {
    TypeTermId id = type_named_tuple_shape(s, fields, names, count, site);
    s->nodes[id].term.member = true;
    return id;
}

TypeTermId type_positional_spread_shape(TypeSolver *s, const TypeTermId *fields, unsigned count, Token *site) {
    TypeTermId id = type_tuple_shape(s, fields, count, site);
    s->nodes[id].term.call_application = true;
    return id;
}

TypeTermId type_iterable_shape(TypeSolver *s, TypeTermId element, EffectRowId effects, bool generator, Token *site) {
    TypeTermId id = shape(s, generator ? GENERATOR_SHAPE : ITERABLE_SHAPE, site);
    s->nodes[id].term.result = element;
    s->nodes[id].term.effects = effects;
    s->nodes[id].term.field = site;
    return id;
}

TypeTermId type_thread_shape(TypeSolver *s, TypeTermId result, EffectRowId effects, Token *site) {
    TypeTermId id = shape(s, THREAD_SHAPE, site);
    s->nodes[id].term.result = result;
    s->nodes[id].term.effects = effects;
    s->nodes[id].term.field = site;
    return id;
}

TypeTermId type_task_shape(TypeSolver *s, TypeTermId result, EffectRowId effects, Token *site) {
    TypeTermId id = shape(s, TASK_SHAPE, site);
    s->nodes[id].term.result = result;
    s->nodes[id].term.effects = effects;
    s->nodes[id].term.field = site;
    return id;
}

void type_task_bind_worker(TypeSolver *s, TypeTermId task, Function *worker, TypeTermId callable,
                           Context *context, bool context_known) {
    const TypeTerm *arrow = type_term(s, callable);
    if (!worker || arrow->kind != FUNCTION_SHAPE || arrow->count != (unsigned)worker->count) return;
    TypeTerm *term = &s->nodes[task].term;
    if (term->kind != TASK_SHAPE) fatal("invalid worker launch shape");
    term->thread_worker = worker;
    term->thread_context = context;
    term->thread_context_known = context_known;
    shape_arguments(term, type_arguments_of(arrow), arrow->count);
}

TypeTermId type_thread_from_task(TypeSolver *s, TypeTermId task, Token *site, bool global_atomics) {
    TypeTermId id = type_thread_shape(s, type_term(s, task)->result, type_term(s, task)->effects, site);
    const TypeTerm *launch = type_term(s, task);
    TypeTerm *term = &s->nodes[id].term;
    term->thread_worker = launch->thread_worker;
    term->thread_context = launch->thread_context;
    term->thread_context_known = launch->thread_context_known;
    term->thread_global_atomics = global_atomics;
    if (launch->thread_worker) shape_arguments(term, type_arguments_of(launch), launch->count);
    return id;
}

TypeTermId type_thread_nominal(TypeSolver *s, Type nominal, Function *worker, TypeTermId result,
                               const TypeTermId *args, unsigned count, Context *context, EffectRowId effects, Token *site) {
    TypeTermId id = type_thread_shape(s, result, effects, site);
    TypeTerm *term = &s->nodes[id].term;
    term->atom = nominal;
    term->thread_worker = worker;
    term->thread_context = context;
    term->thread_context_known = true;
    for (unsigned j = 0; j < count; ++j)
        term->thread_global_atomics |= type_term(s, args[j])->atom == ATOMIC_REF;
    shape_arguments(term, args, count);
    return id;
}

TypeTermId type_list_shape(TypeSolver *s, TypeTermId element, Token *site) {
    TypeTermId id = shape(s, LIST_SHAPE, site);
    TypeTerm *t = &s->nodes[id].term;
    t->result = element;
    t->field = site;
    t->fresh = true;
    return id;
}

TypeTermId type_size(TypeSolver *s, uint32_t length, Token *site) {
    if (!length || length > MAX_LENGTH) error(site, "a fixed size requires a positive constant integer");
    TypeTermId id = shape(s, SIZE_SHAPE, site);
    s->nodes[id].term.atom = SIZE_ARGUMENT | length;
    return id;
}

TypeTermId type_computed_size(TypeSolver *s, const DimensionExpression *expression, Token *site) {
    TypeTermId output = type_variable(s, site);
    ComputedSize *entry = allocate(sizeof(*entry));
    *entry = (ComputedSize){expression, output, site, false, s->dimensions};
    s->dimensions = entry;
    return output;
}

const ComputedSize *type_computed_sizes(const TypeSolver *s) {
    return s->dimensions;
}

TypeTermId type_fixed_list(TypeSolver *s, TypeTermId list, TypeTermId dimension, Token *site) {
    const TypeTerm *term = type_term(s, list);
    TypeTermId item;
    bool fresh = term->kind == LIST_SHAPE && term->fresh;
    bool scalar = term->kind == LIST_SHAPE && term->fixed_scalar;
    if (term->kind == LIST_SHAPE) {
        item = term->result;
        if (term->count) {
            TypeTermId old = type_arguments_of(term)[0];
            type_require_subtype(s, old, dimension, site);
            type_require_subtype(s, dimension, old, site);
        }
    } else if (term->kind == ATOM_SHAPE && type_plain_list(term->atom))
        item = type_atom(s, element(term->atom), site);
    else unsupported(site, "this fixed array layout in principal inference");
    TypeTermId id = type_list_shape(s, item, site);
    s->nodes[id].term.fresh = fresh;
    s->nodes[id].term.fixed_scalar = scalar;
    shape_arguments(&s->nodes[id].term, &dimension, 1);
    return id;
}

TypeTermId type_fixed_record_list(TypeSolver *s, TypeTermId list, TypeTermId dimension, Token *site) {
    TypeTermId id = type_fixed_list(s, list, dimension, site);
    s->nodes[id].term.fixed_scalar = true;
    return id;
}

TypeTermId type_fixed_text(TypeSolver *s, Type type, TypeTermId capacity, Token *site) {
    if (!string(type)) error(site, "a fixed string capacity requires a string type");
    TypeTermId id = shape(s, TEXT_CAPACITY_SHAPE, site);
    TypeTerm *term = &s->nodes[id].term;
    term->atom = type;
    shape_arguments(term, &capacity, 1);
    return id;
}

TypeTermId type_fixed_guard(TypeSolver *s, TypeTermId formal, EffectRowId effects, Token *site) {
    TypeTermId id = shape(s, FIXED_GUARD_SHAPE, site);
    s->nodes[id].term.result = formal;
    s->nodes[id].term.effects = effects;
    return id;
}

TypeTermId type_refinement_guard(TypeSolver *s, TypeTermId formal, EffectRowId effects, Token *site) {
    TypeTermId id = shape(s, REFINEMENT_GUARD_SHAPE, site);
    s->nodes[id].term.result = formal;
    s->nodes[id].term.effects = effects;
    return id;
}

TypeTermId type_fixed_initializer(TypeSolver *s, TypeTermId formal, EffectRowId effects, Token *site) {
    TypeTermId guard = type_fixed_guard(s, formal, effects, site);
    s->nodes[guard].term.fresh = true;
    return guard;
}

static void freeze_children(TypeSolver *s, TypeTermId field, Token *site) {
    for (unsigned edge = s->nodes[field].incoming; edge; ) {
        Bound bound = s->edges[edge];
        edge = bound.next_in;
        TypeTermId frozen = type_freeze_shape(s, bound.lower, site);
        if (frozen != bound.lower) type_require_subtype(s, frozen, field, site);
    }
}

TypeTermId type_freeze_shape(TypeSolver *s, TypeTermId id, Token *site) {
    const TypeTerm *t = type_term(s, id);
    if (t->kind == LITERAL_SHAPE) {
        if (t->atom == U64 && !s->nodes[id].term.literal_context)
            (void)parse_literal(t->literal, UNKNOWN, UNKNOWN);
        return type_atom(s, t->atom, site);
    }
    if ((t->kind != LIST_SHAPE && t->kind != TABLE_SHAPE) || !t->fresh) return id;
    s->nodes[id].term.fresh = false;
    if (t->kind == LIST_SHAPE || t->dictionary) freeze_children(s, t->result, site);
    if (t->kind == TABLE_SHAPE) freeze_children(s, type_arguments_of(t)[0], site);
    return id;
}

TypeTermId type_table_shape(TypeSolver *s, TypeTermId key, TypeTermId item, bool dictionary, bool flat, Token *site) {
    TypeTermId id = shape(s, TABLE_SHAPE, site);
    TypeTerm *t = &s->nodes[id].term;
    t->result = item;
    t->field = site;
    t->dictionary = dictionary;
    t->flat = flat;
    t->fresh = true;
    shape_arguments(t, &key, 1);
    return id;
}

TypeTermId type_pointer_pattern(TypeSolver *s, Type pattern, TypeTermId item, Token *site) {
    TypeTermId id = shape(s, POINTER_PATTERN_SHAPE, site);
    s->nodes[id].term.atom = POINTER_TYPE | (pattern & (CONST_POINTER | RESTRICT_POINTER));
    s->nodes[id].term.result = item;
    return id;
}

TypeTermId type_deref_shape(TypeSolver *s, TypeTermId result, bool write, Token *site) {
    TypeTermId id = shape(s, DEREF_SHAPE, site);
    TypeTerm *t = &s->nodes[id].term;
    t->field = site;
    t->result = result;
    t->writable = write;
    return id;
}

void type_infer_database(TypeSolver *s, TypeDatabaseInference inference, void *context) {
    s->database_inference = inference;
    s->database_context = context;
}

TypeTermId type_database_operation(TypeSolver *s, TypeTermId receiver, TypeTermId result, Token *site) {
    TypeTermId id = shape(s, DATABASE_OP_SHAPE, site);
    s->nodes[id].term.field = site;
    s->nodes[id].term.result = result;
    type_require_subtype(s, receiver, id, site);
    return id;
}

/* A fresh local memory database has a lexical identity and an invariant
 * row constraint, but no concrete catalog/ABI until normal specialization.
 * This shape can never materialize a runtime capability or result type. */
TypeTermId type_database_memory(TypeSolver *s, Token *site) {
    TypeTermId schema=type_variable(s,site);
    TypeTermId id=shape(s,DATABASE_MEMORY_SHAPE,site);
    s->nodes[id].term.result=schema;
    return id;
}

void type_require_database_row(TypeSolver *s, TypeTermId row, Token *site) {
    TypeTermId id = shape(s, DATABASE_ROW_SHAPE, site);
    s->nodes[id].term.field = site;
    type_require_subtype(s, row, id, site);
}

TypeTermId type_pointer_field(TypeSolver *s, Token *name, Module *scope, TypeTermId result, bool write) {
    TypeTermId id = shape(s, POINTER_FIELD_SHAPE, name);
    TypeTerm *t = &s->nodes[id].term;
    t->field = name;
    t->scope = scope;
    t->result = result;
    t->writable = write;
    return id;
}

void type_require_link_pointer(TypeSolver *s, TypeTermId pointer, bool write, Token *site) {
    TypeTermId id = shape(s, LINK_POINTER_SHAPE, site);
    s->nodes[id].term.field = site;
    s->nodes[id].term.writable = write;
    type_require_subtype(s, pointer, id, site);
}

void type_require_pool_anchor(TypeSolver *s, TypeTermId owner, Type node, Token *field,
                              bool indirect, Module *scope, Token *site) {
    TypeTermId id = shape(s, POOL_ANCHOR_SHAPE, site);
    TypeTerm *t = &s->nodes[id].term;
    t->atom = node;
    t->field = field ? field : site;
    t->count = field != NULL;
    t->writable = indirect;
    t->scope = scope;
    type_require_subtype(s, owner, id, site);
}

TypeTermId type_index_shape_many(TypeSolver *s, const TypeTermId *indices, unsigned count,
                                 TypeTermId result, bool write, bool membership, EffectRowId effects,
                                 Module *module, Token *site) {
    if (!count || count >= MAX_ARGS) error(site, "too many indices");
    TypeTermId id = shape(s, INDEX_SHAPE, site);
    TypeTerm *t = &s->nodes[id].term;
    t->result = result;
    t->field = site;
    t->writable = write;
    t->member = membership;
    t->effects = effects;
    t->scope = module;
    shape_arguments(t, indices, count);
    return id;
}

TypeTermId type_index_write_shape(TypeSolver *s, const TypeTermId *indices, unsigned count,
                                  TypeTermId value, TypeTermId result, EffectRowId effects,
                                  Module *module, Token *site) {
    if (!count || count >= MAX_ARGS - 1) error(site, "too many indices");
    TypeTermId arguments[MAX_ARGS];
    memcpy(arguments, indices, count * sizeof(*arguments));
    arguments[count] = value;
    TypeTermId id = type_index_shape_many(s, arguments, count + 1, result, true, false, effects, module, site);
    s->nodes[id].term.write_value = true;
    return id;
}

TypeTermId type_index_shape(TypeSolver *s, TypeTermId index, TypeTermId result, bool write, bool membership,
                            EffectRowId effects, Token *site) {
    return type_index_shape_many(s, &index, 1, result, write, membership, effects, NULL, site);
}

TypeTermId type_borrow_index(TypeSolver *s, TypeTermId index, TypeTermId result,
                            EffectRowId effects, Token *site) {
    TypeTermId id = type_index_shape(s, index, result, false, false, effects, site);
    s->nodes[id].term.borrow_index = true;
    return id;
}

TypeTermId type_table_items(TypeSolver *s, TypeTermId result, Token *site) {
    TypeTermId id = shape(s, TABLE_ITEMS_SHAPE, site);
    s->nodes[id].term.result = result;
    s->nodes[id].term.field = site;
    return id;
}

TypeTermId type_slice_shape(TypeSolver *s, Node *slice, const TypeTermId *bounds, TypeTermId result) {
    TypeTermId id = shape(s, SLICE_SHAPE, slice->token);
    TypeTerm *t = &s->nodes[id].term;
    t->result = result;
    t->field = slice->token;
    t->literal = slice;
    shape_arguments(t, bounds, 2);
    return id;
}

static void check_slice_bounds(TypeSolver *s, const TypeTerm *access, bool concrete) {
    Node *slice = access->literal;
    Node *parts[] = {slice->b, slice->c};
    for (unsigned j = 0; j < 2; ++j) {
        if (!parts[j]) continue;
        Type bound = type_single_atom(s, type_arguments_of(access)[j]);
        Token *site = parts[j]->token;
        if (concrete && !bound) unsupported(site, "an unresolved slice bound in principal inference");
        if (bound && bound != NEVER && (!integer(bound) || (bound & WRAP)))
            error(site, "slice bound must be an integer with checked arithmetic in principal inference");
    }
    if (concrete && !access->indexed)
        unsupported(access->field, "an unresolved sliced sequence in principal inference");
}

/* A fixed array initializer can have several contextual literal lower
   bounds but one concrete storage bound (for example uint8). Their
   default literal types are not the array representation. The worklist
   has already checked each lower bound against this upper bound. */
static Type fixed_item_representation(const TypeSolver *s, TypeTermId id) {
    Type exact = type_single_atom(s, id);
    if (exact || s->nodes[id].term.kind != VARIABLE_SHAPE) return exact;
    Type storage = UNKNOWN;
    for (unsigned edge = s->nodes[id].outgoing; edge; edge = s->edges[edge].next_out) {
        const TypeTerm *upper = type_term(s, s->edges[edge].upper);
        if (upper->kind != ATOM_SHAPE) continue;
        Type candidate = upper->atom;
        if (!integer(candidate) && !floating(candidate) && unqualified(candidate) != BOOL &&
            !string(candidate) && !type_plain_list(candidate)) return UNKNOWN;
        if (storage && storage != candidate) return UNKNOWN;
        storage = candidate;
    }
    return storage;
}

void type_require_printable(TypeSolver *s, TypeTermId operand, Module *scope, Token *site) {
    TypeTermId id;
    for (id = 0; id < s->node_count; ++id)
        if (s->nodes[id].term.kind == PRINTABLE_SHAPE && s->nodes[id].term.scope == scope) break;
    if (id == s->node_count) {
        id = shape(s, PRINTABLE_SHAPE, site);
        s->nodes[id].term.scope = scope;
    }
    type_require_subtype(s, operand, id, site);
}

void type_require_copy(TypeSolver *s, TypeTermId operand, EffectRowId effects, Token *site) {
    TypeTermId id = shape(s, COPY_EFFECT_SHAPE, site);
    s->nodes[id].term.field = site;
    s->nodes[id].term.effects = effects;
    type_require_subtype(s, operand, id, site);
}

TypeTermId type_copy_result(TypeSolver *s, TypeTermId operand, EffectRowId effects, Token *site) {
    TypeTermId result = type_variable(s, site);
    TypeTermId id = shape(s, COPY_EFFECT_SHAPE, site);
    s->nodes[id].term.field = site;
    s->nodes[id].term.effects = effects;
    s->nodes[id].term.exact_result = true;
    s->nodes[id].term.result = result;
    type_require_subtype(s, operand, id, site);
    return result;
}

void type_require_layout(TypeSolver *s, TypeTermId operand, Token *site) {
    TypeTermId id = shape(s, LAYOUT_SHAPE, site);
    s->nodes[id].term.field = site;
    type_require_subtype(s, operand, id, site);
}

void type_require_capture_write(TypeSolver *s, TypeTermId operand, Token *site) {
    TypeTermId id = shape(s, CAPTURE_WRITE_SHAPE, site);
    s->nodes[id].term.field = site;
    type_require_subtype(s, operand, id, site);
}

static bool resolved_callable_shape(const TypeSolver *s, TypeTermId id, unsigned depth) {
    if (depth >= 64) return false;
    const TypeSlot *slot = &s->nodes[id];
    if (slot->term.kind == FUNCTION_SHAPE) {
        const TypeTerm *arrow = &slot->term;
        for (unsigned j = 0; j < arrow->count; ++j) {
            TypeTermId parameter = type_arguments_of(arrow)[j];
            if (!type_single_atom(s, parameter) && !resolved_callable_shape(s, parameter, depth + 1)) return false;
        }
        return type_single_atom(s, arrow->result) || resolved_callable_shape(s, arrow->result, depth + 1);
    }
    if (slot->term.kind != VARIABLE_SHAPE) return false;
    bool found = false;
    for (unsigned e = slot->incoming; e; e = s->edges[e].next_in) {
        TypeTermId lower = s->edges[e].lower;
        const TypeTerm *type = type_term(s, lower);
        if (type->kind == VARIABLE_SHAPE || (type->kind == ATOM_SHAPE && type->atom == NEVER)) continue;
        if (!resolved_callable_shape(s, lower, depth + 1)) return false;
        found = true;
    }
    return found;
}

void type_check_indexes(TypeSolver *s, bool concrete, bool latent, EffectRowId row) {
    unsigned char *memo = latent_effect_memo(s, latent);
    if (concrete)
        for (const ComputedSize *entry = s->dimensions; entry; entry = entry->next)
            if (!entry->solved) unsupported(entry->site, "an unresolved fixed size expression in principal inference");

    for (TypeTermId id = 0; id < s->node_count; ++id) {
        const TypeTerm *access = &s->nodes[id].term;
        if (access->kind == CAPTURE_WRITE_SHAPE) {
            if (concrete && !access->indexed)
                unsupported(access->field, "an unresolved mutable capture in principal inference");
            continue;
        }
        if (access->kind == LAYOUT_SHAPE) {
            if (concrete && !access->indexed)
                unsupported(access->field, "an unresolved measured layout in principal inference");
            continue;
        }
        if (access->kind == TEXT_CAPACITY_SHAPE) {
            Type dimension = type_single_atom(s, type_arguments_of(access)[0]);
            if (dimension && !(dimension & SIZE_ARGUMENT)) error(access->field, "expected a generic size");
            if (concrete && !dimension) unsupported(access->field, "an unresolved fixed string capacity in principal inference");
            continue;
        }
        if (access->kind == LIST_SHAPE && access->count) {
            Type dimension = type_single_atom(s, type_arguments_of(access)[0]);
            Type item = fixed_item_representation(s, access->result);
            if (dimension && !(dimension & SIZE_ARGUMENT)) error(access->field, "expected a generic size");
            if (access->fixed_scalar && item && !integer(item) && !floating(item) && unqualified(item) != BOOL)
                error(access->field, "fixed array requires a scalar element");
            if (concrete && (!dimension || !item))
                unsupported(access->field, "an unresolved fixed array layout in principal inference");
            continue;
        }
        if (access->kind == DATABASE_OP_SHAPE || access->kind == DATABASE_ROW_SHAPE) {
            if (concrete && !access->indexed)
                unsupported(access->field, "an unresolved database capability or schema in principal inference");
            continue;
        }
        if (access->kind == POOL_ANCHOR_SHAPE) {
            if (concrete && !access->indexed)
                unsupported(access->field, "an unresolved pool allocator in principal inference");
            continue;
        }
        if (access->kind == POINTER_FIELD_SHAPE || access->kind == LINK_POINTER_SHAPE) {
            if (concrete && !access->indexed)
                unsupported(access->field, "an unresolved pointer projection in principal inference");
            continue;
        }
        if (access->kind == DEREF_SHAPE) {
            if (concrete && !access->indexed)
                unsupported(access->field, "an unresolved borrowed pointer in principal inference");
            continue;
        }
        if (access->kind == TABLE_ITEMS_SHAPE) {
            if (concrete && !access->indexed)
                unsupported(access->field, "an unresolved dictionary in principal inference");
            continue;
        }
        if (access->kind == SLICE_SHAPE) {
            check_slice_bounds(s, access, concrete);
            continue;
        }
        if (access->kind != INDEX_SHAPE) continue;
        bool deferred = latent_effect_flow(s, access->effects, row, memo, 0);
        for (unsigned j = 0; j < access->count - access->write_value; ++j) {
            Type index = type_single_atom(s, type_arguments_of(access)[j]);
            if (concrete && !deferred && (!index || !access->indexed)) unsupported(access->field, "an unresolved index type in principal inference");
            if (access->integer_index && index && (!integer(index) || (index & WRAP)))
                error(access->field, "index must be an integer with checked arithmetic in principal inference");
        }
        if (concrete && !deferred && !type_single_atom(s, access->result) &&
            !resolved_callable_shape(s, access->result, 0) &&
            (access->writable || !qualifier_lower_join(s, access->result)))
            unsupported(access->field, "an unresolved indexed storage type in principal inference");
    }
}

TypeTermId type_application(TypeSolver *s, Type model, const TypeTermId *args, unsigned count,
                            TypeTermId fields, Token *site) {
    TypeTermId id = shape(s, APPLICATION_SHAPE, site);
    TypeTerm *term = &s->nodes[id].term;
    term->field = site;
    term->atom = model;
    term->result = fields;
    shape_arguments(term, args, count);
    return id;
}

TypeTermId type_record(TypeSolver *s, const TypeTermId *fields, unsigned count, Type nominal, Token *site) {
    if (count > MAX_ARGS) error(site, "type solver field limit reached");
    TypeTermId id = shape(s, RECORD_SHAPE, site);
    TypeTerm *term = &s->nodes[id].term;
    term->atom = nominal;
    shape_arguments(term, fields, count);
    return id;
}

TypeAtomSet type_atom_set(Type atom) {
    _Static_assert(F64 - BOOL < 32, "primitive type set fits its representation");
    return atom >= BOOL && atom <= F64 ? (TypeAtomSet)1 << (atom - BOOL) : 0;
}

// Inspect only pointer-ABI evidence, not the pointee types. Generic
// constraints may make cycles; those are not independent layout evidence.
static unsigned pointer_pattern_layout(const TypeSolver *s, TypeTermId id, TypeTermId *path,
                                       unsigned depth, unsigned *budget) {
    if (!*budget || depth == 64) return 3; // unresolved/mixed is conservative
    --*budget;
    for (unsigned j = 0; j < depth; ++j)
        if (path[j] == id) return 0;
    path[depth] = id;
    const TypeSlot *slot = &s->nodes[id];
    unsigned layout = 0;
    for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in) {
        TypeTermId lower = s->edges[edge].lower;
        const TypeTerm *actual = &s->nodes[lower].term;
        if (actual->kind == ATOM_SHAPE && pointer_type(actual->atom))
            layout |= actual->atom & INDEX_POINTER ? 2u : 1u;
        else if (actual->kind == POINTER_PATTERN_SHAPE)
            layout |= pointer_pattern_layout(s, lower, path, depth + 1, budget);
        if (layout == 3) break;
    }
    return layout;
}

static Type concrete_lower_bound(const TypeSolver *s, TypeTermId id, unsigned depth) {
    if (depth == 64) return UNKNOWN;
    const TypeSlot *slot = &s->nodes[id];
    if (slot->term.kind == ATOM_SHAPE || slot->term.kind == LITERAL_SHAPE ||
        slot->term.kind == RECORD_SHAPE || slot->term.kind == SIZE_SHAPE ||
        slot->term.kind == TEXT_CAPACITY_SHAPE || slot->term.kind == FUNCTION_SHAPE || slot->term.kind == THREAD_SHAPE)
        return slot->term.atom;
    if (slot->term.kind == POINTER_PATTERN_SHAPE) {
        Type item = concrete_lower_bound(s, slot->term.result, depth + 1);
        if (!item || item == VOID || item == NEVER || item >= POINTER_TYPE || open_type(item)) return UNKNOWN;
        // The pattern supplies the static rights and element type; only an
        // actual argument or initializer supplies the direct/projected ABI.
        TypeTermId path[64];
        unsigned budget = 4096;
        unsigned layout = pointer_pattern_layout(s, id, path, 0, &budget);
        if (layout != 1 && layout != 2) return UNKNOWN;
        return slot->term.atom | item | (layout == 2 ? INDEX_POINTER : 0);
    }
    if (slot->term.kind == APPLICATION_SHAPE) {
        Type args[MAX_ARGS];
        for (unsigned j = 0; j < slot->term.count; ++j) {
            args[j] = concrete_lower_bound(s, type_arguments_of(&slot->term)[j], depth + 1);
            if (!args[j] || args[j] == VOID || args[j] == NEVER || open_type(args[j])) return UNKNOWN;
        }
        return apply_type(slot->term.field, record(slot->term.atom), args, slot->term.count);
    }
    if (slot->term.kind == TUPLE_SHAPE) {
        Field fields[MAX_ARGS];
        for (unsigned j = 0; j < slot->term.count; ++j) {
            Type item = concrete_lower_bound(s, type_arguments_of(&slot->term)[j], depth + 1);
            if (!item || item == VOID || item == NEVER || item & SIZE_ARGUMENT) return UNKNOWN;
            fields[j] = (Field){.type = item, .name = tuple_label(&slot->term, NULL, j)};
        }
        return tuple_type(slot->term.field, fields, (int)slot->term.count);
    }
    if (slot->term.kind == LIST_SHAPE) {
        Type item = concrete_lower_bound(s, slot->term.result, depth + 1);
        // Declared callable-view lists have a dedicated borrowed ABI.
        // Their nominal arrow is already checked by the shape solver.
        // This is not the ordinary owning list_type conversion, which
        // deliberately rejects borrowed elements and nested view lists.
        if (callable_view_rule(list_leaf(item))) {
            if (list_depth(item)) return UNKNOWN;
            return LIST | item;
        }
        return type_plain_list(item) || type_atom_set(unqualified(item)) || integer(item) || string(item) ||
            principal_record_item(unqualified(list_leaf(item))) ? list_type(slot->term.field, item) : UNKNOWN;
    }
    if (slot->term.kind == TABLE_SHAPE) {
        Type key = concrete_lower_bound(s, type_arguments_of(&slot->term)[0], depth + 1);
        Type value = slot->term.dictionary ? concrete_lower_bound(s, slot->term.result, depth + 1) : UNKNOWN;
        if (!key || (slot->term.dictionary && !value)) return UNKNOWN;
        return checked_table(slot->term.field, key, value, slot->term.flat);
    }
    if (slot->term.kind != VARIABLE_SHAPE) return UNKNOWN;
    Type result = UNKNOWN;
    bool bottom = false;
    for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in) {
        TypeTermId lower = s->edges[edge].lower;
        if (s->nodes[lower].term.kind == VARIABLE_SHAPE) continue;
        Type concrete = concrete_lower_bound(s, lower, depth + 1);
        if (concrete == NEVER) {
            bottom = true;
            continue;
        }
        if (!concrete || (result && result != concrete)) return UNKNOWN;
        result = concrete;
    }
    return result ? result : bottom ? NEVER : UNKNOWN;
}

bool type_unique_function_lower(const TypeSolver *s, TypeTermId id, TypeTermId *arrow) {
    const TypeSlot *slot = &s->nodes[id];
    if (slot->term.kind == FUNCTION_SHAPE && !slot->term.call_application) {
        *arrow = id;
        return true;
    }
    if (slot->term.kind != VARIABLE_SHAPE) return false;
    bool found = false;
    for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in) {
        TypeTermId lower = s->edges[edge].lower;
        const TypeTerm *term = &s->nodes[lower].term;
        if (term->kind == VARIABLE_SHAPE || (term->kind == ATOM_SHAPE && term->atom == NEVER)) continue;
        if (term->kind != FUNCTION_SHAPE || term->call_application || (found && lower != *arrow)) return false;
        found = true;
        *arrow = lower;
    }
    return found;
}

Type type_result_representation(const TypeSolver *s, TypeTermId id, Token *site) {
    const TypeSlot *slot = &s->nodes[id];
    if (slot->term.kind != VARIABLE_SHAPE) return concrete_lower_bound(s, id, 0);
    TypeBounds bounds = {0};
    bool bottom = false;
    for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in) {
        TypeTermId lower = s->edges[edge].lower;
        if (s->nodes[lower].term.kind == VARIABLE_SHAPE) continue;
        Type concrete = concrete_lower_bound(s, lower, 0);
        if (!concrete) return UNKNOWN;
        if (concrete == NEVER) bottom = true;
        else type_add_lower_bound(&bounds, concrete, site);
    }
    return bounds.representation ? bounds.representation : bottom ? NEVER : UNKNOWN;
}

static bool thread_seed_term(TypeSolver *s, TypeTermId id, Token *site, PrincipalThreadSeed *seed) {
    const TypeTerm *term = type_term(s, id);
    if (term->kind != THREAD_SHAPE || !term->thread_worker || !term->thread_context_known || term->count > MAX_ARGS) return false;
    PrincipalThreadSeed candidate = {.worker = term->thread_worker, .count = term->count,
                                     .global_atomics = term->thread_global_atomics};
    candidate.result = type_result_representation(s, term->result, site);
    if (!candidate.result) return false;
    for (unsigned j = 0; j < term->count; ++j) {
        Type actual = type_single_atom(s, type_arguments_of(term)[j]);
        if (!actual || actual == NEVER || actual == VOID || open_type(actual)) return false;
        candidate.args[j] = actual;
    }
    if (seed->worker && (seed->worker != candidate.worker || seed->count != candidate.count ||
                         seed->result != candidate.result || seed->global_atomics != candidate.global_atomics ||
                         memcmp(seed->args, candidate.args, candidate.count * sizeof(Type))))
        error(site, "thread result alternatives belong to different worker specializations");
    if (!seed->worker) *seed = candidate;
    for (PrincipalThreadContext *c = seed->contexts; c; c = c->next)
        if (c->context == term->thread_context) return true;
    PrincipalThreadContext *context = allocate(sizeof(*context));
    *context = (PrincipalThreadContext){term->thread_context, seed->contexts};
    seed->contexts = context;
    return true;
}

bool type_thread_result_seed(TypeSolver *s, TypeTermId result, Token *site, PrincipalThreadSeed *seed) {
    PrincipalThreadSeed pending = {0};
    const TypeSlot *slot = &s->nodes[result];
    if (slot->term.kind != VARIABLE_SHAPE) {
        if (!thread_seed_term(s, result, site, &pending)) return false;
    } else {
        for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in) {
            TypeTermId lower = s->edges[edge].lower;
            const TypeTerm *term = type_term(s, lower);
            if (term->kind == VARIABLE_SHAPE || (term->kind == ATOM_SHAPE && term->atom == NEVER)) continue;
            if (!thread_seed_term(s, lower, site, &pending)) return false;
        }
    }
    if (!pending.worker) return false;
    *seed = pending;
    return true;
}

Type type_single_atom(const TypeSolver *s, TypeTermId id) {
    return concrete_lower_bound(s, id, 0);
}

static Type same_witness(TypeSolver *s, TypeTermId id, Token *site) {
    const TypeSlot *slot = &s->nodes[id];
    if (slot->term.kind != VARIABLE_SHAPE) return type_single_atom(s, id);
    Type witness = UNKNOWN;
    bool unresolved = false;
    for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in) {
        if (++s->work > SOLVER_WORK) error(site, "type solver work limit reached");
        TypeTermId lower = s->edges[edge].lower;
        if (s->nodes[lower].term.kind == VARIABLE_SHAPE) continue;
        Type actual = type_single_atom(s, lower);
        if (actual == NEVER) continue;
        if (!actual) unresolved = true;
        else if (witness && witness != actual)
            error(site, "incompatible types in exact generic inference");
        else witness = actual;
    }
    return unresolved ? UNKNOWN : witness;
}

const TypeEquality *type_equalities(const TypeSolver *s) {
    return s->same;
}

void type_check_same(TypeSolver *s, bool concrete) {
    for (const TypeEquality *bound = s->same; bound; bound = bound->next) {
        Type left = same_witness(s, bound->edge.lower, bound->site);
        Type right = same_witness(s, bound->edge.upper, bound->site);
        if (left && right && left != right)
            error(bound->site, "incompatible types in exact generic inference");
        if (concrete && (!left || !right))
            unsupported(bound->site, "an unresolved exact generic argument in principal inference");
    }
}

bool type_result_seeded(const TypeSolver *s, TypeTermId result, const TypeTermId *inputs, unsigned count) {
    const TypeSlot *slot = &s->nodes[result];
    if (slot->term.kind != VARIABLE_SHAPE)
        return slot->term.kind != ATOM_SHAPE || slot->term.atom != NEVER;
    for (unsigned j = 0; j < count; ++j) {
        if (inputs[j] == result ||
            solver_relation_seen(s, inputs[j], result)) return true;
    }
    for (unsigned edge = slot->incoming; edge; edge = s->edges[edge].next_in)
        if (s->nodes[s->edges[edge].lower].term.kind != VARIABLE_SHAPE &&
            !(s->nodes[s->edges[edge].lower].term.kind == ATOM_SHAPE &&
              s->nodes[s->edges[edge].lower].term.atom == NEVER)) return true;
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
