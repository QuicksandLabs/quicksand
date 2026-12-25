#ifndef QS_TYPE_SOLVER_H
#define QS_TYPE_SOLVER_H

#include "compiler.h"
#include "principal_effects.h"

enum { TYPE_INLINE_ARGUMENTS = 8 };

typedef unsigned TypeTermId;
typedef unsigned EffectRowId;
typedef struct TypeOutcomeTerm {
    TypeTermId payload;
    unsigned family;
    PrincipalReasons arrival; // one flag for each way this alternative is met
    Token *site;
    struct TypeOutcomeTerm *next;
} TypeOutcomeTerm;

typedef uint32_t TypeAtomSet;
typedef enum { VARIABLE_SHAPE, ATOM_SHAPE, LITERAL_SHAPE, FUNCTION_SHAPE, FIELD_SHAPE, RECORD_SHAPE, LIST_SHAPE, TABLE_SHAPE, INDEX_SHAPE, TABLE_ITEMS_SHAPE, SLICE_SHAPE, DEREF_SHAPE, TUPLE_SHAPE, ITERABLE_SHAPE, GENERATOR_SHAPE, VARIANT_SHAPE, PATTERN_BIND_SHAPE, TYPE_LIST_SHAPE, APPLICATION_SHAPE, REST_SPREAD_SHAPE, SIZE_SHAPE, FIXED_GUARD_SHAPE, TEXT_CAPACITY_SHAPE, LAYOUT_SHAPE, CAPTURE_WRITE_SHAPE, TASK_SHAPE, THREAD_SHAPE, POINTER_PATTERN_SHAPE, COPY_EFFECT_SHAPE, KEYWORD_FIELD_SHAPE, PRINTABLE_SHAPE, REST_TUPLE_SHAPE, REFINEMENT_GUARD_SHAPE, POINTER_FIELD_SHAPE, LINK_POINTER_SHAPE, POOL_ANCHOR_SHAPE, DATABASE_OP_SHAPE, DATABASE_ROW_SHAPE, DATABASE_MEMORY_SHAPE, NOMINAL_INTERFACE_SHAPE } TypeTermKind;

typedef struct {
    Token *name, *site;
    bool named_spread, spread;
} TypeCallArgument;

typedef struct {
    TypeTermKind kind;
    Type atom;
    unsigned ordinal, count;
    EffectRowId effects;
    TypeTermId result, inline_args[TYPE_INLINE_ARGUMENTS];
    const TypeTermId *extra_args;
    union { Token *field; const TypeCallArgument *call_arguments; };
    union { Node *literal; Token *const *tuple_names; };
    union { Module *scope; Context *thread_context; };
    union { const struct TypeRule *rule; Function *thread_worker; };
    bool writable, fresh, dictionary, flat, member, indexed, integer_index, write_value, fixed_scalar, call_application, borrow_index, exact_result, view_contract, literal_context;
    bool nominal_join : 1, partial_application : 1, union_argument : 1, thread_global_atomics : 1, thread_context_known : 1;
} TypeTerm;

static inline const TypeTermId *type_arguments_of(const TypeTerm *term) {
    return term->extra_args ? term->extra_args : term->inline_args;
}

typedef struct {
    TypeTermId lower, upper;
} TypeEdge;

typedef enum { STORE_CONVERTIBLE, STORE_ASSIGN, STORE_INITIALIZE, STORE_ELEMENT, STORE_REASON, STORE_VIEW_LIST_BORROW, STORE_DYNAMIC_BORROW, STORE_INTERFACE_BORROW } TypeStoreKind;

typedef struct TypeStore {
    TypeEdge edge;
    Token *site;
    struct TypeStore *next;
    TypeStoreKind kind;
    unsigned latent_row_plus_one;
    TypeTermId callable_target_plus_one;
} TypeStore;

typedef enum {
    VALUE_DISCARDABLE, VALUE_ROW_LAYOUT, VALUE_OBSERVABLE, VALUE_OBSERVATION_KEY, VALUE_OBJECTIVE
} TypeValueRequirementKind;
typedef struct TypeValueRequirement {
    TypeTermId value;
    Token *site;
    TypeValueRequirementKind kind;
    struct TypeValueRequirement *next;
} TypeValueRequirement;

