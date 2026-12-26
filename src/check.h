#ifndef QS_CHECK_H
#define QS_CHECK_H

#include "compiler.h"
#include "generic.h"
#include "members.h"
#include "rows.h"
#include "numeric.h"
#include "type_solver.h"

typedef struct TextViewOrigin {
    struct TextViewOrigin *next;
    uint16_t owner;
    unsigned epoch;
} TextViewOrigin;

typedef struct {
    int slot;
    Type type;
    bool known, stack_atomic;
    union {
        uint8_t access;
        uint8_t merged;
    };
    bool zero_literal : 1, unit_literal : 1, text_view : 1, contains_views : 1,
         text_persistent : 1, text_local_borrow : 1;
    uint16_t text_owner;
    unsigned text_epoch;
    uint32_t shape;
    TextViewOrigin *text_origins;
    union {
        uint64_t bits;
        Instruction *text;
        struct Pointer *pointer;
    };
} Ref;

typedef struct {
    Type type;
    uint64_t bits;
} Literal;

typedef struct {
    Type type, expected;
    int condition;
    struct JoinArm *first, *last, *selected;
} Join;

typedef struct Variable {
    Token *name;
    Ref ref, entry;
    bool immutable, used, borrowed, parameter, fuel, explicit_mut, changed, output;
    uint8_t collection_access, pin, row_layout;
    bool released : 1, keywords : 1, expired : 1, pattern_copy : 1, captured : 1, capture : 1, reference : 1,
         generator_capture : 1, paused_copy : 1;
    unsigned written_at;
    uint8_t atomic;
    uint16_t collection, index, column, payload;
    Type collection_type;
    struct Variable *next, *owner;
    struct ListPlace *path;
    Function *bound;
    struct StoredGenerator *generator;
    Function *stepper;
} Variable;

typedef enum { LIST_ITERATE, LIST_ASSIGN, LIST_RESIZE } ListUse;

typedef struct {
    Ref table, key, original;
    int cursor;
} TableEntry;

typedef struct ListPlace {
    Variable *root, *object;
    Node *receiver;
    Ref target;
    TableEntry *entry;
    struct RowPath *row;
    int base, indices;
    unsigned count, relative;
    bool borrowed;
} ListPlace;

typedef struct {
    int count;
    Ref items[];
} Receivers;

typedef struct Loan {
    Variable *view;
    Receivers *owners;
    struct Loan *next;
} Loan;

typedef struct TextViewRead {
    struct TextViewRead *next;
    Token *site;
    Variable *owner;
    unsigned epoch;
} TextViewRead;

typedef struct Loop {
    Label *step, *end;
    int carried[2], source, remaining;
    Node *node;
    Variable *scope, *key, *object;
    Node *field;
    int table, cursor;
    struct Loop *outer;
    Instruction *header, *prologue;
    struct Motion *motion;
    ListPlace *path;
    bool breaks, clause, driven;
    unsigned entry_clock;
    TextViewRead *text_reads;
} Loop;

typedef struct YieldLoop {
    struct Check *caller;
    Node *loop;
    Function *function;
    Label *end, *exit;
    struct Guard *guards;
    Type item;
    bool typed;
    struct YieldLoop *outer;
    void (*each)(struct Check *s, struct YieldLoop *y, Ref item);
    void *data;
    struct Check *generator;
    struct YieldLoop *driven_outer;
} YieldLoop;

typedef struct RowEdit RowEdit;

typedef struct ReceiverWrite {
    struct ReceiverWrite *next;
    int slot;
} ReceiverWrite;

typedef struct {
    Node *expression;
    int first, past;
} ReceiverRange;

typedef struct {
    int first, past;
} TupleRange;

typedef struct ListTemporary {
    struct ListTemporary *next;
    int slot;
} ListTemporary;

typedef struct {
    Node *node;
    Type type;
    uint32_t shape;
    uint8_t policy;
    bool handled;
} FixedSliceRequest;

/* A direct interpolation operand may have an upper bound even when its
 * type is an ordinary (not fixed-size) list. Do not turn it into shape. */
typedef struct {
    Node *node;
    uint32_t upper_plus_one;
} FormatSliceRequest;

struct Check {
    Program *program;
    Module *module;
    Instance *instance, *usage;
    Context *context;
    Record *callee_value;
    Function *callee_bound;
    Ref callee_ref;
    unsigned write_clock;
    struct ContextPath *path;
    struct Guard *guards;
    Variable *vars, *parameters, *receiver;
    TextViewOrigin *expired_text_owners;
    ListTemporary *list_temporaries;
    struct Exclusive *exclusive;
    struct IndexUse *indices;
    struct Separation *separate;
    struct LinkGuard *link_guards;
    Loan *loans;
    Receivers *capture_owners;
    Ref *clause_result;
    Instruction *clause_make;
    Ref *clause_remaining;
    bool clause_loop;
    Node *sort_key;
    bool sort_reverse;
    int capture_slot;
    ReceiverWrite *writes;
    ReceiverRange receivers;
    struct TextChain *chain;
    struct TuplePlan *tuple_targets;
    Instruction *tuple_call;
    uint16_t *tuple_inputs;
    Node *growing, *temporary, *row_source, *variant_source;
    FixedSliceRequest *fixed_slice;
    FormatSliceRequest *format_slice;
    struct CoverageMember *coverage_member;
    TypeBindings bindings;
    Label *handler;
    Loop *loop;
    struct JumpScope *jumps;
    Node *jump_region, *becoming;
    Node *switching;
    bool lifting;
    unsigned jump_steps;
    unsigned handled;
    YieldLoop *yielding, *driving;
    struct Resumable *resumable;
    struct Check *paused_caller;
    Function *paused_function;
    uint8_t paused_region;
    Label *paused_end, *inline_end;
    Ref *paused_result;
    struct InlinedCall *inlined;
    OutcomeRow typed_handled;
    int depth, call_depth;
    unsigned statement_depth;
    bool rebind_borrows;
    int virtual_self;
    bool returned, bare_return, mutable_records;
    Reason contract;
    Ref result;
    bool proving, unevaluated;
    unsigned proof_remaining;
    unsigned *comptime_budget;
    unsigned rules;
    uint8_t profile, ceiling, row_layout, encoding;
    TypeBounds return_bounds;
};

static inline bool pure_clause(Check *s) {
    return s->contract && (s->contract != P_ASSERT || s->proving);
}

static inline Ref reference(int slot, Type type) {
    return (Ref){.slot = slot, .type = type, .text_view = text_view_type(type),
                 .contains_views = (type & LIST) && text_view_type(list_leaf(type))};
}

static inline Record *borrowed_record(Type type) {
    Record *r = type >= 256 ? record(type) : NULL;
    return r && r->borrows ? r : NULL;
}

static inline Record *linked_pointer(Type type) {
    if (!pointer_type(type)) return NULL;
    Record *r = record(pointee(type));
    return r && r->links ? r : NULL;
}

static inline Type declared_result(Instance *i) {
    if (i->mock_contract) return i->mock_contract->result;
    Function *f = i->function;
    if (is_constructor(f)) return generic_record(f->receiver) ? i->result : f->receiver->type;
    if (updates_receiver(f)) return i->args[0];
    if (f->scheme && f->scheme->result) return i->result ? i->result : generic_result(i);
    return f->result;
}