typedef struct TypeEquality {
    TypeEdge edge;
    Token *site;
    struct TypeEquality *next;
} TypeEquality;

typedef struct TypeOperation {
    TypeTermId left, right, result;
    Operator op;
    union { Type representation; TypeTermId structural_layout; };
    Type cast_target;
    Token *site;
    Module *module;
    Function *selected;
    const Type *selected_args;
    unsigned selected_count;
    EffectRowId evaluation;
    bool has_evaluation, lowered;
    Token *method;
    union { const Function *requirement; struct Unit *quantity_unit; };
    const TypeTermId *arguments;
    unsigned count, label_count;
    TypeTermId expected_join; /* term ID plus one, zero means no explicit context */
    TypeTermId join_predicate; /* term ID plus one, zero means unconditional */
    bool nullable_choice, link_presence, binary, formatting, dependent_cast, range, address, read_only, predicate_join, generator_sum, index_read, index_write, solved, quantity_conversion, indexed_address, structural_method, contextual_join, text_conversion, intrinsic_call, vector_build, prefetch, stream_store, iteration_write, disjoint, list_sum, reassociate, reverse_option, key_option;
    uint8_t unit_mode;
    struct TypeOperation *next;
} TypeOperation;

typedef enum { DIMENSION_LITERAL, DIMENSION_FORMAL, DIMENSION_UNARY, DIMENSION_BINARY } DimensionKind;
typedef struct DimensionExpression {
    DimensionKind kind;
    Token *site;
    Operator op;
    TypeTermId formal;
    uint64_t bits;
    const struct DimensionExpression *left, *right;
} DimensionExpression;

typedef struct ComputedSize {
    const DimensionExpression *expression;
    TypeTermId output;
    Token *site;
    bool solved;
    struct ComputedSize *next;
} ComputedSize;

typedef struct TypeSolver TypeSolver;
typedef TypeTermId (*TypeOverloadInference)(void *context, Function *function,
                                            const Type *arguments, unsigned count, Token *site);
typedef bool (*TypeCallableInference)(void *context, TypeTermId callable, TypeTermId application, Token *site);
typedef TypeTermId (*TypeProjectionInference)(void *context, Type type, Module *scope, Token *site);
typedef void (*TypeKeywordFallbackInference)(void *context, TypeTermId requirement, Token *site);
typedef void (*TypeDatabaseInference)(void *context, TypeTermId receiver, TypeTermId requirement, Token *site);

/* Streaming checked lower bounds at a concrete ABI boundary. */
typedef struct {
    Type representation;
} TypeBounds;

bool type_concrete_subtype(Type from, Type to);
Type type_concrete_join(Type a, Type b, Token *site);
Type type_scalar_result(Operator op, Type operands);
void type_add_lower_bound(TypeBounds *bounds, Type lower, Token *site);
Type type_validate_principal_return(Type principal, Type actual, Type previous, Token *site);

TypeSolver *type_solver(void);
TypeSolver *type_solver_reserved(unsigned terms, unsigned edges);
typedef Type (*TypeSolverLocalAction)(TypeSolver *, void *);
Type type_solver_with_local(TypeSolverLocalAction action, void *context);
TypeTermId type_variable(TypeSolver *s, Token *site);
TypeTermId type_join_variable(TypeSolver *s, Token *site);
TypeTermId type_union_argument(TypeSolver *s, Token *site);
void type_partial_application(TypeSolver *s, TypeTermId application);
TypeTermId type_boolean(void);
TypeTermId type_atom(TypeSolver *s, Type atom, Token *site);
TypeTermId type_literal(TypeSolver *s, Node *literal);
TypeTermId type_function(TypeSolver *s, const TypeTermId *args, unsigned count, TypeTermId result, EffectRowId effects, Token *site);
void type_function_contract(TypeSolver *s, TypeTermId id, bool exact_result);
void type_function_nominal(TypeSolver *s, TypeTermId id, Type nominal);
TypeTermId type_function_application(TypeSolver *s, const TypeTermId *args, const TypeCallArgument *metadata,
                                     unsigned count, TypeTermId result, EffectRowId effects, Token *site);