bool literal(Node *n);
bool constant_name(Token *name);
Ref constant(Check *s, Token *t, Type type, uint64_t value);
_Noreturn void constant_failure(Check *s, Token *t, Reason reason);
Ref constant_absent(Check *s, Token *t, Type type);
void constant_work(Check *s, Token *t, size_t bytes);
Ref constant_search(Check *s, Token *t, Ref haystack, Ref needle, Opcode op);
Ref text_product(Check *s, Token *t, Ref a, Ref b, bool grow);
Ref text_sum(Check *s, Token *t, Ref a, Ref b, Type type);
Ref text_addition(Check *s, Node *n, Type expected);
Ref materialize_text(Check *s, Token *t, Ref a);
Ref text_operand(Check *s, Node *n, Type expected);
Ref interpolate(Check *s, Node *n);
Ref format_value(Check *s, Token *t, Ref v);
Ref temporary_value(Check *s, Node *n, Type expected);
bool text_update(Check *s, Node *n, Variable *var);
void observe_text_view(Check *, Variable *, Token *);
void finish_text_view_loop(Loop *loop);
void inherit_text_view_origins(Ref *result, Ref source);
bool type_contains_text_views(Type type);
Ref immutable_text_view(Check *s, Ref result, Ref source);
void require_text_access(Check *s, Token *at, Ref text, unsigned access);
Ref transcode(Check *s, Token *t, Ref v, Type type);
char *encoded_literal(Check *s, Token *t, Type type, uint64_t *length);
Ref text_value(Check *s, Token *t, Type type, char *data, size_t size);
Literal parse_literal(Node *n, Type expected, Type adjacent);
Literal parse_literal_seed(Node *n);
Ref convert(Check *s, Token *t, Ref value, Type target, bool cast);
Ref arithmetic(Check *s, Token *t, Operator op, Node *left, Node *right, Type expected);
Ref arithmetic_operand(Check *s, Operator op, Node *n, Type peer, bool left, Type context);
void select_math(Check *s, Instruction *op, Ref a, Ref b);
bool selection_block(Check *s, Node *n);
bool encoding_block(Check *s, Node *n);
void check_encoding(Check *s, Instruction *op);
Ref math_op(Check *s, Token *t, Operator op, Ref a, Ref b);
Ref compare(Check *s, Token *t, Operator op, Ref a, Ref b);
void bind_fields(Check *s, Function *f);
void bind_receiver_fields(Check *s, Record *r, Variable *self, const Ref *values);
void finish_receiver(Check *s, Token *t);
void capture_receiver(Check *s, Variable *root);
void layout_borrows(Record *r);
struct Pointer *pointer_fact(Check *s, int slot);
bool plain_target(Type type);
unsigned pointer_target_bytes(Type type);
Ref pointer_value(Check *s, Ref value);
void remember_pointer(Check *s, Token *site, int slot, struct Pointer *pointer);
void copy_pointers(Check *s, Token *site, int dst, int src, Type type);
void join_borrowed(Check *s, Token *site, Ref result, Ref arm);
void check_borrowed(Check *s, Token *site, Ref value);
void returned_fields(Check *s, Token *site, Ref result, struct Pointer *sources);
const BorrowLayout *borrow_layout(Check *s, Function *f, Ref *args, unsigned total);
void pointer_parameter(Check *s, Variable *var, unsigned index);
void pointer_return(Check *s, Token *site, Ref result);
void join_pointer(Token *site, Ref *target, Ref source);
void check_pointer(Check *s, Token *site, Ref value);
bool payload_target(Type type);
int open_payload(Check *s, Node *subject, Ref source, Variable **owner);
void pointer_binding(Check *s, Token *site, Variable *var, Ref source);
void observe_access(Check *s, Instruction *op);
void observe_index(Check *s, Node *n, Ref index, bool relative);
bool checked_branch(Check *s, Node *condition, Node *body, bool yes);
Ref disjoint_pointers(Check *s, Node *call);
void checked_separation(Check *s, Node *test);
struct Pointer *pointer_call(Check *s, Node *call, Instance *target, Ref *arguments,
                             const uint16_t *origins, bool indirect);