TypeTermId type_keyword_field(TypeSolver *s, Token *name, TypeTermId result, EffectRowId effects);
TypeTermId type_field(TypeSolver *s, Token *name, Module *scope, TypeTermId result, bool write);
TypeTermId type_member_read(TypeSolver *s, Token *name, Module *scope, TypeTermId result, EffectRowId effects);
TypeTermId type_member_write(TypeSolver *s, Token *name, Module *scope, TypeTermId value, EffectRowId effects);
TypeTermId type_pointer_pattern(TypeSolver *s, Type pattern, TypeTermId pointee, Token *site);
TypeTermId type_deref_shape(TypeSolver *s, TypeTermId result, bool write, Token *site);
TypeTermId type_pointer_field(TypeSolver *s, Token *name, Module *scope, TypeTermId result, bool write);
void type_require_link_pointer(TypeSolver *s, TypeTermId pointer, bool write, Token *site);
void type_require_pool_anchor(TypeSolver *s, TypeTermId owner, Type node, Token *field, bool indirect, Module *scope, Token *site);
TypeTermId type_database_operation(TypeSolver *s, TypeTermId receiver, TypeTermId result, Token *site);
TypeTermId type_database_memory(TypeSolver *s, Token *site);
void type_require_database_row(TypeSolver *s, TypeTermId row, Token *site);
TypeTermId type_index_shape_many(TypeSolver *s, const TypeTermId *indices, unsigned count,
                                 TypeTermId result, bool write, bool membership, EffectRowId effects,
                                 Module *module, Token *site);
TypeTermId type_index_write_shape(TypeSolver *s, const TypeTermId *indices, unsigned count,
                                  TypeTermId value, TypeTermId result, EffectRowId effects,
                                  Module *module, Token *site);
TypeTermId type_index_shape(TypeSolver *s, TypeTermId index, TypeTermId result, bool write, bool membership,
                            EffectRowId effects, Token *site);
TypeTermId type_table_items(TypeSolver *s, TypeTermId result, Token *site);
TypeTermId type_slice_shape(TypeSolver *s, Node *slice, const TypeTermId *bounds, TypeTermId result);
TypeTermId type_table_shape(TypeSolver *s, TypeTermId key, TypeTermId item, bool dictionary, bool flat, Token *site);
void type_check_indexes(TypeSolver *s, bool concrete, bool latent, EffectRowId row);
void type_require_layout(TypeSolver *s, TypeTermId operand, Token *site);
void type_require_copy(TypeSolver *s, TypeTermId operand, EffectRowId effects, Token *site);
TypeTermId type_copy_result(TypeSolver *s, TypeTermId operand, EffectRowId effects, Token *site);
void type_require_printable(TypeSolver *s, TypeTermId operand, Module *scope, Token *site);
void type_require_capture_write(TypeSolver *s, TypeTermId operand, Token *site);
bool type_plain_list(Type type);
TypeTermId type_list_shape(TypeSolver *s, TypeTermId element, Token *site);
TypeTermId type_size(TypeSolver *s, uint32_t length, Token *site);
TypeTermId type_computed_size(TypeSolver *s, const DimensionExpression *expression, Token *site);
const ComputedSize *type_computed_sizes(const TypeSolver *s);
TypeTermId type_fixed_list(TypeSolver *s, TypeTermId list, TypeTermId dimension, Token *site);
TypeTermId type_fixed_record_list(TypeSolver *s, TypeTermId list, TypeTermId dimension, Token *site);
TypeTermId type_fixed_guard(TypeSolver *s, TypeTermId formal, EffectRowId effects, Token *site);
TypeTermId type_refinement_guard(TypeSolver *s, TypeTermId formal, EffectRowId effects, Token *site);
TypeTermId type_fixed_initializer(TypeSolver *s, TypeTermId formal, EffectRowId effects, Token *site);
TypeTermId type_fixed_text(TypeSolver *s, Type type, TypeTermId capacity, Token *site);
TypeTermId type_iterable_shape(TypeSolver *s, TypeTermId element, EffectRowId effects, bool generator, Token *site);
TypeTermId type_task_shape(TypeSolver *s, TypeTermId result, EffectRowId effects, Token *site);
TypeTermId type_thread_shape(TypeSolver *s, TypeTermId result, EffectRowId effects, Token *site);
void type_task_bind_worker(TypeSolver *s, TypeTermId task, Function *worker, TypeTermId callable,
                           Context *context, bool context_known);