Ref take_address(Check *s, Node *n);
bool owned_state(Record *r, int j);
Type capture_argument_type(Record *r, int j);
Ref dereference(Check *s, Node *n);
bool indirect_field(Node *n);
void pointer_assign(Check *s, Node *n);
void keep_pointer(Check *s, Token *site, Ref address);
void transfer_receiver(Check *s);
void commit_receiver(Check *s, Token *site, Variable *root, Ref target, Ref result);
void update_receiver(Check *s, Node *n, Ref actual, Instruction *address, Instruction *call,
                     uint16_t *origins);
Ref preserve_operand(Check *s, Token *site, Ref value, Node *next);
void bind_results(Check *s, Record *r);
void finish_results(Check *s, Token *site, Ref result);
ResultUse *protect_results(Check *s, Instruction *before, Ref value, Ref target);
void protect_field(ResultUse *use, int field, Ref target);
bool unnamed_tuple_target(Record *from, Record *to);
Ref construct(Check *s, Node *n, Record *r);
Record *base_constructor(Record *r, Token *site);
Ref initialize_base(Check *s, Token *site, Record *base);
void begin_constructor(Check *s, Function *f);
void observe_receiver(Check *s, Token *site);
void read_field(Check *s, Token *site, Ref field);
void store_field(Check *s, Token *site, Variable *root, Ref base, Ref dest, Ref input);
void check_object(Check *s, Token *site, Ref object, const Ref *values);
void validate_invariants(Program *program);
void check_mutation(Check *s, Token *site, Variable *root, Node *target);
void check_tuple_mutation(Check *s, Node *pattern, Variable **roots);
void check_invariant(Check *s, Node *clause, Token *site, bool constant);
void check_refinement(Check *s, Node *clause, Token *site, bool constant, const char *violation);
Ref refined_value(Ref v);
Ref refine_value(Check *s, Token *site, Ref v, Type target, bool cast);
Ref invoke_values(Check *s, Node *n, Function *f, Ref receiver, const Ref *values);
Function *typed_operator_candidate(Module *module, Token *site, Operator op, Type left, Type right,
                                   Type *arguments);
Function *typed_index_candidate(Module *module, Token *site, Type receiver, const Type *indices,
                                Node *const *literals, unsigned count, bool write, Type *arguments);