TypeTermId type_thread_from_task(TypeSolver *s, TypeTermId task, Token *site, bool global_atomics);
TypeTermId type_thread_nominal(TypeSolver *s, Type nominal, Function *worker, TypeTermId result,
                               const TypeTermId *args, unsigned count, Context *context, EffectRowId effects, Token *site);
struct PrincipalThreadSeed;
bool type_thread_result_seed(TypeSolver *s, TypeTermId result, Token *site, struct PrincipalThreadSeed *seed);
TypeTermId type_contextual_join(TypeSolver *s, TypeTermId left, TypeTermId right, Module *module, Token *site);
TypeTermId type_conditional_join(TypeSolver *s, TypeTermId predicate, TypeTermId left,
                                TypeTermId right, Module *module, Token *site);
TypeTermId type_nullable_choice(TypeSolver *s, TypeTermId success, TypeTermId expected, EffectRowId effects, Module *module, Token *site);
TypeTermId type_link_presence(TypeSolver *s, TypeTermId pointer, TypeTermId expected, Module *module, Token *site);
TypeTermId type_match_join(TypeSolver *s, const TypeTermId *arms, unsigned count, Module *module, Token *site);
void type_expect_join(TypeSolver *s, TypeTermId result, TypeTermId expected);
TypeTermId type_predicate_join(TypeSolver *s, TypeTermId left, TypeTermId right, Module *module, Token *site);
TypeTermId type_generator_sum(TypeSolver *s, TypeTermId item, EffectRowId effects, Module *module, Token *site);
TypeTermId type_list_sum_operation(TypeSolver *s, TypeTermId list, TypeTermId split, bool has_split, bool reassociate, EffectRowId effects, Module *module, Token *site);
TypeTermId type_prefetch_operation(TypeSolver *s, TypeTermId base, TypeTermId index, bool indexed, TypeTermId locality, bool has_locality, EffectRowId effects, Module *module, Token *site);
TypeTermId type_stream_operation(TypeSolver *s, TypeTermId base, Module *module, Token *site);
TypeTermId type_iteration_write_operation(TypeSolver *s, TypeTermId base, EffectRowId effects, Module *module, Token *site);
TypeTermId type_disjoint_operation(TypeSolver *s, TypeTermId first, TypeTermId second, Module *module, Token *site);
TypeTermId type_range_operation(TypeSolver *s, TypeTermId left, TypeTermId right, Module *module, Token *site);
bool type_tuple_lower(TypeSolver *s, TypeTermId id, TypeTermId *tuple);
TypeTermId type_rest_tuple(TypeSolver *s, bool keywords, Token *site);
TypeTermId type_tuple_shape(TypeSolver *s, const TypeTermId *fields, unsigned count, Token *site);
TypeTermId type_output_tuple_shape(TypeSolver *s, const TypeTermId *fields, Token *const *names, unsigned count, Token *site);
TypeTermId type_positional_spread_shape(TypeSolver *s, const TypeTermId *fields, unsigned count, Token *site);
TypeTermId type_named_tuple_shape(TypeSolver *s, const TypeTermId *fields, Token *const *names, unsigned count, Token *site);
TypeTermId type_rest_spread(TypeSolver *s, TypeTermId list, TypeTermId item, bool exact, Token *site);
TypeTermId type_variant_shape(TypeSolver *s, Token *variant, Module *scope, const TypeTermId *fields, unsigned count);
TypeTermId type_pattern_binding(TypeSolver *s, Token *name, TypeTermId result);
TypeTermId type_freeze_shape(TypeSolver *s, TypeTermId id, Token *site);
TypeTermId type_application(TypeSolver *s, Type model, const TypeTermId *args, unsigned count,
                            TypeTermId fields, Token *site);