Type declared_operator_result(Module *module, Token *site, Operator op, Type left, Type right);
Ref user_operation(Check *s, Token *t, unsigned code, Ref a, Ref b);
Type operation_hint(Check *s, unsigned code, Type peer, bool left);
Ref named_operation(Check *s, Node *n, Ref receiver, Function *f);
Ref read_member(Check *s, Node *n);
Ref read_indices(Check *s, Node *n, Ref receiver);
bool write_member(Check *s, Node *n, Variable *root, Ref target);
void write_indices(Check *s, Node *n, Variable *root, Ref base);
Ref assign_operand(Check *s, Node *n, Ref old);
int slots(Check *s, Token *t, int count);
Instruction *emit(Check *s, Token *t, Opcode op, int dst, int a, int b, uint64_t imm);
void fallible(Check *s, Instruction *i, unsigned outcomes);
Label *label(void);
void bind_label(Check *s, Label *label);
bool labelled_block(Check *s, Node *block);
void checked_goto(Check *s, Node *n);
void tail_position(Check *s, Node *n);
void tail_transfer(Check *s, Node *n, Ref result);
void scalar_binding(Check *s, Variable *v);
void check_scalar_argument(Check *s, Token *site, Ref arg, bool receiver);
void jump(Check *s, Token *t, Opcode op, int value, Label *target);
Variable *lookup(Check *s, Token *name, bool required);
Variable *declare(Check *s, Token *name, Ref value, bool immutable);
Variable *declare_local(Check *s, Token *name, Ref value, bool immutable, Token *pin);
Variable *declare_argument(Check *s, Token *name, Ref value);
void writable(Check *s, Variable *v, Token *t, bool resize);
void store_value(Check *s, Variable *var, Token *name, Node *source, Ref v);
void leave(Check *s, Variable *outer);
void bind_pin(Check *s, Variable *v, Token *pin);
void release_pin(Check *s, Variable *v, Token *site, bool explicit);
Ref expression(Check *s, Node *n, Type expected);
Ref value(Check *s, Node *n, Type expected);
Ref predicate(Check *s, Node *n);
void jump_predicate(Check *s, Token *t, Opcode op, Node *n, Ref cond, Label *target, int preference);
Ref branch_condition(Check *s, Token *site, Opcode op, Node *n, Label *target, int preference);
bool compound_condition(Node *n);
Ref aggregate(Check *s, Node *n, Record *r);
Ref variant_value(Check *s, Node *n, Record *r, int index, Type expected);
Ref variant_source(Check *s, Node *n, Type expected);
Ref variant_key(Check *s, Token *t, Ref v);
Ref variant_test(Check *s, Token *t, Ref v, int index);
Ref variant_payload(Check *s, Token *t, Ref v, int index);
Ref field_ref(Ref v, Field field);
Ref field_value(Check *s, Ref base, Token *name);
Type stored_type(Check *s, Node *n);
Ref measure_value(Check *s, Node *n);
Ref machine_field(Check *s, Node *n);
Type machine_field_type(Node *n);
bool target_numeric_field(Program *p, unsigned profile, Node *n, uint64_t *result);
Ref system_comparison(Check *s, Node *n);
void comptime_step(Check *s, Node *n);
Ref comptime_value(Check *s, Node *n, Type expected);
Ref hoist_expression(Check *s, Node *n, Type expected);
void loop_header(Check *s, Loop *loop, Label *start);
void check_motion(Check *s, Loop *loop);
bool switched_condition(Check *s, Node *n, Ref *test);
bool movable(Instruction *op);
Ref cpu_region(Check *s, Node *n, Type expected, bool *complete);
Instance *cpu_callee(Check *s, Function *f, Type *types, Dispatch **table, const Type *bindings,
                     const BorrowLayout *layout);
Instance *cpu_entry(Program *p, Function *f, Type *types, bool external);
Instance *specialize_profile(Program *p, Function *f, Type *args, int depth, Context *context, unsigned profile);
Instance *specialize_sizes(Program *p, Function *f, Type *args, int depth, Context *context,
                           unsigned profile, const Type *bindings);
Instance *specialize_layout(Program *p, Function *f, Type *args, int depth, Context *context,
                            unsigned profile, const Type *bindings, const BorrowLayout *layout);