TypeTermId type_record(TypeSolver *s, const TypeTermId *fields, unsigned count, Type nominal, Token *site);
void type_require_subtype(TypeSolver *s, TypeTermId lower, TypeTermId upper, Token *site);
void type_require_same(TypeSolver *s, TypeTermId left, TypeTermId right, Token *site);
void type_default_atom(TypeSolver *s, TypeTermId term, Type atom);
void type_check_same(TypeSolver *s, bool concrete);
const TypeEquality *type_equalities(const TypeSolver *s);
EffectRowId type_effect_row(TypeSolver *s, Token *site);
enum {
    TYPED_FAILURES = 1u << R_OK,
    TEXT_FAILURES = PANIC_MASK | (1u << E_MEMORY) | (1u << E_ENCODING),
    TABLE_FAILURES = TEXT_FAILURES | (1u << E_RANDOM)
};
void type_effect_add(TypeSolver *s, EffectRowId row, unsigned mask, bool open);
PrincipalReasons type_effect_arrivals(const TypeSolver *s, EffectRowId row, bool *open);
void type_effect_restore(TypeSolver *s, EffectRowId row, unsigned mask, bool open, PrincipalReasons arrivals);
void type_effect_open(TypeSolver *s, EffectRowId row, unsigned hidden);
unsigned type_hidden_reasons(const TypeSolver *s, EffectRowId row);
unsigned type_left_reasons(const TypeSolver *s, EffectRowId row);
void type_operator_lowered(TypeSolver *s, EffectRowId row);
void type_close_payload_bindings(const TypeSolver *s, TypeTermId result);
void type_defer_callable_effect(TypeSolver *s, TypeTermId callee, EffectRowId row);
void type_effect_include(TypeSolver *s, EffectRowId from, EffectRowId into, Token *site);
void type_handle_reasons(TypeSolver *s, EffectRowId from, EffectRowId into, unsigned handled, Token *site);
void type_replace_reasons(TypeSolver *s, EffectRowId from, EffectRowId into,
                          unsigned replaced, unsigned replacement, Token *site);
void type_route_reasons(TypeSolver *s, EffectRowId from, EffectRowId into, unsigned handled,
                        PrincipalRoute route, Token *site);
void type_reason_add(TypeSolver *s, EffectRowId row, unsigned reasons);
void type_reason_leave(TypeSolver *s, EffectRowId row, unsigned reasons);
void type_tasks_open(TypeSolver *s, EffectRowId row);
void type_payload_add(TypeSolver *s, EffectRowId row, unsigned family, TypeTermId payload, Token *site);
void type_payload_limit(TypeSolver *s, EffectRowId row, OutcomeRow allowed);
void type_payload_patterns(TypeSolver *s, EffectRowId row, OutcomeRow caught);
TypeTermId type_payload_binding(TypeSolver *s, EffectRowId row, unsigned family, unsigned named, OutcomeRow patterns, Token *site);
void type_handle_payloads(TypeSolver *s, EffectRowId from, EffectRowId into, unsigned handled,
                          OutcomeRow payloads, Token *site);
const TypeOutcomeTerm *type_payloads(const TypeSolver *s, EffectRowId row);
unsigned type_payload_families(const TypeSolver *s, EffectRowId row);