Ref snapshot(Check *s, Token *name, Ref input, bool clone);
void unpack(Check *s, Node *pattern, Ref input, int mode);
void assign_tuple(Check *s, Node *n);
void tuple_addresses(Check *s, Node *call, Variable *vars, Module *module, TypeBindings bindings);
Ref assignment_base(Check *s, Node *n, Variable **root);
Ref call(Check *s, Node *n, Type expected);
typedef bool (*LambdaCaptureVisible)(void *context, Token *name);
int lambda_capture_names(Function *f, LambdaCaptureVisible visible, void *context, Token **names);
bool lambda_capture_written(Function *f, Token *name, bool fields);
Ref function_value(Check *s, Token *site, Function *f);
Record *closure_record_layout(Function *f, Context *context, const Param *params, const Type *types, int count);
Function *named_function(Check *s, Token *name);
bool captured_name(Check *s, Token *name);
bool captures_block_context(Check *s, Type type);
Ref invoke_bound(Check *s, Node *n, Function *f, Ref receiver, const Ref *first, Node *thread);
void resolve_tasks(Program *program);
void connect_tasks(Program *program);
void propagate_native_outcomes(Program *program, const unsigned *cleanup_reasons);
AtomicCell *global_atomic(Module *module, Token *name);
void declare_atomic(Check *s, Node *n);
Ref atomic_argument(Check *s, Node *arg, Type type);
AtomicAction atomic_action(Token *name, Type type);
unsigned atomic_arity(AtomicAction action);
Type atomic_result(AtomicAction action, Type type);
bool atomic_can_overflow(AtomicAction action, Type type);
AtomicOrder atomic_order(Node *arg, AtomicAction action);
Ref atomic_method(Check *s, Node *n, Variable *v, AtomicCell *cell);
void store_handler_state(Check *s, Token *site, AtomicCell *cell, Ref value);
Ref task_expression(Check *s, Node *n);
Ref begin_task(Check *s, Token *site, Instance *worker, int args, Ref *values);
void defer_task(Check *s, Token *site, Ref handle);
void add_worker(ThreadGroup *group, Instance *worker);
Ref begin_thread(Check *s, Token *site, Instance *worker, int args, Node *options, Ref *values, struct StackUse *rest);
Ref thread_call(Check *s, Node *n, Token *site);
bool hold_thread(Check *s, Token *site, Ref handle);
Ref memory_database(Check *s, Node *n);
Ref database_method(Check *s, Node *n, Ref receiver);
Ref authority(Check *s, Node *expr);
Ref native_call(Check *s, Node *n, Type expected);
Ref prefetch(Check *s, Node *n);
Ref stream_store(Check *s, Node *n);
Ref vector_constructor(Check *s, Node *n, Type type);
Ref vector_binary(Check *s, Token *t, Operator kind, Ref a, Ref b);
Ref vector_method(Check *s, Node *n, Ref v);
Ref vector_intrinsic(Check *s, Token *name, Ref *args);
Type vector_operator_type(Token *site, Operator kind, Type type);
static inline bool view_list(Type type) {
    return list_depth(type) == 1 && type >= 256 && type < TYPE_VARIABLE && record(element(type))->view_of;
}

Ref view_argument(Check *s, Node *node, Type type, Receivers **keep);
Type callable_view_source(Check *s, Node *node);
bool rebind_view(Check *s, Node *n, Variable *v);
Ref append_view(Check *s, Node *n, Variable *v);
void set_view(Check *s, Node *n, Variable *v);
Ref owned_function_view(Check *s, Token *site, Ref v, Type type);
Ref dynamic_receiver(Check *s, Variable *v);
Receivers *view_owners(Check *s, Variable *v);
Receivers *merge_receivers(Check *s, Receivers **roots, int count);
Receivers *captured_views(Check *s, Node *source, Ref v);
Variable *named_view_list(Check *s, Node *node);
Ref read_view(Check *s, Node *node, Variable *list);
void track_view(Check *s, Variable *v, Receivers *owners);
bool bind_view(Check *s, Node *n, Type declared);
Dispatch *dispatch(Check *s, Function *method, Record *view, Type *types);
bool linear(Type type);
void resolve_destroyers(Program *program);
void link_cleanup(Program *program);
void acquire_resource(Check *s, Token *t, Ref v, bool parameter);
void move_resource(Check *s, Token *t, Ref v);
Ref destruct(Check *s, Node *n);
Ref collection(Check *s, Node *n, Type expected);
Ref literal_list(Check *s, Node *n, Type expected, uint32_t shape, uint8_t policy);
uint32_t fixed_length(Check *s, Node *bound);
size_t fixed_bytes(Type type, uint32_t shape, bool alignment);
Ref fixed_storage(Check *s, Token *site, Ref src, Type type, uint32_t shape, uint8_t policy, unsigned mode);
Ref fixed_value(Check *s, Node *n, Type type, uint32_t shape, uint8_t policy);
Ref fixed_copy(Check *s, Token *site, Ref source, uint32_t shape);
Ref parameter_value(Check *s, Node *n, Type expected, uint32_t shape);
void require_shape(Check *s, Token *site, Param param, Ref *value, Type *bindings);
Type collection_hint(Check *s, Node *assignment);
Ref table_literal(Check *s, Node *n, Type expected);
Ref table_method(Check *s, Node *n, Ref table);
Ref table_items(Check *s, Node *n, Ref source);
Ref table_lookup(Check *s, Token *site, Ref table, Ref key, unsigned mode);
Ref table_comparison(Check *s, Token *site, Operator op, Ref a, Ref b);
Ref table_column_list(Check *s, Token *site, Ref table, bool values);
Ref table_projection(Check *s, Token *site, Ref table, int cursor, bool value);
void set_table_entry(Check *s, Node *n, Variable *var, Ref table);
TableEntry *table_entry(Check *s, Token *t, Ref table, Node *index, int cursor);
void store_entry(Check *s, Token *t, TableEntry *entry);
int existing_entry(Check *s, Ref table, Node *key);
void set_table_value(Check *s, Token *site, Ref table, int cursor, Ref item);
void collect_table(Check *s, Node *n, Type expected, Ref *result);
Ref row_value(Check *s, Node *n, Type expected);
void exact_row(Token *site, Type type, Type source);
Ref row_get(Check *s, Token *site, Ref list, int index, unsigned flags, bool checked);
Instruction *row_update(Check *s, Token *site, Ref list, Opcode kind, int a, int b, unsigned flags);
Ref row_search(Check *s, Token *site, Ref list, Ref needle, Opcode op);
Ref row_equality(Check *s, Token *site, Ref left, Ref right, bool equal);
Ref sorted_copy(Check *s, Token *site, Ref list);
Ref list_extreme(Check *s, Token *site, Ref list, bool maximum, Node *key);
int lookup_field(Record *r, Token *name);
Ref read_row_member(Check *s, Node *n);
bool assign_row_member(Check *s, Node *n);
Ref edit_row(Check *s, Node *place, RowEdit **edits, Variable **root);
Ref edit_index(Check *s, Node *place, RowEdit **edits);
int row_origin(RowEdit *edits, int slot);
void commit_rows(Check *s, Token *site, RowEdit *edits, const TupleRange *targets, int count);
bool row_list_member(Check *s, Node *receiver);
void row_list_place(Check *s, Node *receiver, ListPlace *place, ListUse use);
void store_row_list(Check *s, Token *site, ListPlace *place);
void leave_row_list(ListPlace *place);
bool borrowed_row(ListPlace *path, int base, ListPlace *write);
Ref row_initializer(Check *s, Node *n, Type expected, uint8_t policy);
Ref layout_binding(Check *s, Token *site, Node *initializer, Ref source, uint8_t policy);
ListPlace list_place(Check *s, Node *receiver, ListUse use);
Ref iteration_item(Check *s, Token *t, Variable *v);
void mutate_list(Check *s, Token *t, ListPlace *place, Opcode kind, int a, int b, unsigned flags, unsigned outcomes);
Ref method(Check *s, Node *n, Type expected);
bool reverse_iterator_expression(Node *n);
void bind_reverse_iterator(Check *s, Node *assignment);
void bind_range_generator(Check *s, Node *assignment);
Ref next_range_generator(Check *s, Node *n, Variable *variable);
bool iterate_stored_generator(Check *s, Node *loop);
bool iterate_yielding_call(Check *s, Node *loop);
bool bind_paused_generator(Check *s, Node *assignment, Token *name);
bool iterate_paused_generator(Check *s, Node *loop);
Ref generator_value(Check *s, Node *call, Function *f);
void iterate_generator_value(Check *s, Node *n, Ref made);
Variable *paused_variable(Check *s, Node *n);
void drive_paused(Check *s, Variable *variable, YieldLoop *y);
Function *generator_of(Type type);
Type generator_type(Function *f);
void prepare_generator(Program *program, Function *f, int depth);
Ref next_paused_generator(Check *s, Node *n, Variable *variable);
bool operation_handled(Check *s, Token *operation);
void resumable_start(Check *s, Function *step);
void resumable_finish(Check *s, Function *step);
Ref resumable_yield(Check *s, Node *perform);
bool resumable_return(Check *s, Node *n);
Function *yielding_function(Check *s, Node *call);
bool pausable_call(Check *s, Node *call);
Ref pausing_value(Check *s, Node *call, Function *f);
Function *pausing_method(Check *s, Node *call);
bool inline_aborting_call(Check *s, Node *call);
Function *binding_function(Check *s);
bool inline_aborting_value(Check *s, Node *call, Function *f, Ref *result);
bool resumable_abort(Check *s, Token *site, struct Binding *b, Token *operation);
bool inline_return(Check *s, Node *n);
void propagate_yields(Program *program);
void prepare_continuations(Program *p);
void mark_performs(Program *p);
Function *named_task(Module *m, Node *target);
Instance *deferred_instance(Program *program, Function *f, const Type *args);
bool continuation_dispatch_call(Check *s, Node *n);
void refuse_unreached_starts(Program *p);
bool builtin_start(Module *m, Token *name);
bool continuation_type(Program *p, Type type);
int continuation_field(Check *s, Token *name);
Ref continuation_none(Check *s, Token *site);
Ref continuation_load(Check *s, Token *site, int field, bool take);
Ref continuation_take(Check *s, Token *site, struct Variable *v);
void continuation_reset(Check *s, Token *site, struct Record *r, int field);
void continuation_store(Check *s, Node *n, int field);
Ref continuation_start(Check *s, Node *n);
Ref continuation_empty(Check *s, Token *site, Ref c, bool empty);
Ref continuation_pause(Check *s, Node *n, Function *arm, Type expected);
Ref continuation_resume(Check *s, Node *n, Ref c, Type expected);
int continuation_queue_field(Check *s, Token *name);
Type continuation_list_item(Check *s, int field);
Ref handler_list_index(Check *s, Node *n, int field);
void handler_list_assign(Check *s, Node *n, int field);
Ref continuation_queue_method(Check *s, Node *n, int field);
void continuation_queue_reset(Check *s, Token *site, struct Record *r, int field);
void drive_generator(Check *s, Node *call, Function *f, YieldLoop *y);
Ref yield_to_loop(Check *s, Node *perform);
bool generator_return(Check *s, Node *n);
Ref perform_call(Check *s, Node *n, Type expected);
Ref hold_across_pause(Check *s, Node *n, Ref v);
Ref index_value(Check *s, Node *n, bool *relative);
Ref loop_limit(Check *s, Node *bound, bool *bounded);
void charge_iteration(Check *s, Node *bound, Ref remaining, bool count_work);
void check_clause(Check *s, Node *clause, Reason reason);
bool precheck(Check *s, Node *n);
void check_prechecks(Program *p, Instance *i);
void check_preconditions(Check *s, Function *f, Token *caller);
void check_postconditions(Check *s, Ref result);
void check_function_postconditions(Check *s, Function *f, Ref result);
void invariants(Check *s, Node *loop);
Ref old_value(Check *s, Node *n);
Ref each(Check *s, Node *n, Type expected);
Ref collect_generator(Check *s, Node *n, Type expected);
Ref match(Check *s, Node *n, Type expected, bool *exits);
void join_arm(Check *s, Join *join, Token *t, Node *n);
Ref join_result(Check *s, Join *join, Token *t, Type taint);
Ref match_value(Check *s, Node *n, Type expected, bool *exits);
void observe_success(Check *s, Node *n, Ref subject);

static inline bool instrument_match(const Check *s) {
    return s->program->coverage && !s->proving && !s->unevaluated && !s->comptime_budget;
}

bool statement(Check *s, Node *n);
Instance *specialize(Program *program, Function *f, Type *args, int depth);
Instance *specialize_context(Program *program, Function *f, Type *args, int depth, Context *context);

#endif