void type_reason_limit(TypeSolver *s, EffectRowId row, unsigned allowed, Token *site);
void type_signature_outcomes(TypeSolver *s, EffectRowId row, unsigned allowed, OutcomeRow payloads, Token *site);
unsigned type_reasons(const TypeSolver *s, EffectRowId row);
void type_reason_defer(TypeSolver *s, EffectRowId row, unsigned reasons);
unsigned type_deferred_reasons(const TypeSolver *s, EffectRowId row);
void type_effect_limit(TypeSolver *s, EffectRowId row, unsigned allowed, Token *site);
unsigned type_effects(const TypeSolver *s, EffectRowId row, bool *open);
void type_solve(TypeSolver *s);
void type_require_store(TypeSolver *s, TypeTermId value, TypeTermId storage, Token *site);
void type_require_storage(TypeSolver *s, TypeTermId value, TypeTermId storage, Token *site, TypeStoreKind kind);
void type_require_type_list(TypeSolver *s, TypeTermId value, const struct TypeRule *rule, Token *site);
void type_require_nominal_interface(TypeSolver *s, TypeTermId value, const struct TypeRule *rule, Token *site);
void type_check_rules(TypeSolver *s, bool concrete);
void type_check_stores(TypeSolver *s, bool concrete, bool latent, EffectRowId row);
void type_check_literals(TypeSolver *s, bool concrete);
void type_require_value(TypeSolver *s, TypeTermId value, TypeValueRequirementKind kind, Token *site);
void type_check_value_requirements(TypeSolver *s);
TypeTermId type_operator(TypeSolver *s, Operator op, TypeTermId left, TypeTermId right, bool binary, Module *module, Token *site);
void type_goto_selector(TypeSolver *s, TypeTermId selector, unsigned labels, EffectRowId effects, Module *module, Token *site);
TypeTermId type_method_requirement(TypeSolver *s, TypeTermId receiver, const TypeTermId *args,
                                   unsigned count, Module *module, const Function *signature, Token *site);
TypeTermId type_method_operation(TypeSolver *s, TypeTermId receiver, const TypeTermId *args,
                                 unsigned count, Module *module, Token *method, Token *site);
TypeTermId type_cast_operation(TypeSolver *s, TypeTermId value, Type target, Module *module, Token *site);
TypeTermId type_dependent_cast_operation(TypeSolver *s, TypeTermId value, TypeTermId target, Module *module, Token *site);
TypeTermId type_intrinsic_operation(TypeSolver *s, unsigned kind, const TypeTermId *args, unsigned count,
                                    Module *module, Token *site);
TypeTermId type_vector_operation(TypeSolver *s, Type vector, const TypeTermId *args, unsigned count,
                                 Module *module, Token *site);
TypeTermId type_format_operation(TypeSolver *s, TypeTermId value, Type target, Module *module, Token *site);
TypeTermId type_text_conversion(TypeSolver *s, TypeTermId value, Type target, Module *module, Token *site);
TypeTermId type_address_operation(TypeSolver *s, TypeTermId value, bool read_only, Module *module, Token *site);
TypeTermId type_project_address(TypeSolver *s, TypeTermId value, TypeTermId pointer, bool indexed,
                                bool read_only, Module *module, Token *site);
TypeTermId type_borrow_index(TypeSolver *s, TypeTermId index, TypeTermId result,
                            EffectRowId effects, Token *site);
const TypeOperation *type_operations(const TypeSolver *s);
TypeTermId type_quantity_to(TypeSolver *s, TypeTermId receiver, struct Unit *unit, unsigned mode, Module *module, Token *site);
void type_operator_effect_row(TypeSolver *s, EffectRowId row);
void type_method_read_only(TypeSolver *s, bool read_only);
void type_method_reverse_option(TypeSolver *s);
void type_method_key_option(TypeSolver *s);
void type_infer_overloads(TypeSolver *s, TypeOverloadInference inference, void *context);
void type_infer_callables(TypeSolver *s, TypeCallableInference inference, void *context);
void type_infer_projections(TypeSolver *s, TypeProjectionInference inference, void *context);
void type_infer_keyword_fallbacks(TypeSolver *s, TypeKeywordFallbackInference inference, void *context);
void type_infer_database(TypeSolver *s, TypeDatabaseInference inference, void *context);
void type_check_operators(TypeSolver *s, bool latent, EffectRowId row);
bool type_unique_function_lower(const TypeSolver *s, TypeTermId id, TypeTermId *arrow);
const TypeStore *type_stores(const TypeSolver *s);
const TypeValueRequirement *type_value_requirements(const TypeSolver *s);
bool type_result_seeded(const TypeSolver *s, TypeTermId result, const TypeTermId *inputs, unsigned count);
Type type_result_representation(const TypeSolver *s, TypeTermId id, Token *site);
Type type_single_atom(const TypeSolver *s, TypeTermId id);
TypeAtomSet type_atom_set(Type atom);
const TypeTerm *type_term(const TypeSolver *s, TypeTermId id);
unsigned type_edge_count(const TypeSolver *s);
TypeEdge type_edge(const TypeSolver *s, unsigned index);

#endif
