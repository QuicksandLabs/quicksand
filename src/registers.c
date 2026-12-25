#include "native_snapshot_move.h"
#include "native_slice_inline.h"
#include "amd64.h"
#include "native_outcome.h"
#include "check.h"
#include "trial.h"
#include "text_repeat_layout.h"
#include "text_owner_transfer.h"
#include "text_ownership.h"
#include "incremental.h"
#include "native_machine.h"
#include "native_ops.h"
#include "native_pins.h"
#include "native_target.h"
#include "numeric.h"
#include "heap_layout.h"
#include "rows.h"
#include "instruction_slots.h"
#include "list_loan.h"
#include "unit.h"
#include "text_origin.h"
#include "text_loan.h"
#include "text_loan_flow.h"
#include "text_call_loan.h"
#include "snapshot_lifetime.h"
#include "snapshot_graph.h"
#include "static_loan_region.h"
#include "argument_layout.h"
#include "arguments.h"
#include "parallel_loop.h"
#include "product_packet.h"
#include "layout_components.h"
#include "text_result.h"
#include "direct_array_layout.h"
#include "rest_pack_layout.h"
#include "fixed_lifetime.h"
#include "fixed_span_inline.h"
#include "generic.h"
#include "context.h"
#include "task_layout.h"
#include "duty_layout.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    int first, last, block, writes;
    uint64_t weight;
    union { int affinity, span_target; };
    int origin;
    union { int available, text_group; };
    int group;
    uint8_t second, third, vector, list_width, text_width, native_words;
    bool pinned : 1, constant : 1, narrow : 1, scalar : 1, loaded : 1, shared : 1, text_use : 1, text_owned : 1, text_literal : 1, text_view : 1, text_slice : 1, compact_word : 1, list_create : 1, list_blocked : 1, slice_create : 1, length_mutated : 1, snapshot_length : 1, packet_home : 1, list_borrowed : 1, list_projection : 1, text_projection : 1, literal_span : 1, piece_span : 1;
} Range;

typedef struct {
    union {
        int depth_change;
        int first;
    };
    int last;
} LoopWindow;

typedef struct {
    int first, last, slot;
} Candidate;

static bool scalar(Type t) {
    return t == ATOMIC_REF || integer(t) || floating(t) || unqualified(t) == BOOL;
}

static bool direct(Instruction *i) {
    if (path_indices(i)) return false;
    if (vector_op(i)) return true;
    Type type = instruction_type(i->imm);
    unsigned op = (unsigned)(i->imm >> 8);
    switch (i->op) {
    case CONSTANT: case IF_FALSE: case IF_TRUE: case IF_COMPARE: case LENGTH: case PREFETCH: case CHECK_INDEX: return true;
    case ITER_BEGIN: case ITER_END: case ITER_LOAD: case ITER_NEXT: return true;
    case ATOMIC_ADDRESS: case ATOMIC_OP: case CPU_VALUE: return true;
    case POINTER_ADDRESS: case POINTER_OFFSET: case POINTER_LOAD: case POINTER_STORE: return true;
    case POINTER_VIEW: case POINTER_GET: case POINTER_SET: case POINTER_EQUAL: return i->native_cell;
    case NODE_LOAD: case NODE_STORE: case NODE_LINK: return true;
    case STACK_ARGS: return !i->contract && !(i->imm & PACK_OWNED) && !i->spreads && scalar(element(type));
    case ARRAY_STORAGE:
        return !i->contract && !(i->imm & (PACK_OWNED | PACK_LAZY)) && scalar(element(type)) &&
               (array_mode(i->imm) == ARRAY_ZERO || array_mode(i->imm) == ARRAY_VALUES);
    case INTRINSIC: return op != SOFTWARE_MULTIPLY_ADD;
    case COPY: return scalar(type) || pointer_type(i->imm);
    case FINISH: return i->split_result || scalar(type) || pointer_type(i->imm) || (i->a && plain_result(i->imm));
    case COMPARE: return scalar(type) && (op & 255) != CONTAINS;
    case MATH:
        if (unqualified(type) == BOOL) return op == NOT;
        if (floating(type)) return op <= DIV || op == NEG || op == POS;
        return integer(type);
    case CONVERT: return (integer(type) || floating(type)) && (integer(op) || floating(op));
    case PAR_STORE: return true;
    case SET: return !string(type) && scalar(element(type));
    case COUNT: return !i->b && byte_string(type);
    case GET: case APPEND: return scalar(element(type));
    case ROW_GET: case ROW_SET: return i->text && row_column(i) >= 0 && scalar(row_operand(i));
    default: return false;
    }
}

static bool abi_scalar(Type type) {
    return integer(type) || floating(type) || unqualified(type) == BOOL;
}

static bool native_pointer_word(Instance *i, Type type) {
    if (!i->native_cell_pointers || !pointer_type(type) || (type & OPTIONAL_POINTER)) return false;
    Record *r = record(pointee(type));
    if (r && (r->links || r->pool)) return false;
    return plain_target(pointee(type));
}

static bool typed_word_result(Instance *i, Type type) {
    return abi_scalar(type) || native_pointer_word(i, type);
}

static bool compact_arguments(Instance *i) {
    if (i->arguments > MAX_ARGS) return false;
    int slots = 0;
    for (int j = 0; j < i->function->count; ++j) {
        Type type = i->args[j];
        if (abi_scalar(type)) {
            ++slots;
            continue;
        }
        Record *r = record(type);
        if (!r || !plain_result(type) || r->has_subclass || r->bytes > 16) return false;
        slots += r->slots;
    }
    return slots == i->arguments;
}

static bool compact_result(Instance *i) {
    return (i->results == 1 && (i->result == VOID || i->result == NEVER || abi_scalar(i->result))) ||
           scalar_aggregate_result(i);
}

static bool compact_signature(Instance *i) {
    if (typed_outcome_body(i)) return false;
    Function *f = i->function;
    if (i->exported || i->external_variant || i->entry_dispatch || i->thread_entry || i->profile ||
        i->resources || i->pointers || i->recursive || i->tail_loop || i->tail_slots ||
        i->needs_cleanup || i->arrays || i->receiver_result || f->receiver || f->stack || f->heap || f->recursion ||
        f->inlining == INLINE_CALL || f->test || (scalar_memory_result(i) && uses_pin(i, PIN_RESULT)))
        return false;
    return compact_result(i) && compact_arguments(i);
}

static bool compact_body(Instance *i, bool before_flow) {
    if (typed_outcome_body(i)) return false;
    if (i->scalar_locals) return false;
    for (Instruction *op = i->first; op; op = op->next) {
        if (before_flow && op->op >= KEEP_ALIVE) continue;
        if (op->handled || (op->reasons && op->target) || op->resource || op->dispatch || op->profile ||
            op->pins || op->split_result || vector_op(op) || tag_arm(op)) return false;
        switch (op->op) {
        case LABEL: case JUMP: case IF_COMPARE: case IF_TRUE: case IF_FALSE: case CHECK_SCOPE:
            break;
        case INVOKE:
            if (op->tail || op->receiver || op->target || !op->callee) return false;
            break;
        case FAIL:
            if (op->a || !op->imm || op->imm >= R_COUNT || op->imm == P_CUSTOM || op->imm == E_CUSTOM)
                return false;
            break;
        case FINISH:
            if (op->a && (!direct(op) || (!abi_scalar(op->imm) && !scalar_aggregate_result(i)))) return false;
            break;
        case COPY:
            if (before_flow && op->a && plain_result(op->imm)) break;
            if (!direct(op)) return false;
            break;
        case CONSTANT: case MATH: case COMPARE: case CONVERT: case INTRINSIC:
            if (!direct(op)) return false;
            break;
        default: return false;
        }
    }
    return true;
}

void prepare_compact_body(Instance *i) {
    if (i->compact_raw_known) return;
    i->compact_raw_known = true;
    if (!compact_arguments(i) || !compact_result(i)) return;
    i->compact_raw_safe = compact_body(i, true);
}

static bool close_compact_calls(Instance *i, unsigned depth) {
    if (!i->compact_call || i->compact_visit == 1 || depth > MAX_DEPTH) return false;
    if (i->compact_visit == 2) return true;
    i->compact_visit = 1;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op == INVOKE && !close_compact_calls(op->callee, depth + 1)) {
            i->compact_call = false;
            return false;
        }
    }
    i->compact_visit = 2;
    return true;
}

bool compact_calls_allowed(Program *p) {
    if (p->arch != ARCH_AMD64 || p->coverage || p->testing || p->library || p->has_tasks ||
        p->contexts || p->cpu_regions) return false;
    for (Instance *i = p->instances; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next)
            if (op->op == INVOKE && !op->dispatch && !op->tail && !op->receiver &&
                compact_result(op->callee))
                return true;
    return false;
}

void select_compact_calls(Program *p) {
    for (Instance *i = p->instances; i; i = i->next) {
        i->compact_visit = 0;
        prepare_compact_body(i);
        i->compact_call = i != p->main && compact_signature(i) && i->compact_raw_safe &&
                          (!i->restored || compact_body(i, false));
    }
    for (Instance *i = p->instances; i; i = i->next) {
        for (Resource *r = i->resources; r; r = r->next)
            if (r->cleanup) r->cleanup->compact_call = false;
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->op == INVOKE && !op->dispatch && !op->tail && !op->receiver) {
                op->callee->compact_visit = 3;
                continue;
            }
            for (size_t j = 0; j < target_count(op); ++j) target_at(op, j)->compact_call = false;
        }
    }
    for (Instance *i = p->instances; i; i = i->next) {
        i->compact_call &= i->compact_visit == 3;
        i->compact_visit = 0;
    }
    for (Instance *i = p->instances; i; i = i->next)
        if (i->compact_call) i->compact_call = close_compact_calls(i, 0);
}

typedef struct {
    ArgumentLayout *layouts;
    ArgumentDependency *edges;
    size_t edge_count, capacity;
} ArgumentGraph;

static size_t argument_node(Instance *i) {
    return 2 * (size_t)i->ordinal;
}

static size_t layout_node(Instance *i) {
    return argument_node(i) + 1;
}

static void layout_dependency(ArgumentGraph *graph, size_t required, size_t dependent) {
    if (required == dependent) return;
    if (graph->edge_count >= graph->capacity) fatal("invalid typed argument dependency count");
    require_argument_layout(graph->layouts, graph->edges, graph->edge_count++, required, dependent);
}

static void argument_dependency(ArgumentGraph *graph, Instance *required, Instance *dependent) {
    layout_dependency(graph, argument_node(required), argument_node(dependent));
}

static bool scalar_list_type(Type type) {
    return (type & LIST) && element_bytes(element(type)) < SLOT_SIZE && abi_scalar(element(type));
}

static bool heap_fixed_scalar(Instruction *op) {
    return op->op == ARRAY_STORAGE && !op->contract && !op->pack_layout &&
           (op->imm & PACK_OWNED) && !(op->imm & PACK_LAZY) &&
           scalar_list_type(instruction_type(op->imm)) &&
           (array_mode(op->imm) == ARRAY_ZERO ||
            (array_mode(op->imm) == ARRAY_VALUES && (op->imm >> 32) <= MAX_ARGS));
}

static bool candidate_list_slot(Instance *i, int slot) {
    return slot > 0 && slot <= i->arguments && slot <= 64 &&
           (i->typed_list_arguments & (UINT64_C(1) << (slot - 1)));
}

static bool native_packet_leaf(Type type) {
    return abi_scalar(type) || string(type) || scalar_list_type(type);
}

static Record *native_packet_record(Type type) {
    return product_packet_record(type, native_packet_leaf);
}

static bool managed_packet_record(const Record *r) {
    if (!r) return false;
    for (int j = 0; j < r->slots; ++j)
        if (!abi_scalar(r->flat[j])) return true;
    return false;
}

static Type packet_argument_type(Instance *i, int slot) {
    for (int j = 0; j < i->function->count; ++j) {
        Type type = i->args[j];
        int count = value_slots(type);
        if (slot < count) {
            Record *r = native_packet_record(type);
            return r ? r->flat[slot] : count == 1 ? type : UNKNOWN;
        }
        slot -= count;
    }
    return UNKNOWN;
}

static bool candidate_text_slot(Instance *i, int slot) {
    return slot > 0 && slot <= i->arguments && slot <= 64 &&
           (i->typed_text_arguments & (UINT64_C(1) << (slot - 1)));
}

static bool direct_argument_edge(Instruction *op) {
    return op->op == INVOKE && !op->dispatch && !op->tail && !op->writes_receiver;
}

static bool thread_borrow_relay_edge(Instruction *op) {
    return direct_argument_edge(op) && op->callee->thread_borrow_relay;
}

/* PAR_FOR synchronously joins every chunk. A read-only typed list
 * capture has the same caller-lifetime obligation as a direct borrow,
 * provided the kernel does not have a writable list output. */
static bool parallel_read_argument_edge(Instruction *op) {
    if (op->op != PAR_FOR || op->dispatch || op->pins || op->resource || (op->imm & LIST)) return false;
    Instance *i = op->callee;
    if (!i->function->parallel || !i->typed_list_arguments || i->typed_text_arguments ||
        i->typed_list_take_arguments || i->typed_list_result || i->resources || i->needs_cleanup ||
        i->pointers || i->directives || i->pin_slots || typed_outcome_body(i) ||
        i->arguments != i->function->count || i->results != 1 ||
        !(abi_scalar(i->result) || i->result == VOID || i->result == NEVER)) return false;
    for (int j = 0; j < i->arguments; ++j)
        if (!abi_scalar(i->args[j]) && (!scalar_list_type(i->args[j]) || parameter_shape(i, j))) return false;
    return true;
}

/* Writable parallel output never shares the ordinary read-only
 * argument graph. A separate closed owner proof selects this edge. */
static bool parallel_output_edge(Instruction *op) {
    return op->op == PAR_FOR && (op->imm & LIST) && op->callee->parallel_output_packet;
}

static int parallel_output_owner(Instruction *op) {
    if (parallel_output_edge(op)) return op->dst;
    if (direct_argument_edge(op) && op->callee->parallel_output_packet) return op->parallel_owner_slot;
    return 0;
}

static bool borrowed_argument_edge(Instruction *op) {
    return direct_argument_edge(op) || parallel_read_argument_edge(op);
}

unsigned typed_list_width(Instance *i, int index) {
    return element_bytes(element(packet_argument_type(i, index)));
}

static bool product_text_leaf(Type type) {
    return abi_scalar(type) || scalar_list_type(type) || (string(type) && !text_view_type(type));
}

static uint64_t product_text_mask(Instance *i) {
    Record *r = product_packet_record(i->result, product_text_leaf);
    if (!r || r->slots != i->results || r->slots < 2 || r->slots > 64) return 0;
    uint64_t text = 0;
    for (int j = 0; j < r->slots; ++j)
        if (string(r->flat[j])) text |= UINT64_C(1) << j;
    return text;
}

static uint64_t product_list_mask(Instance *i) {
    Record *r = product_packet_record(i->result, product_text_leaf);
    if (!r || r->slots != i->results || r->slots < 2 || r->slots > 64) return 0;
    uint64_t lists = 0;
    for (int j = 0; j < r->slots; ++j)
        if (scalar_list_type(r->flat[j])) lists |= UINT64_C(1) << j;
    return lists;
}

static bool product_result_call(Instruction *op) {
    return direct_argument_edge(op) && typed_product_result_mask(op->callee) && op->dst && !op->native_product_forward &&
           !op->pins && !op->resource && !inline_call(op);
}

static bool plain_word_call(Instruction *op) {
    return op->op == INVOKE && !op->tail && !op->writes_receiver &&
           (!op->dispatch || !op->dispatch->base) && op->callee->typed_plain_packet;
}

static bool word_result_call(Instruction *op) {
    return product_result_call(op) || (plain_word_call(op) && !op->callee->typed_register_result && op->dst);
}

static bool table_result_call(Instruction *op) {
    return direct_argument_edge(op) && op->callee->typed_table_result && op->dst;
}

static bool list_result_call(Instruction *op) {
    return (direct_argument_edge(op) || (op->op == THREAD_JOIN && native_thread_list_result(op->callee))) &&
           op->callee->typed_list_result && op->dst;
}

static bool piece_result_edge(Instruction *op) {
    return direct_argument_edge(op) && op->callee->typed_piece_result &&
           !op->pins && !op->resource && !inline_call(op);
}

static bool piece_result_call(Instruction *op) {
    return piece_result_edge(op) && op->dst;
}

/* The caller keeps every possible backing origin alive. The emitted
 * piece cells are still only pointer/count pairs; no origin selector or
 * runtime ownership flag crosses the call. */
static uint64_t piece_result_sources(Instruction *op) {
    return piece_result_call(op) ? text_piece_result_loan_sources(op) : 0;
}

static bool list_result_signature(Instance *i) {
    return scalar_list_type(i->result) && i->results == 1 && !i->receiver_result && !i->resources &&
           !i->needs_cleanup && !i->pointers && !i->recursive && !i->tail_loop && !i->tail_slots;
}

static bool owned_list_producer(Instruction *op) {
    Type type = instruction_type(op->imm);
    return scalar_list_type(type) && !op->contract &&
           (op->op == NEW_LIST || op->op == CLONE ||
            (op->op==VIEW && op->native_slice_result && op->slice_plan==SLICE_COPY));
}

static bool list_preserving_mutation(Instruction *op) {
    Type type = instruction_type(op->imm);
    return scalar_list_type(type) && !path_indices(op) && !op->contract &&
           (op->op == APPEND || op->op == SET || op->op == SORT || op->op == REVERSE ||
            op->op == EXTEND || op->op == INSERT || op->op == PAR_STORE || op->op == PAR_UNIQUE ||
            (op->op == PAR_FOR && (op->imm & LIST)));
}

static bool packed_list_result_kind(Instance *i, unsigned depth) {
    if (i->compact_visit == 2) return i->typed_list_result;
    if (i->compact_visit == 1 || depth > MAX_DEPTH || !list_result_signature(i)) return false;
    i->compact_visit = 1;
    TextOrigin *origins = allocate((size_t)i->slots * sizeof(*origins));
    for (int j = 0; j < i->slots; ++j) origins[j].parent = j;
    for (int j = 1; j <= i->arguments; ++j) origins[j].blocked = true;
    for (Instruction *op = i->first; op; op = op->next) {
        if (!op->dst || op->op == DROP || op->op >= KEEP_ALIVE) continue;
        TextOrigin *dst = origins + op->dst;
        Type type = instruction_type(op->imm);
        if (op->op == COPY && scalar_list_type(type) && op->a && !op->b && !op->c && !op->target && !op->reasons) {
            dst->defined = true;
            text_origin_link(origins, op->dst, op->a);
        } else if (owned_list_producer(op) ||
                   (direct_argument_edge(op) && instruction_output_slots(op) == 1 && packed_list_result_kind(op->callee, depth + 1))) {
            dst->defined = dst->whole = true;
        } else if (!list_preserving_mutation(op)) {
            int count = instruction_output_slots(op);
            for (int j = 0; j < count; ++j) dst[j].blocked = true;
        }
    }
    text_origin_finish(origins, i->slots);
    bool returned = false;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op != FINISH || !op->a) continue;
        if (!scalar_list_type((Type)op->imm) || op->split_result || !text_origin_whole(origins, op->a)) {
            returned = false;
            break;
        }
        returned = true;
    }
    i->typed_list_result = returned;
    i->compact_visit = 2;
    return returned;
}

static bool text_result_call(Instruction *op) {
    return direct_argument_edge(op) && op->callee->typed_text_result && op->dst;
}

static bool text_result_signature(Instance *i) {
    return string(i->result) && i->results == 1 && !i->receiver_result && !i->resources &&
           !i->needs_cleanup && !i->pointers && !i->recursive && !i->tail_loop && !i->tail_slots;
}

static bool replace_shape(Instruction *op) {
    return op->op == STRING_OP && (op->imm & 255) == REPLACE && string((Type)(op->imm >> 8)) &&
           op->dst && op->a && op->b && op->c;
}

static bool native_trial_text_read(Instruction *op) {
    return op->op == TRIAL && (op->trial->action == TRIAL_NOTE || op->trial->action == SIM_OUTPUT) && op->a > 0 && !op->dst && !op->b && !op->c;
}

static bool text_read_shape(Instruction *op) {
    if (!string(instruction_type(op->imm)) || !op->a || op->c || path_indices(op)) return false;
    if (op->op == ITER_BEGIN || op->op == ITER_END) return !op->b;
    return (op->op == GET || op->op == CHECK_INDEX || op->op == ITER_LOAD || op->op == ITER_NEXT) && op->b;
}

static bool native_text_edit(Instance *i, Instruction *op) {
    return op->op == SET && string(instruction_type(op->imm)) && op->dst > i->arguments &&
           op->dst < i->slots && op->a > 0 && op->b > 0 && !op->c && !path_indices(op);
}

static bool text_trim_shape(Instruction *op) {
    unsigned method = (unsigned)(op->imm & 255);
    return op->op == STRING_OP && method >= STRIP && method <= RSTRIP &&
           string((Type)(op->imm >> 8)) && op->a && op->dst && !op->c;
}

static bool text_view_shape(Instruction *op) {
    return (op->op == VIEW && string(instruction_type(op->imm))) || text_trim_shape(op);
}

static bool native_validation(Instruction *op) {
    return text_kernel(op) == TEXT_VALIDATE && !op->b && !op->c && op->a && op->dst;
}

static bool text_alias_shape(Instruction *op) {
    return (op->op == COPY && string((Type)op->imm) && op->a && !op->b && !op->c &&
            !op->target && !op->reasons) || native_validation(op);
}

static bool native_unary_text_shape(Instruction *op) {
    return op->op == STRING_OP && ((op->imm & 255) <= LOWER || (op->imm & 255) == TEXT_REVERSED) &&
           string((Type)(op->imm >> 8)) && !op->b && !op->c;
}

static bool text_clone_shape(Instruction *op) {
    return op->op == CLONE && string((Type)op->imm) && op->a && op->a != op->dst && !op->b && !op->c;
}

static bool intrinsically_owned_text(Instruction *op) {
    return text_clone_shape(op) || op->op == TRANSCODE || native_unary_text_shape(op) || replace_shape(op) ||
           (op->op == INPUT && !op->a && !op->b && !op->c) || typed_scalar_format(op) ||
           (native_format_shape_words(op) && !(op->imm >> 16)) ||
           (op->op == CONCAT && !op->imm && !op->c) ||
           (op->op == TEXT_JOIN && !(op->imm & GROW_TEXT)) ||
           (op->op == TEXT_REPEAT && op->dst != op->a && (op->imm & (REPEAT_NONUNIT | REPEAT_OWNED_SOURCE)));
}

static bool text_growth_shape(Instruction *op) {
    return (op->op == TEXT_EXTEND && op->a == op->dst && !(op->imm & ~(uint64_t)WIDE_TEXT) && !op->c) ||
           (op->op == TEXT_JOIN && (op->imm & GROW_TEXT)) ||
           (op->op == TEXT_REPEAT && op->dst == op->a);
}

static bool repeat_ownership_edge(Instruction *op) {
    return op->op == TEXT_REPEAT && op->dst != op->a && !(op->imm & REPEAT_NONUNIT);
}

static void prove_repeat_sources(Instance *i) {
    if (i->pointers || i->resources) return;
    unsigned count = 0;
    for (Instruction *op = i->first; op; op = op->next)
        if (repeat_ownership_edge(op)) ++count;
    if (!count) return;
    size_t slots = (size_t)i->slots;
    TextOrigin *origins = allocate(slots * sizeof(*origins));
    unsigned *pending = allocate(slots * sizeof(*pending));
    int *heads = allocate(slots * sizeof(*heads));
    int *queue = allocate(slots * sizeof(*queue));
    TextOwnershipEdge *edges = allocate(((size_t)count + 1) * sizeof(*edges));
    for (int j = 0; j < i->slots; ++j) origins[j].parent = j;
    for (int j = 1; j <= i->arguments; ++j) origins[j].blocked = true;
    for (Instruction *op = i->first; op; op = op->next) {
        if (!op->dst || op->op == DROP || op->op >= KEEP_ALIVE) continue;
        TextOrigin *dst = origins + op->dst;
        if (text_alias_shape(op)) {
            dst->defined = true;
            text_origin_link(origins, op->a, op->dst);
        } else if (repeat_ownership_edge(op)) {
            op->imm &= ~(uint64_t)REPEAT_OWNED_SOURCE;
            dst->defined = true;
        } else if (intrinsically_owned_text(op)) {
            dst->defined = dst->whole = true;
        } else if (!text_growth_shape(op)) {
            int width = instruction_output_slots(op);
            for (int j = 0; j < width; ++j) dst[j].blocked = true;
        }
    }
    text_origin_finish(origins, i->slots);
    unsigned edge = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        if (!repeat_ownership_edge(op)) continue;
        int source = text_origin_root(origins, op->a);
        int dst = text_origin_root(origins, op->dst);
        edges[++edge] = (TextOwnershipEdge){dst, heads[source], false};
        heads[source] = (int)edge;
        ++pending[dst];
    }
    prove_owned_edges(origins, i->slots, pending, heads, edges, queue);
    edge = 0;
    for (Instruction *op = i->first; op; op = op->next)
        if (repeat_ownership_edge(op) && edges[++edge].proven) op->imm |= REPEAT_OWNED_SOURCE;
}

/* A returned view into immutable executable data needs neither a
 * retained allocation nor an owner in the caller. Link aliases and view
 * producers, then require every definition in each returned component to
 * come from a literal or a separately proven static result. */
static bool static_text_result_span(Instance *i) {
    if (i->text_result_aliases) return false;
    size_t slots = (size_t)i->slots;
    TextOrigin *origins = allocate(slots * sizeof(*origins));
    unsigned char *kinds = allocate(slots);
    for (int j = 0; j < i->slots; ++j) origins[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (text_alias_shape(op) || text_view_shape(op)) text_origin_link(origins, op->a, op->dst);
    for (int j = 1; j <= i->arguments; ++j)
        text_origin_classify(origins, kinds, j, OTHER_TEXT_ORIGIN);
    for (Instruction *op = i->first; op; op = op->next) {
        if (!op->dst || op->op == IF_TAG || op->op == IF_REASON || op->op == DROP || op->op >= KEEP_ALIVE ||
            text_alias_shape(op) || text_view_shape(op)) continue;
        bool literal = op->op == TEXT || op->op == TEXT16 ||
            (text_result_call(op) && (op->callee->typed_text_result == TEXT_HOME_STATIC ||
                                     (op->callee->typed_text_result == TEXT_HOME_SPAN && !op->callee->text_result_aliases)));
        int outputs = instruction_output_slots(op);
        for (int j = 0; j < outputs; ++j)
            text_origin_classify(origins, kinds, op->dst + j,
                literal || (product_result_call(op) && ((op->callee->typed_product_text & ~op->callee->typed_product_owned) & (UINT64_C(1) << j))) ?
                    LITERAL_TEXT_ORIGIN : OTHER_TEXT_ORIGIN);
    }
    bool returned = false;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op != FINISH || !op->a) continue;
        if (!text_origin_literal(origins, kinds, op->a)) return false;
        returned = true;
    }
    return returned;
}

/* A view may be returned unchanged, or through ordinary aliases of a
 * caller parameter. Unlike a newly produced view it has no definition
 * in the result group. Every non-argument definition must be an alias
 * operation, and every argument root must be an admitted caller origin. */
static bool borrowed_argument_result(Instance *i, TextOrigin *origins, int root) {
    uint64_t arguments = text_result_loan_arguments(i);
    if (!arguments) return false;
    bool found = false;
    for (int j = 1; j < i->slots; ++j) {
        if (text_origin_root(origins, j) != root) continue;
        if (j <= i->arguments) {
            if (j > 64 || !(arguments & (UINT64_C(1) << (j - 1)))) return false;
            found = true;
        } else if (!origins[j].defined) return false;
    }
    if (!found) return false;
    for (Instruction *op = i->first; op; op = op->next) {
        if (!op->dst || op->op == DROP || op->op == IF_TAG || op->op == IF_REASON ||
            op->op >= KEEP_ALIVE || text_alias_shape(op)) continue;
        int count = instruction_output_slots(op);
        for (int j = 0; j < count; ++j)
            if (text_origin_root(origins, op->dst + j) == root) return false;
    }
    return true;
}

static bool immortal_text_argument(Instance *i, int slot);
static bool whole_text_return(Instance *i) {
    return text_result_signature(i) && !i->result_text_view && !text_view_type(i->result);
}

static unsigned text_result_kind(Instance *i, unsigned depth) {
    if (i->compact_visit == 2) return i->typed_text_result;
    if (i->compact_visit == 1 || depth > MAX_DEPTH || !text_result_signature(i)) return TEXT_HOME_VALUE;
    i->compact_visit = 1;
    TextOrigin *origins = allocate((size_t)i->slots * sizeof(*origins));
    unsigned char *kinds = allocate((size_t)i->slots);
    for (int j = 0; j < i->slots; ++j) origins[j].parent = j;
    for (int j=1;j<=i->arguments;++j) {
        if (whole_text_return(i) && immortal_text_argument(i,j)) {
            origins[j].defined=true;
            kinds[j]=RESULT_STATIC;
        } else origins[j].blocked=true;
    }
    for (Instruction *op = i->first; op; op = op->next) {
        if (!op->dst || op->op == DROP || op->op >= KEEP_ALIVE) continue;
        TextOrigin *dst = origins + op->dst;
        if (text_alias_shape(op)) {
            dst->defined = true;
            text_origin_link(origins, op->a, op->dst);
            continue;
        }
        unsigned kind = 0;
        if (op->op == TEXT || op->op == TEXT16) kind = RESULT_STATIC;
        else if (text_view_shape(op) && !op->c) kind = RESULT_SLICE;
        else if (intrinsically_owned_text(op)) kind = RESULT_OWNED;
        else if (text_growth_shape(op)) {
            kinds[op->dst] |= RESULT_GROW;
            continue;
        } else if (direct_argument_edge(op) && instruction_output_slots(op) == 1) {
            unsigned result = text_result_kind(op->callee, depth + 1);
            kind = result == TEXT_HOME_OWNED ? RESULT_OWNED : result == TEXT_HOME_STATIC ? RESULT_STATIC :
                   (result == TEXT_HOME_SLICE || result == TEXT_HOME_SPAN) ? RESULT_SLICE : 0;
        }
        if (kind) {
            dst->defined = true;
            kinds[op->dst] |= kind;
        } else {
            int count = instruction_output_slots(op);
            for (int j = 0; j < count; ++j) dst[j].blocked = true;
        }
    }
    for (int j = 1; j < i->slots; ++j) {
        int root = text_origin_root(origins, j);
        origins[root].blocked |= origins[j].blocked || !origins[j].defined;
        kinds[root] |= kinds[j];
    }
    unsigned result = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op != FINISH || !op->a) continue;
        int root = text_origin_root(origins, op->a);
        unsigned kind = result_storage_kind(kinds[root], origins[root].blocked);
        if (!kind && !kinds[root] && borrowed_argument_result(i, origins, root)) kind = RESULT_SLICE;
        result = merge_result_kind(result, kind);
        if (!result) break;
    }
    i->typed_text_result = result == RESULT_OWNED ? TEXT_HOME_OWNED :
                           result == RESULT_STATIC ? ((i->result_text_view || text_view_type(i->result)) ? TEXT_HOME_SPAN : TEXT_HOME_STATIC) :
                           result == RESULT_SLICE ? ((text_result_loan_arguments(i) || static_text_result_span(i)) ? TEXT_HOME_SPAN : TEXT_HOME_SLICE) : TEXT_HOME_VALUE;
    i->compact_visit = 2;
    return i->typed_text_result;
}

/* A whole string passed by reference may originate in immortal literal
 * storage at every closed direct caller. Unlike an ordinary borrowed
 * argument, that header may safely escape in a whole-text result, a
 * returned product, or a static diagnostic. It is independent
 * of physical argument homes: it
 * classifies flattened source definitions, not a runtime owner flag. */
static bool immortal_text_argument(Instance *i, int slot) {
    return slot > 0 && slot <= i->arguments && slot <= 64 &&
           (i->immortal_text_arguments & (UINT64_C(1) << (slot-1)));
}

static bool immortal_text_argument_group(Instance *i, TextOrigin *groups, int root) {
    bool found=false;
    for (int j=1;j<=i->arguments;++j) {
        if (text_origin_root(groups,j) != root) continue;
        if (!immortal_text_argument(i,j)) return false;
        found=true;
    }
    return found;
}

static bool worker_literal_result(Instruction *op, bool proposed);

static bool classify_caller_literals(Instance *i, TextOrigin *groups, unsigned char *kinds,
                                    bool worker_sites, bool proposed) {
    memset(kinds, 0, (size_t)i->slots);
    for (int j = 1; j <= i->arguments; ++j)
        text_origin_classify(groups, kinds, j, !worker_sites && immortal_text_argument(i, j) ? LITERAL_TEXT_ORIGIN : OTHER_TEXT_ORIGIN);
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->writes_receiver && op->a > 0) {
            int count = instruction_input_slots(op);
            if (op->a >= i->slots || count < 0 || count > i->slots - op->a) return false;
            for (int j = 0; j < count; ++j) text_origin_classify(groups, kinds, op->a + j, OTHER_TEXT_ORIGIN);
        }
        if (!op->dst || op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE || text_alias_shape(op)) continue;
        bool literal = op->op == TEXT || op->op == TEXT16 || (worker_sites && worker_literal_result(op, proposed));
        int count = instruction_output_slots(op);
        if (op->dst <= 0 || op->dst >= i->slots || count < 0 || count > i->slots - op->dst) return false;
        for (int j = 0; j < count; ++j)
            text_origin_classify(groups, kinds, op->dst + j, literal ? LITERAL_TEXT_ORIGIN : OTHER_TEXT_ORIGIN);
    }
    return true;
}

static unsigned char *caller_literal_origins(Instance *i, TextOrigin **out, bool worker_sites, bool proposed) {
    if (i->pointers || (!worker_sites && (i->resources || i->needs_cleanup || i->thread_entry)) ||
        i->external_variant || i->external_imports || i->directives || i->pin_slots) return NULL;
    TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
    unsigned char *kinds = allocate((size_t)i->slots);
    for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (text_alias_shape(op)) text_origin_link(groups, op->a, op->dst);
    if (!classify_caller_literals(i, groups, kinds, worker_sites, proposed)) return NULL;
    *out = groups;
    return kinds;
}

static bool immortal_text_result_or_reason(Instance *i) {
    if (i->typed_product_text || whole_text_return(i)) return true;
    for (Instruction *op=i->first;op;op=op->next)
        if (op->op == FAIL && (typed_outcome_payload(op) || op->imm == E_CUSTOM || op->imm == P_CUSTOM))
            return true;
    return false;
}

static uint64_t immortal_argument_candidates(Instance *i) {
    if (!i->retained || !i->arguments || i->arguments > 64 || i->exported || i->external_variant ||
        i->entry_dispatch || i->thread_entry || i->recursive || i->tail_slots || i->tail_loop || i->function->receiver ||
        i->function->captures || i->function->test || i->function->inlining == INLINE_CALL ||
        i->pointers || i->resources || i->needs_cleanup || i->external_imports || i->directives || i->pin_slots) return 0;
    uint64_t mask=0;
    for (int j=0;j<i->arguments;++j) {
        Type type=packet_argument_type(i,j);
        if (string(type) && !text_view_type(type)) mask |= UINT64_C(1) << j;
    }
    return mask;
}

/* Ground argument provenance in callers outside the candidate component,
 * then propagate through direct edges in dependency order. A callee must
 * intersect all incoming claims before its parameters can certify another
 * direct call. Unresolved cycles (and everything depending on them) prove
 * nothing; there is no vacuous self-justification. */
static void prove_immortal_text_arguments(Program *p) {
    bool any=false;
    for (Instance *i=p->instances;i;i=i->next) {
        i->immortal_text_arguments=immortal_argument_candidates(i);
        any |= i->immortal_text_arguments && immortal_text_result_or_reason(i);
    }
    if (!any || p->threaded) {
        for (Instance *i=p->instances;i;i=i->next) i->immortal_text_arguments=0;
        return;
    }
    size_t capacity=(size_t)p->instance_count, count=0;
    unsigned *ordinals=allocate(capacity*sizeof(*ordinals));
    bool *candidate=allocate(capacity*sizeof(*candidate));
    size_t *incoming=allocate(capacity*sizeof(*incoming));
    Instance **queue=allocate(capacity*sizeof(*queue));
    for (Instance *i=p->instances;i;i=i->next) {
        if (count >= capacity) fatal("invalid immortal argument graph");
        candidate[count]=i->immortal_text_arguments != 0;
        ordinals[count]=i->ordinal;
        i->ordinal=(unsigned)count++;
    }
    for (Instance *i=p->instances;i;i=i->next) {
        for (Resource *r=i->resources;r;r=r->next)
            if (r->cleanup) r->cleanup->immortal_text_arguments=0;
        for (Instruction *op=i->first;op;op=op->next)
            for (size_t edge=0;edge<target_count(op);++edge) {
                Instance *callee=target_at(op,edge);
                if (candidate[callee->ordinal]) ++incoming[callee->ordinal];
            }
    }
    size_t begin=0,end=0;
    for (Instance *i=p->instances;i;i=i->next)
        if (!incoming[i->ordinal]) {
            i->immortal_text_arguments=static_argument_finish(i->immortal_text_arguments,false);
            queue[end++]=i;
        }
    while (begin < end) {
        Instance *i=queue[begin++];
        bool inspected=false;
        TextOrigin *groups=NULL;
        unsigned char *kinds=NULL;
        for (Instruction *op=i->first;op;op=op->next)
            for (size_t edge=0;edge<target_count(op);++edge) {
                Instance *callee=target_at(op,edge);
                if (!candidate[callee->ordinal]) continue;
                if (callee->immortal_text_arguments) {
                    bool direct=direct_argument_edge(op) && op->callee == callee && !op->resource && !op->pins &&
                        !inline_call(op) && op->a > 0 && op->a < i->slots && callee->arguments <= i->slots-op->a &&
                        instruction_input_slots(op) == callee->arguments;
                    uint64_t literal=0;
                    if (direct) {
                        if (!inspected) { kinds=caller_literal_origins(i,&groups,false,false); inspected=true; }
                        if (kinds)
                            for (uint64_t bits=callee->immortal_text_arguments;bits;bits&=bits-1) {
                                unsigned j=(unsigned)__builtin_ctzll(bits);
                                if (text_origin_literal(groups,kinds,op->a+(int)j)) literal |= UINT64_C(1) << j;
                            }
                    }
                    callee->immortal_text_arguments=static_argument_intersection(callee->immortal_text_arguments,literal,direct);
                }
                if (!incoming[callee->ordinal]) fatal("invalid immortal argument dependency");
                if (static_argument_arrived(&incoming[callee->ordinal])) queue[end++]=callee;
            }
    }
    for (Instance *i=p->instances;i;i=i->next) {
        if (incoming[i->ordinal] || !immortal_text_result_or_reason(i)) i->immortal_text_arguments=0;
        i->ordinal=ordinals[i->ordinal];
    }
}

/* Infer one storage class per returned text leaf. This is a compile-time
 * property of the signature, not an ownership selector in the packet. */
static bool classify_product_result(Instance *i, unsigned depth) {
    if (!typed_product_result_mask(i) || depth > MAX_DEPTH || i->compact_visit == 1) return false;
    if (!i->typed_product_text) return true;
    if (i->compact_visit == 2) return true;
    i->compact_visit = 1;
    TextOrigin *origins = allocate((size_t)i->slots * sizeof(*origins));
    unsigned char *kinds = allocate((size_t)i->slots);
    for (int j = 0; j < i->slots; ++j) origins[j].parent = j;
    for (int j=1;j<=i->arguments;++j) {
        if (immortal_text_argument(i,j)) {
            origins[j].defined=true;
            kinds[j]=RESULT_STATIC;
        } else origins[j].blocked=true;
    }
    for (Instruction *op = i->first; op; op = op->next) {
        if (!op->dst || op->op == DROP || op->op >= KEEP_ALIVE || op->op == IF_TAG || op->op == IF_REASON) continue;
        TextOrigin *dst = origins + op->dst;
        if (text_alias_shape(op)) {
            dst->defined = true;
            text_origin_link(origins, op->a, op->dst);
            continue;
        }
        if (product_result_call(op) && classify_product_result(op->callee, depth + 1)) {
            for (int j = 0; j < op->callee->results; ++j) {
                uint64_t bit = UINT64_C(1) << j;
                if (op->callee->typed_product_text & bit) {
                    dst[j].defined = true;
                    kinds[op->dst + j] |= op->callee->typed_product_owned & bit ? RESULT_OWNED : RESULT_STATIC;
                } else dst[j].blocked = true;
            }
            continue;
        }
        unsigned kind = 0;
        if (op->op == TEXT || op->op == TEXT16) kind = RESULT_STATIC;
        else if (intrinsically_owned_text(op)) kind = RESULT_OWNED;
        else if (text_growth_shape(op) || native_text_edit(i, op)) {
            kinds[op->dst] |= RESULT_GROW;
            continue;
        } else if (direct_argument_edge(op) && instruction_output_slots(op) == 1) {
            unsigned home = text_result_kind(op->callee, depth + 1);
            kind = home == TEXT_HOME_STATIC ? RESULT_STATIC : home == TEXT_HOME_OWNED ? RESULT_OWNED : 0;
        }
        if (kind) {
            dst->defined = true;
            kinds[op->dst] |= kind;
        } else {
            int count = instruction_output_slots(op);
            for (int j = 0; j < count; ++j) dst[j].blocked = true;
        }
    }
    for (int j = 1; j < i->slots; ++j) {
        int root = text_origin_root(origins, j);
        origins[root].blocked |= origins[j].blocked || !origins[j].defined;
        kinds[root] |= kinds[j];
    }
    uint64_t owned = 0;
    bool returned = false, valid = true;
    for (Instruction *op = i->first; op && valid; op = op->next) {
        if (op->op != FINISH || !op->a) continue;
        uint64_t result = 0;
        for (uint64_t bits = i->typed_product_text; bits; bits &= bits - 1) {
            unsigned index = (unsigned)__builtin_ctzll(bits);
            int root = text_origin_root(origins, op->a + (int)index);
            unsigned kind = result_storage_kind(kinds[root], origins[root].blocked);
            if (kind == RESULT_OWNED) result |= UINT64_C(1) << index;
            else if (kind != RESULT_STATIC) { valid = false; break; }
        }
        if (returned && owned != result) valid = false;
        owned = result;
        returned = true;
    }
    if (!returned || !valid) i->typed_product_text = i->typed_product_lists = 0;
    i->typed_product_owned = i->typed_product_text ? owned : 0;
    i->compact_visit = 2;
    return i->typed_product_text != 0;
}

static bool text_predicate_shape(Instance *i, Instruction *op) {
    TextKernel kernel = wide_text_kernel(op);
    if (!kernel) kernel = text_kernel(op);
    return ((kernel == TEXT_FIND && op->target) ||
            ((kernel == TEXT_COMPARE || kernel == TEXT_AFFIX || kernel == TEXT_COUNT || kernel == TEXT_CONTAINS) &&
             !op->reasons && !op->target)) && !op->c && op->dst > i->arguments && op->dst < i->slots &&
           op->a > 0 && op->a < i->slots && op->b > 0 && op->b < i->slots;
}

static bool whole_binary_text(Instance *i, Instruction *op) {
    return (op->op == CONCAT || (op->op == TEXT_EXTEND && op->dst == op->a)) &&
           !(op->imm & ~(uint64_t)WIDE_TEXT) && !op->c && op->dst > i->arguments && op->dst < i->slots &&
           (op->a > i->arguments || candidate_text_slot(i, op->a)) && op->a < i->slots &&
           (op->b > i->arguments || candidate_text_slot(i, op->b)) && op->b < i->slots;
}

static unsigned whole_join_parts(Instance *i, Instruction *op) {
    if (op->op != TEXT_JOIN || (op->imm & ~(uint64_t)(TEXT_PARTS | GROW_TEXT | WIDE_TEXT)) || op->c ||
        op->dst <= i->arguments || op->dst >= i->slots || op->a <= i->arguments || op->a >= i->slots ||
        ((op->imm & GROW_TEXT) ? op->b != op->dst : op->b != 0)) return 0;
    unsigned count = (unsigned)(op->imm & TEXT_PARTS);
    if (!count || count > (unsigned)(i->slots - op->a) ||
        (op->dst >= op->a && (unsigned)(op->dst - op->a) < count)) return 0;
    return count;
}

static unsigned whole_join_stack(Instance *i, Instruction *op) {
    unsigned count = whole_join_parts(i, op);
    if (!count || (op->imm & GROW_TEXT ? count == 1 : count == 2)) return 0;
    return (unsigned)typed_argument_bytes(count);
}

static bool candidate_whole_copy(Instance *i, Instruction *op) {
    return text_alias_shape(op) &&
           (op->a > i->arguments || candidate_text_slot(i, op->a)) && op->a < i->slots &&
           op->dst > i->arguments && op->dst < i->slots;
}

static bool native_replace(Instance *i, Instruction *op) {
    return replace_shape(op) && op->dst > i->arguments && op->dst < i->slots &&
           op->a > 0 && op->a < i->slots && op->b > 0 && op->b < i->slots &&
           op->c > 0 && op->c < i->slots;
}

static bool native_repeat(Instance *i, Instruction *op) {
    return op->op == TEXT_REPEAT &&
           op->dst > i->arguments && op->dst < i->slots && op->a > 0 && op->a < i->slots &&
           (op->a > i->arguments || candidate_text_slot(i, op->a)) && op->b > 0 && op->b < i->slots;
}

static bool native_text_transform(Instance *i, Instruction *op) {
    return ((op->op == TRANSCODE && string((Type)op->imm) && !op->b && !op->c) || native_unary_text_shape(op) ||
            text_clone_shape(op)) &&
           op->dst > i->arguments && op->dst < i->slots && op->a > 0 && op->a < i->slots;
}

/* Encoding is a compile-time layout fact, never a runtime descriptor. */
static void text_slot_width(Instance *i, Range *ranges, int slot, unsigned width) {
    if (slot <= 0 || slot >= i->slots) return;
    Range *r = ranges + slot;
    if (r->text_width && r->text_width != width) r->pinned = true;
    r->text_width = (uint8_t)width;
    i->storage[slot].text_wide = width == 2;
}

static bool text_argument_member(TextOrigin *groups, int slot) {
    return slot && text_origin_marked(groups, slot);
}

static bool text_argument_range(TextOrigin *groups, int slots, int first, int count) {
    if (!first || !count) return false;
    if (first < 0 || first >= slots || count < 0 || count > slots - first) return true;
    for (int j = 0; j < count; ++j)
        if (text_argument_member(groups, first + j)) return true;
    return false;
}

static bool candidate_text_view(Instance *i, Instruction *op, bool text_views) {
    if (!text_view_shape(op) ||
        !(op->a > i->arguments || candidate_text_slot(i, op->a)) || op->a >= i->slots ||
        op->dst <= i->arguments || op->dst >= i->slots || op->c) return false;
    if (text_trim_shape(op))
        return !op->b || ((op->b > i->arguments || candidate_text_slot(i, op->b)) && op->b < i->slots);
    return text_views && op->b > i->arguments && op->b < i->slots - 1;
}

static bool whole_reason_slot(Instance *i, Instruction *op, TextOrigin **origins, bool owned);
static bool view_list_producer(Instance *fn, Instruction *op);
static bool view_list_copy(Instance *fn, Instruction *op);
static bool view_list_homes(Instance *fn, Range *ranges, Storage *layout);

/* A literal-derived span has no runtime owner, including after its own
 * pointer/count home is dropped or reused. Classify the full component,
 * not just the last definition before split/lines. Arguments and any
 * nonliteral producer conservatively exclude this proof. */
static unsigned char *literal_text_origins(Instance *i, TextOrigin *groups, bool text_views, const Storage *layout) {
    bool pieces = false;
    for (Instruction *op = i->first; op; op = op->next)
        if ((view_list_producer(i, op) || piece_result_call(op)) && layout[op->dst].view_list_home) { pieces = true; break; }
    if (!pieces) return NULL;
    unsigned char *origins = allocate((size_t)i->slots);
    for (int j = 1; j <= i->arguments; ++j)
        text_origin_classify(groups, origins, j, OTHER_TEXT_ORIGIN);
    for (Instruction *op = i->first; op; op = op->next) {
        if (!op->dst || op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        if (candidate_whole_copy(i, op) || candidate_text_view(i, op, text_views)) continue;
        bool literal = op->op == TEXT || op->op == TEXT16 ||
            (text_result_call(op) && (op->callee->typed_text_result == TEXT_HOME_STATIC ||
                                     (op->callee->typed_text_result == TEXT_HOME_SPAN && !op->callee->text_result_aliases)));
        unsigned char kind = literal ? LITERAL_TEXT_ORIGIN : OTHER_TEXT_ORIGIN;
        int count = instruction_output_slots(op);
        if (op->dst <= 0 || op->dst >= i->slots || count > i->slots - op->dst)
            fatal("invalid literal text origin range");
        for (int j = 0; j < count; ++j)
            text_origin_classify(groups, origins, op->dst + j,
                product_result_call(op) && ((op->callee->typed_product_text & ~op->callee->typed_product_owned) & (UINT64_C(1) << j)) ?
                    LITERAL_TEXT_ORIGIN : kind);
    }
    return origins;
}

/* A text argument is a loan for the duration of the call. Follow only
 * transparent copies and subviews; a locally allocated transformation
 * cannot claim this external lifetime. Static alternatives are harmless. */
static bool *external_piece_sources(Instance *i, bool text_views, uint64_t allowed) {
    if (!allowed) return NULL;
    size_t n = (size_t)i->slots;
    TextOrigin *origins = allocate(n * sizeof(*origins));
    unsigned char *kinds = allocate(n);
    bool *external = allocate(n * sizeof(*external));
    for (int j = 0; j < i->slots; ++j) origins[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (candidate_whole_copy(i, op) || candidate_text_view(i, op, text_views))
            text_origin_link(origins, op->a, op->dst);
    for (int j = 1; j <= i->arguments; ++j)
        text_origin_classify(origins, kinds, j, candidate_text_slot(i, j) && j <= 64 &&
                             (allowed & (UINT64_C(1) << (j - 1))) ? EXTERNAL_TEXT_ORIGIN : OTHER_TEXT_ORIGIN);
    for (Instruction *op = i->first; op; op = op->next) {
        if (!op->dst || op->op == DROP || op->op == IF_TAG || op->op == IF_REASON ||
            op->op >= KEEP_ALIVE || candidate_whole_copy(i, op) || candidate_text_view(i, op, text_views)) continue;
        bool literal = op->op == TEXT || op->op == TEXT16 ||
            (text_result_call(op) && (op->callee->typed_text_result == TEXT_HOME_STATIC ||
             (op->callee->typed_text_result == TEXT_HOME_SPAN && !op->callee->text_result_aliases)));
        int count = instruction_output_slots(op);
        if (op->dst <= 0 || op->dst >= i->slots || count > i->slots - op->dst)
            fatal("invalid external text origin range");
        for (int j = 0; j < count; ++j)
            text_origin_classify(origins, kinds, op->dst + j,
                literal || (product_result_call(op) && ((op->callee->typed_product_text & ~op->callee->typed_product_owned) & (UINT64_C(1) << j))) ?
                    LITERAL_TEXT_ORIGIN : OTHER_TEXT_ORIGIN);
    }
    for (int j = 1; j < i->slots; ++j)
        external[j] = text_origin_external(origins, kinds, j);
    return external;
}

/* Select a primary source for the closed element-use graph. A real local
 * allocation takes precedence over an externally owned argument, so
 * filtering parameter-only intervals cannot hide any local loan. The
 * lifetime proof links all other possible local owners into the group. */
static int piece_plan_source(Instance *i, Instruction *op, const unsigned char *kinds,
                             const bool *external) {
    uint64_t sources = piece_result_sources(op), local = 0, parameters = 0;
    if (!sources) return 0;
    for (uint64_t bits = sources; bits; bits &= bits - 1) {
        unsigned index = (unsigned)__builtin_ctzll(bits);
        int source = op->a + (int)index;
        if (source <= 0 || source >= i->slots) fatal("invalid piece result origin slot");
        if (kinds[source] == 2 || kinds[source] == 3) local |= UINT64_C(1) << index;
        else if (kinds[source] == 1 && external && external[source]) parameters |= UINT64_C(1) << index;
    }
    return text_loan_preferred_slot(sources, local, parameters, op->a, op->callee->arguments);
}

static void remove_external_piece_intervals(Instance *i, int *pieces, const unsigned char *kinds,
                                           const bool *external, Range *ranges) {
    if (!pieces || !external) return;
    for (int j = 1; j < i->slots; ++j) {
        int source = pieces[j];
        if (source && kinds[source] == 1 && external[source]) {
            if (ranges) ranges[source].piece_span = true;
            pieces[j] = 0;
        }
    }
}

/* Validate every dynamic call origin, not just the primary list source.
 * External argument loans need no local owner proof. The Range markings
 * are compile-time facts used by the final view-list home classifier. */
static bool piece_call_origin_homes(Instance *i, const unsigned char *kinds, const bool *external,
                                   const bool *proven, Range *ranges) {
    for (Instruction *op = i->first; op; op = op->next) {
        for (uint64_t bits = piece_result_sources(op); bits; bits &= bits - 1) {
            int source = op->a + (int)__builtin_ctzll(bits);
            if (source <= 0 || source >= i->slots) return false;
            if (kinds[source] == 2 || kinds[source] == 3) {
                if (!proven || !proven[source]) return false;
            } else if (kinds[source] != 1) return false;
        }
    }
    /* Publish the entire proof at once. A failed local origin must not
     * leave an earlier origin marked as native in the fallback path. */
    if (ranges)
        for (Instruction *op = i->first; op; op = op->next)
            for (uint64_t bits = piece_result_sources(op); bits; bits &= bits - 1) {
                int source = op->a + (int)__builtin_ctzll(bits);
                if (kinds[source] == 2 || kinds[source] == 3 ||
                    (external && external[source])) ranges[source].piece_span = true;
            }
    return true;
}

typedef struct TextDropPlan TextDropPlan;
static bool *prove_local_text_views(Instance *fn, int operations, const unsigned char *kinds,
                                    const int *pieces, TextDropPlan *drops);
static bool piece_span_plan(Instance *fn, const unsigned char *kinds, const bool *external, const Storage *layout, int **result);

static uint64_t returned_span_sources(Instruction *op) {
    return text_result_call(op) && op->callee->typed_text_result == TEXT_HOME_SPAN ? text_result_loan_sources(op) : 0;
}

static bool local_piece_join(Instance *i, Instruction *op, const Storage *layout) {
    return layout && op->op == STRING_OP && (op->imm & 255) == JOIN &&
           op->a > 0 && op->a < i->slots && layout[op->a].view_list_home &&
           op->b > 0 && op->b < i->slots && !op->c && !path_indices(op) &&
           op->dst > i->arguments && op->dst < i->slots;
}

static bool read_whole_layout(Instance *i, ArgumentGraph *graph, bool results, bool text_views,
                              bool local_views, unsigned char *layout_kinds, bool *literal_spans, bool dynamic_pieces) {
    uint64_t mask = i->typed_text_arguments;
    if (!mask && !i->typed_text_result && !i->typed_product_text && !results && !local_views) return true;
    const Storage *piece_layout = local_views && literal_spans ? i->storage : NULL;
    if (graph && (results || mask) && !piece_layout) {
        bool span = mask != 0, pieces = false;
        for (Instruction *op = i->first; op; op = op->next) {
            span |= (text_result_call(op) && op->callee->typed_text_result == TEXT_HOME_SPAN) ||
                    piece_result_sources(op) != 0;
            pieces |= view_list_producer(i, op) || piece_result_call(op);
        }
        if (span && pieces) {
            // The graph precedes frame placement. Reuse the exact closed
            // view-list use analysis on an empty proposed frame; external
            // parameter and incoming text-result loans must fit this layout.
            size_t slots = (size_t)i->slots;
            Storage *layout = allocate(slots * sizeof(*layout));
            Range *ranges = allocate(slots * sizeof(*ranges));
            if (view_list_homes(i, ranges, layout)) piece_layout = layout;
        }
    }
    const Storage *join_layout = local_views ? i->storage : piece_layout;
    TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
    TextOrigin *aliases = allocate((size_t)i->slots * sizeof(*aliases));
    TextOrigin *failure_origins = NULL, *static_failure_origins = NULL;
    unsigned char *kinds = allocate((size_t)i->slots);
    for (int j = 0; j < i->slots; ++j) groups[j].parent = aliases[j].parent = j;
    bool whole_owner = !i->tail_slots && !i->tail_loop && !i->resources;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->resource || op->tail || op->op == ENTER_SCOPE || op->op == EXIT_SCOPE ||
            op->op == ACQUIRE || op->op == GROUP_ENTER || op->op == SCHED_OPEN || op->op == UNWIND_DUTIES)
            whole_owner = false;
        if (native_text_transform(i, op) || native_repeat(i, op)) text_origin_link(groups, op->dst, op->a);
        if (whole_binary_text(i, op)) {
            text_origin_link(groups, op->dst, op->a);
            text_origin_link(groups, op->dst, op->b);
        }
        unsigned parts = whole_join_parts(i, op);
        for (unsigned j = 0; j < parts; ++j) text_origin_link(groups, op->dst, op->a + (int)j);
        if (local_piece_join(i, op, join_layout)) text_origin_link(groups, op->dst, op->b);
        if (native_format_shape_words(op))
            for (unsigned j = 0; j < (op->imm & TEXT_PARTS); ++j)
                if (byte_string((unsigned char)op->text[j])) text_origin_link(groups, op->dst, op->a + (int)j);
        uint64_t result_sources = returned_span_sources(op);
        if (text_result_call(op) && op->callee->typed_text_result == TEXT_HOME_SPAN && op->callee->text_result_aliases) {
            if (!result_sources) return false;
            for (uint64_t bits = result_sources; bits; bits &= bits - 1) {
                int source = op->a + (int)__builtin_ctzll(bits);
                if (source >= i->slots) return false;
                text_origin_link(groups, source, op->dst);
            }
        }
        if (candidate_whole_copy(i, op)) {
            text_origin_link(groups, op->a, op->dst);
            text_origin_link(aliases, op->a, op->dst);
        } else if (candidate_text_view(i, op, text_views)) {
            text_origin_link(groups, op->a, op->dst);
            if (text_trim_shape(op) && op->b) text_origin_link(groups, op->a, op->b);
        }
    }
    for (int j = 1; j <= i->arguments; ++j) {
        if (!candidate_text_slot(i, j)) continue;
        text_origin_mark(groups, j);
        aliases[j].defined = true;
        kinds[text_origin_root(aliases, j)] = 1;
    }
    for (Instruction *op = i->first; op; op = op->next) {
        if (local_views && candidate_text_view(i, op, text_views)) text_origin_mark(groups, op->dst);
        if (local_piece_join(i, op, join_layout)) text_origin_mark(groups, op->dst);
        if (graph || local_views)
            for (uint64_t bits = piece_result_sources(op); bits; bits &= bits - 1) {
                int source = op->a + (int)__builtin_ctzll(bits);
                if (!piece_layout || !piece_layout[op->dst].view_list_home || source >= i->slots) return false;
                text_origin_mark(groups, source);
            }
        if (local_views && dynamic_pieces && literal_spans && view_list_producer(i, op) &&
            i->storage[op->dst].view_list_home && op->a > i->arguments)
            text_origin_mark(groups, op->a);
        if (text_result_call(op)) {
            if ((!whole_owner && !(op->callee->typed_text_result == TEXT_HOME_OWNED && !i->tail_slots && !i->tail_loop && !i->pointers)) || op->dst <= i->arguments || op->dst >= i->slots || instruction_output_slots(op) != 1) return false;
            text_origin_mark(groups, op->dst);
        }
        if (product_result_call(op)) {
            int count = op->callee->results;
            if (!whole_owner || op->dst <= i->arguments || count != instruction_output_slots(op) ||
                op->dst >= i->slots || count > i->slots - op->dst) return false;
            for (uint64_t bits = op->callee->typed_product_text; bits; bits &= bits - 1)
                text_origin_mark(groups, op->dst + (int)__builtin_ctzll(bits));
        }
        if (i->typed_product_text && op->op == FINISH && op->a && !op->native_product_forward) {
            if (!whole_owner || op->imm != i->result || op->split_result || op->a >= i->slots ||
                i->results > i->slots - op->a) return false;
            for (uint64_t bits = i->typed_product_text; bits; bits &= bits - 1) {
                int slot = op->a + (int)__builtin_ctzll(bits);
                text_origin_mark(groups, slot);
                aliases[text_origin_root(aliases, slot)].result = true;
            }
        }
        if (i->typed_text_result && op->op == FINISH && op->a) {
            if (!whole_owner || !string(op->imm) || op->split_result || op->a >= i->slots) return false;
            text_origin_mark(groups, op->a);
            aliases[text_origin_root(aliases, op->a)].result = true;
        }
    }
    for (int j = 1; j <= i->arguments; ++j)
        if (text_argument_member(groups, j) && !candidate_text_slot(i, j)) return false;
    unsigned char *literal_origins = piece_layout ?
        literal_text_origins(i, groups, text_views, piece_layout) : NULL;
    bool *external = literal_origins && (graph || dynamic_pieces) ? external_piece_sources(i, text_views, i->typed_text_arguments) : NULL;
    bool graph_piece_loans = false;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE || op->op == DROP) continue;
        if (product_result_call(op)) {
            for (int j = 0; j < op->callee->results; ++j) {
                int slot = op->dst + j;
                bool text = (op->callee->typed_product_text & (UINT64_C(1) << j)) != 0;
                if (text != text_argument_member(groups, slot)) return false;
                if (!text) continue;
                int root = text_origin_root(aliases, slot);
                unsigned char kind = op->callee->typed_product_owned & (UINT64_C(1) << j) ? 2 : 1;
                if (kinds[root] && kinds[root] != kind) return false;
                kinds[root] = kind;
                aliases[slot].defined = true;
            }
        } else if (op->op == CATCH && op->dst && typed_outcome_payload(op) && i->outcome_text_slots) {
            for (int j = 0; j < instruction_output_slots(op); ++j) {
                int slot = op->dst + j;
                if (!text_argument_member(groups, slot)) continue;
                unsigned char kind = i->outcome_text_slots[slot];
                if (kind != OUTCOME_TEXT_STATIC && kind != OUTCOME_TEXT_OWNED) return false;
                int root = text_origin_root(aliases, slot);
                if (kinds[root] && kinds[root] != kind) return false;
                kinds[root] = kind;
                aliases[slot].defined = true;
            }
        } else if (op->op == CATCH && op->dst && i->native_reason_span_slots &&
                   i->native_reason_span_slots[op->dst] && text_argument_member(groups, op->dst)) {
            int root = text_origin_root(aliases, op->dst);
            if (kinds[root] && kinds[root] != 1) return false;
            kinds[root] = 1;
            aliases[op->dst].defined = true;
        } else if (text_argument_range(groups, i->slots, op->dst, instruction_output_slots(op))) {
            if (op->dst <= i->arguments || instruction_output_slots(op) != 1) return false;
            int root = text_origin_root(aliases, op->dst);
            unsigned parts = whole_join_parts(i, op);
            bool binary = whole_binary_text(i, op);
            if (whole_owner && native_text_edit(i, op)) {
                if (kinds[root] != 2) return false;
            } else if (whole_owner && candidate_text_view(i, op, text_views)) {
                unsigned char source = kinds[text_origin_root(aliases, op->a)];
                unsigned char kind = source == 1 ? 1 : source == 2 || source == 3 ? 3 : 0;
                if (!kind || (kinds[root] && kinds[root] != kind)) return false;
                kinds[root] = kind;
            } else if (whole_owner && ((parts && (op->imm & GROW_TEXT)) || (binary && op->op == TEXT_EXTEND) ||
                (native_repeat(i, op) && op->dst == op->a))) {
                if (kinds[root] != 2) return false;
            } else if (!whole_owner || !candidate_whole_copy(i, op)) {
                if (native_repeat(i, op) && (op->imm & REPEAT_OWNED_SOURCE) &&
                    kinds[text_origin_root(aliases, op->a)] != 2) return false;
                uint64_t result_sources = returned_span_sources(op);
                unsigned char result_kind = 1;
                for (uint64_t bits = result_sources; bits; bits &= bits - 1) {
                    int source = op->a + (int)__builtin_ctzll(bits);
                    unsigned char source_kind = kinds[text_origin_root(aliases, source)];
                    if (!source_kind) { result_kind = 0; break; }
                    if (source_kind == 2 || source_kind == 3) result_kind = 3;
                }
                unsigned char kind = (op->op == TEXT || op->op == TEXT16) && !op->target && !op->reasons ? 1 :
                                     whole_owner && result_sources ? result_kind :
                                     text_result_call(op) && (whole_owner || op->callee->typed_text_result == TEXT_HOME_OWNED) ?
                                         ((op->callee->typed_text_result == TEXT_HOME_STATIC || op->callee->typed_text_result == TEXT_HOME_SPAN) ? 1 :
                                          op->callee->typed_text_result == TEXT_HOME_SLICE ? 3 : 2) :
                                     whole_owner && native_format_words(op) && (op->imm >> 16) ? 1 :
                                     whole_owner && (native_text_transform(i, op) || native_repeat(i, op) || native_replace(i, op) || (op->op == INPUT && !op->a && !op->b && !op->c) || typed_scalar_format(op) || native_format_words(op) ||
                                                     (native_format_shape_words(op) && aliases[root].result) || parts ||
                                                     local_piece_join(i, op, join_layout) || (binary && op->op == CONCAT)) ? 2 : 0;
                if (!kind || (kinds[root] && kinds[root] != kind)) return false;
                kinds[root] = kind;
            }
            aliases[op->dst].defined = true;
        }
        int other = op->op == DB_WRITE ? (int)op->imm :
                    op->op == VIEW ? 2 : op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        bool a = text_argument_range(groups, i->slots, op->a, instruction_input_slots(op));
        bool b = text_argument_range(groups, i->slots, op->b, other);
        bool c = text_argument_range(groups, i->slots, op->c, third);
        if (replace_shape(op)) continue;
        if (c) return false;
        if (!a && !b) continue;
        if (whole_owner && literal_origins && view_list_producer(i, op) && piece_layout[op->dst].view_list_home) {
            if (!a || text_origin_literal(groups, literal_origins, op->a)) continue;
            unsigned char source_kind = kinds[text_origin_root(aliases, op->a)];
            if (external && external[op->a] && source_kind == 1) {
                graph_piece_loans |= graph != NULL;
                continue;
            }
            if ((dynamic_pieces || graph) && (source_kind == 2 || source_kind == 3)) {
                graph_piece_loans |= graph != NULL;
                continue;
            }
        }
        if (!a && b && !c && op->op == THREAD_START && text_argument_member(groups, op->b) &&
            !text_argument_member(groups, op->b + 1) && !text_argument_member(groups, op->b + 2)) continue;
        if (!a && b && !c && op->op == TABLE_GET && i->typed_table_arguments && i->storage &&
            native_text_key_table_type(native_table_operation(i->storage, op))) continue;
        if (i->typed_product_text && op->op == FINISH && a && !b && !op->native_product_forward && instruction_input_slots(op) == i->results) {
            for (int j = 0; j < i->results; ++j)
                if (text_argument_member(groups, op->a + j) != ((i->typed_product_text & (UINT64_C(1) << j)) != 0))
                    return false;
            continue;
        }
        if (i->typed_text_result && op->op == FINISH && a && !b && instruction_input_slots(op) == 1) continue;
        if (a && !b && !c && op->op == FAIL && typed_outcome_payload(op) && i->outcome_text_slots) {
            Record *r = record(typed_outcome_payload(op));
            for (int j = 0; j < r->slots; ++j) {
                int slot = op->a + j;
                if (text_argument_member(groups, slot) &&
                    (!string(r->flat[j]) || !i->outcome_text_slots[slot])) return false;
            }
            continue;
        }
        if (whole_owner && a && !b && op->op == FAIL && (op->imm == E_CUSTOM || op->imm == P_CUSTOM) &&
            instruction_input_slots(op) == 1) {
            unsigned char kind=kinds[text_origin_root(aliases, op->a)];
            if ((kind == 2 && whole_reason_slot(i,op,&failure_origins,true)) ||
                (kind == 1 && whole_reason_slot(i,op,&static_failure_origins,false))) continue;
        }
        if (text_predicate_shape(i, op) && instruction_input_slots(op) == 1 && other == 1) continue;
        if (whole_owner && a && !b &&
            (native_format_words(op) || (native_format_shape_words(op) && aliases[text_origin_root(aliases, op->dst)].result))) {
            for (unsigned j = 0; j < (op->imm & TEXT_PARTS); ++j)
                if (text_argument_member(groups, op->a + (int)j) && !byte_string((unsigned char)op->text[j]))
                    return false;
            continue;
        }
        if (whole_owner && local_piece_join(i, op, join_layout) && !a && b && !c) continue;
        if (whole_owner && whole_join_parts(i, op) && a) continue;
        if (whole_owner && whole_binary_text(i, op) && a && b) continue;
        if (whole_owner && (native_text_transform(i, op) || native_repeat(i, op)) && a && !b) continue;
        if (whole_owner && candidate_whole_copy(i, op) && a && !b) continue;
        if (whole_owner && candidate_text_view(i, op, text_views) && a &&
            (text_trim_shape(op) ? (!op->b || b) : !b)) continue;
        if (whole_owner && direct_argument_edge(op) && a && !b && op->callee->typed_text_arguments) {
            if (graph || local_views)
                for (uint64_t bits = piece_result_sources(op); bits; bits &= bits - 1) {
                    int source = op->a + (int)__builtin_ctzll(bits);
                    unsigned char kind = kinds[text_origin_root(aliases, source)];
                    bool literal = literal_origins && text_origin_literal(groups, literal_origins, source);
                    bool caller = external && external[source];
                    if (!kind || (kind == 1 && !literal && !caller)) return false;
                    if (kind != 1 || caller) {
                        if (!graph && !dynamic_pieces) return false;
                        graph_piece_loans |= graph != NULL;
                    }
                }
            int count = instruction_input_slots(op);
            if (op->a <= 0 || op->a >= i->slots || count > i->slots - op->a) return false;
            for (int j = 0; j < count; ++j)
                if (text_argument_member(groups, op->a + j) && !candidate_text_slot(op->callee, j + 1)) return false;
            if (graph) layout_dependency(graph, argument_node(op->callee), layout_node(i));
            continue;
        }
        if (op->op == PARSE_INT && op->b && a && !b && instruction_input_slots(op) == 1) continue;
        if (b || instruction_input_slots(op) != 1) return false;
        if (op->op == LENGTH || text_read_shape(op) || native_trial_text_read(op) || (op->op == COUNT && !op->b && byte_string(instruction_type(op->imm))) ||
            (op->op == PRINT && string((Type)op->imm)) || (op->op == PARSE_INT && !op->b)) continue;
        return false;
    }
    for (int j = i->arguments + 1; j < i->slots; ++j)
        if (text_argument_member(groups, j) &&
            (!aliases[j].defined || !kinds[text_origin_root(aliases, j)])) return false;
    if (i->typed_product_text) {
        bool returned = false;
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->op != FINISH || !op->a) continue;
            if (op->native_product_forward) { returned = true; continue; }
            for (uint64_t bits = i->typed_product_text; bits; bits &= bits - 1) {
                int root = text_origin_root(aliases, op->a + (int)__builtin_ctzll(bits));
                unsigned char kind = i->typed_product_owned & (UINT64_C(1) << __builtin_ctzll(bits)) ? 2 : 1;
                if ((root <= i->arguments && (kind != 1 || !immortal_text_argument_group(i,aliases,root))) || kinds[root] != kind) return false;
            }
            returned = true;
        }
        if (!returned) return false;
        for (Instruction *op = i->first; op; op = op->next) {
            if (!op->dst || op->op == DROP || op->op == IF_TAG || op->op == IF_REASON ||
                op->op >= KEEP_ALIVE || candidate_whole_copy(i, op)) continue;
            for (int j = 0; j < instruction_output_slots(op); ++j) {
                int root = text_origin_root(aliases, op->dst + j);
                if (!aliases[root].result || kinds[root] != 1) continue;
                if (op->op == TEXT || op->op == TEXT16) continue;
                if (product_result_call(op) && ((op->callee->typed_product_text & ~op->callee->typed_product_owned) & (UINT64_C(1) << j))) continue;
                if (text_result_call(op) && op->callee->typed_text_result == TEXT_HOME_STATIC &&
                    !op->callee->text_result_aliases) continue;
                return false; // a borrowed parameter, view or stack buffer is not immortal
            }
        }
    }
    if (i->typed_text_result) {
        bool returned = false;
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->op != FINISH || !op->a) continue;
            int root = text_origin_root(aliases, op->a);
            bool argument = root > 0 && root <= i->arguments && root <= 64 &&
                            i->typed_text_result == TEXT_HOME_SPAN &&
                            (text_result_loan_arguments(i) & (UINT64_C(1) << (root - 1)));
            bool immortal=root > 0 && root <= i->arguments && i->typed_text_result == TEXT_HOME_STATIC &&
                          immortal_text_argument_group(i,aliases,root);
            if ((root <= i->arguments && !argument && !immortal) ||
                kinds[root] != ((i->typed_text_result == TEXT_HOME_STATIC || i->typed_text_result == TEXT_HOME_SPAN) ? 1 :
                                i->typed_text_result == TEXT_HOME_SLICE ? 3 : 2)) return false;
            returned = true;
        }
        if (!returned) return false;
    }
    if (graph) {
        bool loan = graph_piece_loans;
        int operations = 0;
        for (Instruction *op = i->first; op; op = op->next) {
            ++operations;
            loan |= returned_span_sources(op) && kinds[text_origin_root(aliases, op->dst)] == 3;
        }
        if (loan) {
            unsigned char *loans = allocate((size_t)i->slots);
            for (int j = 1; j < i->slots; ++j)
                if (text_argument_member(groups, j)) loans[j] = kinds[text_origin_root(aliases, j)];
            int *pieces = NULL;
            if (graph_piece_loans && (!piece_layout ||
                !piece_span_plan(i, loans, external, piece_layout, &pieces))) return false;
            remove_external_piece_intervals(i, pieces, loans, external, NULL);
            bool *proven = prove_local_text_views(i, operations, loans, pieces, NULL);
            for (Instruction *op = i->first; op; op = op->next)
                if (returned_span_sources(op) && loans[op->dst] == 3 && (!proven || !proven[op->dst])) return false;
            if (pieces)
                for (int j = 1; j < i->slots; ++j)
                    if (pieces[j] && (!proven || !proven[pieces[j]])) return false;
            if (graph_piece_loans && !piece_call_origin_homes(i, loans, external, proven, NULL)) return false;
        }
    }
    if (layout_kinds)
        for (int j = 1; j < i->slots; ++j)
            if (text_argument_member(groups, j)) layout_kinds[j] = kinds[text_origin_root(aliases, j)];
    if (literal_origins && literal_spans)
        for (int j = 1; j < i->slots; ++j)
            literal_spans[j] = text_origin_literal(groups, literal_origins, j);
    return true;
}

static bool format_range_contains(int slot,int first,int count) {
    return first>0 && count>0 && slot>=first && slot-first<count;
}

static bool format_reads_slot(Instruction *op,int slot) {
    if (op->op==IF_TAG || op->op==IF_REASON || op->op==DROP || op->op>=KEEP_ALIVE) return false;
    int bn=op->op==VIEW?2:op->op==DB_WRITE?(int)op->imm:
           op->b&&vector_op(op)?vector_slots(op,2):1;
    int cn=path_indices(op)?(int)path_indices(op):op->c&&vector_op(op)?vector_slots(op,3):1;
    return format_range_contains(slot,op->a,instruction_input_slots(op)) ||
           format_range_contains(slot,op->b,bn) || format_range_contains(slot,op->c,cn);
}

/* A fixed interpolation's literal text arguments must have closed
 * single-use staging chains. No dynamic text layout or generic
 * reference can pin the native result through these inputs. */
static bool format_literal_input(Instance *i,int slot,Instruction *use,size_t *budget) {
    for (unsigned depth=0;depth<MAX_DEPTH;++depth) {
        if (slot<=i->arguments || slot>=i->slots) return false;
        Instruction *definition=NULL;
        for (Instruction *op=i->first;op;op=op->next) {
            if (!*budget) return false;
            --*budget;
            if (op->op!=DROP && op->op!=IF_TAG && op->op!=IF_REASON && op->op<KEEP_ALIVE &&
                format_range_contains(slot,op->dst,instruction_output_slots(op))) {
                if (definition || op->dst!=slot || instruction_output_slots(op)!=1) return false;
                definition=op;
            }
            if (op!=use && format_reads_slot(op,slot)) return false;
        }
        if (!definition || definition->reasons || definition->target ||
            definition->pins || definition->resource || definition->inactive) return false;
        if (definition->op==TEXT) return true;
        if (definition->op!=COPY || !byte_string((Type)definition->imm) ||
            !definition->a || definition->b || definition->c || definition->a==slot) return false;
        slot=definition->a;
        use=definition;
    }
    return false;
}

/* Each produced fixed text buffer may move through single-use text
 * staging slots into another bounded native interpolation, or terminate
 * in a print/length read. Other text inputs in that chain must be known
 * literal staging; no generic consumer can pin this native text group. */
static bool fixed_format_output_chain(Instance *i,Instruction *format,size_t *budget) {
    int slot=format->dst;
    Instruction *definition=format;
    for (unsigned depth=0;depth<MAX_DEPTH;++depth) {
        if (slot<=i->arguments || slot>=i->slots) return false;
        Instruction *use=NULL;
        for (Instruction *op=i->first;op;op=op->next) {
            if (!*budget) return false;
            --*budget;
            if (op==definition) continue;
            if (op->op!=DROP && op->op!=IF_TAG && op->op!=IF_REASON && op->op<KEEP_ALIVE &&
                format_range_contains(slot,op->dst,instruction_output_slots(op))) return false;
            if (!format_reads_slot(op,slot)) continue;
            if (use) return false;
            use=op;
        }
        if (!use) return false;
        if (use->a==slot && !use->b && !use->c) {
            if (use->op==LENGTH || (use->op==PRINT && !(use->imm&END_PRINT) &&
                byte_string(instruction_type(use->imm)))) return true;
            if (use->op==COPY && byte_string((Type)use->imm) && !use->target &&
                !use->reasons && !use->inactive) {
                slot=use->dst;
                definition=use;
                continue;
            }
        }
        if (!native_format_words(use) || !(use->imm>>16) || use->b || use->c ||
            use->a<=0 || instruction_input_slots(use)>i->slots-use->a ||
            !format_range_contains(slot,use->a,instruction_input_slots(use))) return false;
        for (int j=0;j<instruction_input_slots(use);++j) {
            Type part=(unsigned char)use->text[j];
            if (use->a+j==slot) {
                if (!byte_string(part)) return false;
            } else if (format_scalar_list(part)) return false;
            else if (byte_string(part) && !format_literal_input(i,use->a+j,use,budget)) return false;
        }
        slot=use->dst;
        definition=use;
    }
    return false;
}

/* Close the fixed interpolation's native text use chain before allowing
 * a caller-owned scalar list or a local slice into its typed packet. */
static bool fixed_list_format_read(Instance *i,Instruction *format) {
    if (!native_format_words(format) || !(format->imm>>16) ||
        format->dst<=i->arguments || format->dst>=i->slots || format->a<=0 ||
        i->resources || i->needs_cleanup || i->pin_slots || i->tail_slots || i->tail_loop) return false;
    int count=(int)(format->imm&TEXT_PARTS);
    if (!count || count>i->slots-format->a ||
        format_range_contains(format->dst,format->a,count)) return false;
    bool list=false;
    size_t budget=4096;
    for (Instruction *op=i->first;op;op=op->next) {
        if (!budget) return false;
        --budget;
        if (op->resource || op->tail || op->pins || op->op==ACQUIRE ||
            op->op==ENTER_SCOPE || op->op==EXIT_SCOPE || op->op==GROUP_ENTER ||
            op->op==SCHED_OPEN || op->op==UNWIND_DUTIES || inline_call(op) ||
            (op->op==LABEL && expand_loop(op->target))) return false;
    }
    for (int j=0;j<count;++j) {
        Type part=(unsigned char)format->text[j];
        list|=format_scalar_list(part);
        if (byte_string(part) && !format_literal_input(i,format->a+j,format,&budget)) return false;
    }
    return list && fixed_format_output_chain(i,format,&budget);
}

static bool list_read_operation(Instruction *op, int slot) {
    if (op->c && path_indices(op)) return false;
    if (packed_search_list(op) == slot) return true;
    if (op->a != slot || instruction_input_slots(op) != 1) return false;
    if (op->op == LENGTH || op->op == CHECK_INDEX || op->op == PREFETCH || op->op == ITER_BEGIN ||
        op->op == ITER_END || op->op == ITER_LOAD || op->op == ITER_NEXT || op->op == GET) return true;
    Type type = instruction_type(op->imm);
    if (!scalar_list_type(type)) return false;
    if (op->op == PRINT && !(op->imm & END_PRINT)) return true;
    unsigned operation = (unsigned)(op->imm >> 8) & 255;
    return op->op == REDUCE && (operation == SUM || operation == MINIMUM || operation == MAXIMUM) &&
           !op->b && !op->c && (integer(element(type)) || floating(element(type)));
}

/* A dynamic list parameter denotes a call-local pointer/count binding.
 * Rebinding that binding to a subview of a caller-owned source does not
 * write or release the payload. Fixed array parameters and flattened
 * record fields keep their existing representation restrictions. */
static bool rebindable_list_parameter(Instance *i, int slot) {
    if (!candidate_list_slot(i, slot)) return false;
    int remaining = slot - 1;
    for (int j = 0; j < i->function->count; ++j) {
        Type type = i->args[j];
        int width = value_slots(type);
        if (remaining < width)
            return width == 1 && scalar_list_type(type) && !parameter_shape(i, j);
        remaining -= width;
    }
    return false;
}

static bool borrowed_list_copy(Instance *i, Instruction *op) {
    return op->op == COPY && scalar_list_type((Type)op->imm) &&
           (op->a > i->arguments || candidate_list_slot(i, op->a)) && op->a < i->slots &&
           (op->dst > i->arguments || rebindable_list_parameter(i, op->dst)) &&
           op->dst < i->slots && !op->b && !op->c && !op->target && !op->reasons;
}

static bool borrowed_list_view(Instance *i, Instruction *op) {
    return op->op == VIEW && op->slice_plan != SLICE_COPY && scalar_list_type(instruction_type(op->imm)) &&
           (op->a > i->arguments || candidate_list_slot(i, op->a)) &&
           op->a < i->slots && op->dst > i->arguments && op->dst < i->slots &&
           op->b > i->arguments && op->b < i->slots - 1 && !op->c;
}

static bool packed_argument_range(Instance *i, TextOrigin *groups, int first, int count) {
    if (groups) return text_argument_range(groups, i->slots, first, count);
    if (!first || !count) return false;
    if (first < 0 || first >= i->slots || count < 0 || count > i->slots - first) return true;
    return first <= i->arguments && packet_mask_has_range(i->typed_list_arguments, (unsigned)first, (unsigned)count);
}

static Storage *unique_list_result_layout(Instance *i);
static bool unique_list_result_home(const Storage *layout, int slot);

/* An explicit copy of a caller borrow has an independently owned native
 * payload. Prove the new value's closed local use graph before accepting
 * the borrowed parameter ABI; no generic consumer may require a Value
 * for either of these homes. Interprocedural owned-copy edges are solved
 * separately by the native transfer pass. */
static bool read_local_borrowed_clones(Instance *i, TextOrigin *borrowed) {
    TextOrigin *copies = allocate((size_t)i->slots * sizeof(*copies));
    for (int j = 0; j < i->slots; ++j) copies[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (borrowed_list_copy(i, op)) text_origin_link(copies, op->a, op->dst);
    for (Instruction *op = i->first; op; op = op->next)
        if (op->op == CLONE && scalar_list_type((Type)op->imm) &&
            packed_argument_range(i, borrowed, op->a, 1))
            text_origin_mark(copies, op->dst);
    for (Instruction *op = i->first; op; op = op->next)
        if ((op->op == INVOKE || op->op == FINISH || op->op == THREAD_START || op->op == TASK_SPAWN) &&
            (text_argument_range(copies, i->slots, op->a, instruction_input_slots(op)) ||
             text_argument_range(copies, i->slots, op->dst, instruction_output_slots(op))))
            return false;
    // The dedicated typed-outcome proof has already validated these
    // independent owner homes; the argument proof checks their sources.
    if (i->outcome_list_slots) {
        bool closed = true;
        for (int j = 1; j < i->slots; ++j)
            if (text_argument_member(copies, j) && !i->outcome_list_slots[j]) closed = false;
        if (closed) return true;
    }
    Storage *layout = unique_list_result_layout(i);
    if (!layout) return false;
    for (Instruction *op = i->first; op; op = op->next)
        if (op->op == CLONE && scalar_list_type((Type)op->imm) &&
            packed_argument_range(i, borrowed, op->a, 1) &&
            (!(layout[op->a].borrowed_list || layout[op->a].fixed_array) ||
             !unique_list_result_home(layout, op->dst))) return false;
    for (int j = 1; j < i->slots; ++j)
        if (text_argument_member(copies, j) && !layout[j].list_home) return false;
    return true;
}

static bool thread_only_resource_frame(Instance *fn) {
    if (!fn->resources || fn->pointers || fn->has_handlers || fn->external_imports ||
        fn->directives || fn->pin_slots || fn->tail_slots || fn->tail_loop) return false;
    for (Resource *r = fn->resources; r; r = r->next)
        if (!r->record->worker || r->cleanup || r->destroyer_input) return false;
    bool thread = false;
    for (Instruction *op = fn->first; op; op = op->next) {
        thread |= (op->op == THREAD_START && (native_thread_span_packet(op->callee) || native_thread_list_result(op->callee))) ||
                  (op->op == THREAD_JOIN && native_thread_list_result(op->callee)) ||
                  thread_borrow_relay_edge(op);
        if ((op->resource && !op->resource->record->worker) || op->tail || op->pins ||
            inline_call(op) || op->op == PIN || op->op == UNPIN ||
            (op->op == LABEL && expand_loop(op->target)) ||
            op->op == ENTER_SCOPE || op->op == EXIT_SCOPE || op->op == SCHED_OPEN ||
            op->op == GROUP_ENTER || op->op == OPEN_NODES) return false;
    }
    return thread;
}

static bool read_packed_arguments(Instance *i, ArgumentGraph *graph) {
    if (!i->typed_list_arguments) return true;
    bool thread_frame = (i->resources || i->needs_cleanup) && thread_only_resource_frame(i);
    if (((i->resources || i->needs_cleanup) && !thread_frame) || i->pointers || i->tail_loop || i->tail_slots)
        return false;
    bool aliases = false, clones = false;
    for (Instruction *op = i->first; op; op = op->next) {
        if (((op->resource || op->op == ACQUIRE) && !(thread_frame && op->resource && op->resource->record->worker)) ||
            op->tail || op->op == ENTER_SCOPE || op->op == EXIT_SCOPE ||
            op->op == GROUP_ENTER || op->op == SCHED_OPEN || (op->op == UNWIND_DUTIES && !thread_frame)) return false;
        aliases |= borrowed_list_copy(i, op) || borrowed_list_view(i, op);
    }
    TextOrigin *groups = NULL;
    if (aliases) {
        groups = allocate((size_t)i->slots * sizeof(*groups));
        for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
        for (Instruction *op = i->first; op; op = op->next)
            if (borrowed_list_copy(i, op) || borrowed_list_view(i, op))
                text_origin_link(groups, op->dst, op->a);
        for (int j = 1; j <= i->arguments; ++j)
            if (candidate_list_slot(i, j)) {
                text_origin_mark(groups, j);
                groups[j].defined = true;
            }
        for (int j = 1; j <= i->arguments; ++j)
            if (text_argument_member(groups, j) && !candidate_list_slot(i, j)) return false;
    }
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE || op->op == DROP) continue;
        bool a = packed_argument_range(i, groups, op->a, instruction_input_slots(op));
        int other = op->op == DB_WRITE ? (int)op->imm :
                    op->op == VIEW ? 2 : op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        bool b = packed_argument_range(i, groups, op->b, other);
        if (packed_argument_range(i, groups, op->c, third) ||
            (parallel_output_owner(op) && packed_argument_range(i, groups, parallel_output_owner(op), 1))) return false;
        if (op->op == PAR_STORE && i->parallel_output_packet && i->function->parallel &&
            op->dst == i->arguments && candidate_list_slot(i, op->dst) && !a && !b) continue;
        if (packed_argument_range(i, groups, op->dst, instruction_output_slots(op))) {
            if (!groups || (!borrowed_list_copy(i, op) && !borrowed_list_view(i, op)) || !a || b) return false;
            groups[op->dst].defined = true;
            continue;
        }
        if (i->typed_list_borrowed_result && op->op == FINISH) {
            if (!a || b || instruction_input_slots(op) != 1 || op->split_result) return false;
            continue;
        }
        if (!a && !b) continue;
        if (a && !b && fixed_list_format_read(i,op)) {
            for (int j=0;j<instruction_input_slots(op);++j)
                if (packed_argument_range(i,groups,op->a+j,1) && !format_scalar_list((unsigned char)op->text[j]))
                    return false;
            continue;
        }
        if (a && !b && op->op==VIEW && (op->native_slice_result || op->native_slice_argument_copy) && op->slice_plan==SLICE_COPY &&
            instruction_input_slots(op)==1 && scalar_list_type(instruction_type(op->imm))) continue;
        if (a && !b && op->op == CLONE && op->dst > i->arguments && !op->c &&
            instruction_input_slots(op) == 1 && scalar_list_type((Type)op->imm)) {
            clones = true;
            continue;
        }
        if (a && !b && op->op==STACK_ARGS && !op->contract && !(op->imm&PACK_OWNED) &&
            op->spreads && scalar_list_type(instruction_type(op->imm))) {
            // A bounded mixed rest pack copies its spread elements into
            // the caller's own stack array. Reading a typed borrowed
            // argument here neither transfers nor retains its owner.
            unsigned count=stack_count(op->imm);
            if (count>64 || op->a<=0 || op->a>=i->slots || count>(unsigned)(i->slots-op->a)) return false;
            for (unsigned j=0;j<count;++j)
                if (packed_argument_range(i,groups,op->a+(int)j,1) &&
                    !(op->spreads & (UINT64_C(1)<<j))) return false;
            continue;
        }
        bool synchronous_thread = (op->op == THREAD_START && native_thread_span_packet(op->callee)) ||
                                  thread_borrow_relay_edge(op);
        if ((borrowed_argument_edge(op) || parallel_output_owner(op) || synchronous_thread) &&
            a && !b && op->callee->typed_list_arguments) {
            // The ordinary dependency is tracked by the argument graph.
            // Native launch and relay inputs are instead closed by the
            // late real-thread transaction: every such call synchronously
            // copies its borrowed input before the handle can escape.
            if (!graph && !parallel_output_owner(op) && !synchronous_thread) return false;
            int count = instruction_input_slots(op);
            if (op->a <= 0 || op->a >= i->slots || count > i->slots - op->a) return false;
            for (int j = 0; j < count; ++j)
                if (packed_argument_range(i, groups, op->a + j, 1) && !candidate_list_slot(op->callee, j + 1)) return false;
            if (graph) layout_dependency(graph, argument_node(op->callee), layout_node(i));
            continue;
        }
        if (a && b && instruction_input_slots(op) == 1 && other == 1 && packed_comparison(op)) continue;
        if ((a && b) || (a && instruction_input_slots(op) != 1) || (b && other != 1) ||
            !list_read_operation(op, a ? op->a : op->b)) return false;
    }
    if (groups)
        for (int j = i->arguments + 1; j < i->slots; ++j)
            if (text_argument_member(groups, j) && !groups[j].defined) return false;
    return !clones || read_local_borrowed_clones(i, groups);
}

static bool local_list_copy(Instance *i, Instruction *op) {
    return op->op == COPY && scalar_list_type((Type)op->imm) && op->a > i->arguments &&
           op->dst > i->arguments && !op->b && !op->c && !op->target && !op->reasons;
}

static bool read_packed_results(Instance *i, ArgumentGraph *graph, bool incoming) {
    if (!i->typed_list_result && !i->typed_product_lists && !incoming) return true;
    if (i->resources || i->pointers || i->needs_cleanup || i->tail_slots || i->tail_loop) return false;
    TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
    for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->resource || op->tail || op->op == ENTER_SCOPE || op->op == EXIT_SCOPE ||
            op->op == ACQUIRE || op->op == GROUP_ENTER || op->op == SCHED_OPEN || op->op == UNWIND_DUTIES) return false;
        if (local_list_copy(i, op) || (op->op == CLONE && owned_list_producer(op) && op->a && op->dst))
            text_origin_link(groups, op->a, op->dst);
        if (packed_comparison(op)) text_origin_link(groups, op->a, op->b);
        if (packed_extension(op)) text_origin_link(groups, op->a, op->dst);
    }
    for (Instruction *op = i->first; op; op = op->next) {
        if (list_result_call(op)) {
            if (op->dst <= i->arguments || op->dst >= i->slots || instruction_output_slots(op) != 1) return false;
            text_origin_mark(groups, op->dst);
        }
        if (product_result_call(op) && op->callee->typed_product_lists) {
            int count = op->callee->results;
            if (op->dst <= i->arguments || op->dst >= i->slots || count > i->slots - op->dst ||
                count != instruction_output_slots(op)) return false;
            for (uint64_t bits = op->callee->typed_product_lists; bits; bits &= bits - 1)
                text_origin_mark(groups, op->dst + (int)__builtin_ctzll(bits));
        }
        if (i->typed_product_lists && op->op == FINISH && op->a) {
            if (op->imm != i->result || op->split_result || op->a <= i->arguments || op->a >= i->slots ||
                i->results > i->slots - op->a) return false;
            for (uint64_t bits = i->typed_product_lists; bits; bits &= bits - 1)
                text_origin_mark(groups, op->a + (int)__builtin_ctzll(bits));
        }
        if (i->typed_list_result && op->op == FINISH && op->a) {
            if (!scalar_list_type((Type)op->imm) || op->split_result || op->a <= i->arguments || op->a >= i->slots) return false;
            text_origin_mark(groups, op->a);
        }
    }
    for (int j = 1; j <= i->arguments; ++j)
        if (text_argument_member(groups, j)) return false;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE || op->op == DROP) continue;
        bool dst = text_argument_range(groups, i->slots, op->dst, instruction_output_slots(op));
        bool a = text_argument_range(groups, i->slots, op->a, instruction_input_slots(op));
        int other = op->op == DB_WRITE ? (int)op->imm :
                    op->op == VIEW ? 2 : op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        bool b = text_argument_range(groups, i->slots, op->b, other);
        if (text_argument_range(groups, i->slots, op->c, third)) return false;
        bool clone = op->op == CLONE && owned_list_producer(op);
        if (product_result_call(op)) {
            for (int j = 0; j < op->callee->results; ++j) {
                int slot = op->dst + j;
                bool list = (op->callee->typed_product_lists & (UINT64_C(1) << j)) != 0;
                if (list != text_argument_member(groups, slot)) return false;
                if (list) {
                    groups[slot].defined = true;
                    groups[text_origin_root(groups, slot)].result = true;
                }
            }
        } else if (dst) {
            if (instruction_output_slots(op) != 1 || op->dst <= i->arguments) return false;
            if (owned_list_producer(op) || list_result_call(op) || local_list_copy(i, op)) {
                groups[op->dst].defined = true;
                if (!local_list_copy(i, op)) groups[text_origin_root(groups, op->dst)].result = true;
            } else if (!list_preserving_mutation(op)) return false;
        }
        if (!a && !b) continue;
        if (i->typed_product_lists && op->op == FINISH && a && !b && instruction_input_slots(op) == i->results) {
            for (int j = 0; j < i->results; ++j)
                if (text_argument_member(groups, op->a + j) != ((i->typed_product_lists & (UINT64_C(1) << j)) != 0))
                    return false;
            continue;
        }
        if (i->typed_list_result && op->op == FINISH && a && !b && instruction_input_slots(op) == 1) continue;
        if ((local_list_copy(i, op) || clone || packed_extension(op) ||
             (op->native_slice_result && op->slice_plan==SLICE_COPY)) && dst && a && !b) continue;
        // The source is a typed result and the slice is an independent
        // local layout. The post-flow snapshot proof must succeed before
        // this provisional edge can be retained.
        if (a && !b && !dst && op->op==VIEW && op->native_slice_call_source &&
            instruction_input_slots(op)==1 && scalar_list_type(instruction_type(op->imm))) continue;
        if (packed_comparison(op) && a && b) continue;
        if ((direct_argument_edge(op) || parallel_output_owner(op)) && a && !b && op->callee->typed_list_arguments) {
            if (!graph && !parallel_output_owner(op)) return false;
            int count = instruction_input_slots(op);
            if (op->a <= 0 || op->a >= i->slots || count > i->slots - op->a) return false;
            for (int j = 0; j < count; ++j)
                if (text_argument_member(groups, op->a + j) && !candidate_list_slot(op->callee, j + 1)) return false;
            if (graph) layout_dependency(graph, argument_node(op->callee), layout_node(i));
            continue;
        }
        int mutated = packed_mutation_list(op);
        if (mutated && text_argument_member(groups, mutated) && !(a && b)) continue;
        if ((a && b) || (a && instruction_input_slots(op) != 1) || (b && other != 1) ||
            !list_read_operation(op, a ? op->a : op->b)) return false;
    }
    for (int j = i->arguments + 1; j < i->slots; ++j)
        if (text_argument_member(groups, j) &&
            (!groups[j].defined || !groups[text_origin_root(groups, j)].result)) return false;
    return true;
}

static TextOrigin *packed_argument_origins(Instance *i) {
    if (i->pointers || i->resources) return NULL;
    TextOrigin *origins = allocate((size_t)i->slots * sizeof(*origins));
    for (int j = 0; j < i->slots; ++j) origins[j].parent = j;
    for (int j = 1; j <= i->arguments; ++j) {
        if (candidate_list_slot(i, j)) origins[j].defined = origins[j].whole = true;
        else origins[j].blocked = true;
    }
    for (Instruction *op = i->first; op; op = op->next) {
        if (!op->dst || op->op == DROP || op->op >= KEEP_ALIVE) continue;
        TextOrigin *dst = origins + op->dst;
        Type type = instruction_type(op->imm);
        bool list = scalar_list_type(type);
        if (op->op == COPY && list && op->a && !op->b && !op->c && !op->target && !op->reasons) {
            dst->defined = true;
            text_origin_link(origins, op->a, op->dst);
        } else if (op->op == VIEW && list) {
            dst->defined = true;
            if (op->slice_plan==SLICE_COPY) dst->whole=true;
            else text_origin_link(origins, op->a, op->dst);
        } else if (product_result_call(op)) {
            for (int j = 0; j < op->callee->results; ++j) {
                if (op->callee->typed_product_lists & (UINT64_C(1) << j))
                    dst[j].defined = dst[j].whole = dst[j].result = true;
                else dst[j].blocked = true;
            }
        } else if (list_result_call(op)) {
            dst->defined = dst->whole = dst->result = true;
        } else if (list && !op->contract &&
                   (op->op == NEW_LIST || op->op == CLONE ||
                    (op->op == STACK_ARGS && !(op->imm & PACK_OWNED)) ||
                    (op->op == ARRAY_STORAGE && (!(op->imm & PACK_LAZY) || op->native_lazy_fixed)))) {
            dst->defined = dst->whole = true;
        } else if (list_preserving_mutation(op)) {
            continue;
        } else {
            int count = instruction_output_slots(op);
            for (int j = 0; j < count; ++j) dst[j].blocked = true;
        }
    }
    text_origin_finish(origins, i->slots);
    return origins;
}

// Only exact fixed-array parameters whose stride is statically known can
// omit their length word. The checked call edge enforces their length before
// entering this ABI. Subviews of the parameter's home still need a span.
static void select_fixed_parameters(Instance *i) {
    i->typed_fixed_arguments = 0;
    if (!i->typed_list_arguments || i->directives) return;
    int slot = 0;
    for (int j = 0; j < i->function->count; ++j) {
        int width = value_slots(i->args[j]);
        if (width == 1 && typed_list_argument(i, slot) && parameter_shape(i, j)) {
            bool span = false;
            for (Instruction *op = i->first; op; op = op->next)
                if (op->op == VIEW && op->a == slot + 1) {
                    span = true;
                    break;
                }
            if (!span) i->typed_fixed_arguments |= UINT64_C(1) << slot;
        }
        slot += width;
    }
}

static uint32_t fixed_parameter_count(Instance *i, int slot) {
    if (!typed_fixed_argument(i, slot)) return 0;
    for (int j = 0; j < i->function->count; ++j) {
        int width = value_slots(i->args[j]);
        if (slot < width) {
            if (slot || width != 1) fatal("invalid fixed-array parameter slot");
            return parameter_shape(i, j);
        }
        slot -= width;
    }
    fatal("missing fixed-array parameter");
}

static bool frame_argument_types(Instance *i) {
    i->typed_text_arguments = i->typed_list_arguments = 0;
    if (i->arguments > MAX_ARGS) return false;
    int slots = 0;
    uint64_t whole = 0, lists = 0;
    for (int j = 0; j < i->function->count; ++j) {
        Type type = i->args[j];
        if (abi_scalar(type)) {
            ++slots;
            continue;
        }
        if (string(type) && slots < 64 && !i->resources && !i->needs_cleanup) {
            whole |= UINT64_C(1) << slots++;
            continue;
        }
        if (scalar_list_type(type) && slots < 64 && !i->resources && !i->needs_cleanup) {
            lists |= UINT64_C(1) << slots++;
            continue;
        }
        Record *r = native_packet_record(type);
        if (managed_packet_record(r) && !i->resources && !i->needs_cleanup) {
            if (r->slots > 64 - slots) return false;
            for (int k = 0; k < r->slots; ++k, ++slots) {
                Type leaf = r->flat[k];
                PacketLeafKind kind = string(leaf) ? PACKET_TEXT : scalar_list_type(leaf) ? PACKET_LIST : PACKET_SCALAR;
                if (kind == PACKET_SCALAR && !abi_scalar(leaf)) return false;
                if (!packet_add_leaf(&whole, &lists, (unsigned)slots, kind)) return false;
            }
            continue;
        }
        r = record(type);
        if (!r || !plain_result(type) || r->has_subclass || r->bytes > 16) return false;
        slots += r->slots;
    }
    if (slots != i->arguments) return false;
    i->typed_text_arguments = whole;
    i->typed_list_arguments = lists;
    return true;
}

static TextOrigin *text_origins(Instance *i, bool text_views) {
    if (i->pointers || i->resources) return NULL;
    TextOrigin *origins = allocate((size_t)i->slots * sizeof(*origins));
    for (int j = 0; j < i->slots; ++j) origins[j].parent = j;
    for (int j = 1; j <= i->arguments; ++j) {
        if (candidate_text_slot(i, j)) origins[j].defined = origins[j].whole = true;
        else origins[j].blocked = true;
    }
    for (Instruction *op = i->first; op; op = op->next) {
        if (!op->dst || op->op == DROP || op->op >= KEEP_ALIVE || native_text_edit(i, op)) continue;
        TextOrigin *dst = origins + op->dst;
        if (text_alias_shape(op)) {
            dst->defined = true;
            text_origin_link(origins, op->a, op->dst);
        } else if (text_trim_shape(op) || (op->op == VIEW && string(instruction_type(op->imm)) &&
                   text_views)) {
            dst->defined = true;
            text_origin_link(origins, op->a, op->dst);
        } else if (product_result_call(op)) {
            for (int j = 0; j < op->callee->results; ++j) {
                if (op->callee->typed_product_text & (UINT64_C(1) << j))
                    dst[j].defined = dst[j].whole = dst[j].result = true;
                else dst[j].blocked = true;
            }
        } else if (text_result_call(op)) {
            dst->defined = dst->whole = dst->result = true;
        } else if (op->op == TEXT || op->op == TEXT16 || native_text_transform(i, op) || native_repeat(i, op) || native_replace(i, op) ||
                   (op->op == INPUT && !op->a && !op->b && !op->c) || typed_scalar_format(op) || native_format_shape_words(op) ||
                   (op->op == CONCAT && !op->imm && !op->c) ||
                   whole_binary_text(i, op) || whole_join_parts(i, op)) {
            dst->defined = dst->whole = true;
        } else {
            int count = instruction_output_slots(op);
            for (int j = 0; j < count; ++j) dst[j].blocked = true;
        }
    }
    text_origin_finish(origins, i->slots);
    return origins;
}

typedef struct {
    int destination, next;
} TextShapeEdge;

static bool text_shape_copy(Instruction *op) {
    return text_alias_shape(op) && op->dst;
}

static bool *text_span_shapes(Instance *i, bool include_views, Range *ranges) {
    bool any = i->typed_text_spans != 0, views = false;
    unsigned copies = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        if (text_view_shape(op) &&
            (include_views || (ranges && ranges[op->dst].text_view && !ranges[op->dst].text_slice))) views = any = true;
        if (text_result_call(op) && (op->callee->typed_text_result == TEXT_HOME_SPAN ||
            (include_views && op->callee->typed_text_result == TEXT_HOME_SLICE))) any = true;
        if (text_shape_copy(op)) ++copies;
    }
    if (!any) return NULL;
    size_t slots = (size_t)i->slots;
    bool *spans = allocate(slots * sizeof(*spans));
    int *heads = allocate(slots * sizeof(*heads));
    int *queue = allocate(slots * sizeof(*queue));
    TextShapeEdge *edges = allocate(((size_t)copies + 1) * sizeof(*edges));
    size_t begin = 0, end = 0;
    unsigned edge = 0;
    for (int j = 1; j <= i->arguments; ++j)
        if (typed_text_span_argument(i, j - 1)) {
            spans[j] = true;
            queue[end++] = j;
        }
    for (Instruction *op = i->first; op; op = op->next) {
        if (text_shape_copy(op)) {
            edges[++edge] = (TextShapeEdge){op->dst, heads[op->a]};
            heads[op->a] = (int)edge;
        } else if (((text_result_call(op) && (op->callee->typed_text_result == TEXT_HOME_SPAN ||
                     (include_views && op->callee->typed_text_result == TEXT_HOME_SLICE))) ||
                    (views && text_view_shape(op) &&
                     (include_views ||
                      (ranges && ranges[op->dst].text_view && !ranges[op->dst].text_slice)))) && !spans[op->dst]) {
            spans[op->dst] = true;
            queue[end++] = op->dst;
        }
    }
    while (begin < end) {
        int source = queue[begin++];
        for (int n = heads[source]; n; n = edges[n].next) {
            int destination = edges[n].destination;
            if (!spans[destination]) {
                spans[destination] = true;
                queue[end++] = destination;
            }
        }
    }
    return spans;
}

static void select_text_spans(Program *p) {
    bool any = false;
    for (Instance *i = p->instances; i; i = i->next) {
        i->typed_text_spans = 0;
        any |= i->typed_text_arguments != 0;
    }
    if (!any) return;
    size_t capacity = (size_t)p->instance_count, count = 0;
    unsigned *ordinals = allocate(capacity * sizeof(*ordinals));
    size_t *incoming = allocate(capacity * sizeof(*incoming));
    Instance **queue = allocate(capacity * sizeof(*queue));
    for (Instance *i = p->instances; i; i = i->next) {
        if (count >= capacity) fatal("invalid borrowed text shape graph");
        ordinals[count] = i->ordinal;
        i->ordinal = (unsigned)count++;
    }
    for (Instance *i = p->instances; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next)
            if (direct_argument_edge(op) && op->callee->typed_text_arguments) ++incoming[op->callee->ordinal];
    size_t begin = 0, end = 0;
    for (Instance *i = p->instances; i; i = i->next)
        if (!incoming[i->ordinal]) queue[end++] = i;
    while (begin < end) {
        Instance *i = queue[begin++];
        bool *spans = NULL;
        bool inspected = false;
        for (Instruction *op = i->first; op; op = op->next) {
            if (!direct_argument_edge(op) || !op->callee->typed_text_arguments) continue;
            if (!inspected) {
                spans = text_span_shapes(i, true, NULL);
                inspected = true;
            }
            Instance *callee = op->callee;
            uint64_t mask = callee->typed_text_arguments;
            while (spans && mask) {
                unsigned j = (unsigned)__builtin_ctzll(mask);
                mask &= mask - 1;
                if (spans[op->a + j]) callee->typed_text_spans |= UINT64_C(1) << j;
            }
            if (!--incoming[callee->ordinal]) queue[end++] = callee;
        }
    }
    for (Instance *i = p->instances; i; i = i->next) {
        if (incoming[i->ordinal]) i->typed_text_spans = i->typed_text_arguments;
        i->ordinal = ordinals[i->ordinal];
    }
}

static bool argument_frame(Instance *i) {
    Function *f = i->function;
    if ((!i->arguments && !i->typed_text_result && !i->typed_list_result && !i->typed_piece_result && !typed_product_result_mask(i)) || i->compact_call || i->scalar_locals || i->exported || i->external_variant || i->entry_dispatch ||
        i->thread_entry || i->profile || i->pointers || i->recursive || i->tail_loop || i->tail_slots ||
        i->receiver_result || f->receiver || f->test || !frame_argument_types(i)) return false;
    // Inline bodies do not need a callable result packet, but their
    // read-only native scalar list parameters still participate in the
    // closed argument graph. The exact same read/escape proof below
    // must succeed before an outer caller can borrow through expansion.
    if (f->inlining == INLINE_CALL &&
        (!i->typed_list_arguments || i->typed_text_arguments || i->typed_list_result ||
         typed_product_result_mask(i) || i->resources || i->needs_cleanup ||
         !(abi_scalar(i->result) || i->result == VOID || i->result == NEVER))) return false;
    if (i->typed_text_arguments || i->typed_list_arguments || i->typed_text_result || i->typed_list_result || i->typed_piece_result || typed_product_result_mask(i) || i->resources || i->needs_cleanup || i->arrays || i->has_handlers ||
        f->stack || f->heap || f->recursion) return true;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op == LABEL || op->op == JUMP || op->op == CHECK_SCOPE || op->op == FINISH ||
            (op->op == COPY && plain_result(op->imm))) continue;
        if (!direct(op)) return true;
    }
    return false;
}

static bool mixed_argument_program(Program *p) {
    for (Instance *i = p->instances; i; i = i->next) {
        // Test reachability is finalized after this ABI transaction.
        // Its pending direct callees must not be mistaken for a wholly
        // scalar image just because they are not yet marked retained.
        if (!i->retained && !p->testing && !p->coverage) continue;
        if (typed_outcome_body(i)) return true;
        Type result = unit_storage(i->result);
        if (result != VOID && result != NEVER && result != ATOMIC_REF && !abi_scalar(result)) return true;
        for (int j = 0; j < i->function->count; ++j) {
            Type type = unit_storage(i->args[j]);
            if (type != ATOMIC_REF && !abi_scalar(type)) return true;
        }
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->op >= KEEP_ALIVE) continue;
            switch (op->op) {
            case INPUT_INT: case LABEL: case JUMP: case IF_COMPARE: case IF_TRUE: case IF_FALSE: case CHECK_SCOPE:
            case TEXT: case DROP: case PRINT: case FAIL: case ATOMIC_ADDRESS: case ATOMIC_OP:
            case CONSTANT: case COPY: case MATH: case COMPARE: case CONVERT: case INTRINSIC: case FINISH: case INVOKE:
                break;
            default: return true;
            }
        }
    }
    return false;
}

static void choose_typed_layouts(Program *p, bool results, bool text_views) {
    bool any = false, any_text = false;
    for (Instance *i = p->instances; i; i = i->next) {
        i->compact_visit = 0;
        i->typed_text_arguments = i->typed_list_arguments = i->typed_text_spans = i->typed_fixed_arguments = 0;
        if (!results) {
            i->typed_text_result = TEXT_HOME_VALUE;
            i->typed_list_result = false;
        }
        i->typed_arguments = i != p->main && argument_frame(i);
        if (!i->typed_arguments) {
            i->typed_text_arguments = i->typed_list_arguments = i->typed_text_spans = i->typed_fixed_arguments = 0;
            i->typed_text_result = TEXT_HOME_VALUE;
            i->typed_list_result = false;
        }
        any |= i->typed_arguments;
        any_text |= i->typed_text_arguments != 0 || i->typed_list_arguments != 0 || i->typed_text_result || i->typed_list_result || i->typed_piece_result || typed_product_result_mask(i);
    }
    if (!any) return;
    unsigned count = 0;
    ArgumentGraph graph = {0};
    unsigned *ordinals = NULL;
    size_t *queue = NULL;
    if (any_text) {
        graph.layouts = allocate(2 * (size_t)p->instance_count * sizeof(*graph.layouts));
        ordinals = allocate((size_t)p->instance_count * sizeof(*ordinals));
        queue = allocate(2 * (size_t)p->instance_count * sizeof(*queue));
        for (Instance *i = p->instances; i; i = i->next) {
            if (count >= (unsigned)p->instance_count) fatal("invalid typed argument graph");
            ordinals[count] = i->ordinal;
            i->ordinal = count++;
            for (Instruction *op = i->first; op; op = op->next)
                if (borrowed_argument_edge(op) && (op->callee->typed_text_arguments || op->callee->typed_list_arguments || op->callee->typed_text_result || op->callee->typed_list_result || op->callee->typed_piece_result || typed_product_result_mask(op->callee))) ++graph.capacity;
        }
        size_t own = 2 * (size_t)count + 1;
        if (own > SIZE_MAX / sizeof(*graph.edges) ||
            graph.capacity > (SIZE_MAX / sizeof(*graph.edges) - own) / 8) fatal("typed argument graph is too large");
        graph.capacity = 8 * graph.capacity + own;
        graph.edges = allocate(graph.capacity * sizeof(*graph.edges));
        graph.edge_count = 1;
        for (Instance *i = p->instances; i; i = i->next) {
            bool incoming = false, incoming_lists = false;
            if (i->typed_text_arguments || i->typed_list_arguments || i->typed_text_result || i->typed_list_result || i->typed_piece_result || typed_product_result_mask(i)) {
                layout_dependency(&graph, layout_node(i), argument_node(i));
                layout_dependency(&graph, argument_node(i), layout_node(i));
            }
            for (Instruction *op = i->first; op; op = op->next) {
                if (!text_result_call(op) && !list_result_call(op) && !piece_result_call(op) && !product_result_call(op)) continue;
                incoming |= text_result_call(op) || piece_result_call(op) || product_result_call(op);
                incoming_lists |= list_result_call(op) || (product_result_call(op) && op->callee->typed_product_lists);
                layout_dependency(&graph, layout_node(i), argument_node(op->callee));
                layout_dependency(&graph, argument_node(op->callee), layout_node(i));
            }
            graph.layouts[layout_node(i)].enabled = read_whole_layout(i, &graph, incoming, text_views, false, NULL, NULL, false) && read_packed_arguments(i, &graph) &&
                                                    read_packed_results(i, &graph, incoming_lists);
        }
    }
    for (Instance *i = p->instances; i; i = i->next) {
        TextOrigin *origins = NULL, *packed = NULL;
        bool inspected = false, packed_inspected = false;
        for (Resource *r = i->resources; r; r = r->next)
            if (r->cleanup) r->cleanup->typed_arguments = false;
        for (Instruction *op = i->first; op; op = op->next) {
            if (borrowed_argument_edge(op)) {
                Instance *callee = op->callee;
                callee->compact_visit = 3;
                if (callee->typed_list_arguments) {
                    if (!packed_inspected) {
                        packed = packed_argument_origins(i);
                        packed_inspected = true;
                    }
                    uint64_t lists = callee->typed_list_arguments;
                    bool borrowed = false, returned = false;
                    while (lists) {
                        unsigned j = (unsigned)__builtin_ctzll(lists);
                        lists &= lists - 1;
                        int slot = op->a + (int)j;
                        if (!packed || !text_origin_whole(packed, slot)) callee->typed_arguments = false;
                        else {
                            int root = text_origin_root(packed, slot);
                            borrowed |= root <= i->arguments;
                            returned |= packed[root].result;
                        }
                    }
                    if (borrowed) argument_dependency(&graph, i, callee);
                    if (returned) layout_dependency(&graph, layout_node(i), argument_node(callee));
                }
                if (callee->typed_text_arguments) {
                    if (!inspected) {
                        origins = text_origins(i, text_views);
                        inspected = true;
                    }
                    uint64_t whole = callee->typed_text_arguments;
                    bool borrowed = false, returned = false;
                    while (whole) {
                        unsigned j = (unsigned)__builtin_ctzll(whole);
                        whole &= whole - 1;
                        int slot = op->a + (int)j;
                        if (!origins || !text_origin_whole(origins, slot)) callee->typed_arguments = false;
                        else {
                            int root = text_origin_root(origins, slot);
                            borrowed |= root <= i->arguments;
                            returned |= origins[root].result;
                        }
                    }
                    if (borrowed) argument_dependency(&graph, i, callee);
                    if (returned) layout_dependency(&graph, layout_node(i), argument_node(callee));
                }
                continue;
            }
            for (size_t j = 0; j < target_count(op); ++j) target_at(op, j)->typed_arguments = false;
        }
    }
    if (graph.layouts) {
        for (Instance *i = p->instances; i; i = i->next)
            graph.layouts[argument_node(i)].enabled = i->typed_arguments && i->compact_visit == 3;
        close_argument_layouts(graph.layouts, graph.edges, 2 * (size_t)count, queue);
    }
    for (Instance *i = p->instances; i; i = i->next) {
        if (graph.layouts) {
            i->typed_arguments = graph.layouts[argument_node(i)].enabled;
            i->ordinal = ordinals[i->ordinal];
        } else i->typed_arguments &= i->compact_visit == 3;
        if (!i->typed_arguments) {
            i->typed_text_arguments = i->typed_list_arguments = i->typed_text_spans = i->typed_fixed_arguments = 0;
            i->typed_text_result = TEXT_HOME_VALUE;
            i->typed_list_result = false;
        }
    }
}

static bool task_word_leaf(Type type) {
    return abi_scalar(unit_storage(type));
}

static bool task_word_type(Type type) {
    return task_word_leaf(type) || product_packet_record(type, task_word_leaf) != NULL;
}

static uint64_t worker_text_mask(Instance *i) {
    uint64_t mask = 0;
    if (i->arguments > 64) return 0;
    for (int j = 0; j < i->arguments; ++j) {
        Type type = packet_argument_type(i, j);
        if (string(type) && !text_view_type(type)) mask |= UINT64_C(1) << j;
    }
    return mask;
}

static bool scalar_task_worker(Instance *i, bool pending_test, bool owning, bool allow_text) {
    Function *f = i->function;
    bool native_duties = i->diagnostic_stride || i->diagnostic_scope_stride;
    for (Resource *r = i->resources; r; r = r->next)
        if (!r->record->task &&
            !(r->record->worker && thread_native_diagnostics(r->record->worker)) &&
            (!r->record->destroyers || r->record->worker || r->record->callable || r->destroyer_input))
            native_duties = false;
    bool text_result = allow_text && whole_text_return(i);
    bool self_loop = i->tail_loop && typed_outcome_body(i) && !worker_text_mask(i) &&
                     !text_result && !i->tail_slots;
    bool siblings = i->tail_outcomes && !worker_text_mask(i) && !text_result;
    // Each spawned recursive worker owns an independently guarded frame.
    // Native diagnostic boundaries already carry the full failure packet.
    bool recursive_words = typed_outcome_body(i) && !worker_text_mask(i) && !text_result &&
                           !i->tail_loop && !i->tail_slots;
    if (owning && (!text_result || worker_text_mask(i))) return false;
    if ((!i->retained && !pending_test) || i->exported || i->external_variant || i->entry_dispatch || i->thread_entry || i->profile ||
        i->pointers || ((i->resources || i->needs_cleanup) && !native_duties) || i->arrays || i->scalar_locals || ((i->recursive || i->tail_loop) && !self_loop && !siblings && !recursive_words) ||
        (i->tail_slots && !siblings) || i->receiver_result || f->receiver || f->test || f->inlining == INLINE_CALL ||
        i->arguments > MAX_ARGS || i->results < 1 || i->results > TASK_MAX_WORD_CELLS ||
        (i->result != VOID && i->result != NEVER && !task_word_type(i->result) && !text_result) ||
        value_slots(i->result) != i->results || (i->results > 1 && typed_outcome_body(i)))
        return false;
    int slots = 0;
    for (int j = 0; j < f->count; ++j) {
        Type type = i->args[j];
        bool text = allow_text && !f->params[j].copy && string(type) && !text_view_type(type);
        if (f->params[j].shape || f->params[j].reference || (!text && !task_word_type(type))) return false;
        slots += value_slots(i->args[j]);
    }
    if (slots != i->arguments) return false;
    // A declared success type does not require a reachable success
    // path: a worker that always raises a typed outcome still uses its
    // declared native result packet, with the inactive success unread.
    bool result = i->result == NEVER || typed_outcome_return(i);
    for (Instruction *op = i->first; op; op = op->next) {
        if ((self_loop || siblings) && op->op == FINISH && op->tail == TAIL_RESULT) continue;
        if (op->pins || (op->tail && !(self_loop && op->tail == TAIL_LOOP && op->callee == i) &&
            !(siblings && op->tail == TAIL_CALL && op->callee->tail_outcomes == i->tail_outcomes)) ||
            (self_loop && op->callee == i && op->tail != TAIL_LOOP) ||
            inline_call(op) || op->op == PIN || op->op == UNPIN || op->op == ARRAY_STORAGE ||
            (op->op == LABEL && expand_loop(op->target))) return false;
        if (op->op == FINISH && i->result == NEVER) return false;
        if (op->op == FINISH && !op->a && i->result == VOID) result = true;
        if (op->op == FINISH && op->a) {
            if (op->split_result || value_slots(op->imm) != i->results ||
                (text_result ? !string(op->imm) || text_view_type(op->imm) :
                 !task_word_type(op->imm) || (i->results == 1 && !direct(op)))) return false;
            result = true;
        }
    }
    if (result) {
        uint64_t text = worker_text_mask(i);
        if (text || text_result) {
            uint64_t previous = i->typed_text_arguments, immortal = i->immortal_text_arguments;
            unsigned char previous_result = i->typed_text_result;
            bool typed = i->typed_arguments;
            i->typed_text_arguments = i->immortal_text_arguments = text;
            i->typed_arguments = true;
            if (text_result) {
                if (owning) i->typed_text_result = TEXT_HOME_OWNED;
                else {
                    TextOrigin *groups = NULL;
                    unsigned char *kinds = caller_literal_origins(i, &groups, false, false);
                    result = kinds != NULL;
                    for (Instruction *op = i->first; result && op; op = op->next)
                        if (op->op == FINISH && op->a)
                            result = text_origin_literal(groups, kinds, op->a);
                    i->typed_text_result = TEXT_HOME_STATIC;
                }
            }
            result = result && read_whole_layout(i, NULL, false, false, false, NULL, NULL, false);
            i->typed_text_arguments = previous;
            i->immortal_text_arguments = immortal;
            i->typed_text_result = previous_result;
            i->typed_arguments = typed;
        }
    }
    return result;
}

static void reset_argument_storage(Instance *i) {
    if (!i->storage) return;
    i->storage = NULL;
    i->saved = i->frame_bytes = i->full_slots = i->whole_slots = i->unique_whole_slots = i->static_text_slots =
        i->borrowed_span_words = i->packed_slots = i->view_list_slots = i->unique_packed_slots = i->header_list_slots = i->nested_list_slots = i->owned_text_table_slots = i->call_stack_bytes = 0;
    i->reads_cpu = 0;
}

typedef enum { TASK_REASON_NONE = 2, TASK_REASON_STATIC, TASK_REASON_OWNED } TaskReasonStorage;

static TextOrigin *reason_origins(Instance *i, bool owned) {
    TextOrigin *origins = allocate((size_t)i->slots * sizeof(*origins));
    for (int j = 0; j < i->slots; ++j) origins[j].parent = j;
    for (int j=1;j<=i->arguments;++j) {
        if (immortal_text_argument(i,j) && byte_string(packet_argument_type(i,j-1)))
            origins[j].defined=origins[j].whole=true;
        else origins[j].blocked=true;
    }
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->writes_receiver && op->a > 0) {
            int count = instruction_input_slots(op);
            if (op->a >= i->slots || count < 0 || count > i->slots - op->a)
                fatal("invalid task reason receiver range");
            for (int j = 0; j < count; ++j) origins[op->a + j].blocked = true;
        }
        if (!op->dst || op->op == DROP || op->op >= KEEP_ALIVE) continue;
        if (op->dst < 0 || op->dst >= i->slots) fatal("invalid task reason destination");
        TextOrigin *dst = origins + op->dst;
        if (op->op == COPY && byte_string((Type)op->imm) && text_alias_shape(op)) {
            dst->defined = true;
            text_origin_link(origins, op->a, op->dst);
        } else if (op->op == TEXT || (owned && (intrinsically_owned_text(op) ||
                   (text_result_call(op) && op->callee->typed_text_result == TEXT_HOME_OWNED))))
            dst->defined = dst->whole = true;
        else if (owned && text_growth_shape(op)) dst->defined = true;
        else {
            int count = instruction_output_slots(op);
            if (count < 0 || count > i->slots - op->dst) fatal("invalid task reason output range");
            for (int j = 0; j < count; ++j) dst[j].blocked = true;
        }
    }
    text_origin_finish(origins, i->slots);
    return origins;
}

static bool whole_reason_slot(Instance *i, Instruction *op, TextOrigin **origins, bool owned) {
    if (op->a <= 0 || op->a >= i->slots || i->pointers || i->resources || i->needs_cleanup ||
        i->receiver_result || i->function->receiver || i->directives || i->external_imports) return false;
    if (!*origins) *origins = reason_origins(i, owned);
    return text_origin_whole(*origins, op->a);
}

static TaskReasonStorage task_custom_reasons(Instance *i, unsigned depth) {
    enum { VISITING = 1 };
    unsigned custom = (1u << E_CUSTOM) | (1u << P_CUSTOM);
    if (!i || depth >= MAX_DEPTH || i->compact_visit == VISITING) return TASK_REASON_OWNED;
    if (i->compact_visit) return (TaskReasonStorage)i->compact_visit;
    i->compact_visit = VISITING;
    TaskReasonStorage storage = i->external_imports || i->external_variant || i->entry_dispatch || i->directives ?
                                TASK_REASON_OWNED : TASK_REASON_NONE;
    TextOrigin *origins = NULL;
    for (Resource *r = i->resources; r && storage != TASK_REASON_OWNED; r = r->next) {
        if (!r->cleanup) continue;
        TaskReasonStorage child = task_custom_reasons(r->cleanup, depth + 1);
        if (child > storage) storage = child;
    }
    for (Instruction *op = i->first; op && storage != TASK_REASON_OWNED; op = op->next) {
        size_t count = target_count(op);
        if (op->op == FAIL && (op->imm == E_CUSTOM || op->imm == P_CUSTOM)) {
            if (!whole_reason_slot(i, op, &origins, false)) storage = TASK_REASON_OWNED;
            else if (storage == TASK_REASON_NONE) storage = TASK_REASON_STATIC;
        } else if ((op->reasons & custom) && !count) storage = TASK_REASON_OWNED;
        for (size_t j = 0; j < count && storage != TASK_REASON_OWNED; ++j) {
            TaskReasonStorage child = task_custom_reasons(target_at(op, j), depth + 1);
            if (child > storage) storage = child;
        }
    }
    if (storage == TASK_REASON_NONE && ((i->reason_mask | i->function->reason_mask) & custom))
        storage = TASK_REASON_OWNED;
    i->compact_visit = storage;
    return storage;
}

enum { PACKET_CANDIDATE = 1, PACKET_TASK = 2, PACKET_THREAD = 4, PACKET_DIRECT = 8 };

static bool worker_packet_edge(Instruction *op) {
    return op->op == TASK_SPAWN || op->op == THREAD_START || direct_argument_edge(op);
}

static bool proposed_worker_packet(Instruction *op) {
    return worker_packet_edge(op) && (op->callee->compact_visit & (PACKET_TASK | PACKET_THREAD));
}

static bool worker_literal_result(Instruction *op, bool proposed) {
    if (op->op != TASK_AWAIT && op->op != THREAD_JOIN && !direct_argument_edge(op)) return false;
    Instance *worker = op->callee;
    if (proposed)
        return whole_text_return(worker) && (worker->compact_visit & (PACKET_TASK | PACKET_THREAD));
    return worker->typed_text_result == TEXT_HOME_STATIC && (worker->task_word_packet || worker->thread_word_packet);
}

typedef struct WorkerLiteralCaller {
    Instance *caller;
    TextOrigin *groups;
    unsigned char *kinds;
    struct WorkerLiteralCaller *next;
} WorkerLiteralCaller;

static void block_worker_literal_range(Instance *i, TextOrigin *groups, int first, int count, uint64_t allowed) {
    if (first <= 0 || first >= i->slots || count <= 0) return;
    if (count > i->slots - first) count = i->slots - first;
    for (int j = 0; j < count; ++j)
        if (j >= 64 || !(allowed & (UINT64_C(1) << j)))
            text_origin_block(groups, first + j);
}

static void close_worker_literal_packets(Program *p) {
    WorkerLiteralCaller *callers = NULL;
    for (Instance *i = p->instances; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next)
            if ((proposed_worker_packet(op) && worker_text_mask(op->callee)) ||
                (worker_literal_result(op, true) && op->dst)) {
                WorkerLiteralCaller *caller = allocate(sizeof(*caller));
                caller->caller = i;
                caller->kinds = caller_literal_origins(i, &caller->groups, true, true);
                caller->next = callers;
                callers = caller;
                break;
            }
    if (!callers) return;
    for (size_t pass = 0;; ++pass) {
        bool changed = false;
        for (WorkerLiteralCaller *site = callers; site; site = site->next) {
            Instance *i = site->caller;
            TextOrigin *groups = site->groups;
            if (groups && !classify_caller_literals(i, groups, site->kinds, true, true)) groups = NULL;
            if (groups) {
                for (int j = 1; j < i->slots; ++j) groups[j].blocked = false;
                for (Instruction *op = i->first; op; op = op->next) {
                    if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
                    if (op->op == COPY && candidate_whole_copy(i, op)) continue;
                    uint64_t allowed = proposed_worker_packet(op) ? worker_text_mask(op->callee) : 0;
                    if ((op->op == PRINT && string((Type)op->imm)) || op->op == LENGTH) allowed |= 1;
                    block_worker_literal_range(i, groups, op->a, instruction_input_slots(op), allowed);
                    int other = op->op == DB_WRITE ? (int)op->imm :
                                op->op == VIEW ? 2 : op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
                    block_worker_literal_range(i, groups, op->b, other, op->op == THREAD_START ? 1 : 0);
                    block_worker_literal_range(i, groups, op->c, path_indices(op) ? (int)path_indices(op) :
                                               op->c && vector_op(op) ? vector_slots(op, 3) : 1, 0);
                }
            }
            for (Instruction *op = i->first; op; op = op->next) {
                if (worker_literal_result(op, true) && op->dst &&
                    (!groups || op->dst >= i->slots || !text_origin_literal_available(groups, site->kinds, op->dst))) {
                    op->callee->compact_visit = 0;
                    changed = true;
                }
                if (!proposed_worker_packet(op)) continue;
                uint64_t text = worker_text_mask(op->callee);
                if (!text) continue;
                bool valid = groups && op->a > 0 && op->a < i->slots &&
                             op->callee->arguments <= i->slots - op->a;
                for (uint64_t bits = text; valid && bits; bits &= bits - 1) {
                    int slot = op->a + (int)__builtin_ctzll(bits);
                    valid = text_origin_literal_available(groups, site->kinds, slot);
                }
                if (!valid) {
                    op->callee->compact_visit = 0;
                    changed = true;
                }
            }
        }
        if (!changed) return;
        if (pass >= MAX_DEPTH) {
            for (Instance *i = p->instances; i; i = i->next)
                if (worker_text_mask(i) || whole_text_return(i)) i->compact_visit = 0;
            return;
        }
    }
}

static TextOrigin *selected_worker_literal_groups(Instance *i) {
    TextOrigin *groups = NULL;
    unsigned char *kinds = NULL;
    for (Instruction *op = i->first; op; op = op->next) {
        bool argument = worker_packet_edge(op) && op->callee->typed_text_arguments &&
                        (op->callee->task_word_packet || op->callee->thread_word_packet);
        bool result = worker_literal_result(op, false) && op->dst;
        if (!argument && !result) continue;
        if (!groups) kinds = caller_literal_origins(i, &groups, true, false);
        if (!kinds) fatal("native worker literal proof lost its source");
        if (result) {
            if (op->dst >= i->slots || !text_origin_literal(groups, kinds, op->dst))
                fatal("native worker literal result changed");
            text_origin_mark(groups, op->dst);
        }
        if (!argument) continue;
        for (uint64_t bits = op->callee->typed_text_arguments; bits; bits &= bits - 1) {
            int slot = op->a + (int)__builtin_ctzll(bits);
            if (slot <= 0 || slot >= i->slots || !text_origin_literal(groups, kinds, slot))
                fatal("native worker literal source changed");
            text_origin_mark(groups, slot);
        }
    }
    return groups;
}

static void select_worker_word_packets(Program *p) {
    if (p->arch != ARCH_AMD64 || p->library || p->cpu_regions) return;
    bool pending_test = p->coverage || p->testing;
    bool simulation_only = pending_test && !p->has_native_task_outcomes;
    bool any = false;
    for (Instance *i = p->instances; i && !any; i = i->next)
        for (Instruction *op = i->first; op; op = op->next)
            if ((op->op == TASK_SPAWN || op->op == THREAD_START) && (!simulation_only || sim_threads(i))) any = true;
    if (!any) return;
    for (Instance *i = p->instances; i; i = i->next)
        i->compact_visit = (!simulation_only || sim_threads(i)) && !i->typed_register_result &&
                           (!typed_outcome_return(i) || p->has_native_task_outcomes) &&
                           scalar_task_worker(i, pending_test, false, !p->coverage || sim_threads(i) || p->has_native_task_outcomes) ? PACKET_CANDIDATE : 0;
    for (Instance *i = p->instances; i; i = i->next) {
        for (Resource *r = i->resources; r; r = r->next)
            if (r->cleanup) r->cleanup->compact_visit = 0;
        for (Instruction *op = i->first; op; op = op->next) {
            for (size_t j = 0; j < target_count(op); ++j) {
                Instance *target = target_at(op, j);
                if (!target->compact_visit) continue;
                if ((op->tail == TAIL_LOOP && target == i) ||
                    (op->tail == TAIL_CALL && i->tail_outcomes && target->tail_outcomes == i->tail_outcomes)) continue;
                if ((!simulation_only || sim_threads(i)) && !op->dispatch &&
                    (op->op == TASK_SPAWN || op->op == THREAD_START))
                    target->compact_visit |= op->op == TASK_SPAWN ? PACKET_TASK : PACKET_THREAD;
                else if ((!simulation_only || sim_threads(i)) && direct_argument_edge(op) &&
                         !op->pins && !op->resource && !inline_call(op) && !target->compact_call)
                    target->compact_visit |= PACKET_DIRECT;
                else if (op->op != SCHED_CLOSE && op->op != GROUP_EXIT &&
                         (op->dispatch || (op->op != TASK_AWAIT && op->op != THREAD_JOIN)))
                    target->compact_visit = 0;
            }
        }
    }
    close_worker_literal_packets(p);
    for (Instance *i = p->instances; i; i = i->next) {
        if (i->compact_visit & (PACKET_TASK | PACKET_THREAD)) {
            i->task_word_packet = (i->compact_visit & PACKET_TASK) != 0;
            i->thread_word_packet = (i->compact_visit & PACKET_THREAD) != 0;
            i->typed_arguments = true;
            i->typed_text_arguments = i->immortal_text_arguments = worker_text_mask(i);
            if (whole_text_return(i)) i->typed_text_result = TEXT_HOME_STATIC;
            else if (i->results > 1 || (i->compact_visit & PACKET_DIRECT)) i->typed_plain_packet = true;
            reset_argument_storage(i);
        }
        i->compact_visit = 0;
    }
    bool custom = false, owned = false, static_reason = false, product = false;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->task_word_packet) continue;
        TaskReasonStorage storage = task_custom_reasons(i, 0);
        i->task_reason_values = storage != TASK_REASON_NONE;
        i->task_reason_owned = storage == TASK_REASON_OWNED;
    }
    for (Instance *i = p->instances; i; i = i->next) i->compact_visit = 0;
    for (Instance *i = p->instances; i; i = i->next) {
        if (sim_threads(i)) continue;
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->op != TASK_SPAWN || !op->callee->task_word_packet) continue;
            Instance *worker = op->callee;
            p->task_word_packets = TASK_RUNTIME_WORDS;
            product |= worker_packet_results(worker) != 1;
            custom |= worker->task_reason_values;
            owned |= worker->task_reason_owned;
            static_reason |= worker->task_reason_values && !worker->task_reason_owned;
        }
    }
    for (Instance *i = p->instances; i; i = i->next) {
        bool real = sim_threads(i) == 0, typed = false;
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->op == THREAD_START || op->op == THREAD_JOIN) {
                typed |= op->callee->thread_word_packet;
                continue;
            }
            if (direct_argument_edge(op) && (op->callee->task_word_packet || op->callee->thread_word_packet)) typed = true;
            if (op->op != TASK_SPAWN && op->op != TASK_AWAIT) continue;
            if (op->callee->task_word_packet) typed = true;
            else if (p->task_word_packets && real) p->task_word_packets = TASK_RUNTIME_MIXED;
        }
        if (typed) reset_argument_storage(i);
    }
    if (p->task_word_packets == TASK_RUNTIME_WORDS) {
        if (product) p->task_word_packets = owned ? TASK_RUNTIME_PRODUCT :
            custom ? TASK_RUNTIME_PRODUCT_HEADERS : TASK_RUNTIME_PRODUCT_CODES;
        else if (!owned) p->task_word_packets = custom ? TASK_RUNTIME_HEADERS : TASK_RUNTIME_CODES;
        else if (!static_reason) p->task_word_packets = TASK_RUNTIME_WORD_VALUES;
    } else if (p->task_word_packets == TASK_RUNTIME_MIXED && !static_reason)
        p->task_word_packets = TASK_RUNTIME_MIXED_VALUES;
}

bool typed_argument_flow_candidates(Program *p) {
    if (p->arch != ARCH_AMD64 || p->coverage || p->testing || p->library || p->has_tasks ||
        p->contexts || p->cpu_regions) return false;
    for (Instance *i = p->instances; i; i = i->next) {
        if (i == p->main) continue;
        if (text_result_signature(i) && text_result_loan_arguments(i)) return true;
        if (product_text_mask(i) || product_list_mask(i)) return true;
        for (Instruction *op = i->first; op; op = op->next)
            if (op->op == CLONE && scalar_list_type((Type)op->imm))
                for (int j = 0; j < i->function->count; ++j)
                    if (scalar_list_type(i->args[j])) return true;
        bool text = false;
        for (int j = 0; j < i->function->count; ++j) {
            if (managed_packet_record(native_packet_record(i->args[j])) ||
                (i->function->params[j].copy && scalar_list_type(i->args[j]))) return true;
            if (scalar_list_type(i->args[j]) && i->arguments == i->function->count) {
                if (scalar_list_type(i->result)) return true;
                for (Instruction *op = i->first; op; op = op->next)
                    if ((op->dst == j + 1 || op->a == j + 1) &&
                        (list_preserving_mutation(op) || op->op == POP || op->op == REMOVE)) return true;
            }
            text |= string(i->args[j]);
        }
        if (text) {
            if (whole_text_return(i)) return true;
            for (Instruction *op = i->first; op; op = op->next)
                if (view_list_producer(i, op) || (op->op == FAIL && (op->imm == E_CUSTOM || op->imm == P_CUSTOM) &&
                    !typed_outcome_payload(op))) return true;
        }
    }
    return false;
}

static bool foreign_word_leaf(Type type) {
    return abi_scalar(unit_storage(type));
}

static bool foreign_word_type(Type type) {
    return foreign_word_leaf(type) || product_packet_record(type, foreign_word_leaf) != NULL;
}

static bool thread_word_type(Type type) {
    Record *r = record(type);
    return r && r->worker && r->slots == 1;
}

static bool word_signature(Instance *i, bool threads) {
    if (typed_outcome_body(i) || i->function->receiver || i->receiver_result || i->thread_entry ||
        i->function->inlining == INLINE_CALL ||
        i->arguments > MAX_ARGS || i->results > MAX_ARGS) return false;
    int slots = 0;
    for (int j = 0; j < i->function->count; ++j) {
        if ((!foreign_word_type(i->args[j]) && !(threads && thread_word_type(i->args[j]))) || i->function->params[j].shape) return false;
        slots += value_slots(i->args[j]);
    }
    return slots == i->arguments && (i->result == VOID || i->result == NEVER ||
           ((foreign_word_type(i->result) || (threads && thread_word_type(i->result))) && value_slots(i->result) == i->results));
}

static bool disable_foreign_words(Instance *i) {
    if (!i->typed_plain_packet) return false;
    i->typed_plain_packet = i->typed_arguments = false;
    return true;
}

static void select_foreign_words(Program *p) {
    if (p->coverage) return;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!word_signature(i, false)) continue;
        i->typed_plain_packet = i->typed_arguments = true;
    }
    bool changed;
    do {
        changed = false;
        // A native C entry and its processor variants must agree on
        // the packet. Unsupported dynamic or mixed tail edges keep the older
        // convention until their whole component has been migrated.
        for (Instance *i = p->instances; i; i = i->next) {
            if (i->entry_dispatch) {
                bool all = i->typed_plain_packet;
                for (size_t j = 0; j < i->entry_dispatch->count; ++j)
                    all &= i->entry_dispatch->targets[j]->typed_plain_packet;
                if (!all) {
                    changed |= disable_foreign_words(i);
                    for (size_t j = 0; j < i->entry_dispatch->count; ++j)
                        changed |= disable_foreign_words(i->entry_dispatch->targets[j]);
                }
            }
            for (Resource *r = i->resources; r; r = r->next)
                if (r->cleanup) changed |= disable_foreign_words(r->cleanup);
            for (Instruction *op = i->first; op; op = op->next) {
                // Self-tail loops lower to transfers and a back edge, not an ABI call.
                if (direct_argument_edge(op) || (op->tail == TAIL_LOOP && op->callee == i)) continue;
                if (op->op == INVOKE && op->dispatch && !op->dispatch->base &&
                    !op->tail && !op->writes_receiver) {
                    // CPU dispatch has no receiver representation; every
                    // selected variant must accept the same native packet.
                    bool all = op->callee->typed_plain_packet;
                    for (size_t j = 0; j < target_count(op); ++j) {
                        Instance *target = target_at(op, j);
                        all &= target->typed_plain_packet && target->arguments == op->callee->arguments &&
                               target->results == op->callee->results;
                    }
                    if (!all) {
                        changed |= disable_foreign_words(op->callee);
                        for (size_t j = 0; j < target_count(op); ++j)
                            changed |= disable_foreign_words(target_at(op, j));
                    }
                    continue;
                }
                if (op->tail == TAIL_CALL) {
                    // A sibling tail transfer reuses the caller's result
                    // packet and exchange: both ends must have the same ABI.
                    if (!i->typed_plain_packet || !op->callee->typed_plain_packet) {
                        changed |= disable_foreign_words(i);
                        changed |= disable_foreign_words(op->callee);
                    }
                    continue;
                }
                if (op->callee) changed |= disable_foreign_words(op->callee);
                for (size_t j = 0; j < target_count(op); ++j)
                    changed |= disable_foreign_words(target_at(op, j));
            }
        }
    } while (changed);
    for (Instance *i = p->instances; i; i = i->next) {
        bool inspect = word_signature(i, false);
        for (Instruction *op = i->first; op; op = op->next)
            if (op->callee && word_signature(op->callee, false)) inspect = true;
        if (inspect) reset_argument_storage(i);
    }
}

/* These ordinary functions need addressable results across a full
 * frame. Leaf and compact scalar aggregates retain their existing
 * direct register/field lowering until their caller homes are native. */
static bool thread_word_signature(Instance *i) {
    if (thread_word_type(i->result)) return true;
    for (int j = 0; j < i->function->count; ++j) if (thread_word_type(i->args[j])) return true;
    return false;
}

static bool plain_word_frame(Instance *i) {
    Function *f = i->function;
    if (thread_word_signature(i)) return true;
    return i->recursive || i->resources || i->has_handlers || f->stack ||
           f->heap || f->recursion;
}

/* Ordinary native calls use the same scalar word packets as C
 * exports. Only closed sibling graphs share an exchange: mixed
 * managed signatures and indirect entry edges remain separate. */
static void select_plain_call_components(Program *p) {
    if (p->arch != ARCH_AMD64 || p->library || p->cpu_regions) return;
    bool handles_only = p->coverage || p->testing || p->has_tasks || p->threaded || p->contexts || p->trials;
    bool any = false;
    for (Instance *i = p->instances; i && !any; i = i->next)
        any = i != p->main && (handles_only ? thread_word_signature(i) : (i->tail_slots || plain_word_frame(i)));
    if (!any) return;
    typedef struct { unsigned ordinal; bool member, eligible, tail, register_blocked; } Choice;
    Choice *choices = allocate((size_t)p->instance_count * sizeof(*choices));
    unsigned n = 0;
    for (Instance *i = p->instances; i; i = i->next) {
        if (n >= (unsigned)p->instance_count) fatal("invalid native tail component inventory");
        choices[n].ordinal = i->ordinal;
        i->ordinal = n++;
    }
    for (Instance *i = p->instances; i; i = i->next) {
        choices[i->ordinal].member |= handles_only ? thread_word_signature(i) : plain_word_frame(i);
        bool pins = i->pin_slots != 0;
        for (Instruction *op = i->first; op && !pins; op = op->next)
            pins = op->op == PIN || op->op == UNPIN || op->pins;
        choices[i->ordinal].register_blocked |= pins;
        if (pins) for (Instruction *op = i->first; op; op = op->next)
            if (op->callee) choices[op->callee->ordinal].register_blocked = true;
        for (Instruction *op = i->first; op; op = op->next)
            if (op->tail == TAIL_CALL) {
                choices[i->ordinal].member = choices[op->callee->ordinal].member = true;
                choices[i->ordinal].tail = choices[op->callee->ordinal].tail = true;
            }
    }
    for (Instance *i = p->instances; i; i = i->next)
        choices[i->ordinal].eligible = choices[i->ordinal].member && i != p->main &&
            (!handles_only || thread_word_signature(i)) && !i->compact_call && word_signature(i, true);
    bool changed;
    do {
        changed = false;
        for (Instance *i = p->instances; i; i = i->next) {
            Choice *source = choices + i->ordinal;
            for (Resource *r = i->resources; r; r = r->next)
                if (r->cleanup) {
                    Choice *target = choices + r->cleanup->ordinal;
                    changed |= target->eligible;
                    target->eligible = false;
                }
            for (Instruction *op = i->first; op; op = op->next) {
                if (direct_argument_edge(op) || (op->tail == TAIL_LOOP && op->callee == i)) continue;
                if (op->tail == TAIL_CALL) {
                    Choice *target = choices + op->callee->ordinal;
                    if (!source->eligible || !target->eligible) {
                        changed |= source->eligible || target->eligible;
                        source->eligible = target->eligible = false;
                    }
                    continue;
                }
                if (op->callee) {
                    Choice *target = choices + op->callee->ordinal;
                    changed |= target->eligible;
                    target->eligible = false;
                }
                for (size_t j = 0; j < target_count(op); ++j) {
                    Choice *target = choices + target_at(op, j)->ordinal;
                    changed |= target->eligible;
                    target->eligible = false;
                }
            }
        }
    } while (changed);
    for (Instance *i = p->instances; i; i = i->next) {
        if (i == p->main) continue;
        bool native = choices[i->ordinal].eligible;
        bool inspect = native || (!handles_only && i->typed_plain_packet);
        if (native || (!handles_only && i->typed_plain_packet)) {
            i->typed_register_result = native && !p->coverage && !p->testing && !choices[i->ordinal].tail && !choices[i->ordinal].register_blocked &&
                i->results == 1 && (abi_scalar(unit_storage(i->result)) || thread_word_type(i->result)) &&
                !i->pin_slots && !i->directives;
            i->typed_plain_packet = native;
            if (native) i->typed_arguments = true;
        }
        for (Instruction *op = i->first; op; op = op->next)
            if (op->callee && choices[op->callee->ordinal].eligible) inspect = true;
        if (inspect) reset_argument_storage(i);
    }
    for (Instance *i = p->instances; i; i = i->next) i->ordinal = choices[i->ordinal].ordinal;
}

/* An ordinary executable's entry has no language arguments and
 * returns only an exit code or no value. Exclude internally called
 * entries and sibling-tail chains until their entry ABI is unified. */
static bool plain_root_signature(Instance *i) {
    return !i->arguments && !i->tail_slots && !typed_outcome_body(i) &&
           (i->result == VOID || i->result == NEVER || i->result == I32);
}

static bool root_target(Instance *root, Instance *candidate) {
    if (root == candidate) return true;
    if (root->entry_dispatch)
        for (size_t j = 0; j < root->entry_dispatch->count; ++j)
            if (root->entry_dispatch->targets[j] == candidate) return true;
    return false;
}

static void select_plain_root(Program *p) {
    Instance *root = p->main;
    if (root && root->diagnostic_stride && !typed_outcome_return(root) && !root->arguments &&
        (root->result == VOID || root->result == NEVER || root->result == I32)) {
        root->typed_plain_packet = true;
        reset_argument_storage(root);
        return;
    }
    if (p->arch != ARCH_AMD64 || p->library || p->testing || p->coverage || p->trials ||
        !root || root->typed_plain_packet || !plain_root_signature(root)) return;
    if (root->entry_dispatch)
        for (size_t j = 0; j < root->entry_dispatch->count; ++j)
            if (!plain_root_signature(root->entry_dispatch->targets[j])) return;
    for (Instance *i = p->instances; i; i = i->next) {
        for (Resource *r = i->resources; r; r = r->next)
            if (r->cleanup && root_target(root, r->cleanup)) return;
        for (Instruction *op = i->first; op; op = op->next) {
            // A local self-tail loop is a back edge, not an entry call.
            if (op->tail == TAIL_LOOP && op->callee == i) continue;
            if (op->callee && root_target(root, op->callee)) return;
            for (size_t j = 0; j < target_count(op); ++j)
                if (root_target(root, target_at(op, j))) return;
        }
    }
    root->typed_plain_packet = true;
    reset_argument_storage(root);
    if (root->entry_dispatch)
        for (size_t j = 0; j < root->entry_dispatch->count; ++j) {
            Instance *target = root->entry_dispatch->targets[j];
            target->typed_plain_packet = true;
            reset_argument_storage(target);
        }
}

static void select_typed_arguments_inner(Program *p) {
    select_plain_root(p);
    // Typed C adapters send scalar words directly. Do not introduce a
    // generic Value argument packet to transport the new result ABI.
    if (p->arch == ARCH_AMD64 && p->library) {
        select_foreign_words(p);
        for (Instance *i = p->instances; i; i = i->next) {
            if (!typed_outcome_return(i)) continue;
            bool scalar = true;
            for (int j = 0; j < i->function->count; ++j) scalar &= abi_scalar(i->args[j]);
            if (scalar) i->typed_arguments = true;
        }
        return;
    }
    if (p->arch == ARCH_AMD64 && !p->coverage)
        for (Instance *i = p->instances; i; i = i->next) prove_repeat_sources(i);
    if (p->arch != ARCH_AMD64 || p->library || p->cpu_regions ||
        (!p->has_native_diagnostics && !p->has_native_managed_outcomes && (p->coverage || p->testing || p->has_tasks || p->contexts))) {
        select_plain_call_components(p);
        return;
    }
    if (!mixed_argument_program(p)) {
        select_plain_call_components(p);
        return;
    }
    bool any_result = false, text_views = false, text_signatures = false;
    for (Instance *i = p->instances; i && !text_signatures; i = i->next) {
        text_signatures = string(i->result) || i->typed_product_text;
        for (int j = 0; j < i->function->count && !text_signatures; ++j) {
            Type type = i->args[j];
            text_signatures = string(type);
            Record *r = native_packet_record(type);
            if (r)
                for (int k = 0; k < r->slots && !text_signatures; ++k)
                    text_signatures = string(r->flat[k]);
        }
    }
    if (text_signatures)
        for (Instance *i = p->instances; i && !text_views; i = i->next)
            for (Instruction *op = i->first; op; op = op->next)
                if (text_view_shape(op)) {
                    text_views = true;
                    break;
                }
    for (Instance *i = p->instances; i; i = i->next) {
        i->compact_visit = 0;
        i->typed_text_result = TEXT_HOME_VALUE;
        i->typed_list_result = false;
    }
    for (Instance *i = p->instances; i; i = i->next)
        if (i != p->main) any_result |= text_result_kind(i, 0) != TEXT_HOME_VALUE || packed_list_result_kind(i, 0);
    typedef struct { uint64_t text, lists; bool enabled, list_result; uint8_t result; } ArgumentChoice;
    ArgumentChoice *choices = NULL;
    if (any_result) {
        choices = allocate((size_t)p->instance_count * sizeof(*choices));
        size_t j = 0;
        for (Instance *i = p->instances; i; i = i->next) {
            if (j >= (size_t)p->instance_count) fatal("invalid typed argument choices");
            choices[j].list_result = i->typed_list_result;
            choices[j++].result = i->typed_text_result;
        }
    }
    choose_typed_layouts(p, false, text_views);
    if (choices) {
        size_t j = 0;
        for (Instance *i = p->instances; i; i = i->next, ++j) {
            choices[j].text = i->typed_text_arguments;
            choices[j].lists = i->typed_list_arguments;
            choices[j].enabled = i->typed_arguments;
            i->typed_text_result = choices[j].result;
            i->typed_list_result = choices[j].list_result;
        }
        choose_typed_layouts(p, true, text_views);
        j = 0;
        for (Instance *i = p->instances; i; i = i->next, ++j) {
            if (!i->typed_arguments && choices[j].enabled) {
                i->typed_arguments = true;
                i->typed_text_arguments = choices[j].text;
                i->typed_list_arguments = choices[j].lists;
            }
        }
    }
    for (Instance *i = p->instances; i; i = i->next) select_fixed_parameters(i);
    if (text_views) select_text_spans(p);
    for (Instance *i = p->instances; i; i = i->next) {
        bool typed_result_used = false;
        for (Instruction *op = i->first; op; op = op->next)
            typed_result_used |= product_result_call(op) || (any_result && (text_result_call(op) || list_result_call(op)));
        if ((i->typed_arguments || typed_result_used) && i->storage) {
            i->storage = NULL;
            i->saved = i->frame_bytes = i->full_slots = i->whole_slots = i->unique_whole_slots = i->static_text_slots = i->borrowed_span_words =
            i->packed_slots = i->view_list_slots = i->unique_packed_slots = i->header_list_slots = i->nested_list_slots = i->owned_text_table_slots = i->call_stack_bytes = 0;
            i->reads_cpu = 0;
        }
    }
    select_plain_call_components(p);
}

/* Parallel kernels are private compiler-generated workers. When all
 * captures and the result are scalar, every chunk can enter the same
 * raw-word ABI as a scalar thread without constructing boxed values. */
static void select_parallel_word_packets(Program *p) {
    if (p->arch != ARCH_AMD64 || p->library || p->testing || p->coverage ||
        p->contexts || p->cpu_regions) return;
    bool any = false;
    for (Instance *i = p->instances; i && !any; i = i->next)
        if (i->function->parallel) any = true;
    if (!any) return;
    for (Instance *i = p->instances; i; i = i->next) i->parallel_word_packet = false;
    for (Instance *caller = p->instances; caller; caller = caller->next)
        for (Instruction *op = caller->first; op; op = op->next) {
            if (op->op != PAR_FOR || op->dispatch || op->pins || op->resource) continue;
            Instance *i = op->callee;
            if (i->typed_arguments && parallel_read_argument_edge(op)) {
                i->parallel_word_packet = true;
                continue;
            }
            if (!i->function->parallel || i->compact_call || i->typed_plain_packet ||
                i->typed_register_arguments || i->typed_register_result || typed_outcome_body(i) ||
                i->arguments != i->function->count || i->results != 1 ||
                !(abi_scalar(i->result) || i->result == VOID || i->result == NEVER) ||
                !scalar_task_worker(i, false, false, false)) continue;
            bool scalar = true;
            for (int j = 0; j < i->arguments; ++j) scalar &= abi_scalar(i->args[j]);
            i->parallel_word_packet = scalar;
        }
    for (Instance *i = p->instances; i; i = i->next) {
        for (Resource *r = i->resources; r; r = r->next)
            if (r->cleanup) r->cleanup->parallel_word_packet = false;
        for (Instruction *op = i->first; op; op = op->next)
            for (size_t j = 0; j < target_count(op); ++j) {
                Instance *target = target_at(op, j);
                // The ordinary borrowed argument graph has already
                // validated any direct call to the same list kernel.
                bool direct_list = target->typed_arguments && target->typed_list_arguments && direct_argument_edge(op);
                if (!direct_list && (op->op != PAR_FOR || op->pins || op->dispatch || op->resource))
                    target->parallel_word_packet = false;
            }
    }
    for (Instance *i = p->instances; i; i = i->next)
        if (i->parallel_word_packet) {
            i->typed_arguments = true;
            reset_argument_storage(i);
        }
}

void select_typed_arguments(Program *p) {
    select_typed_arguments_inner(p);
    select_worker_word_packets(p);
    select_parallel_word_packets(p);
    for (Instance *i = p->instances; i; i = i->next) if (i->outcome_text_slots) {
        if (i->typed_text_take_arguments) {
            i->typed_arguments = true;
            i->typed_text_arguments |= i->typed_text_take_arguments;
            i->typed_register_arguments = 0;
            reset_argument_storage(i);
        }
        for (int j = 1; j <= i->arguments; ++j)
            if (i->outcome_text_slots[j] && j <= 64) i->typed_text_spans &= ~(UINT64_C(1) << (j - 1));
    }
    for (Instance *i = p->instances; i; i = i->next)
        if (i->tail_outcomes || i->cpu_outcome_packet) {
            if (i->tail_text_cells)
                for (int j = 0; j < i->arguments; ++j)
                    if (string(packet_argument_type(i, j)) && !typed_text_take_argument(i, j))
                        unsupported(i->function->name, "native sibling tail text requires a private argument generation");
            i->typed_arguments = i->typed_plain_packet = true;
            i->typed_register_arguments = 0;
            i->typed_register_result = i->native_frame_register_result = false;
            reset_argument_storage(i);
        }
    for (Instance *i = p->instances; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next)
            if (op->op == INVOKE && (op->callee->tail_outcomes || op->callee->cpu_outcome_packet ||
                (op->dispatch && op->dispatch->cpu_outcome_packet))) { reset_argument_storage(i); break; }
}

/* Select a closed direct-call component. A whole-text field is a static
 * header word only when every definition and every use admits that home.
 * No generic descriptor or owner state travels in this packet. */
void prepare_native_product_results(Program *p) {
    for (Instance *i = p->instances; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next) op->native_product_forward = false;
    if (p->arch != ARCH_AMD64 || p->coverage || p->testing || p->library || p->has_tasks ||
        p->contexts || p->cpu_regions) return;
    for (Instance *i = p->instances; i; i = i->next) {
        if (i == p->main || !i->retained || i->resources || i->needs_cleanup || i->pointers ||
            i->has_handlers || i->directives || i->pin_slots || typed_outcome_body(i)) continue;
        i->typed_product_text = product_text_mask(i);
        i->typed_product_lists = product_list_mask(i);
        i->typed_product_owned = 0;
    }
    prove_immortal_text_arguments(p);
    for (Instance *i = p->instances; i; i = i->next) i->compact_visit = 0;
    for (Instance *i = p->instances; i; i = i->next)
        if (typed_product_result_mask(i)) (void)classify_product_result(i, 0);
}

static TextOrigin *unique_text_result_origins(Instance *i, size_t budget);
static Storage *unique_list_result_layout(Instance *i);
static bool unique_list_result_home(const Storage *layout, int slot);

void select_native_product_results(Program *p) {
    bool any = false;
    for (Instance *i = p->instances; i; i = i->next) any |= typed_product_result_mask(i) != 0;
    if (!any) return;
    enum { SEEN = 1, BLOCKED = 2 };
    // The argument/result graph is saturated with provisional product
    // edges. Removing an edge requires recomputing that graph; never
    // keep an argument choice that depended on a rejected result packet.
    for (unsigned pass = 0; pass < 8; ++pass) {
        for (Instance *i = p->instances; i; i = i->next)
            if (typed_product_result_mask(i)) i->compact_visit = i->typed_arguments ? 0 : BLOCKED;
        for (Instance *i = p->instances; i; i = i->next) {
            bool incoming = false, owned = i->typed_product_owned != 0, lists = i->typed_product_lists != 0;
            for (Resource *r = i->resources; r; r = r->next)
                if (r->cleanup && typed_product_result_mask(r->cleanup)) r->cleanup->compact_visit |= BLOCKED;
            for (Instruction *op = i->first; op; op = op->next) {
                for (size_t j = 0; j < target_count(op); ++j) {
                    Instance *target = target_at(op, j);
                    if (!typed_product_result_mask(target)) continue;
                    if (!direct_argument_edge(op) || op->pins || op->resource || inline_call(op) ||
                        i->resources || i->pointers || i->pin_slots || i->has_handlers || typed_outcome_body(i))
                        target->compact_visit |= BLOCKED;
                    else {
                        target->compact_visit |= SEEN;
                        incoming |= op->dst != 0;
                        owned |= op->dst && target->typed_product_owned;
                        lists |= op->dst && target->typed_product_lists;
                    }
                }
            }
            if (!incoming && !typed_product_result_mask(i)) continue;
            reset_argument_storage(i);
            if (read_whole_layout(i, NULL, incoming, true, false, NULL, NULL, false)) {
                // Exact move-only text ownership proof; packed lists use
                // the same dry native layout/unique checker as direct list
                // results. Each returned managed field has its own proof.
                TextOrigin *origins = owned ? unique_text_result_origins(i, 0) : NULL;
                Storage *layout = lists ? unique_list_result_layout(i) : NULL;
                bool valid = (!owned || origins) && (!lists || layout);
                for (Instruction *op = i->first; valid && op; op = op->next) {
                    uint64_t text_bits = op->op == FINISH && op->a ? i->typed_product_owned :
                                         product_result_call(op) ? op->callee->typed_product_owned : 0;
                    uint64_t list_bits = op->op == FINISH && op->a ? i->typed_product_lists :
                                         product_result_call(op) ? op->callee->typed_product_lists : 0;
                    int base = op->op == FINISH ? op->a : op->dst;
                    for (; text_bits; text_bits &= text_bits - 1)
                        if (!text_origin_whole(origins, base + (int)__builtin_ctzll(text_bits))) valid = false;
                    for (; list_bits; list_bits &= list_bits - 1)
                        if (!unique_list_result_home(layout, base + (int)__builtin_ctzll(list_bits))) valid = false;
                }
                if (valid) continue;
            }
            if (typed_product_result_mask(i)) i->compact_visit |= BLOCKED;
            for (Instruction *op = i->first; op; op = op->next)
                if (product_result_call(op)) op->callee->compact_visit |= BLOCKED;
        }
        bool changed = false;
        for (Instance *i = p->instances; i; i = i->next) {
            if (!typed_product_result_mask(i) || i->compact_visit == SEEN) continue;
            i->typed_product_text = i->typed_product_owned = i->typed_product_lists = 0;
            changed = true;
        }
        if (!changed) return;
        select_typed_arguments(p);
        select_native_piece_results(p);
    }
    for (Instance *i = p->instances; i; i = i->next) i->typed_product_text = i->typed_product_owned = i->typed_product_lists = 0;
    select_typed_arguments(p);
    select_native_piece_results(p);
}

void verify_compact_call(Instance *i) {
    if (i->compact_call && (!compact_signature(i) || !compact_body(i, false)))
        fatal("scalar register ABI changed during flow checking");
}

void bound_compact_calls(Program *p) {
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->compact_call) continue;
        Instance *body = native_body(i);
        unsigned spill = 0;
        for (int j = 1; j < body->slots; ++j) {
            Storage slot = body->storage[j];
            if (!slot.reg && (slot.offset || slot.zero_offset)) ++spill;
        }
        size_t frame = compact_call_frame(spill + body->call_stack_bytes / 8 + (scalar_memory_result(i) != 0), body->saved);
        if (frame > MAX_STACK) error(i->function->name, "frame exceeds native stack budget");
        body->compact_frame = (unsigned)frame;
        i->compact_frame = body->compact_frame;
    }
}

static bool static_text_home(Instance *i, int slot) {
    unsigned home = slot ? i->storage[slot].text_home : TEXT_HOME_VALUE;
    return home == TEXT_HOME_STATIC || home == TEXT_HOME_LITERAL || home == TEXT_HOME_SPAN;
}

static bool frame_independent(Instance *i, Instruction *op) {
    if (!op->target && !op->reasons) {
        if ((op->op == TEXT || op->op == DROP) && static_text_home(i, op->dst)) return true;
        if (op->op == COPY && static_text_home(i, op->dst) && static_text_home(i, op->a)) return true;
        if (op->op == FINISH && i->typed_text_result == TEXT_HOME_STATIC && static_text_home(i, op->a)) return true;
    }
    // Fixed frame payloads and read-only borrowed pointers do not own a
    // runtime allocation. Their inline operations can remain ordinary leaf
    // frames, using the existing stack guard and tail failure path.
    if (!op->target) {
        if (op->op == DROP && !op->reasons &&
            (i->storage[op->dst].fixed_array || i->storage[op->dst].borrowed_list)) return true;
        if (op->op == COPY && !op->reasons &&
            (i->storage[op->dst].fixed_array || i->storage[op->dst].borrowed_list) &&
            (i->storage[op->a].fixed_array || i->storage[op->a].borrowed_list)) return true;
        if (op->native && (op->op == ARRAY_STORAGE || op->op == SET) && i->storage[op->dst].fixed_array) return true;
        if (inline_fixed_sum_supported(i, op) || inline_fixed_search_supported(i, op)) return true;
    }
    if (op->op == JUMP || op->op == PROPAGATE || op->op == LABEL || op->op == CHECK_SCOPE || op->op == IF_CPU) return true;
    if (op->op == FAIL && !op->a && !op->target && op->imm && op->imm < R_COUNT &&
        op->imm != P_CUSTOM && op->imm != E_CUSTOM)
        return true;
    if (inline_absolute_borrowed_slice(i, op)) return true;
    if (op->op == STACK_ARGS && op->native && !op->reasons && !op->pins &&
        i->storage[op->dst].borrowed_list) return true;
    if (op->op == FINISH)
        return !op->a || op->native || (i->typed_list_borrowed_result &&
               i->storage[op->a].borrowed_list && !op->pins && !op->reasons);
    if (!op->native || (op->target && op->reasons)) return false;
    if (vector_op(op)) return true;
    switch (op->op) {
    case ATOMIC_ADDRESS: case ATOMIC_OP: case CONSTANT: case COPY: case CONVERT: case MATH: case COMPARE: case INTRINSIC:
    case IF_TRUE: case IF_FALSE: case IF_COMPARE: case CHECK_INDEX: case LENGTH: case COUNT: case CPU_VALUE:
    case GET: case ROW_GET: case PREFETCH: case ITER_BEGIN: case ITER_END: case ITER_LOAD: case ITER_NEXT:
        return true;
    case POINTER_VIEW: case POINTER_GET: case POINTER_SET: case POINTER_EQUAL: return op->native_cell;
    default: return false;
    }
}

static bool drops_argument(Instance *i, Instruction *op) {
    return op->op == DROP && op->dst && op->dst <= i->arguments;
}

static bool typed_text_leaf(Instance *i) {
    Function *f = i->function;
    if (!i->typed_text_arguments || i->typed_text_spans || i->typed_text_take_arguments || uses_pin(i, PIN_BX) ||
        i->tail_slots || i->recursive || i->needs_cleanup || i->resources || i->has_handlers ||
        f->stack || f->heap || f->recursion) return false;
    for (Instruction *op = i->first; op; op = op->next)
        if (!drops_argument(i, op) && !frame_independent(i, op)) return false;
    return true;
}

// A non-owning caller can charge the same stack budget directly instead of
// linking an empty default Frame. Restrict calls to scalar/native return
// transfers: their destinations need not be prepared as generic Values.
static bool accounted_native_call(Instruction *op) {
    Instance *callee = op->callee;
    if (!direct_argument_edge(op) || op->target || op->resource || op->pins ||
        !callee || typed_outcome_body(callee) || callee->directives || callee->receiver_result ||
        (!callee->typed_arguments && !callee->compact_call)) return false;
    // Closed caller-borrowed spans have no allocation or generic result
    // ownership to unwind. Their independently placed leaf callee needs
    // no default Frame link in its caller.
    bool borrowed = callee->typed_list_borrowed_result && callee->typed_arguments &&
                    native_body(callee) == callee && native_frame(callee) == LEAF_SPILLS;
    if (!compact_result(callee) && !borrowed) return false;
    for (Instruction *it = callee->first; it; it = it->next)
        if (it->op == FINISH && it->a && !it->native && !callee->compact_call &&
            !(borrowed && callee->storage[it->a].borrowed_list && callee->storage[it->a].packed)) return false;
    return true;
}

void select_accounted_frames(Program *p) {
    if (p->arch != ARCH_AMD64 || p->contexts || p->has_context || p->has_tasks || p->coverage ||
        p->testing || p->library || p->cpu_regions) return;
    // Threaded images use the runtime's linked frame accounting.
    // The final reachability/effect pass sets p->threaded later, so
    // do not select the incompatible direct charge merely because a
    // spawn is nested inside a called function rather than this body.
    if (p->threaded || p->spawns) return;
    for (Instance *i = p->instances; i; i = i->next) {
        if (i->allocator_mode && is(i->allocator_mode, "true")) return;
        for (Instruction *op = i->first; op; op = op->next)
            if (!op->inactive && (op->op == THREAD_START || op->op == PAR_FOR ||
                                 (op->op == SCHED_OPEN && op->imm))) return;
    }
    for (Instance *i = p->instances; i; i = i->next) {
        Function *f = i->function;
        if (!i->storage || typed_outcome_body(i) || i->compact_call || i->directives || i->pin_slots || i->recursive || i->has_handlers ||
            i->needs_cleanup || i->resources || i->pointers || i->tail_slots || i->tail_loop || i->receiver_result ||
            f->stack || f->heap || f->recursion || f->test || i->exported || i->thread_entry || i->external_variant ||
            i->entry_dispatch || !compact_result(i) || (i->arguments && !i->typed_arguments && !compact_arguments(i)))
            continue;
        bool call = false, eligible = true;
        for (Instruction *op = i->first; op && eligible; op = op->next) {
            if (op->op == INVOKE) {
                call = true;
                eligible = accounted_native_call(op);
            } else if (drops_argument(i, op)) continue;
            else eligible = frame_independent(i, op);
        }
        i->accounted_calls = call && eligible;
    }
}

// The standalone entry maps the statically measured peak (rounded up) plus
// its recovery reserve. In an acyclic closed program with no alternative
// entries, dynamic stack ceilings or resource scopes, the default ceiling
// cannot be exceeded by any measured frame path. In this closed setting
// dynamic stack accounting cannot affect a guard's verdict: native frame
// charges may be elided as well. Full runtime frames still link and restore
// their own accounting, and all other resource checks remain intact.
void select_static_stack_guards(Program *p) {
    if (p->arch != ARCH_AMD64 || !p->main || !p->main->stack_bound || p->main->stack_bound > MAX_STACK ||
        p->library || p->testing || p->coverage || p->has_tasks || p->threaded || p->spawns || p->contexts ||
        p->has_context || p->cpu_regions || p->catalogs || p->trials || p->trial_options || p->has_models ||
        p->has_invariants || p->exports || p->conformance || p->lean_model) return;
    for (Instance *i = p->instances; i; i = i->next) {
        Function *f = i->function;
        if (!i->stack_bound || i->stack_bound > MAX_STACK || i->recursive || i->tail_loop || i->tail_slots ||
            i->resources || i->needs_cleanup || (i->pointers && !i->native_cell_pointers) || i->pin_slots || i->entry_dispatch ||
            i->external_variant || i->thread_entry || i->exported || i->profile ||
            f->stack || f->heap || f->recursion || f->test) return;
        Instance *body = native_body(i);
        if (body->directives || body->resources || (body->pointers && !body->native_cell_pointers) || body->needs_cleanup || body->pin_slots) return;
        for (int pass = 0; pass < (body == i ? 1 : 2); ++pass) {
            for (Instruction *op = (pass ? body : i)->first; op; op = op->next) {
                if (op->tail || op->dispatch || op->resource || op->pins || thread_edge(op)) return;
                switch (op->op) {
                case PIN: case UNPIN:
                case TRIAL: case ENTER_SCOPE: case EXIT_SCOPE: case SAVE_DUTIES: case UNWIND_DUTIES:
                case ACQUIRE: case GROUP_ENTER: case SCHED_OPEN: case OPEN_NODES:
                    return;
                default: break;
                }
            }
        }
    }
    for (Instance *i = p->instances; i; i = i->next) {
        Instance *body = native_body(i);
        if (body->storage && (i->compact_call || native_frame(body) != FULL_FRAME))
            i->static_stack = body->static_stack = true;
    }
}

/* Select scalar register results before allocating caller and callee
 * homes. The result ABI is independent of the argument packet: even
 * arguments still using the legacy layout cannot require a generic
 * scalar result slot. Only closed direct edges are eligible. */
static bool frame_register_candidate(Program *p, Instance *i) {
    bool mixed = i->typed_arguments && (i->typed_text_arguments || i->typed_list_arguments || i->typed_table_arguments);
    bool arguments = i->typed_arguments ? mixed : !i->function->receiver && i->function->inlining != INLINE_CALL;
    // A typed mixed packet can return its scalar directly even if it
    // needs a full frame solely for a text/list kernel, not an explicit
    // resource ceiling or handler. Ordinary legacy leaf arguments keep
    // their existing selection rules.
    return i != p->main && arguments && !i->typed_plain_packet &&
           (mixed || plain_word_frame(i)) && !i->tail_slots && !i->tail_loop && !i->compact_call &&
           !i->directives && !i->pin_slots && !i->entry_dispatch && !i->external_variant &&
           !i->exported && !i->thread_entry && !i->receiver_result && !typed_outcome_body(i) &&
           i->results == 1 && abi_scalar(unit_storage(i->result));
}

bool frame_register_candidates(Program *p) {
    if (p->arch != ARCH_AMD64 || p->testing || p->coverage || p->library ||
        p->has_tasks || p->threaded || p->contexts || p->cpu_regions || p->trials) return false;
    for (Instance *i = p->instances; i; i = i->next)
        if (frame_register_candidate(p, i)) return true;
    return false;
}

void select_frame_register_results(Program *p) {
    if (!frame_register_candidates(p)) return;
    for (Instance *i = p->instances; i; i = i->next) {
        i->native_frame_register_result = i->thread_borrow_relay || frame_register_candidate(p, i);
        bool returns = false;
        for (Instruction *op = i->first; op && i->native_frame_register_result; op = op->next) {
            if (op->pins || op->op == PIN || op->op == UNPIN || op->tail)
                i->native_frame_register_result = false;
            if (op->op == FINISH) {
                returns = true;
                if (!op->a || op->split_result ||
                    !(abi_scalar(unit_storage((Type)op->imm)) ||
                      (i->thread_borrow_relay && thread_word_type((Type)op->imm))))
                    i->native_frame_register_result = false;
            }
        }
        i->native_frame_register_result &= returns;
    }
    for (Instance *i = p->instances; i; i = i->next) {
        bool pins = i->pin_slots || i->directives;
        for (Instruction *op = i->first; op && !pins; op = op->next)
            pins = op->pins || op->op == PIN || op->op == UNPIN;
        for (Resource *r = i->resources; r; r = r->next)
            if (r->cleanup) r->cleanup->native_frame_register_result = false;
        for (Instruction *op = i->first; op; op = op->next)
            for (size_t j = 0; j < target_count(op); ++j)
                if (pins || !direct_argument_edge(op) ||
                    (!target_at(op, j)->typed_arguments && (op->resource || inline_call(op) || op->b || op->c)))
                    target_at(op, j)->native_frame_register_result = false;
    }
    for (Instance *i = p->instances; i; i = i->next) {
        bool inspect = i->native_frame_register_result;
        if (inspect) i->typed_register_result = true;
        for (Instruction *op = i->first; op; op = op->next)
            if (op->callee && op->callee->native_frame_register_result) inspect = true;
        if (inspect) reset_argument_storage(i);
    }
}

// Native non-owning typed entries already return the outcome status in RAX.
// A single scalar value can use RDX instead of an addressable result slot;
// no managed object, tagged payload or external entry participates in this ABI.
void select_typed_register_results(Program *p) {
    if (p->arch != ARCH_AMD64 || p->testing || p->coverage || p->library ||
        p->has_tasks || p->threaded || p->contexts || p->cpu_regions) return;
    bool *invalid_expanded = NULL;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->lowered) continue;
        for (Instruction *op = native_body(i)->first; op; op = op->next) {
            if (direct_argument_edge(op) && !op->pins) continue;
            for (size_t j = 0; j < target_count(op); ++j) {
                Instance *target = target_at(op, j);
                if (!invalid_expanded) invalid_expanded = allocate((size_t)p->instance_count * sizeof(*invalid_expanded));
                invalid_expanded[target->ordinal] = true;
            }
        }
    }
    for (Instance *i = p->instances; i; i = i->next) {
        Instance *body = native_body(i);
        if (i->typed_plain_packet || i->typed_list_take_arguments) continue;
        if (i->typed_list_borrowed_result) {
            // The closed borrow ABI already proves the two result words
            // refer to live caller storage. Return both in registers only
            // through an unaccounted leaf exit that preserves those words.
            bool valid = i->typed_arguments && body == i && native_frame(body) == LEAF_SPILLS &&
                         !body->directives && !i->pin_slots && !body->pin_slots &&
                         !(invalid_expanded && invalid_expanded[i->ordinal]) && i->caller_count;
            bool returns = false;
            for (unsigned j = 0; j < i->caller_count && valid; ++j) {
                Caller via = i->callers[j];
                valid = via.op && direct_argument_edge(via.op) && !via.op->pins &&
                        !native_body(via.instance)->directives;
            }
            for (Instruction *op = body->first; op && valid; op = op->next) {
                if (op->op != FINISH) continue;
                returns = true;
                valid = op->a && !op->split_result && !op->pins &&
                        body->storage[op->a].borrowed_list && body->storage[op->a].packed;
            }
            i->typed_register_span_result = valid && returns;
            size_t words = typed_argument_packet_word(typed_pair_arguments(i), (size_t)i->arguments);
            if (i->typed_register_span_result && words && words <= 2)
                i->typed_register_arguments = (uint8_t)words;
            continue;
        }
        if (i->native_frame_register_result) {
            // Early result selection must not erase the small incoming
            // packet optimization when placement still produced a leaf.
            size_t words=typed_argument_packet_word(typed_pair_arguments(i),(size_t)i->arguments);
            if (i->typed_arguments && body == i && native_frame(body) != FULL_FRAME &&
                !body->typed_text_borrowed && words && words <= 2 && i->caller_count &&
                !(invalid_expanded && invalid_expanded[i->ordinal]))
                i->typed_register_arguments = (uint8_t)words;
            continue;
        }
        if (body->outcome_leaf) {
            bool valid = i->typed_arguments && i->caller_count && i->arguments > 0 && i->arguments <= 2 &&
                         !body->directives && !i->pin_slots && !body->pin_slots &&
                         !(invalid_expanded && invalid_expanded[i->ordinal]) &&
                         !i->typed_text_arguments && !i->typed_list_arguments && !i->typed_table_arguments;
            for (unsigned j = 0; j < i->caller_count && valid; ++j) {
                Caller via = i->callers[j];
                valid = via.op && direct_argument_edge(via.op) && !via.op->pins &&
                        !native_body(via.instance)->directives;
            }
            if (valid) i->typed_register_arguments = body->typed_register_arguments = (uint8_t)i->arguments;
            continue;
        }
        if (!i->typed_arguments || body->directives || i->pin_slots || body->pin_slots ||
            i->results != 1 || !typed_word_result(i, i->result) || i->typed_text_result || i->typed_list_result || i->typed_table_result ||
            native_frame(body) == FULL_FRAME || (invalid_expanded && invalid_expanded[i->ordinal])) continue;
        bool valid = i->caller_count != 0, returns = false;
        for (unsigned j = 0; j < i->caller_count && valid; ++j) {
            Caller via = i->callers[j];
            valid = via.op && direct_argument_edge(via.op) && !via.op->pins &&
                    !native_body(via.instance)->directives;
        }
        for (Instruction *op = body->first; op && valid; op = op->next) {
            if (op->op != FINISH) continue;
            returns = true;
            valid = op->native && op->a && !op->split_result && typed_word_result(body, (Type)op->imm);
        }
        i->typed_register_result = body->typed_register_result = valid && returns;
        size_t words = typed_argument_packet_word(typed_pair_arguments(i), (size_t)i->arguments);
        if (i->typed_register_result && !body->typed_text_borrowed && words && words <= 2)
            i->typed_register_arguments = body->typed_register_arguments = (uint8_t)words;
    }
}

FrameMode native_frame(Instance *i) {
    if (i->typed_list_take_arguments || i->typed_text_take_arguments) return FULL_FRAME;
    if (i->outcome_leaf) return LEAF_SPILLS;
    if (typed_outcome_body(i)) return FULL_FRAME;
    if (i->accounted_calls) return ACCOUNTED_SPILLS;
    Function *f = i->function;
    if (i->tail_slots || i->recursive || i->needs_cleanup || i->resources || i->has_handlers ||
        f->stack || f->heap || f->recursion) return FULL_FRAME;
    bool borrow = !uses_pin(i, PIN_BX);
    for (Instruction *op = i->first; op; op = op->next) {
        if (drops_argument(i, op)) continue;
        if (!frame_independent(i, op)) return FULL_FRAME;
        if (op->dst && op->dst <= i->arguments && (!i->storage[op->dst].reg || vector_op(op)))
            borrow = false;
    }
    if (i->typed_text_borrowed) {
        if (!typed_text_leaf(i)) fatal("invalid borrowed whole text leaf");
        return TYPED_BORROWED_SPILLS;
    }
    if (!borrow || i->typed_arguments || i->arrays) return LEAF_SPILLS;
    if (i->pin_slots) return BORROWED_SPILLS;
    for (int j = i->arguments + 1; j < i->slots; ++j)
        if ((i->storage[j].offset || i->storage[j].zero_offset) && !i->storage[j].reg) return BORROWED_SPILLS;
    return BORROWED_ARGUMENTS;
}

static void pin(Range *ranges, int start, int count) {
    for (int j = 0; j < count; ++j) ranges[start + j].pinned = true;
}

static void pin_layout(Range *ranges, int start, int count, bool layout) {
    if (!layout) pin(ranges, start, count);
    else if (start) for (int j = 0; j < count; ++j) ranges[start + j].list_blocked = true;
}

static void fixed(Range *ranges, Instruction *op, bool layout) {
    if (op->op == IF_TAG || op->op == IF_REASON) return;
    int src = 1, dst = 1;
    if (op->op == INVOKE || thread_edge(op)) {
        src = call_inputs(op);
        dst = call_outputs(op);
    } else if (row_operation(op)) {
        src = row_slots(op, 1);
        dst = row_slots(op, 0);
    } else if (op->op == DB_READ || op->op == DB_OPEN) dst = (int)op->imm;
    else if (op->op == FAIL) { dst = 0; if (typed_outcome_payload(op)) src = value_slots(typed_outcome_payload(op)); }
    else if (op->op == CATCH && typed_outcome_payload(op) && op->dst) dst = value_slots(typed_outcome_payload(op));
    else if (op->op == OPEN_VIEW) dst = value_slots(op->imm);
    else if (op->op == TRIAL && op->dst) dst = 2;
    else if (op->op == POINTER_VIEW) dst = op->native_cell ? 1 : projected_slots(op->imm);
    else if (op->op == VIEW_LIST || op->op == COV_SAMPLE) src = (int)op->imm;
    else if (op->op == STACK_ARGS) src = stack_slots(op);
    else if (op->op == ARRAY_STORAGE && array_mode(op->imm) == ARRAY_VALUES) src = (int)(op->imm >> 32);
    else if (op->op == TEXT_JOIN || op->op == TEXT_FORMAT) src = (int)(op->imm & TEXT_PARTS);
    else if (op->op == BORROW_VIEW || op->op == ACQUIRE || (op->op == FINISH && op->a))
        src = value_slots(op->imm);
    pin_layout(ranges, op->dst, dst, layout);
    pin_layout(ranges, op->a, src, layout);
    pin_layout(ranges, op->b, op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 : (op->op == THREAD_START && op->b) ? 3 : 1, layout);
    pin_layout(ranges, op->c, path_indices(op) ? (int)path_indices(op) : 1, layout);
}

static void extend_range(Range *r, int pc, int block, uint64_t weight, bool write) {
    if (!r->first) {
        r->first = pc;
        r->block = write ? block : -1;
    } else if (r->block != block) r->block = -1;
    if (write) ++r->writes;
    r->last = pc;
    r->weight += weight;
}

static void touch(Range *r, int pc, int block, uint64_t weight, bool write) {
    r->scalar = true;
    extend_range(r, pc, block, weight, write);
}

enum { RETURNED_LIST = -3, CREATED_LIST = -2, UNKNOWN_LAYOUT = -1 };

static void vector_ranges(Range *ranges, Instruction *op, int pc, int block, uint64_t weight) {
    int slots[] = {op->dst, op->a, op->b, op->c};
    for (unsigned k = 0; k < 4; ++k) {
        int slot = slots[k];
        if (!slot) continue;
        Type type = unqualified(vector_operand(op, k));
        int count = vector_slots(op, k);
        Range *base = ranges + slot;
        if (!type) {
            for (int j = 0; j < count; ++j) touch(base + j, pc, block, weight, !k);
            continue;
        }
        if (base->vector && base->vector != type) {
            pin(ranges, slot, vector_lanes(base->vector));
            pin(ranges, slot, count);
        }
        base->vector = (uint8_t)type;
        for (int j = 0; j < count; ++j) {
            Range *r = base + j;
            if (r->group && r->group != slot) r->pinned = true;
            if (!k) r->origin = UNKNOWN_LAYOUT;
            r->group = slot;
        }
        extend_range(base, pc, block, weight, !k);
    }
}

static bool narrow_result(Instruction *i) {
    if (i->op == COPY && pointer_type(i->imm)) return false;
    Type type = instruction_type(i->imm);
    switch (i->op) {
    case COPY: break;
    case MATH:
        if ((i->imm >> 8) == DIV) return false;
        break;
    case CONVERT: type = i->imm >> 8; break;
    case GET: case ITER_LOAD: type = element(type); break;
    case ROW_GET: type = row_operand(i); break;
    default: return false;
    }
    return (unqualified(type) & ~WRAP) == I32;
}

static void list_layout(Range *ranges, Instruction *op, uint64_t weight) {
    int mutated = packed_mutation_list(op);
    if (mutated && op->op != REVERSE && op->op != SORT) ranges[mutated].length_mutated = true;
    if (packed_extension(op)) ranges[op->dst].length_mutated = true;
    if (op->op == POP || op->op == REMOVE || op->op == TABLE_REMOVE || op->op == ROW_REMOVE)
        ranges[op->a].origin = UNKNOWN_LAYOUT;
    if (path_indices(op)) {
        ranges[op->dst].origin = UNKNOWN_LAYOUT;
        return;
    }
    if (!op->dst || op->op == DROP) return;
    Range *dst = &ranges[op->dst];
    if (row_operation(op)) {
        for (int j = row_slots(op, 0); j; --j) dst[j - 1].origin = UNKNOWN_LAYOUT;
        return;
    }
    if (op->op == APPEND && op->native) {
        if (weight > 1) dst->weight += weight * 2;
        return;
    }
    if (op->op == SORT || op->op == REVERSE || op->op == SET || op->op == PAR_STORE ||
        op->op == EXTEND || op->op == INSERT || op->op == PAR_UNIQUE || parallel_output_edge(op)) return;
    if (op->op == INVOKE || thread_edge(op) || op->op == OPEN_VIEW || op->op == DB_READ || op->op == DB_OPEN) {
        int outputs = op->op == INVOKE || thread_edge(op) ? call_outputs(op) :
                      op->op == OPEN_VIEW ? value_slots(op->imm) : (int)op->imm;
        if (op->op == INVOKE && !op->dispatch && outputs == 1 && !dst->origin &&
            (op->callee->result & LIST) && scalar(element(op->callee->result))) {
            dst->origin = RETURNED_LIST;
            return;
        }
        for (int j = 0; j < outputs; ++j) dst[j].origin = UNKNOWN_LAYOUT;
        return;
    }
    Type type = instruction_type(op->imm);
    if (dst->origin || !(type & LIST) || !scalar(element(type))) dst->origin = UNKNOWN_LAYOUT;
    else if (op->op == NEW_LIST || op->op == CLONE || op->op == ARRAY_STORAGE) dst->origin = CREATED_LIST;
    else if (op->op == COPY) dst->origin = op->a;
    else dst->origin = UNKNOWN_LAYOUT;
}

static void loop_branch(Range *ranges, Instruction *op) {
    switch (op->op) {
    case GET: case ITER_LOAD: case ROW_GET: ranges[op->dst].loaded = true; break;
    case COPY: case CONVERT: case MATH: case COMPARE: case INTRINSIC: case POWER_MOD:
        ranges[op->dst].loaded = ranges[op->a].loaded || ranges[op->b].loaded || ranges[op->c].loaded;
        break;
    case IF_TRUE: case IF_FALSE:
        op->loaded_branch = !op->imm && ranges[op->a].loaded;
        break;
    case IF_COMPARE:
        op->loaded_branch = !(op->imm >> 16) && (ranges[op->a].loaded || ranges[op->b].loaded);
        break;
    default: break;
    }
}

static unsigned entry_cpu(Instance *fn) {
    return (fn->function->all_variants && profile_filter(fn->profile)) || fn->entry_dispatch ? DETECT_DISPATCH : 0;
}

static unsigned operation_cpu(Instruction *op) {
    if (op->inactive) return 0;
    if (op->op == IF_CPU || (op->dispatch && !op->dispatch->base)) return DETECT_DISPATCH;
    if (op->op != CPU_VALUE && op->op != CPU_HERE) return 0;
    if (op->imm >= MACHINE_FIELDS) fatal("invalid CPU field");
    return op->imm >= PERFORMANCE_CORES ? DETECT_TOPOLOGY : DETECT_PROCESSOR;
}

void refresh_cpu_reads(Instance *fn) {
    fn->reads_cpu = entry_cpu(fn);
    for (Instruction *op = fn->first; op; op = op->next) fn->reads_cpu |= operation_cpu(op);
}

static int layout_root(Range *ranges, int slot) {
    int root = slot;
    if (!ranges[root].text_group) ranges[root].text_group = root;
    while (ranges[root].text_group != root)
        root = ranges[root].text_group;
    while (slot != root) {
        int next = ranges[slot].text_group;
        ranges[slot].text_group = root;
        slot = next;
    }
    return root;
}

static void link_layout(Range *ranges, int dst, int src) {
    int a = layout_root(ranges, dst), b = layout_root(ranges, src);
    if (a < b) ranges[b].text_group = a;
    else ranges[a].text_group = b;
}

/* An allocating text transform has an independent result layout.
 * The typed kernel accepts either a native span/header or the contiguous
 * legacy input; a generic result, however, still requires generic input.
 * Close this implication from blocked result groups back to their source
 * groups, without forcing a typed result to inherit a legacy source. */
static void close_text_transform_blocks(Instance *fn, Range *ranges) {
    size_t count = 0, slots = (size_t)fn->slots;
    for (Instruction *op = fn->first; op; op = op->next)
        if (native_text_transform(fn, op)) ++count;
    if (!count) return;
    ArgumentLayout *layouts = allocate(slots * sizeof(*layouts));
    ArgumentDependency *edges = allocate((count + 1) * sizeof(*edges));
    size_t *queue = allocate(slots * sizeof(*queue)), edge = 0;
    for (size_t j = 0; j < slots; ++j)
        layouts[j].enabled = ranges[j].text_group != (int)j || !ranges[j].pinned;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (!native_text_transform(fn, op)) continue;
        size_t source = (size_t)layout_root(ranges, op->a), result = (size_t)layout_root(ranges, op->dst);
        if (source != result) require_argument_layout(layouts, edges, ++edge, result, source);
    }
    close_argument_layouts(layouts, edges, slots, queue);
    for (size_t j = 1; j < slots; ++j)
        if (!layouts[j].enabled) ranges[j].pinned = true;
}

static bool whole_copy(Instance *fn, Instruction *op) {
    return candidate_whole_copy(fn, op);
}

static bool whole_text_operation(Instance *fn, Instruction *op) {
    return whole_binary_text(fn, op);
}

static bool scalar_list(Type type) {
    return (type & LIST) && element_bytes(element(type)) < SLOT_SIZE;
}

static bool packed_reduction(Instruction *op) {
    unsigned operation = (unsigned)(op->imm >> 8) & 255;
    if (op->op != REDUCE || (operation != SUM && operation != MINIMUM && operation != MAXIMUM) || op->b || op->c) return false;
    Type type = instruction_type(op->imm);
    return (type & LIST) && (integer(element(type)) || floating(element(type)));
}

static bool slice_candidate(Instance *fn, Range *ranges, Instruction *op) {
    return op->op == VIEW && (op->scratch || ranges[op->a].list_borrowed || op->slice_plan) &&
           (op->a > fn->arguments || typed_list_argument(fn, op->a - 1)) &&
           op->dst > fn->arguments && scalar_list(instruction_type(op->imm));
}


static void mark_list_width(Range *r, unsigned width) {
    if (r->list_width && r->list_width != width) r->list_blocked = true;
    else r->list_width = (uint8_t)width;
}

static bool compact_list_storage(const Storage *slot) {
    return slot->list_home || slot->slice_home;
}

typedef struct {
    int destination, next;
} SliceEdge;


typedef struct {
    Instruction *writer, *reader;
    bool repeated_write, repeated_read;
} PacketUse;

static bool packet_use_range(PacketUse *uses, int slots, int first, int count, Instruction *op, bool write) {
    if (!first || !count) return true;
    if (first < 0 || first >= slots || count < 0 || count > slots - first) return false;
    for (int j = first; j < first + count; ++j) {
        PacketUse *use = uses + j;
        if (write) {
            use->repeated_write |= use->writer != NULL;
            use->writer = op;
        } else {
            use->repeated_read |= use->reader != NULL;
            use->reader = op;
        }
    }
    return true;
}

static bool packet_copy(Instance *fn, PacketUse *uses, int slot, Instruction *reader, bool text) {
    if (slot <= fn->arguments || slot >= fn->slots) return false;
    PacketUse *use = uses + slot;
    Instruction *op = use->writer;
    return op && !use->repeated_write && !use->repeated_read && use->reader == reader &&
           op->dst == slot && op->op == COPY && (text ? byte_string(op->imm) : scalar_list_type(op->imm)) &&
           op->a > 0 && op->a < fn->slots && op->a != slot && !op->b && !op->c &&
           !op->target && !op->reasons && !op->pins && !op->inactive;
}

static bool packet_owner_live(Instruction **chain, int count, Instruction *call, int owner, bool text, bool stack_packet) {
    unsigned remaining = 64;
    int next = count - 1;
    for (Instruction *op = chain[next]; op && remaining--; op = op->next) {
        if (op == call) return next < 0 && !packet_writes_slot(op->dst, instruction_output_slots(op), owner);
        if (next >= 0 && op == chain[next]) --next;
        // Dropping a non-owning caller stack span ends only its binding,
        // not the stack payload's proven call lifetime.
        if (stack_packet && op->op == DROP && op->dst == owner &&
            !op->target && !op->reasons && !op->resource && !op->pins) continue;
        // A scalar pop changes only the source
        // length, not its bytes or address. The already formed packet
        // has its own pointer/count and observes the original sequence.
        if (!text && op->op == POP && op->a == owner && scalar_list_type(instruction_type(op->imm)) &&
            !op->c && !op->contract && !op->target && !op->resource && !op->pins &&
            !packet_writes_slot(op->dst,instruction_output_slots(op),owner)) continue;
        if (op->target || op->reasons || op->resource || op->pins ||
            (op->op != COPY && op->op != DROP && op->op != CONSTANT &&
             op->op != MATH && op->op != CONVERT && op->op != COMPARE)) return false;
        if (packet_writes_slot(op->dst, instruction_output_slots(op), owner)) return false;
        if (op->op != COPY && op->op != DROP && op->op != CONSTANT && !direct(op)) return false;
    }
    return false;
}

static bool private_stack_span_packet(Instance *fn, PacketUse *uses, Instruction *copy, Instruction *call,
                                      int parameter, bool text) {
    int root = copy->a;
    if (text || call->callee->arguments != 1 || typed_fixed_argument(call->callee, parameter) ||
        root <= fn->arguments || root >= fn->slots) return false;
    PacketUse *source = uses + root;
    Instruction *pack = source->writer;
    return pack && pack->op == STACK_ARGS && pack->dst == root && !pack->contract && !pack->spreads &&
           !(pack->imm & PACK_OWNED) && scalar_list_type(instruction_type(pack->imm)) &&
           !source->repeated_write && !source->repeated_read && source->reader == copy;
}

static void project_borrowed_packets(Instance *fn, Range *ranges, bool lists, bool text) {
    bool calls = false;
    for (Instruction *op = fn->first; op; op = op->next)
        if ((borrowed_argument_edge(op) || parallel_output_edge(op)) && op->callee->typed_arguments &&
            ((lists && op->callee->typed_list_arguments) || (text && op->callee->typed_text_spans))) calls = true;
    if (!calls || fn->pointers || fn->resources) return;
    PacketUse *uses = allocate((size_t)fn->slots * sizeof(*uses));
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == DROP || op->op >= KEEP_ALIVE) continue;
        int other = op->op == DB_WRITE ? (int)op->imm :
                    op->op == VIEW ? 2 : op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        if (!packet_use_range(uses, fn->slots, op->dst, instruction_output_slots(op), op, true) ||
            !packet_use_range(uses, fn->slots, op->a, instruction_input_slots(op), op, false) ||
            !packet_use_range(uses, fn->slots, op->b, other, op, false) ||
            !packet_use_range(uses, fn->slots, op->c, third, op, false)) return;
    }
    for (Instruction *call = fn->first; call; call = call->next) {
        if (!(borrowed_argument_edge(call) || parallel_output_edge(call)) || !call->callee->typed_arguments ||
            (!(lists && call->callee->typed_list_arguments) && !(text && call->callee->typed_text_spans))) continue;
        for (int j = 0; j < call_inputs(call); ++j) {
            bool span = text && typed_text_span_argument(call->callee, j);
            if (typed_list_take_argument(call->callee, j) ||
                (!span && !(lists && typed_list_argument(call->callee, j)))) continue;
            Instruction *chain[8];
            int count = 0, slot = call->a + j;
            Instruction *reader = call;
            while (count < 8 && packet_copy(fn, uses, slot, reader, span)) {
                Instruction *copy = uses[slot].writer;
                chain[count++] = reader = copy;
                slot = copy->a;
            }
            bool reuse = false;
            while (count) {
                int root = chain[count - 1]->a;
                reuse = !ranges[root].list_projection &&
                        private_stack_span_packet(fn, uses, chain[count - 1], call, j, span);
                if (packet_owner_live(chain, count, call, root, span, reuse)) break;
                --count;
            }
            if (!count) continue;
            int root = chain[count - 1]->a;
            // The private stack span has the exact pointer/count layout.
            // Its sole read is a closed call-staging chain, so all copies
            // can share its two-word home. No owner is retained.
            if (reuse) {
                ranges[root].list_projection = true;
                ranges[root].span_target = 0;
            }
            for (int k = 0; k < count; ++k) {
                Range *r = &ranges[chain[k]->dst];
                r->span_target = reuse ? root : k ? chain[0]->dst : 0;
                if (span) {
                    r->text_projection = r->pinned = true;
                    Storage *projected = &fn->storage[chain[k]->dst];
                    projected->text_home = TEXT_HOME_SPAN;
                    projected->slice_home = projected->list_home = projected->borrowed_list = false;
                } else {
                    r->list_projection = true;
                    fn->storage[chain[k]->dst].slice_width = typed_list_width(call->callee, j);
                    fn->storage[chain[k]->dst].fixed_count = fixed_parameter_count(call->callee, j);
                }
            }
        }
    }
}

static void borrowed_list_layout(Storage *slot, unsigned width) {
    slot->list_home = slot->borrowed_list = slot->packed = true;
    slot->slice_width = width;
}

static void typed_list_parameter_layout(Instance *fn, Storage *slot, int index) {
    if (typed_list_take_argument(fn, index)) {
        slot->list_home = slot->packed = true;
        slot->slice_width = typed_list_width(fn, index);
    } else borrowed_list_layout(slot, typed_list_width(fn, index));
}

static void mark_borrowed_list_origins(Instance *fn, Range *ranges) {
    bool aliases = false;
    for (Instruction *op = fn->first; op; op = op->next)
        if ((fn->typed_list_arguments && (borrowed_list_view(fn,op) || borrowed_list_copy(fn,op))) ||
            (list_result_call(op) && op->callee->typed_list_borrowed_result)) aliases=true;
    if (!aliases) return;
    TextOrigin *groups = allocate((size_t)fn->slots * sizeof(*groups));
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if ((borrowed_list_copy(fn, op) && !op->cell_read_alias) ||
            (borrowed_list_view(fn, op) && !op->slice_plan))
            text_origin_link(groups, op->dst, op->a);
    for (int j = 1; j <= fn->arguments; ++j)
        if (typed_list_argument(fn, j - 1) && !typed_list_take_argument(fn, j - 1)) text_origin_mark(groups, j);
    for (Instruction *op = fn->first; op; op = op->next)
        if (list_result_call(op) && op->callee->typed_list_borrowed_result) text_origin_mark(groups, op->dst);
    for (int j = 1; j < fn->slots; ++j)
        if (text_origin_marked(groups, j)) ranges[j].list_borrowed = true;
}

static bool fixed_array_origin(Instance *fn, Instruction *op);
static bool fixed_array_copy(Instance *fn, Instruction *op);

/* Direct fixed storage has no list handle to connect to a rest packet.
 * Keep its origin group out of the packed-list dependency graph; the
 * native fixed-storage lifetime pass independently validates the read. */
static bool *fixed_span_sources(Instance *fn) {
    if (!fn->arrays) return NULL;
    bool mixed = false;
    for (Instruction *op = fn->first; op; op = op->next)
        mixed |= (op->op == STACK_ARGS && op->spreads && !op->contract && !(op->imm & PACK_OWNED)) ||
                 (op->op == THREAD_START && native_thread_span_packet(op->callee) && !op->callee->function->rest);
    if (!mixed) return NULL;
    TextOrigin *groups = allocate((size_t)fn->slots * sizeof(*groups));
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if (fixed_array_copy(fn, op)) text_origin_link(groups, op->a, op->dst);
    for (Instruction *op = fn->first; op; op = op->next) {
        if (fixed_array_origin(fn, op)) {
            int root = text_origin_root(groups, op->dst);
            if (groups[root].defined) groups[root].blocked = true;
            groups[root].defined = true;
            continue;
        }
        if (fixed_array_copy(fn, op) || op->op == DROP || op->op >= KEEP_ALIVE ||
            op->op == IF_TAG || op->op == IF_REASON || op->op == SET ||
            op->op == REVERSE || op->op == SORT) continue;
        int count = instruction_output_slots(op);
        for (int j = op->dst; j > 0 && j < fn->slots && j - op->dst < count; ++j)
            groups[text_origin_root(groups, j)].blocked = true;
    }
    bool *fixed = allocate((size_t)fn->slots);
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        int root = text_origin_root(groups, j);
        fixed[j] = groups[root].defined && !groups[root].blocked;
    }
    return fixed;
}

static void packed_list_homes(Instance *fn, Range *ranges) {
    unsigned view_count = 0, pairs = 0;
    mark_borrowed_list_origins(fn, ranges);
    bool *fixed_spreads = fixed_span_sources(fn);
    for (int j = 1; j < fn->slots; ++j) ranges[j].available = 0;
    for (int j = 1; j <= fn->arguments; ++j) {
        if (!typed_list_argument(fn, j - 1)) continue;
        Range *r = &ranges[j];
        r->list_create = true;
        r->list_borrowed = !typed_list_take_argument(fn, j - 1);
        mark_list_width(r, element_bytes(element(packet_argument_type(fn, j - 1))));
        layout_root(ranges, j);
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == KEEP_ALIVE && op->parallel_owner_slot) continue;
        Type type = instruction_type(op->imm);
        if (nested_scalar_path(op) && native_nested_list_home(fn->storage[op->dst])) {
            if (op->op != EXTEND) pin_layout(ranges, op->a, 1, true);
            pin_layout(ranges, op->b, 1, true);
            pin_layout(ranges, op->c, 1, true);
            continue;
        }
        int nested_store = nested_list_store_operand(op);
        if (nested_store && native_nested_list_home(fn->storage[op->dst])) {
            mark_list_width(&ranges[nested_store], element_bytes(element(element(type))));
            layout_root(ranges, nested_store);
            int index = op->op == INSERT ? op->a : op->b;
            pin_layout(ranges, index, 1, true);
            continue;
        }
        if ((op->op == GET || op->op == POP || op->op == REMOVE) &&
            native_nested_list_home(fn->storage[op->a])) {
            Range *r = &ranges[op->dst];
            r->list_create = true;
            r->list_borrowed = fn->storage[op->dst].borrowed_list;
            mark_list_width(r, element_bytes(element(element(type))));
            layout_root(ranges, op->dst);
            pin_layout(ranges, op->b, 1, true);
            continue;
        }
        bool numeric_list = scalar_list(type);
        unsigned width = numeric_list ? element_bytes(element(type)) : 0;
        if (op->op == STACK_ARGS && numeric_list && !op->contract &&
            !(op->imm & PACK_OWNED) && op->dst > fn->arguments) {
            // The argument packet is a caller-owned, nonescaping stack
            // array. A typed read-only callee needs only its pointer/count.
            // Keep the input packet homes compatible with all other users;
            // spread sources are read as contiguous typed spans in place.
            // Any incompatible consumer pins the output group to legacy.
            Range *r = &ranges[op->dst];
            r->list_create = r->list_borrowed = true;
            mark_list_width(r, width);
            layout_root(ranges, op->dst);
            for (unsigned j = 0; j < stack_count(op->imm); ++j) {
                int slot=op->a+(int)j;
                if (j<64 && (op->spreads & (UINT64_C(1)<<j)) &&
                    (!fixed_spreads || !fixed_spreads[slot]) &&
                    (ranges[slot].list_borrowed || ranges[slot].text_group)) {
                    mark_list_width(&ranges[slot],width);
                    layout_root(ranges,slot);
                    ++pairs;
                } else pin_layout(ranges,slot,1,true);
            }
            continue;
        }
        if ((op->op == NEW_LIST || (op->op == TABLE_COLLECT && native_table_operation(fn->storage, op))) &&
            numeric_list && op->dst > fn->arguments) {
            ranges[op->dst].list_create = true;
            mark_list_width(&ranges[op->dst], width);
            layout_root(ranges, op->dst);
            continue;
        }
        if (op->native_fixed_owner) {
            Range *r = &ranges[op->dst];
            r->list_create = true;
            mark_list_width(r, width);
            layout_root(ranges, op->dst);
            if (array_mode(op->imm) == ARRAY_VALUES)
                for (unsigned j = 0; j < op->imm >> 32; ++j)
                    pin_layout(ranges, op->a + (int)j, 1, true);
            continue;
        }
        if (slice_candidate(fn, ranges, op)) {
            if (op->slice_plan) {
                ranges[op->dst].snapshot_length = true;
                // The selected helper takes the actual contiguous source
                // span, regardless of whether it lives inline or on heap.
                // The destination's type/lifetime chooses its own layout.
                ranges[op->dst].list_create = true;
                ranges[op->dst].list_borrowed = op->slice_plan == SLICE_BORROW;
            } else {
                ranges[op->dst].slice_create = true;
                ++view_count;
            }
            mark_list_width(&ranges[op->dst], width);
            mark_list_width(&ranges[op->a], width);
            layout_root(ranges, op->dst);
            layout_root(ranges, op->a);
            continue;
        }
        if (op->op == COPY && numeric_list && op->cell_read_alias) {
            Range *r = &ranges[op->dst];
            r->snapshot_length = true;
            r->list_create = r->list_borrowed = true;
            mark_list_width(r, width);
            mark_list_width(&ranges[op->a], width);
            layout_root(ranges, op->dst);
            layout_root(ranges, op->a);
            continue;
        }
        if (op->op == COPY && numeric_list && ranges[op->dst].list_projection) {
            Range *r = &ranges[op->dst];
            r->list_create = r->list_borrowed = true;
            mark_list_width(r, width);
            layout_root(ranges, op->dst);
            mark_list_width(&ranges[op->a], width);
            layout_root(ranges, op->a);
            continue;
        }
        if (op->op == CLONE && numeric_list && ranges[op->a].list_borrowed &&
            op->dst > fn->arguments && !op->b && !op->c) {
            Range *r = &ranges[op->dst];
            r->list_create = true;
            mark_list_width(r, width);
            mark_list_width(&ranges[op->a], width);
            layout_root(ranges, op->dst);
            layout_root(ranges, op->a);
            ++pairs;
            continue;
        }
        if (((op->op == COPY && !op->target && !op->reasons) || op->op == CLONE) && numeric_list &&
            (op->a > fn->arguments || typed_list_argument(fn, op->a - 1)) &&
            (op->dst > fn->arguments || (borrowed_list_copy(fn, op) &&
             rebindable_list_parameter(fn, op->dst))) && !op->b && !op->c) {
            link_layout(ranges, op->a, op->dst);
            mark_list_width(&ranges[op->a], width);
            mark_list_width(&ranges[op->dst], width);
            if (op->dst <= fn->arguments) ranges[op->dst].snapshot_length = true;
            continue;
        }
        if (parallel_output_edge(op)) {
            mark_list_width(&ranges[op->dst], width);
            layout_root(ranges, op->dst);
            for (int j = 0; j < call_inputs(op); ++j) {
                int slot = op->a + j;
                if (typed_list_argument(op->callee, j)) {
                    mark_list_width(&ranges[slot], typed_list_width(op->callee, j));
                    layout_root(ranges, slot);
                } else pin_layout(ranges, slot, 1, true);
            }
            continue;
        }
        if (op->op == PAR_STORE && fn->parallel_output_packet && candidate_list_slot(fn, op->dst)) {
            mark_list_width(&ranges[op->dst], width);
            layout_root(ranges, op->dst);
            pin_layout(ranges, op->a, 1, true);
            pin_layout(ranges, op->b, 1, true);
            continue;
        }
        if (op->op == THREAD_JOIN && native_thread_list_result(op->callee)) {
            if (op->dst) {
                Range *r = &ranges[op->dst];
                r->list_create = true;
                mark_list_width(r, element_bytes(element(op->callee->result)));
                layout_root(ranges, op->dst);
            }
            pin_layout(ranges, op->a, 1, true);
            continue;
        }
        if ((op->op == INVOKE || parallel_read_argument_edge(op) ||
             (op->op == THREAD_START && native_thread_span_packet(op->callee))) &&
            op->callee->typed_arguments &&
            (op->callee->typed_list_arguments || op->callee->typed_list_result || op->callee->typed_product_lists)) {
            for (int j = 0; j < call_inputs(op); ++j) {
                int slot = op->a + j;
                if (typed_list_argument(op->callee, j) &&
                    !(op->op == THREAD_START && fixed_spreads && fixed_spreads[slot])) {
                    Type list = packet_argument_type(op->callee, j);
                    mark_list_width(&ranges[slot], element_bytes(element(list)));
                    layout_root(ranges, slot);
                } else pin_layout(ranges, slot, 1, true);
            }
            if (product_result_call(op)) {
                Record *result = record(op->callee->result);
                for (int j = 0; j < op->callee->results; ++j) {
                    int slot = op->dst + j;
                    if (op->callee->typed_product_lists & (UINT64_C(1) << j)) {
                        Range *r = &ranges[slot];
                        r->list_create = true;
                        mark_list_width(r, element_bytes(element(result->flat[j])));
                        layout_root(ranges, slot);
                    } else pin_layout(ranges, slot, 1, true);
                }
            } else if (list_result_call(op)) {
                Range *r = &ranges[op->dst];
                r->list_create = true;
                r->list_borrowed = op->callee->typed_list_borrowed_result;
                if (r->list_borrowed) r->snapshot_length = true;
                mark_list_width(r, element_bytes(element(op->callee->result)));
                layout_root(ranges, op->dst);
            } else if (!parallel_read_argument_edge(op)) pin_layout(ranges, op->dst, call_outputs(op), true);
            continue;
        }
        if (op->op == FINISH && op->native_product_forward) continue;
        if (op->op == FINISH && fn->typed_product_lists && op->a) {
            Record *result = record(fn->result);
            for (int j = 0; j < fn->results; ++j) {
                int slot = op->a + j;
                if (fn->typed_product_lists & (UINT64_C(1) << j)) {
                    mark_list_width(&ranges[slot], element_bytes(element(result->flat[j])));
                    layout_root(ranges, slot);
                } else pin_layout(ranges, slot, 1, true);
            }
            continue;
        }
        if (op->op == FINISH && fn->typed_list_result && op->a) {
            mark_list_width(&ranges[op->a], element_bytes(element((Type)op->imm)));
            layout_root(ranges, op->a);
            continue;
        }
        if (op->op == DROP) continue;
        if (op->op == POINTER_VIEW && op->native_cell && !projected_width(op->imm)) {
            mark_list_width(&ranges[op->a], element_bytes(element((Type)(op->imm & 65535u))));
            pin_layout(ranges, op->dst, 1, true);
            pin_layout(ranges, op->b, 1, true);
            continue;
        }
        if (op->op == PRINT && numeric_list && !(op->imm & END_PRINT)) {
            mark_list_width(&ranges[op->a], width);
            continue;
        }
        if (native_format_words(op) && fn->storage[op->dst].text_home ==
            (op->imm>>16?TEXT_HOME_STATIC:TEXT_HOME_OWNED)) {
            bool lists=false;
            for (unsigned j=0;j<(op->imm&TEXT_PARTS);++j)
                lists|=format_scalar_list((unsigned char)op->text[j]);
            if (lists) {
                for (unsigned j=0;j<(op->imm&TEXT_PARTS);++j) {
                    Type part=(unsigned char)op->text[j];
                    int slot=op->a+(int)j;
                    if (format_scalar_list(part)) {
                        mark_list_width(&ranges[slot],element_bytes(element(part)));
                        layout_root(ranges,slot);
                    } else pin_layout(ranges,slot,1,true);
                }
                continue;
            }
        }
        if (packed_comparison(op) && (op->a > fn->arguments || typed_list_argument(fn, op->a - 1)) &&
            (op->b > fn->arguments || typed_list_argument(fn, op->b - 1))) {
            mark_list_width(&ranges[op->a], width);
            mark_list_width(&ranges[op->b], width);
            pin_layout(ranges, op->dst, 1, true);
            layout_root(ranges, op->a);
            layout_root(ranges, op->b);
            ++pairs;
            continue;
        }
        if (packed_extension(op) && op->a > fn->arguments && op->dst > fn->arguments) {
            mark_list_width(&ranges[op->dst], width);
            mark_list_width(&ranges[op->a], width);
            layout_root(ranges, op->dst);
            layout_root(ranges, op->a);
            ++pairs;
            continue;
        }
        int mutated = packed_mutation_list(op);
        if (mutated) {
            mark_list_width(&ranges[mutated], width);
            if (op->op == POP || op->op == REMOVE) pin_layout(ranges, op->dst, 1, true);
            if (op->op == REMOVE || op->op == INSERT) pin_layout(ranges, op->b, 1, true);
            if (op->op == INSERT) pin_layout(ranges, op->a, 1, true);
            continue;
        }
        int searched = packed_search_list(op);
        if (searched) {
            mark_list_width(&ranges[searched], width);
            pin_layout(ranges, op->dst, 1, true);
            pin_layout(ranges, packed_search_needle(op), 1, true);
            continue;
        }
        if (packed_reduction(op)) {
            mark_list_width(&ranges[op->a], width);
            pin_layout(ranges, op->dst, 1, true);
            continue;
        }
        if (op->native && !path_indices(op)) {
            if ((op->op == APPEND || (op->op == SET && (!(op->imm & STREAM_STORE) || op->native_stream_owner))) &&
                numeric_list && !op->contract) {
                mark_list_width(&ranges[op->dst], width);
                pin_layout(ranges, op->a, 1, true);
                pin_layout(ranges, op->b, 1, true);
                pin_layout(ranges, op->c, 1, true);
                continue;
            }
            if (op->op == LENGTH || op->op == CHECK_INDEX || op->op == PREFETCH || op->op == ITER_BEGIN ||
                ((op->op == GET || op->op == ITER_END ||
                  op->op == ITER_LOAD || op->op == ITER_NEXT) && numeric_list)) {
                if (numeric_list) mark_list_width(&ranges[op->a], width);
                pin_layout(ranges, op->dst, 1, true);
                pin_layout(ranges, op->b, 1, true);
                pin_layout(ranges, op->c, 1, true);
                continue;
            }
        }
        fixed(ranges, op, true);
    }
    for (int j = fn->typed_list_arguments ? 1 : fn->arguments + 1; j < fn->slots; ++j) {
        Range *r = &ranges[j];
        if (!r->text_group) continue;
        Range *root = &ranges[layout_root(ranges, j)];
        if ((root->list_borrowed && r->list_create && !r->list_borrowed) ||
            (r->list_borrowed && root->list_create && !root->list_borrowed)) root->list_blocked = true;
        root->list_create |= r->list_create;
        root->list_borrowed |= r->list_borrowed;
        root->slice_create |= r->slice_create;
        root->snapshot_length |= r->snapshot_length;
        if (r->list_width) mark_list_width(root, r->list_width);
        root->list_blocked |= r->list_blocked || r->group || r->scalar || r->compact_word || fn->storage[j].text_home;
    }
    int *parents = NULL;
    bool *blocked = NULL;
    if (view_count || pairs) {
        size_t slots = (size_t)fn->slots;
        parents = allocate(slots * sizeof(*parents));
        blocked = allocate(slots * sizeof(*blocked));
        bool *reachable = allocate(slots * sizeof(*reachable));
        int *heads = allocate(slots * sizeof(*heads));
        int *queue = allocate(slots * sizeof(*queue));
        SliceEdge *edges = allocate(((size_t)view_count + 1) * sizeof(*edges));
        unsigned edge_count = 0, begin = 0, end = 0;
        for (Instruction *op = fn->first; op; op = op->next) {
            if (op->op == COPY && op->cell_read_alias) continue;
            if (op->op==STACK_ARGS && op->spreads && !op->contract && !(op->imm&PACK_OWNED) &&
                scalar_list(instruction_type(op->imm))) {
                for (unsigned j=0;j<stack_count(op->imm) && j<64;++j) {
                    int slot=op->a+(int)j;
                    if ((op->spreads & (UINT64_C(1)<<j)) && ranges[slot].text_group &&
                        (!fixed_spreads || !fixed_spreads[slot]))
                        link_dependency(parents,layout_root(ranges,op->dst),layout_root(ranges,slot));
                }
                continue;
            }
            if (op->op == CLONE && scalar_list((Type)op->imm) && ranges[op->a].list_borrowed) {
                // A typed outcome independently fixes the destination's
                // owner home; do not let its nominal FAIL consumer block
                // the source span in the ordinary packed-layout graph.
                if (!fn->outcome_list_slots || !fn->outcome_list_slots[op->dst])
                    link_dependency(parents, layout_root(ranges, op->a), layout_root(ranges, op->dst));
                continue;
            }
            if (packed_comparison(op) && (op->a > fn->arguments || typed_list_argument(fn, op->a - 1)) &&
                (op->b > fn->arguments || typed_list_argument(fn, op->b - 1))) {
                link_dependency(parents, layout_root(ranges, op->a), layout_root(ranges, op->b));
                continue;
            }
            if (packed_extension(op) && op->a > fn->arguments && op->dst > fn->arguments) {
                link_dependency(parents, layout_root(ranges, op->a), layout_root(ranges, op->dst));
                continue;
            }
            if (op->slice_plan || !slice_candidate(fn, ranges, op)) continue;
            int source = layout_root(ranges, op->a), destination = layout_root(ranges, op->dst);
            link_dependency(parents, source, destination);
            edges[++edge_count] = (SliceEdge){destination, heads[source]};
            heads[source] = (int)edge_count;
        }
        for (int j = fn->typed_list_arguments ? 1 : fn->arguments + 1; j < fn->slots; ++j) {
            Range *r = &ranges[j];
            if (!r->text_group || layout_root(ranges, j) != j) continue;
            int component = dependency_root(parents, j);
            blocked[component] |= r->list_blocked || (!r->list_create && !r->slice_create) || !r->list_width;
            if (r->list_create && r->list_width) {
                reachable[j] = true;
                queue[end++] = j;
            }
        }
        while (begin < end) {
            int source = queue[begin++];
            if (blocked[dependency_root(parents, source)]) continue;
            for (int edge = heads[source]; edge; edge = edges[edge].next) {
                int destination = edges[edge].destination;
                if (!reachable[destination]) {
                    reachable[destination] = true;
                    queue[end++] = destination;
                }
            }
        }
        for (int j = fn->typed_list_arguments ? 1 : fn->arguments + 1; j < fn->slots; ++j) {
            Range *r = &ranges[j];
            if (r->text_group && layout_root(ranges, j) == j && r->slice_create && !reachable[j])
                blocked[dependency_root(parents, j)] = true;
        }
    }
    for (int j = fn->typed_list_arguments ? 1 : fn->arguments + 1; j < fn->slots; ++j) {
        Range *r = &ranges[j];
        if (!r->text_group) continue;
        int home = layout_root(ranges, j);
        Range *root = &ranges[home];
        // Rebound view generations need a complete live-range proof
        // before a cached register length may cross control-flow joins.
        // The native pointer/count home always remains authoritative.
        if (root->snapshot_length) r->length_mutated = true;
        if (root->list_blocked || (parents && blocked[dependency_root(parents, home)])) continue;
        if (root->slice_create && root->list_borrowed) {
            borrowed_list_layout(&fn->storage[j], root->list_width);
            r->pinned = true;
        } else if (root->slice_create) {
            fn->storage[j].slice_home = true;
            fn->storage[j].slice_width = root->list_width;
            fn->storage[j].packed = true;
            r->pinned = true;
        } else if (root->list_create) {
            fn->storage[j].list_home = true;
            if (root->list_borrowed)
                borrowed_list_layout(&fn->storage[j], root->list_width);
            r->pinned = true;
        }
    }
}

static bool text_range_home(Storage slot) {
    return slot.text_home == TEXT_HOME_SPAN || slot.text_home == TEXT_HOME_SLICE;
}

unsigned text_span_parts(Instance *fn, Instruction *op) {
    if (replace_shape(op)) {
        if (fn->storage[op->dst].text_home != TEXT_HOME_OWNED) return 3;
        int sources[] = {op->a, op->b, op->c};
        for (unsigned j = 0; j < 3; ++j)
            if (!fn->storage[sources[j]].text_home || text_range_home(fn->storage[sources[j]])) return 3;
        return 0;
    }
    if (op->op == TEXT_JOIN && fn->storage[op->dst].text_home == TEXT_HOME_OWNED) {
        unsigned count = whole_join_parts(fn, op);
        for (unsigned j = 0; j < count; ++j)
            if (text_range_home(fn->storage[op->a + (int)j])) return count;
    } else if ((op->op == CONCAT || op->op == TEXT_EXTEND) &&
               fn->storage[op->dst].text_home == TEXT_HOME_OWNED &&
               (text_range_home(fn->storage[op->a]) || text_range_home(fn->storage[op->b])))
        return op->op == CONCAT ? 2 : 1;
    return 0;
}

static void borrowed_text_homes(Instance *fn, Range *ranges) {
    bool any = fn->typed_text_spans != 0 || fn->typed_text_result == TEXT_HOME_SLICE || fn->typed_text_result == TEXT_HOME_SPAN;
    if (!any)
        for (Instruction *op = fn->first; op; op = op->next)
            if ((text_view_shape(op) && ranges[op->dst].text_view) ||
                (text_result_call(op) && (op->callee->typed_text_result == TEXT_HOME_SLICE || op->callee->typed_text_result == TEXT_HOME_SPAN))) {
                any = true;
                break;
            }
    if (!any) return;
    bool *spans = text_span_shapes(fn, false, ranges);
    for (int j = 1; j < fn->slots; ++j) {
        Storage *slot = &fn->storage[j];
        if (ranges[j].text_slice) {
            if (slot->text_home != TEXT_HOME_OWNED) fatal("owned text slice escaped its layout");
            slot->text_home = TEXT_HOME_SLICE;
            slot->slice_home = true;
            ranges[j].pinned = true;
            continue;
        }
        if (!spans || !spans[j]) continue;
        if (slot->text_home != TEXT_HOME_STATIC && slot->text_home != TEXT_HOME_LITERAL)
            fatal("borrowed text span escaped its static layout");
        slot->text_home = TEXT_HOME_SPAN;
        ranges[j].pinned = true;
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        unsigned count = text_span_parts(fn, op);
        if (!count) continue;
        unsigned bytes = (unsigned)typed_argument_bytes(2 * count);
        if (fn->call_stack_bytes < bytes) fn->call_stack_bytes = bytes;
    }
}

typedef struct {
    int owner, first, last, write, drop;
    bool blocked, interference;
} LocalTextLoan;

/* A slot can be both the union-find root for a group of views and one
 * of its possible owning homes: group fields (owner/first/last/owners/
 * blocked) and per-owner generation fields (next/write/drop/interference)
 * are independent, so they share one compiler-only array. */
typedef struct {
    int owner, first, last, next, write, drop;
    unsigned owners;
    bool blocked, interference, pieces;
} MultiTextLoan;

struct TextDropPlan { Instruction *drop, *after, *original_next, *early, *early_anchor; int witness, after_position; };

static unsigned text_loan_home(Instance *fn, const unsigned char *kinds, int slot) {
    if (!kinds) return fn->storage[slot].text_home;
    return kinds[slot] == 2 ? TEXT_HOME_OWNED : kinds[slot] == 3 ? TEXT_HOME_SLICE : TEXT_HOME_VALUE;
}

static void record_text_loan(Instance *fn, const unsigned char *kinds, const int *pieces, TextOrigin *groups, MultiTextLoan *loans,
                             int first, int count, int pc) {
    if (!first) return;
    if (first < 0 || first >= fn->slots || count < 0 || count > fn->slots - first)
        fatal("invalid text loan range");
    for (int j = first; j < first + count; ++j) {
        unsigned home = text_loan_home(fn, kinds, j);
        if (home != TEXT_HOME_SLICE && (!pieces || !pieces[j])) continue;
        MultiTextLoan *loan = &loans[text_origin_root(groups, j)];
        if (!loan->owner) continue;
        if (pieces && pieces[j]) loan->pieces = true;
        text_loan_note_use(pc, &loan->first, &loan->last);
    }
}

/* A lexical interval may contain a DROP on an error arm that never
 * reaches a later successful view use. For a single defining owner and
 * an acyclic graph, check definite owner liveness on each actual edge.
 * A failed definition leaves the incoming state unchanged. This does
 * not lengthen a lifetime or add runtime storage. */
static bool view_loan_range(Instance *fn, const unsigned char *kinds, const int *pieces, TextOrigin *groups,
                            int root, int first, int count) {
    if (!first) return false;
    if (first < 0 || first >= fn->slots || count < 0 || count > fn->slots - first)
        fatal("invalid forward text loan range");
    for (int j = first; j < first + count; ++j)
        if ((text_loan_home(fn, kinds, j) == TEXT_HOME_SLICE || (pieces && pieces[j])) &&
            text_origin_root(groups, j) == root) return true;
    return false;
}

static bool forward_text_loan(Instance *fn, const unsigned char *kinds, const int *pieces, TextOrigin *groups,
                              int root, int owner, int operations, size_t *budget) {
    if (fn->pointers || fn->resources || fn->tail_slots || fn->tail_loop ||
        owner <= fn->arguments || operations < 0 || (size_t)operations > *budget) return false;
    *budget -= (size_t)operations;
    unsigned definitions = 0;
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->target && op->op != LABEL && op->target->position <= (size_t)pc) return false;
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        if (op->dst && op->dst <= owner && owner - op->dst < instruction_output_slots(op)) ++definitions;
    }
    if (definitions != 1 || pc != operations) return false;
    // No runtime tag: these are compiler facts, 0 unreachable, 1 maybe
    // dead, 2 definitely live from the sole successful definition.
    unsigned char *states = allocate((size_t)operations + 2);
    states[1] = 1;
    pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        unsigned char live = states[pc];
        if (!live) continue;
        if (op->target && op->op != LABEL) {
            size_t target = op->target->position;
            if (target > (size_t)operations) return false;
            text_owner_flow_merge(states + target, live);
        }
        if (op->op == DROP) {
            if (op->dst == owner) live = 1;
        } else if (op->op != IF_TAG && op->op != IF_REASON && op->op < KEEP_ALIVE) {
            int outputs = instruction_output_slots(op);
            int other = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                        op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
            int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
            if ((view_loan_range(fn, kinds, pieces, groups, root, op->dst, outputs) ||
                 view_loan_range(fn, kinds, pieces, groups, root, op->a, instruction_input_slots(op)) ||
                 view_loan_range(fn, kinds, pieces, groups, root, op->b, other) ||
                 view_loan_range(fn, kinds, pieces, groups, root, op->c, third)) && live != 2)
                return false;
            if (op->dst && op->dst <= owner && owner - op->dst < outputs) live = 2;
        }
        if (op->op != JUMP && op->op != FAIL && op->op != PROPAGATE && op->op != FINISH)
            text_owner_flow_merge(states + pc + 1, live);
    }
    return true;
}

/* A loan created and consumed inside one straight segment of a loop
 * does not need to keep its temporary owner alive on the backedge. Check
 * the exact generation, exclude all entries into its interior, and require
 * each derived slot to be defined before its first read in that segment.
 * This is separate from an entry-stable owner proof; a previous iteration's
 * borrowed pointer cannot be carried across a replacement of this owner. */
static bool iteration_text_loan(Instance *fn, const unsigned char *kinds, const int *pieces, TextOrigin *groups,
                                int root, int owner, const MultiTextLoan *loan, MultiTextLoan generation,
                                const int *rewind, int operations, size_t *budget) {
    // This check runs independently for every possible owner. Each
    // generation must cover the whole derived-view segment, even when a
    // callee conditionally selects a different parameter's span.
    if (generation.interference ||
        !text_loan_iteration_interval(loan->first, loan->last, generation.write, generation.drop,
                                      rewind[generation.write], rewind[loan->last]) ||
        operations < 0 || (size_t)operations > *budget || fn->resources || fn->pointers || fn->has_handlers ||
        fn->tail_loop || fn->tail_slots) return false;
    *budget -= (size_t)operations;
    bool *defined = allocate((size_t)fn->slots * sizeof(*defined));
    int pc = 0;
    unsigned owner_defs = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->target && op->op != LABEL &&
            !text_loan_iteration_edge(generation.write, loan->last, pc, (int)op->target->position)) return false;
        if (generation.drop && pc == generation.drop && (op->op != DROP || op->dst != owner)) return false;
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        int outputs = instruction_output_slots(op);
        if (pc < generation.write || pc > loan->last) continue;
        if (op->dst && op->dst <= owner && owner - op->dst < outputs) ++owner_defs;
        if (op->op == FINISH || op->op == PROPAGATE || op->resource || op->pins || op->tail || inline_call(op)) return false;
        int other = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                    op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        int starts[] = {op->a, op->b, op->c};
        int counts[] = {instruction_input_slots(op),other,third};
        for (unsigned j = 0; j < 3; ++j) {
            if (!starts[j]) continue;
            for (int k = starts[j]; k < starts[j] + counts[j]; ++k)
                if ((text_loan_home(fn, kinds, k) == TEXT_HOME_SLICE || (pieces && pieces[k])) &&
                    text_origin_root(groups, k) == root && !defined[k]) return false;
        }
        for (int k = op->dst; op->dst && k < op->dst + outputs; ++k) {
            if ((text_loan_home(fn, kinds, k) != TEXT_HOME_SLICE && (!pieces || !pieces[k])) ||
                text_origin_root(groups, k) != root) continue;
            // A piece list and its extracted views already passed the
            // closed piece use/producer graph. Require their exact local
            // definition too, not just the source view definition.
            bool piece = pieces && pieces[k] && (view_list_producer(fn, op) || piece_result_call(op) ||
                         view_list_copy(fn, op) || (op->op == GET && pieces[op->a]));
            if (defined[k] || !(text_view_shape(op) || text_alias_shape(op) || returned_span_sources(op) || piece)) return false;
            defined[k] = true;
        }
    }
    return owner_defs == 1;
}

/* The old retained-slice lowering sometimes drops a header immediately
 * after view formation. A local view or piece loan can instead extend that exact
 * owner generation. Only a single ordinary compiler-generated DROP may
 * move: no redefinition, independent use after the old destruction or
 * explicit control edge may cross the closed region. Unhandled failures
 * still release the owning home during ordinary frame unwinding. */
static bool whole_text_read_packet(Instruction *copy) {
    for (;;) {
        Instruction *drop = copy->next;
        if (copy->op != COPY || !string((Type)copy->imm) || !copy->a || copy->a == copy->dst ||
            copy->b || copy->c || copy->target || copy->reasons || copy->pins || copy->inactive ||
            !drop || drop->op != DROP || drop->dst != copy->a || drop->target || drop->reasons ||
            drop->pins || drop->inactive || drop->profile != copy->profile) return false;
        int slot = copy->dst;
        Instruction *next = drop->next;
        if (!next) return false;
        if (next->op == COPY && next->a == slot) {
            copy = next;
            continue;
        }
        Instruction *end = next->next;
        if (!end || end->op != DROP || end->dst != slot || end->pins || end->target ||
            end->reasons || end->inactive) return false;
        if (next->op == INVOKE && next->callee && !next->dispatch && next->a &&
            next->a <= slot && slot-next->a < call_inputs(next))
            return typed_text_argument(next->callee,slot-next->a);
        return next->a == slot && !next->b && !next->c &&
               (next->op == LENGTH || (next->op == PRINT && string((Type)next->imm)));
    }
}

static bool text_owner_transfer_drop(Instruction *previous, int owner) {
    if (!previous || previous->a != owner || previous->dst == owner) return false;
    if (previous->op == COPY && string((Type)previous->imm))
        return !whole_text_read_packet(previous);
    return repeat_last_use_shape(previous) || validation_last_use_shape(previous);
}

static bool plan_text_owner_drop(Instance *fn, int owner, const MultiTextLoan *loan,
                                  MultiTextLoan generation, const int *rewind, const int *pieces, int witness, TextDropPlan *plans,
                                  bool scalar_pins) {
    if (loan->owners != 1 || loan->blocked || !generation.interference ||
        generation.write <= 0 || generation.write >= loan->first || loan->last < loan->first ||
        fn->resources || fn->needs_cleanup || fn->pointers || fn->has_handlers ||
        fn->tail_loop || fn->tail_slots || (fn->pin_slots && !scalar_pins) || fn->function->inlining == INLINE_CALL)
        return false;
    bool iteration = !loan->pieces && loan->last < rewind[generation.write] &&
                     rewind[loan->last] == rewind[generation.write];
    if (!iteration && rewind[generation.write] >= loan->first) return false;
    int pc = 0, destruction = 0;
    int endpoint = iteration ? loan->last : text_loan_closing_position(loan->last, rewind[loan->last]);
    // A list used in a loop keeps the original storage live through
    // the backedge. Permit only its immediately adjacent exit labels,
    // not an arbitrary forward extension through unrelated work.
    if (endpoint > loan->last) {
        Instruction *at = fn->first;
        for (int j = 1; j < endpoint && at; ++j) at = at->next;
        while (at && at->next && at->next->op == LABEL) { at = at->next; ++endpoint; }
    }
    Instruction *drop = NULL, *after = NULL, *previous = NULL;
    unsigned pin_mask=0;
    bool pin_mask_set=false;
    for (Instruction *op = fn->first; op; previous = op, op = op->next) {
        ++pc;
        if (pc < loan->first) continue;
        if (pc > endpoint) break;
        if (pc == endpoint) after = op;
        if (scalar_pins) {
            if (pin_mask_set && op->pins!=pin_mask) return false;
            pin_mask=op->pins; pin_mask_set=true;
        }
        if ((!scalar_pins && op->pins) || op->resource || op->tail || op->op == PIN || op->op == UNPIN || inline_call(op) ||
            op->op == FINISH || op->op == PROPAGATE ||
            (op->op == LABEL && (expand_loop(op->target) || op->target->hoist)))
            return false;
        if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        // Through a loop, a live list keeps the source borrowed even on
        // the final backedge. Do not delay ownership through early list
        // destruction; only a direct alias transfer preserves its loan.
        if (endpoint > loan->last && drop && op->op == DROP && pieces && pieces[op->dst] &&
            fn->storage[op->dst].view_list_home &&
            (!previous || !view_list_copy(fn, previous) || previous->a != op->dst ||
             previous->dst == op->dst || pieces[previous->dst] != pieces[op->dst])) return false;
        bool writes = op->dst && op->dst <= owner && owner - op->dst < instruction_output_slots(op);
        if (writes) {
            if (op->op != DROP || op->dst != owner || drop || op->inactive || op->target || op->reasons ||
                text_owner_transfer_drop(previous,owner))
                return false;
            drop = op;
            destruction = pc;
            continue;
        }
        if (drop) {
            int inputs = instruction_input_slots(op);
            int other = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                        op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
            int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
            if ((op->a && op->a <= owner && owner - op->a < inputs) ||
                (op->b && op->b <= owner && owner - op->b < other) ||
                (op->c && op->c <= owner && owner - op->c < third) || op->profile != drop->profile)
                return false;
        }
    }
    if (!drop || !after || drop == after || (!iteration && rewind[destruction] >= destruction)) return false;
    pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->target && op->op != LABEL &&
            !loan_drop_edge_closed((size_t)destruction, (size_t)endpoint + 1, (size_t)pc, op->target->position))
            return false;
    }
    TextDropPlan *plan = &plans[destruction];
    if (plan->drop && plan->drop != drop) return false;
    if (!plan->drop || plan->after_position < endpoint)
        *plan = (TextDropPlan){.drop = drop, .after = after, .witness = witness, .after_position = endpoint};
    return true;
}

static int apply_text_owner_drops(Instance *fn, TextDropPlan *plans, int count, bool undo) {
    for (int j = 1; j <= count; ++j) {
        TextDropPlan *plan = &plans[undo ? count + 1 - j : j];
        if (!plan->drop) continue;
        if (undo && plan->early) {
            Instruction **early = &fn->first;
            while (*early && *early != plan->early) early = &(*early)->next;
            if (!*early) fatal("lost statically scheduled early text destruction");
            *early = plan->early->next;
        }
        Instruction **link = &fn->first;
        if (!undo || plan->after) {
            while (*link && *link != plan->drop) link = &(*link)->next;
            if (!*link) fatal("lost statically extended text source");
            if (!undo) plan->original_next = plan->drop->next;
            *link = plan->drop->next;
        }
        if (!undo) {
            if (!plan->after) continue;
            link = &plan->after->next;
        } else {
            link = &fn->first;
            while (*link && *link != plan->original_next) link = &(*link)->next;
            if (*link != plan->original_next) fatal("lost original text source destruction position");
        }
        plan->drop->next = *link;
        *link = plan->drop;
        if (!undo && plan->early) {
            Instruction **early = &fn->first;
            while (*early && *early != plan->early_anchor) early = &(*early)->next;
            if (!*early) fatal("lost static text destruction edge");
            if (plan->early_anchor->op == LABEL) early = &plan->early_anchor->next;
            plan->early->next = *early;
            *early = plan->early;
        }
    }
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op == LABEL) op->target->position = (size_t)pc;
        fn->last = op;
    }
    return pc;
}

typedef struct {
    TextLoanStep *steps;
    TextLoanState *states;
    uint64_t *live_in;
    bool *harmful, *direct_future;
    unsigned *predecessors;
    Instruction **order;
    bool valid;
} OriginLoanFlow;

static uint64_t loan_range_mask(const uint8_t *indices, int slots, int first, int count) {
    uint64_t mask = 0;
    for (int j = first; j && j < slots && j-first < count; ++j)
        if (indices[j]) mask |= UINT64_C(1) << (indices[j]-1);
    return mask;
}

static OriginLoanFlow *origin_loan_flow(Instance *fn, const unsigned char *kinds, const int *pieces,
                                       TextOrigin *groups, int root, int owner, int operations, size_t *budget) {
    if (pieces || operations < 0 || (size_t)operations > *budget || fn->resources || fn->pointers ||
        fn->tail_slots || fn->tail_loop) return NULL;
    *budget -= (size_t)operations;
    uint8_t *indices = allocate((size_t)fn->slots);
    unsigned views = 0;
    for (int j = 1; j < fn->slots; ++j)
        if (text_loan_home(fn,kinds,j) == TEXT_HOME_SLICE && text_origin_root(groups,j) == root) {
            if (views == 64) return NULL;
            indices[j] = (uint8_t)++views;
        }
    size_t size = (size_t)operations+2;
    OriginLoanFlow *flow = allocate(sizeof(*flow));
    flow->steps = allocate(size*sizeof(*flow->steps));
    flow->states = allocate(size*sizeof(*flow->states));
    flow->live_in = allocate(size*sizeof(*flow->live_in));
    flow->harmful = allocate(size*sizeof(*flow->harmful));
    flow->direct_future = allocate(size*sizeof(*flow->direct_future));
    flow->predecessors = allocate(size*sizeof(*flow->predecessors));
    flow->order = allocate(size*sizeof(*flow->order));
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (++pc > operations) return NULL;
        flow->order[pc] = op;
        TextLoanStep *step = &flow->steps[pc];
        if (op->target && op->op != LABEL) {
            if (op->target->position <= (size_t)pc || op->target->position > (size_t)operations) return NULL;
            step->target = (unsigned)op->target->position;
            ++flow->predecessors[step->target];
        }
        step->falls = op->op != JUMP && op->op != FAIL && op->op != PROPAGATE && op->op != FINISH;
        if (step->falls) ++flow->predecessors[pc+1];
        if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        int output = instruction_output_slots(op);
        step->kills = loan_range_mask(indices,fn->slots,op->dst,output);
        if (op->dst && op->dst <= owner && owner-op->dst < output)
            step->owner_event = op->op == DROP ? TEXT_OWNER_DROPPED : TEXT_OWNER_DEFINED;
        if (op->op == DROP) continue;
        int inputs = instruction_input_slots(op);
        int second = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                     op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        step->uses = loan_range_mask(indices,fn->slots,op->a,inputs) |
                     loan_range_mask(indices,fn->slots,op->b,second) |
                     loan_range_mask(indices,fn->slots,op->c,third);
        step->direct_use = (op->a && op->a <= owner && owner-op->a < inputs) ||
                           (op->b && op->b <= owner && owner-op->b < second) ||
                           (op->c && op->c <= owner && owner-op->c < third);
        step->consuming_growth = op->dst == owner && text_growth_shape(op) && !op->pins &&
                                 !op->resource && !op->tail && !op->inactive;
        if (!step->kills) continue;
        if (output != 1 || !op->dst || !indices[op->dst]) return NULL;
        step->make = step->kills;
        uint64_t sources = returned_span_sources(op);
        if (sources) {
            for (uint64_t bits = sources; bits; bits &= bits-1) {
                int source = op->a + (int)__builtin_ctzll(bits);
                if (source <= 0 || source >= fn->slots) return NULL;
                step->source_owner |= source == owner;
                if (indices[source]) step->sources |= UINT64_C(1) << (indices[source]-1);
            }
        } else {
            if (!text_view_shape(op) && !text_alias_shape(op)) return NULL;
            step->source_owner = op->a == owner;
            if (indices[op->a]) step->sources = UINT64_C(1) << (indices[op->a]-1);
        }
    }
    if (pc != operations) return NULL;
    flow->valid = text_loan_origin_flow(flow->steps,operations,flow->states,flow->live_in,
                                        flow->harmful,flow->direct_future);
    return flow;
}

static bool origin_edge_needs_owner(OriginLoanFlow *flow, int pc, int next) {
    TextLoanState state = flow->states[pc];
    return ((state.live_origins | state.dead_origins) & flow->live_in[next]) != 0 ||
           flow->direct_future[next];
}

static bool plan_forward_view_owner(Instance *fn, int owner, const MultiTextLoan *loan,
                                    int operations, int witness, TextDropPlan *plans, size_t *budget,
                                    const unsigned char *kinds, const int *pieces, TextOrigin *groups, int root, OriginLoanFlow *flow) {
    if (loan->pieces || loan->blocked || owner <= fn->arguments || operations < 0 ||
        (size_t)operations > *budget || fn->resources || fn->needs_cleanup || fn->pointers ||
        fn->tail_slots || fn->tail_loop || fn->pin_slots || fn->function->inlining == INLINE_CALL)
        return false;
    *budget -= (size_t)operations;
    size_t size = (size_t)operations+2;
    int *targets = allocate(size*sizeof(*targets));
    bool *falls = allocate(size*sizeof(*falls)), *uses = allocate(size*sizeof(*uses));
    bool *reaches_use = allocate(size*sizeof(*reaches_use));
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (++pc > operations) return false;
        if (op->target && op->op != LABEL) {
            if (op->target->position <= (size_t)pc || op->target->position > (size_t)operations) return false;
            targets[pc] = (int)op->target->position;
        }
        falls[pc] = op->op != JUMP && op->op != FAIL && op->op != PROPAGATE && op->op != FINISH;
        if (op->op != DROP && op->op != IF_TAG && op->op != IF_REASON && op->op < KEEP_ALIVE) {
            int second = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                         op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
            int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
            uses[pc] = view_loan_range(fn,kinds,pieces,groups,root,op->dst,instruction_output_slots(op)) ||
                       view_loan_range(fn,kinds,pieces,groups,root,op->a,instruction_input_slots(op)) ||
                       view_loan_range(fn,kinds,pieces,groups,root,op->b,second) ||
                       view_loan_range(fn,kinds,pieces,groups,root,op->c,third);
        }
    }
    if (pc != operations) return false;
    text_loan_forward_reads(targets, falls, uses, reaches_use, operations);
    pc = 0;
    int definition = 0, first_drop = 0, last_drop = 0, later_drop = 0;
    Instruction *endpoint = NULL, *previous = NULL;
    for (Instruction *op = fn->first; op; previous = op, op = op->next) {
        ++pc;
        if (pc == loan->last) endpoint = op;
        if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE ||
            !op->dst || op->dst > owner || owner - op->dst >= instruction_output_slots(op)) continue;
        if (op->op != DROP) {
            if (definition || pc >= loan->first) return false;
            definition = pc;
            continue;
        }
        if (op->dst != owner || !definition || op->inactive || op->pins || op->target ||
            op->resource || op->tail || op->reasons || plans[pc].drop) return false;
        if (pc <= loan->last && (flow ? flow->harmful[pc] : reaches_use[pc+1])) {
            if (text_owner_transfer_drop(previous,owner)) return false;
            if (!first_drop) first_drop = pc;
            last_drop = pc;
        } else if (pc > loan->last && !later_drop) later_drop = pc;
    }
    if (!definition || !first_drop || !endpoint || loan->last < first_drop) return false;
    int end = later_drop ? later_drop : loan->last;
    if (!later_drop)
        while (endpoint->next && endpoint->next->op == LABEL) {
            endpoint = endpoint->next;
            ++end;
        }
    pc = 0;
    Instruction *old = NULL;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (pc == first_drop) old = op;
        if (pc < first_drop || pc > end) continue;
        if (op->resource || op->pins || op->tail || op->op == PIN || op->op == UNPIN ||
            inline_call(op) || op->op == FINISH || op->op == PROPAGATE || op->profile != old->profile)
            return false;
        if (op->target && op->op != LABEL && op->target->position > (size_t)end) return false;
        if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE || op->op == DROP) continue;
        int inputs = instruction_input_slots(op);
        int second = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                     op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        if ((op->a && op->a <= owner && owner-op->a < inputs) ||
            (op->b && op->b <= owner && owner-op->b < second) ||
            (op->c && op->c <= owner && owner-op->c < third)) return false;
    }
    pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (pc < first_drop || pc > last_drop || op->op != DROP || op->dst != owner ||
            !(flow ? flow->harmful[pc] : reaches_use[pc+1])) continue;
        plans[pc] = (TextDropPlan){.drop = op, .after = !later_drop && pc == last_drop ? endpoint : NULL,
                                  .witness = witness, .after_position = end};
    }
    if (flow && !later_drop) {
        TextDropPlan *moved = &plans[last_drop];
        for (int j = first_drop; j < end && !moved->early; ++j) {
            TextLoanStep step = flow->steps[j];
            Instruction *branch = flow->order[j];
            bool split = branch->op == IF_TRUE || branch->op == IF_FALSE || branch->op == IF_COMPARE ||
                         branch->op == IF_TAG || branch->op == IF_REASON || branch->op == IF_CPU;
            if (!split || !step.falls || !step.target || step.target > (unsigned)end) continue;
            bool takes = origin_edge_needs_owner(flow,j,(int)step.target);
            bool falls_need = origin_edge_needs_owner(flow,j,j+1);
            if (takes == falls_need) continue;
            int early = takes ? j+1 : (int)step.target;
            if (flow->predecessors[early] != 1) continue;
            Instruction *anchor = flow->order[early];
            if (anchor->op == DROP && text_loan_home(fn,kinds,anchor->dst) == TEXT_HOME_OWNED) continue;
            if (anchor->profile != moved->drop->profile) continue;
            moved->early = allocate(sizeof(*moved->early));
            *moved->early = *moved->drop;
            moved->early->next = NULL;
            moved->early_anchor = anchor;
        }
    }
    return true;
}

static int text_owner_event_position(Instance *fn, const unsigned char *kinds, const int *pieces,
                                     TextOrigin *groups, int root, const MultiTextLoan *loan,
                                     Instruction *op, int owner, int pc) {
    if (pc != loan->last || loan->pieces || op->dst != owner || !text_growth_shape(op) ||
        op->pins || op->resource || op->tail || op->inactive || pc == INT_MAX)
        return pc;
    if (op->op == TEXT_EXTEND)
        return view_loan_range(fn, kinds, pieces, groups, root, op->b, 1) ? pc+1 : pc;
    return view_loan_range(fn, kinds, pieces, groups, root, op->a, instruction_input_slots(op)) ? pc+1 : pc;
}

static int independent_text_origin(Instance *fn, Instruction *op) {
    uint64_t sources = returned_span_sources(op);
    if (sources) return text_loan_single_slot(sources, op->a, fn->slots - op->a);
    return (text_view_shape(op) || text_alias_shape(op)) ? op->a : 0;
}

static void prove_independent_text_loans(Instance *fn, int operations, const unsigned char *kinds,
                                          const int *rewind, bool *borrowed, TextDropPlan *drops, size_t *budget) {
    bool unresolved = false;
    for (int j = 1; j < fn->slots; ++j)
        unresolved |= text_loan_home(fn, kinds, j) == TEXT_HOME_SLICE && !borrowed[j];
    if (!unresolved || (size_t)operations > *budget) return;
    *budget -= (size_t)operations;
    size_t n = (size_t)fn->slots;
    TextOrigin *views = allocate(n * sizeof(*views));
    MultiTextLoan *loans = allocate(n * sizeof(*loans));
    uint8_t *proven = allocate(n);
    for (int j = 0; j < fn->slots; ++j) views[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (!op->dst || op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE ||
            text_loan_home(fn, kinds, op->dst) != TEXT_HOME_SLICE) continue;
        int source = independent_text_origin(fn, op);
        if (source && text_loan_home(fn, kinds, source) == TEXT_HOME_SLICE)
            text_origin_link(views, op->dst, source);
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        if (op->op == FINISH && op->a && text_loan_home(fn, kinds, op->a) == TEXT_HOME_SLICE)
            loans[text_origin_root(views, op->a)].blocked = true;
        int output = instruction_output_slots(op);
        for (int j = op->dst; j && j < fn->slots && j - op->dst < output; ++j) {
            if (text_loan_home(fn, kinds, j) != TEXT_HOME_SLICE) continue;
            MultiTextLoan *loan = &loans[text_origin_root(views, j)];
            int source = j == op->dst ? independent_text_origin(fn, op) : 0;
            if (source && text_loan_home(fn, kinds, source) == TEXT_HOME_SLICE) continue;
            if (!source || text_loan_home(fn, kinds, source) != TEXT_HOME_OWNED ||
                (loan->owner && loan->owner != source)) loan->blocked = true;
            else {
                loan->owner = source;
                loan->owners = 1;
            }
        }
    }
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        record_text_loan(fn, kinds, NULL, views, loans, op->dst, instruction_output_slots(op), pc);
        record_text_loan(fn, kinds, NULL, views, loans, op->a, instruction_input_slots(op), pc);
        int second = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                     op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        record_text_loan(fn, kinds, NULL, views, loans, op->b, second, pc);
        record_text_loan(fn, kinds, NULL, views, loans, op->c, third, pc);
    }
    for (int j = 1; j < fn->slots; ++j) {
        if (text_loan_home(fn, kinds, j) != TEXT_HOME_SLICE || borrowed[j]) continue;
        int root = text_origin_root(views, j);
        MultiTextLoan *loan = &loans[root];
        if (!loan->owner || !loan->first || loan->blocked) continue;
        if (!proven[root]) {
            if ((size_t)operations > *budget) return;
            *budget -= (size_t)operations;
            MultiTextLoan generation = {0};
            int owner = loan->owner;
            pc = 0;
            for (Instruction *op = fn->first; op; op = op->next) {
                ++pc;
                if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
                if (op->dst && op->dst <= owner && owner - op->dst < instruction_output_slots(op)) {
                    int at = text_owner_event_position(fn, kinds, NULL, views, root, loan, op, owner, pc);
                    text_loan_owner_event(loan->first, loan->last, at, op->op == DROP,
                                          &generation.write, &generation.drop, &generation.interference);
                }
            }
            bool safe = !generation.interference && text_loan_interval(loan->first, loan->last,
                generation.write, generation.drop, rewind[generation.write], rewind[loan->last]);
            if (!safe) safe = iteration_text_loan(fn, kinds, NULL, views, root, owner, loan, generation,
                                                  rewind, operations, budget) ||
                              forward_text_loan(fn, kinds, NULL, views, root, owner, operations, budget);
            if (!safe && drops)
                safe = plan_text_owner_drop(fn, owner, loan, generation, rewind, NULL, j, drops, false);
            if (!safe) {
                OriginLoanFlow *flow = origin_loan_flow(fn,kinds,NULL,views,root,owner,operations,budget);
                safe = flow && flow->valid;
                if (!safe && drops)
                    safe = plan_forward_view_owner(fn, owner, loan, operations, j, drops, budget, kinds, NULL, views, root, flow);
            }
            proven[root] = safe ? 2 : 1;
            if (safe) borrowed[owner] = true;
        }
        borrowed[j] = proven[root] == 2;
    }
}

/* The same lifetime proof is used before an interprocedural unique
 * result is selected and again when its native homes are assigned. */
static bool *prove_local_text_views(Instance *fn, int operations, const unsigned char *kinds, const int *pieces, TextDropPlan *drops) {
    // Direct whole-string split/lines can create a loan without a VIEW.
    bool any = pieces != NULL;
    for (Instruction *op = fn->first; !any && op; op = op->next)
        if ((text_view_shape(op) || returned_span_sources(op)) && text_loan_home(fn, kinds, op->dst) == TEXT_HOME_SLICE) {
            any = true;
            break;
        }
    if (!any) return NULL;
    TextOrigin *groups = allocate((size_t)fn->slots * sizeof(*groups));
    MultiTextLoan *loans = allocate((size_t)fn->slots * sizeof(*loans));
    int *rewind = allocate(((size_t)operations + 1) * sizeof(*rewind));
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next) {
        uint64_t result_sources = returned_span_sources(op);
        if ((text_view_shape(op) || text_alias_shape(op) || result_sources) && text_loan_home(fn, kinds, op->dst) == TEXT_HOME_SLICE) {
            if (result_sources) {
                bool owned = false;
                for (uint64_t bits = result_sources; bits; bits &= bits - 1) {
                    int anchor = op->a + (int)__builtin_ctzll(bits);
                    unsigned source = text_loan_home(fn, kinds, anchor);
                    if (source == TEXT_HOME_OWNED || source == TEXT_HOME_SLICE) {
                        text_origin_link(groups, op->dst, anchor);
                        owned = true;
                    } else if (kinds ? kinds[anchor] != 1 :
                               source != TEXT_HOME_STATIC && source != TEXT_HOME_LITERAL && source != TEXT_HOME_SPAN)
                        fatal("inconsistent text result origin");
                }
                if (!owned) fatal("text result loan lacks its local owner");
            } else {
                unsigned source = text_loan_home(fn, kinds, op->a);
                if (source != TEXT_HOME_OWNED && source != TEXT_HOME_SLICE) fatal("inconsistent text slice origin");
                text_origin_link(groups, op->dst, op->a);
            }
        }
    }
    if (pieces) {
        for (int j = 1; j < fn->slots; ++j)
            if (pieces[j]) text_origin_link(groups, j, pieces[j]);
        for (Instruction *op = fn->first; op; op = op->next) {
            if (!op->dst || !pieces[op->dst]) continue;
            for (uint64_t bits = piece_result_sources(op); bits; bits &= bits - 1) {
                int source = op->a + (int)__builtin_ctzll(bits);
                unsigned home = text_loan_home(fn, kinds, source);
                if (home == TEXT_HOME_OWNED || home == TEXT_HOME_SLICE)
                    text_origin_link(groups, op->dst, source);
            }
        }
    }
    for (int j = 1; j < fn->slots; ++j)
        if (text_loan_home(fn, kinds, j) == TEXT_HOME_SLICE || (pieces && pieces[j]))
            text_origin_mark(groups, j);
    for (int j = 1; j < fn->slots; ++j) {
        if (text_loan_home(fn, kinds, j) != TEXT_HOME_OWNED || !text_origin_marked(groups, j)) continue;
        MultiTextLoan *loan = &loans[text_origin_root(groups, j)];
        loans[j].next = loan->owner;
        loan->owner = j;
        ++loan->owners;
    }
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op == LABEL) op->target->position = (size_t)pc;
    }
    if (pc != operations) fatal("invalid text loan operation count");
    pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->target && op->op != LABEL && op->target->position < (size_t)pc)
            rewind[op->target->position] = pc;
        // A borrowed span has no destructor. Its loan ends at the last
        // actual read/definition, not at the discarded descriptor's DROP.
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        if (op->op == FINISH && op->a && (text_loan_home(fn, kinds, op->a) == TEXT_HOME_SLICE || (pieces && pieces[op->a])))
            loans[text_origin_root(groups, op->a)].blocked = true;
        record_text_loan(fn, kinds, pieces, groups, loans, op->dst, instruction_output_slots(op), pc);
        record_text_loan(fn, kinds, pieces, groups, loans, op->a, instruction_input_slots(op), pc);
        int other = op->op == DB_WRITE ? (int)op->imm :
                    op->op == VIEW ? 2 : op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        record_text_loan(fn, kinds, pieces, groups, loans, op->b, other, pc);
        record_text_loan(fn, kinds, pieces, groups, loans, op->c, third, pc);
    }
    if (pc != operations) fatal("invalid text loan operation count");
    // The source is allowed to be edited/rebound before formation or
    // after the final borrowed use. Inspect its exact generation only
    // after collecting the entire view interval, including nested views.
    pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (!op->dst || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        int count = instruction_output_slots(op);
        if (op->dst < 0 || op->dst >= fn->slots || count < 0 || count > fn->slots - op->dst)
            fatal("invalid text owner range");
        for (int j = op->dst; j < op->dst + count; ++j) {
            if (text_loan_home(fn, kinds, j) != TEXT_HOME_OWNED) continue;
            MultiTextLoan *loan = &loans[text_origin_root(groups, j)];
            if (!loan->owner || !loan->first) continue;
            MultiTextLoan *generation = &loans[j];
            int at = text_owner_event_position(fn, kinds, pieces, groups, text_origin_root(groups, j), loan, op, j, pc);
            text_loan_owner_event(loan->first, loan->last, at, op->op == DROP,
                                  &generation->write, &generation->drop, &generation->interference);
        }
    }
    text_loan_rewinds(rewind, operations);
    bool *borrowed = allocate((size_t)fn->slots * sizeof(*borrowed));
    unsigned char *proven = allocate((size_t)fn->slots);
    size_t budget = 65536;
    for (int j = 1; j < fn->slots; ++j) {
        unsigned home = text_loan_home(fn, kinds, j);
        // Report the proven whole owner as an anchor, not as a span home.
        if (home != TEXT_HOME_SLICE && !(home == TEXT_HOME_OWNED && text_origin_marked(groups, j))) continue;
        int root = text_origin_root(groups, j);
        MultiTextLoan *loan = &loans[root];
        if (!loan->owner || loan->blocked) continue;
        if (!proven[root]) {
            bool safe = true;
            for (int owner = loan->owner; owner; owner = loans[owner].next) {
                MultiTextLoan generation = loans[owner];
                bool lexical = loan->owners == 1 && !generation.interference &&
                    text_loan_interval(loan->first, loan->last, generation.write, generation.drop,
                                       rewind[generation.write], rewind[loan->last]);
                // When a view may select between several owners, require
                // each possible owner to be definitely live at every
                // reachable use. A single runtime pointer/length is enough;
                // no owner selector or retain operation is necessary.
                if (!lexical && !iteration_text_loan(fn, kinds, pieces, groups, root, owner, loan, generation, rewind, operations, &budget) &&
                    !forward_text_loan(fn, kinds, pieces, groups, root, owner, operations, &budget)) {
                    if (drops && plan_text_owner_drop(fn, owner, loan, generation, rewind, pieces, j, drops, false))
                        continue;
                    OriginLoanFlow *flow = origin_loan_flow(fn,kinds,pieces,groups,root,owner,operations,&budget);
                    if ((flow && flow->valid) ||
                        (drops && plan_forward_view_owner(fn, owner, loan, operations, j, drops, &budget, kinds, pieces, groups, root, flow)))
                        continue;
                    safe = false;
                    break;
                }
            }
            proven[root] = safe ? 2 : 1;
        }
        borrowed[j] = proven[root] == 2;
    }
    if (!pieces) prove_independent_text_loans(fn, operations, kinds, rewind, borrowed, drops, &budget);
    return borrowed;
}

static void borrow_local_text_views(Instance *fn, int operations, const int *pieces) {
    bool *borrowed = prove_local_text_views(fn, operations, NULL, pieces, NULL);
    if (!borrowed) return;
    for (int j = 1; j < fn->slots; ++j)
        if (borrowed[j] && fn->storage[j].text_home == TEXT_HOME_SLICE) {
            fn->storage[j].text_home = TEXT_HOME_SPAN;
            fn->storage[j].slice_home = false;
        }
}

/* The view-list home pass already closes all list aliases and rejects
 * escaping lists. Close the text-element aliases as well before letting
 * them borrow an existing whole-string or slice allocation. Each candidate
 * list has one producer; every later read of the list or a derived text view
 * is recorded against that producer's original source. */
static bool piece_text_range(Instance *fn, const int *pieces, const Storage *layout, int first, int count) {
    if (!first) return false;
    if (first < 0 || first >= fn->slots || count < 0 || count > fn->slots - first) return true;
    for (int j = first; j < first + count; ++j)
        if (pieces[j] && !layout[j].view_list_home) return true;
    return false;
}

static bool piece_span_plan(Instance *fn, const unsigned char *kinds, const bool *external, const Storage *layout, int **result) {
    bool any = false;
    for (Instruction *op = fn->first; op; op = op->next) {
        int source = view_list_producer(fn, op) ? op->a : piece_plan_source(fn, op, kinds, external);
        if (source && layout[op->dst].view_list_home && (kinds[source] == 2 || kinds[source] == 3 ||
            (kinds[source] == 1 && external && external[source]))) {
            any = true;
            break;
        }
    }
    if (!any) return true;
    size_t slots = (size_t)fn->slots;
    TextOrigin *lists = allocate(slots * sizeof(*lists)), *views = allocate(slots * sizeof(*views));
    int *sources = allocate(slots * sizeof(*sources)), *item_sources = allocate(slots * sizeof(*item_sources));
    unsigned *producers = allocate(slots * sizeof(*producers));
    int *pieces = allocate(slots * sizeof(*pieces));
    for (int j = 0; j < fn->slots; ++j) lists[j].parent = views[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (view_list_copy(fn, op) && layout[op->dst].view_list_home)
            text_origin_link(lists, op->a, op->dst);
        if (candidate_whole_copy(fn, op)) text_origin_link(views, op->a, op->dst);
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        bool local = view_list_producer(fn, op);
        if ((!local && !piece_result_call(op)) || !layout[op->dst].view_list_home) continue;
        int root = text_origin_root(lists, op->dst), source = local ? op->a : piece_plan_source(fn, op, kinds, external);
        ++producers[root];
        if (source && (kinds[source] == 2 || kinds[source] == 3 ||
                       (kinds[source] == 1 && external && external[source]))) sources[root] = source;
    }
    for (int j = 1; j < fn->slots; ++j) {
        if (!layout[j].view_list_home) continue;
        int root = text_origin_root(lists, j);
        if (!sources[root]) continue;
        if (producers[root] != 1) return false;
        pieces[j] = sources[root];
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op != GET || !pieces[op->a] || !layout[op->a].view_list_home) continue;
        if (op->dst <= fn->arguments || op->dst >= fn->slots || !op->b || op->c ||
            direct(op) || !string(element(instruction_type(op->imm)))) return false;
        int root = text_origin_root(views, op->dst), source = pieces[op->a];
        if (item_sources[root] && item_sources[root] != source) return false;
        item_sources[root] = source;
    }
    for (int j = 1; j < fn->slots; ++j) {
        int source = item_sources[text_origin_root(views, j)];
        if (!source) continue;
        if (j <= fn->arguments || pieces[j]) return false;
        pieces[j] = source;
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        int outputs = instruction_output_slots(op), inputs = instruction_input_slots(op);
        int second = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                     op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        bool dst = piece_text_range(fn, pieces, layout, op->dst, outputs);
        bool a = piece_text_range(fn, pieces, layout, op->a, inputs);
        bool b = piece_text_range(fn, pieces, layout, op->b, second);
        bool c = piece_text_range(fn, pieces, layout, op->c, third);
        if (!dst && !a && !b && !c) continue;
        if (b || c) return false;
        if (dst && !a && op->op == GET && pieces[op->a] && layout[op->a].view_list_home &&
            pieces[op->dst] == pieces[op->a]) continue;
        if (dst && a && candidate_whole_copy(fn, op) && pieces[op->dst] == pieces[op->a]) continue;
        if (dst || !a || inputs != 1) return false;
        // Exactly the read-only operations already supported by compact
        // view-list element spans; unfamiliar calls or result forwarding
        // may escape and are intentionally not treated as local reads.
        if ((op->op == LENGTH && direct(op)) || (direct(op) && text_read_shape(op)) ||
            (op->op == PRINT && string((Type)op->imm) && !op->b && !op->c) ||
            (op->op == COUNT && direct(op) && !op->b && byte_string(instruction_type(op->imm))) ||
            (op->op == PARSE_INT && !op->b && !op->c) || native_text_transform(fn, op)) continue;
        return false;
    }
    *result = pieces;
    return true;
}

static int *mark_text_views(Instance *fn, Range *ranges, int *count) {
    int operations = *count;
    bool incoming = false;
    for (Instruction *op = fn->first; op; op = op->next) incoming |= text_result_call(op) || piece_result_call(op) || product_result_call(op);
    unsigned char *kinds = allocate((size_t)fn->slots);
    bool *literal = NULL;
    for (Instruction *op = fn->first; op; op = op->next)
        if ((view_list_producer(fn, op) || piece_result_call(op)) && fn->storage[op->dst].view_list_home) {
            literal = allocate((size_t)fn->slots * sizeof(*literal));
            break;
        }
    int *pieces = NULL;
    bool *external = literal ? external_piece_sources(fn, true, fn->typed_text_arguments) : NULL;
    bool planned = read_whole_layout(fn, NULL, incoming, true, true, kinds, literal, literal != NULL);
    if (planned && literal) {
        planned = piece_span_plan(fn, kinds, external, fn->storage, &pieces);
        if (planned && pieces) {
            // External backing storage outlives the whole call; only local
            // ownership generations require exact scheduled drop intervals.
            remove_external_piece_intervals(fn, pieces, kinds, external, ranges);
            TextDropPlan *drops = allocate(((size_t)operations + 1) * sizeof(*drops));
            bool *borrowed = prove_local_text_views(fn, operations, kinds, pieces, drops);
            bool deferred = false;
            for (int j = 1; j < fn->slots; ++j) {
                if (pieces[j] && (!borrowed || !borrowed[pieces[j]])) { planned = false; break; }
            }
            for (int j = 1; j <= operations; ++j) deferred |= drops[j].drop != NULL;
            int plan_count = operations;
            if (planned && deferred) {
                operations = apply_text_owner_drops(fn, drops, plan_count, false);
                borrowed = prove_local_text_views(fn, operations, kinds, pieces, NULL);
                for (int j = 1; j < fn->slots; ++j)
                    if (pieces[j] && (!borrowed || !borrowed[pieces[j]])) { planned = false; break; }
                for (int j = 1; planned && j <= plan_count; ++j)
                    if (drops[j].drop && (!borrowed || !borrowed[drops[j].witness])) planned = false;
                if (!planned) operations = apply_text_owner_drops(fn, drops, plan_count, true);
            }
            if (planned && !piece_call_origin_homes(fn, kinds, external, borrowed, ranges)) {
                if (deferred) operations = apply_text_owner_drops(fn, drops, plan_count, true);
                planned = false;
            }
        }
    }
    if (!planned) {
        pieces = NULL;
        if (external)
            for (int j = 1; j < fn->slots; ++j)
                if (external[j]) ranges[j].piece_span = false;
        memset(kinds, 0, (size_t)fn->slots);
        if (literal) memset(literal, 0, (size_t)fn->slots * sizeof(*literal));
        if (!literal || !read_whole_layout(fn, NULL, incoming, true, true, kinds, literal, false)) {
            if (!fn->typed_text_arguments && !fn->typed_text_result && !incoming) return NULL;
            memset(kinds, 0, (size_t)fn->slots);
            if (!read_whole_layout(fn, NULL, incoming, true, false, kinds, NULL, false)) return NULL;
        }
    }
    if (!pieces) {
        bool direct_views = false;
        for (int j = 1; j < fn->slots; ++j) direct_views |= kinds[j] == 3;
        if (direct_views) {
            TextDropPlan *drops = allocate(((size_t)operations + 1) * sizeof(*drops));
            prove_local_text_views(fn, operations, kinds, NULL, drops);
            bool deferred = false;
            for (int j = 1; j <= operations; ++j) deferred |= drops[j].drop != NULL;
            if (deferred) {
                int plan_count = operations;
                operations = apply_text_owner_drops(fn, drops, plan_count, false);
                bool *borrowed = prove_local_text_views(fn, operations, kinds, NULL, NULL);
                bool valid = true;
                for (int j = 1; j <= plan_count; ++j)
                    if (drops[j].drop && (!borrowed || !borrowed[drops[j].witness])) valid = false;
                if (!valid) operations = apply_text_owner_drops(fn, drops, plan_count, true);
            }
        }
    }
    for (int j = 1; j < fn->slots; ++j) {
        if (kinds[j] == 3) ranges[j].text_slice = true;
        ranges[j].literal_span = literal && literal[j];
        if (pieces && pieces[j]) ranges[pieces[j]].piece_span = true;
    }
    for (Instruction *op = fn->first; op; op = op->next)
        if (candidate_text_view(fn, op, true) && kinds[op->dst]) ranges[op->dst].text_view = true;
    *count = operations;
    return pieces;
}

static void native_words(Range *range, unsigned words) {
    if (range->native_words && range->native_words != words) fatal("inconsistent native frame storage");
    range->pinned = range->compact_word = true;
    range->native_words = (uint8_t)words;
}

/* The selected real-thread rest packet is independent stack storage,
 * even when the caller has a linear thread handle and therefore cannot
 * select the general local owning-list layout. Preserve only the proven
 * closed packet's non-owning pointer/count homes in that resource frame. */
static bool thread_span_source_frame(Instance *fn) {
    if (!thread_only_resource_frame(fn)) return false;
    for (Instruction *op = fn->first; op; op = op->next)
        if ((op->op == STACK_ARGS && op->spreads && !op->contract && !(op->imm & PACK_OWNED)) ||
            (op->op == THREAD_START && native_thread_span_packet(op->callee) && !op->callee->function->rest) ||
            (op->op == THREAD_JOIN && native_thread_list_result(op->callee)) ||
            thread_borrow_relay_edge(op)) return true;
    return false;
}

static void thread_rest_span_homes(Instance *fn, Range *ranges) {
    bool any = false;
    for (Instruction *op = fn->first; op; op = op->next)
        any |= op->op == THREAD_START && native_thread_span_packet(op->callee) && op->callee->function->rest;
    if (!any) return;
    TextOrigin *groups = allocate((size_t)fn->slots * sizeof(*groups));
    uint8_t *widths = allocate((size_t)fn->slots);
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == COPY && scalar_list_type((Type)op->imm) && op->a && op->dst && !op->b && !op->c)
            text_origin_link(groups, op->a, op->dst);
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op != THREAD_START || !native_thread_span_packet(op->callee) || !op->callee->function->rest) continue;
        int argument = (int)__builtin_ctzll(op->callee->typed_list_arguments);
        int root = text_origin_root(groups, op->a + argument);
        unsigned width = typed_list_width(op->callee, argument);
        if (root <= fn->arguments || (widths[root] && widths[root] != width))
            fatal("invalid closed thread rest span origin");
        widths[root] = (uint8_t)width;
    }
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        unsigned width = widths[text_origin_root(groups, j)];
        if (!width) continue;
        borrowed_list_layout(&fn->storage[j], width);
        ranges[j].pinned = true;
        ranges[j].list_borrowed = true;
        ranges[j].list_create = true;
        mark_list_width(&ranges[j], width);
    }
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == STACK_ARGS && fn->storage[op->dst].borrowed_list) op->native = true;
}

static bool usage(Instance *fn, Range *ranges, LoopWindow **windows, bool *leaf, bool *drops, bool whole_text, bool eliminate_duties) {
    TextOrigin *worker_literals = whole_text ? selected_worker_literal_groups(fn) : NULL;
    bool vectors = false, text_views = false, text_pieces = false, slice_results = fn->typed_text_result == TEXT_HOME_SLICE || fn->typed_text_result == TEXT_HOME_SPAN;
    TextOrigin *failure_origins = NULL;
    int n = 0;
    bool rows = false, copied_text = false, combined_text = false, text_edits = false, packed_lists = fn->typed_list_arguments != 0 || fn->typed_list_result || fn->typed_product_lists;
    bool whole_owner = whole_text && !fn->tail_slots && !fn->tail_loop && !fn->resources;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++n;
        if (op->resource || op->tail || op->op == ENTER_SCOPE || op->op == EXIT_SCOPE ||
            op->op == ACQUIRE || op->op == GROUP_ENTER || op->op == SCHED_OPEN || op->op == UNWIND_DUTIES)
            whole_owner = false;
        if (op->callee || op->dispatch || target_group(op) || op->op == ACQUIRE) fn->no_calls = false;
        if (op->op == ROW_GET || op->op == ROW_SET ||
            (op->op == POINTER_VIEW && projected_width(op->imm))) rows = true;
        if (text_view_shape(op)) text_views = true;
        if ((view_list_producer(fn, op) || piece_result_call(op)) && fn->storage[op->dst].view_list_home)
            text_pieces = true;
        if (text_result_call(op) && (op->callee->typed_text_result == TEXT_HOME_SLICE || op->callee->typed_text_result == TEXT_HOME_SPAN)) slice_results = true;
        if (op->op == VIEW && native_nested_list_home(fn->storage[op->dst]) && fn->call_stack_bytes < 16)
            fn->call_stack_bytes = 16;
        if (((op->op == NEW_LIST || (op->op == TABLE_COLLECT && native_table_operation(fn->storage, op))) &&
             scalar_list(instruction_type(op->imm))) ||
            (op->op == VIEW && op->slice_plan) ||
            (parallel_output_edge(op)) ||
            ((op->op == INVOKE || parallel_read_argument_edge(op)) &&
             (op->callee->typed_list_arguments || op->callee->typed_list_result || op->callee->typed_product_lists)) ||
            (op->op == THREAD_START && native_thread_span_packet(op->callee)) ||
            (op->op == THREAD_JOIN && native_thread_list_result(op->callee))) packed_lists = true;
        if (op->op == LABEL) {
            op->target->position = (size_t)n;
            if (op->target->detached) fn->has_cold = true;
            if (expand_loop(op->target)) fn->directives = true;
        } else if (op->target) op->target->incoming = true;
        if (inline_call(op) || op->op == PIN || op->tail) fn->directives = true;
        if (op->op == INVOKE && op->dispatch && op->dispatch->base)
            for (size_t j = 0; j < op->dispatch->count; ++j)
                if (op->dispatch->targets[j]->function->inlining == INLINE_CALL)
                    error(op->token, "cannot inline a dynamically dispatched call");
    }
    if (rows) {
        plan_rows(fn);
        for (Instruction *op = fn->first; op; op = op->next) {
            int slot = op->op == ROW_GET || op->op == POINTER_VIEW ? op->a :
                       op->op == ROW_SET ? op->dst : 0;
            if (slot && native_row_home(fn->storage[slot]))
                op->text = (char *)native_row_layout(fn->storage[slot]);
        }
    }
    int *piece_anchors = whole_text && (text_views || slice_results || text_pieces) ? mark_text_views(fn, ranges, &n) : NULL;
    LoopWindow *loops = NULL;
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if ((op->op == JUMP || op->op == IF_COMPARE) && op->target->position < (size_t)pc) {
            if (!loops) loops = allocate(sizeof(*loops) * (size_t)(n + 2));
            ++loops[op->target->position].depth_change;
            --loops[pc + 1].depth_change;
            loops[op->target->position].last = pc;
        }
    }
    *windows = loops;
    int level = 0, block = 1, start = 0, end = 0;
    unsigned profile = fn->profile;
    bool capped = false;
    fn->reads_cpu |= entry_cpu(fn);
    pc = 0;
    ranges[0].pinned = true;
    for (int j = 1; j <= fn->arguments; ++j)
        if (typed_text_argument(fn, j - 1)) {
            if (typed_text_take_argument(fn, j-1)) ranges[j].text_owned = true;
            else ranges[j].text_literal = true;
            text_slot_width(fn, ranges, j, (unsigned)text_width(packet_argument_type(fn, j - 1)));
        }
    Instruction *empty_consume = NULL;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (loops) {
            level += loops[pc].depth_change;
            if (pc > end) start = end = pc;
            if (end < loops[pc].last) end = loops[pc].last;
            loops[pc] = (LoopWindow){.first = start, .last = end};
        }
        if (profile != op->profile || capped != capped_vector(op->encoding)) ++block;
        profile = op->profile;
        capped = capped_vector(op->encoding);
        if (eliminate_duties && (op == empty_consume || empty_duty_pair(op))) {
            if (op != empty_consume) empty_consume = op->next;
            else empty_consume = NULL;
            continue;
        }
        switch (op->op) {
        case ACQUIRE: case CONSUME: case EXIT_SCOPE: case SCHED_OPEN: case SCHED_CLOSE:
            native_words(&ranges[op->dst], DUTY_WORDS);
            break;
        case ENTER_SCOPE:
            native_words(&ranges[op->dst], DUTY_WORDS);
            if (op->imm == SCOPE_FUEL) {
                native_words(&ranges[op->a], 1);
                native_words(&ranges[op->b], WORK_SCOPE_WORDS);
            }
            break;
        case GROUP_ENTER: case GROUP_EXIT:
            native_words(&ranges[op->a], DUTY_WORDS);
            native_words(&ranges[op->dst], THREAD_GROUP_BYTES / sizeof(uint64_t));
            break;
        case GROUP_ADD:
            native_words(&ranges[op->dst], THREAD_GROUP_BYTES / sizeof(uint64_t));
            break;
        case OPEN_NODES: case CLOSE_NODES:
            native_words(&ranges[op->dst], NODE_ANCHOR_WORDS);
            break;
        case NODE_NEW:
            native_words(&ranges[op->a], NODE_ANCHOR_WORDS);
            break;
        default: break;
        }
        uint64_t weight = UINT64_C(1) << (level < 5 ? level * 3 : 15);
        op->native = direct(op);
        if (replace_shape(op) && fn->call_stack_bytes < typed_argument_bytes(6))
            fn->call_stack_bytes = (unsigned)typed_argument_bytes(6);
        if (whole_text) {
            if (op->op == TEXT || op->op == TEXT16)
                text_slot_width(fn, ranges, op->dst, op->op == TEXT16 ? 2 : 1);
            else if (op->op == COPY && string((Type)op->imm) && !op->b && !op->c) {
                unsigned width = (unsigned)text_width((Type)op->imm);
                text_slot_width(fn, ranges, op->dst, width);
                text_slot_width(fn, ranges, op->a, width);
            } else if (op->op == VIEW && string(instruction_type(op->imm))) {
                unsigned width = (unsigned)text_width(instruction_type(op->imm));
                text_slot_width(fn, ranges, op->dst, width);
                text_slot_width(fn, ranges, op->a, width);
            } else if (replace_shape(op)) {
                unsigned width = (unsigned)text_width((Type)(op->imm >> 8));
                text_slot_width(fn, ranges, op->dst, width);
                text_slot_width(fn, ranges, op->a, width);
                text_slot_width(fn, ranges, op->b, width);
                text_slot_width(fn, ranges, op->c, width);
            } else if (text_trim_shape(op)) {
                unsigned width = (unsigned)text_width((Type)(op->imm >> 8));
                text_slot_width(fn, ranges, op->dst, width);
                text_slot_width(fn, ranges, op->a, width);
                if (op->b) text_slot_width(fn, ranges, op->b, width);
            } else if (native_validation(op)) {
                text_slot_width(fn, ranges, op->dst, 1);
                text_slot_width(fn, ranges, op->a, 1);
            } else if (native_unary_text_shape(op) || text_clone_shape(op)) {
                unsigned width = (unsigned)text_width((Type)(op->op == CLONE ? op->imm : op->imm >> 8));
                text_slot_width(fn, ranges, op->dst, width);
                text_slot_width(fn, ranges, op->a, width);
            } else if (op->op == TRANSCODE && string((Type)op->imm)) {
                unsigned width = (unsigned)text_width((Type)op->imm);
                text_slot_width(fn, ranges, op->dst, width);
                text_slot_width(fn, ranges, op->a, 3 - width);
            } else if (whole_join_parts(fn, op)) {
                unsigned width = op->imm & WIDE_TEXT ? 2 : 1;
                text_slot_width(fn, ranges, op->dst, width);
                for (unsigned j = 0; j < whole_join_parts(fn, op); ++j)
                    text_slot_width(fn, ranges, op->a + (int)j, width);
            } else if (native_repeat(fn, op)) {
                unsigned width = op->imm & WIDE_TEXT ? 2 : 1;
                text_slot_width(fn, ranges, op->dst, width);
                text_slot_width(fn, ranges, op->a, width);
            } else if (whole_text_operation(fn, op)) {
                unsigned width = op->imm & WIDE_TEXT ? 2 : 1;
                text_slot_width(fn, ranges, op->dst, width);
                text_slot_width(fn, ranges, op->a, width);
                text_slot_width(fn, ranges, op->b, width);
            } else if (text_predicate_shape(fn, op) && wide_text_kernel(op)) {
                text_slot_width(fn, ranges, op->a, 2);
                text_slot_width(fn, ranges, op->b, 2);
            } else if (op->op == PRINT && string((Type)op->imm))
                text_slot_width(fn, ranges, op->a, (unsigned)text_width((Type)op->imm));
        }
        if (op->profile != fn->profile) *leaf = false;
        if (drops_argument(fn, op)) *drops = true;
        else if (op->op != LABEL && op->op != JUMP && op->op != CHECK_SCOPE && op->op != FINISH &&
                 op->tail != TAIL_CALL && !(fn->outcome_leaf && op->op == FAIL) && (!op->native || op->op == APPEND || op->op == SET ||
                                          op->op == ROW_SET || (op->target && op->reasons)))
            *leaf = false;
        fn->reads_cpu |= operation_cpu(op);
        if (op->op == FINISH && op->native_product_forward) {
            ++block;
            continue;
        }
        if ((fn->typed_plain_packet || fn->native_frame_register_result) && op->op == FINISH && op->a) {
            for (int j = 0; j < fn->results; ++j) touch(&ranges[op->a + j], pc, block, weight, false);
            ++block;
            continue;
        }
        if (op->native && op->op == FINISH && !op->split_result && record(op->imm)) {
            if (fn->compact_call && scalar_aggregate_result(fn)) {
                for (int j = 0; j < fn->results; ++j) touch(&ranges[op->a + j], pc, block, weight, false);
            } else fixed(ranges, op, false);
            ++block;
            continue;
        }
        if (op->split_result) {
            int count = value_slots(op->imm);
            for (int j = 0; j < count; ++j) touch(&ranges[op->a + j], pc, block, weight, false);
            ++block;
            continue;
        }
        if (vector_op(op)) {
            vectors = true;
            vector_ranges(ranges, op, pc, block, weight);
            continue;
        }
        list_layout(ranges, op, weight);
        if (op->dst && op->op != DROP) {
            Range *dst = ranges + op->dst;
            if (dst->origin == CREATED_LIST || dst->origin > 0) {
                if (!dst->first) dst->first = pc;
                dst->last = pc;
            }
        }
        if (level) loop_branch(ranges, op);
        if (!op->native) {
            if (op->op == LABEL && !branch_label(op->target)) continue;
            if (op->native_fixed_owner) {
                ranges[op->dst].pinned = ranges[op->dst].length_mutated = true;
                unsigned count = array_mode(op->imm) == ARRAY_VALUES ? (unsigned)(op->imm >> 32) : 0;
                for (unsigned j = 0; j < count; ++j)
                    touch(&ranges[op->a + (int)j], pc, block, weight, false);
                unsigned reserve = (unsigned)typed_argument_bytes(count);
                if (fn->call_stack_bytes < reserve) fn->call_stack_bytes = reserve;
            } else if (op->op == COV_SAMPLE) {
                for (unsigned j = 0; j < op->imm; ++j)
                    touch(&ranges[op->a + (int)j], pc, block, weight, false);
                unsigned reserve = (unsigned)typed_argument_bytes(op->imm);
                if (fn->call_stack_bytes < reserve) fn->call_stack_bytes = reserve;
            } else if (typed_scalar_print(op)) touch(&ranges[op->a], pc, block, weight, false);
            else if (whole_text && native_trial_text_read(op)) {
                ranges[op->a].text_use = true;
                text_slot_width(fn, ranges, op->a, 1);
            } else if (native_table_operation(fn->storage, op)) {
                int home = native_table_slot(op);
                ranges[home].pinned = ranges[home].length_mutated = true;
                Type type = native_table_home(fn->storage[home]);
                bool text_key = native_text_key_table_type(type);
                bool text_item = native_text_item_table_type(type);
                if (home == op->dst) {
                    if ((text_key && (op->op == TABLE_NEW || op->op == TABLE_PUT)) ||
                        (text_item && op->op == TABLE_REPLACE))
                        ranges[op->a].text_use = true;
                    else if (op->a && native_table_home(fn->storage[op->a])) ranges[op->a].pinned = true;
                    else if (op->a) touch(&ranges[op->a], pc, block, weight, false);
                    if (text_item && (op->op == TABLE_NEW || op->op == TABLE_PUT))
                        ranges[op->b].text_use = true;
                    else if (op->b && native_table_home(fn->storage[op->b])) ranges[op->b].pinned = true;
                    else if (op->b) touch(&ranges[op->b], pc, block, weight, false);
                } else {
                    if (text_key && (op->op == TABLE_GET || op->op == TABLE_REMOVE))
                        ranges[op->b].text_use = true;
                    else if (op->b && native_table_home(fn->storage[op->b])) ranges[op->b].pinned = true;
                    else if (op->b) touch(&ranges[op->b], pc, block, weight, op->op == TABLE_STEP);
                    if (op->op == TABLE_COLLECT) ranges[op->dst].pinned = ranges[op->dst].length_mutated = true;
                    else if ((text_key && ((op->op == TABLE_READ && !(uint32_t)op->imm) ||
                                            (op->op == TABLE_REMOVE && !table_item(type)))) ||
                             (text_item && ((op->op == TABLE_READ && (uint32_t)op->imm) ||
                                           (op->op == TABLE_GET && !(uint32_t)op->imm) || op->op == TABLE_REMOVE))) {
                        Range *r = &ranges[op->dst];
                        text_slot_width(fn, ranges, op->dst, text_width(text_item ? table_item(type) : table_key(type)));
                        r->text_use = r->text_literal = true;
                        if (fn->storage[op->dst].text_home != TEXT_HOME_BORROWED_HEADER &&
                            !(fn->storage[op->dst].text_home == TEXT_HOME_OWNED &&
                              native_table_owned_items(fn->storage[home]) && op->op == TABLE_REMOVE))
                            fn->storage[op->dst].text_home = TEXT_HOME_STATIC;
                    } else if (op->dst) touch(&ranges[op->dst], pc, block + 1, weight, true);
                }
            }
            else if (op->op == FAIL && typed_outcome_payload(op)) {
                for (int j = 0; j < value_slots(typed_outcome_payload(op)); ++j) {
                    int slot = op->a + j;
                    if (fn->outcome_list_slots && fn->outcome_list_slots[slot]) ranges[slot].pinned = true;
                    else if (fn->outcome_text_slots && fn->outcome_text_slots[slot]) {
                        ranges[slot].text_use = true;
                        text_slot_width(fn, ranges, slot, (unsigned)text_width(record(typed_outcome_payload(op))->flat[j]));
                    } else touch(&ranges[slot], pc, block, weight, false);
                }
            } else if (op->op == CATCH && op->dst && fn->native_reason_span_slots &&
                       fn->native_reason_span_slots[op->dst]) {
                Range *r = &ranges[op->dst];
                r->text_use = r->text_literal = true;
                text_slot_width(fn, ranges, op->dst, 1);
                fn->storage[op->dst].text_home = TEXT_HOME_SPAN;
            } else if (op->op == COPY && op->dst && fn->native_reason_span_slots &&
                       fn->native_reason_span_slots[op->dst]) {
                ranges[op->dst].text_use = ranges[op->dst].text_literal = true;
                ranges[op->a].text_use = true;
                fn->storage[op->dst].text_home = TEXT_HOME_SPAN;
            } else if (op->op == CATCH && typed_outcome_payload(op)) {
                if (op->dst) for (int j = 0; j < value_slots(typed_outcome_payload(op)); ++j) {
                    int slot = op->dst + j;
                    if (fn->outcome_list_slots && fn->outcome_list_slots[slot]) ranges[slot].pinned = true;
                    else if (fn->outcome_text_slots && fn->outcome_text_slots[slot]) {
                        Range *r = &ranges[slot];
                        text_slot_width(fn, ranges, slot, (unsigned)text_width(record(typed_outcome_payload(op))->flat[j]));
                        bool owned = fn->outcome_text_slots[slot] == OUTCOME_TEXT_OWNED;
                        r->text_use = true;
                        if (owned) r->text_owned = true;
                        else r->text_literal = true;
                        if ((r->text_literal && r->text_owned) || r->scalar || r->pinned) r->pinned = true;
                        else fn->storage[slot].text_home = owned ? TEXT_HOME_OWNED : TEXT_HOME_STATIC;
                    } else touch(&ranges[slot], pc, block + 1, weight, true);
                }
            }
            else if (whole_text && op->op == FAIL && (op->imm == P_CUSTOM || op->imm == E_CUSTOM) &&
                     whole_reason_slot(fn, op, &failure_origins, whole_owner)) {
                text_slot_width(fn, ranges, op->a, 1);
                ranges[op->a].text_use = true;
            }
            else if (op->op == INVOKE && op->callee->compact_call) {
                unsigned outgoing = scalar_call_stack(op->callee);
                if (fn->call_stack_bytes < outgoing) fn->call_stack_bytes = outgoing;
                for (int j = 0; j < op->callee->arguments; ++j)
                    touch(&ranges[op->a + j], pc, block, weight, false);
                if (op->dst && (abi_scalar(op->callee->result) || scalar_aggregate_result(op->callee)))
                    for (int j = 0; j < op->callee->results; ++j)
                        touch(&ranges[op->dst + j], pc, block + 1, weight, true);
            } else if (op->op == SAVE_DUTIES || op->op == UNWIND_DUTIES) {
                touch(&ranges[op->dst], pc, block, weight, op->op == SAVE_DUTIES);
            } else if (op->op == NODE_NEW || op->op == POOL_NEW) {
                if (op->op == NODE_NEW) ranges[op->a].pinned = true;
                else touch(&ranges[op->a], pc, block, weight, false);
                touch(&ranges[op->dst], pc, block + 1, weight, true);
            } else if (op->op == NODE_FREE || op->op == ARENA_RESET) {
                touch(&ranges[op->a], pc, block, weight, false);
            } else if (op->op == NODE_READ_VALUE || op->op == NODE_WRITE_VALUE) {
                touch(&ranges[op->a], pc, block, weight, false);
                ranges[op->op == NODE_READ_VALUE ? op->dst : op->b].pinned = true;
            } else if (op->op == ENTER_SCOPE || op->op == EXIT_SCOPE) {
                ranges[op->dst].pinned = true;
                if (op->op == ENTER_SCOPE) {
                    if (op->imm == SCOPE_FUEL || op->imm == SCOPE_AUTHORITY) {
                        ranges[op->a].pinned = ranges[op->b].pinned = true;
                    } else touch(&ranges[op->a], pc, block, weight, false);
                }
            } else if (op->op == GROUP_ENTER || op->op == GROUP_ADD || op->op == GROUP_EXIT) {
                ranges[op->dst].pinned = ranges[op->dst].compact_word = true;
                ranges[op->a].pinned = true;
            } else if (op->op == SCHED_OPEN || op->op == SCHED_CLOSE) {
                ranges[op->dst].pinned = true;
                if (op->op == SCHED_OPEN) touch(&ranges[op->a], pc, block, weight, false);
            } else if (op->op == PAR_FOR && op->callee->parallel_word_packet) {
                unsigned outgoing = (unsigned)typed_argument_bytes(parallel_packet_words(op) + parallel_output_words(op));
                if (fn->call_stack_bytes < outgoing) fn->call_stack_bytes = outgoing;
                for (int j = 0; j < call_inputs(op); ++j) {
                    if (typed_list_argument(op->callee, j)) ranges[op->a + j].pinned = true;
                    else touch(&ranges[op->a + j], pc, block, weight, false);
                }
                if (parallel_output_edge(op)) ranges[op->dst].pinned = true;
                else if (op->dst) {
                    touch(&ranges[op->dst], pc, block, weight, false);
                    touch(&ranges[op->dst], pc, block + 1, weight, true);
                }
            } else if ((op->op == TASK_SPAWN && op->callee->task_word_packet) || op->op == THREAD_START) {
                bool words = op->op == TASK_SPAWN || op->callee->thread_word_packet;
                unsigned outgoing = words ? (unsigned)typed_argument_bytes(op->op == THREAD_START ?
                    thread_packet_words(op->callee) : (size_t)op->callee->arguments) : 0;
                if ((op->op == THREAD_START && (native_thread_owned_result(op->callee) || thread_native_diagnostics(op->callee))) ||
                    (op->callee->typed_text_unique_result && sim_threads(fn)))
                    outgoing += THREAD_RESULT_ENTRY_BYTES;
                if (op->op == THREAD_START && op->b) {
                    outgoing += THREAD_OPTIONS_BYTES;
                    if (whole_text && !op->pins) {
                        ranges[op->b].text_use = true;
                        text_slot_width(fn, ranges, op->b, 1);
                    } else ranges[op->b].pinned = true;
                    for (int j = 1; j < 3; ++j) {
                        if (op->pins) ranges[op->b + j].pinned = true;
                        else touch(&ranges[op->b + j], pc, block, weight, false);
                    }
                }
                if (fn->call_stack_bytes < outgoing) fn->call_stack_bytes = outgoing;
                if (words) {
                    for (int j = 0; j < op->callee->arguments; ++j) {
                        if (typed_text_argument(op->callee, j)) {
                            ranges[op->a + j].text_use = true;
                            text_slot_width(fn, ranges, op->a + j, (unsigned)text_width(packet_argument_type(op->callee, j)));
                        } else if (typed_list_argument(op->callee, j)) ranges[op->a + j].pinned = true;
                        else touch(&ranges[op->a + j], pc, block, weight, false);
                    }
                } else pin(ranges, op->a, call_inputs(op));
                ranges[op->dst].pinned = true;
            } else if ((op->op == TASK_AWAIT && op->callee->task_word_packet) ||
                       (op->op == THREAD_JOIN && op->callee->thread_word_packet)) {
                ranges[op->a].pinned = true;
                if (op->dst && worker_packet_results(op->callee)) {
                    if (op->op == THREAD_JOIN && native_thread_list_result(op->callee)) {
                        ranges[op->dst].pinned = true;
                    } else if (op->callee->typed_text_result) {
                        Range *r = &ranges[op->dst];
                        bool owned = op->callee->typed_text_unique_result;
                        r->text_use = true;
                        if (owned) r->text_owned = true;
                        else r->text_literal = true;
                        text_slot_width(fn, ranges, op->dst, (unsigned)text_width(op->callee->result));
                        if ((r->text_owned && r->text_literal) || r->scalar || r->pinned) r->pinned = true;
                        else fn->storage[op->dst].text_home = owned ? TEXT_HOME_OWNED : TEXT_HOME_STATIC;
                    } else for (int j = 0; j < op->callee->results; ++j)
                        touch(&ranges[op->dst + j], pc, block + 1, weight, true);
                    if ((op->op == THREAD_JOIN && !native_thread_owned_result(op->callee)) || op->callee->results > 1) {
                        unsigned result_bytes = (unsigned)typed_argument_packet_bytes(0, worker_packet_results(op->callee));
                        if (fn->call_stack_bytes < result_bytes) fn->call_stack_bytes = result_bytes;
                    }
                }
            } else if (op->op == INVOKE && op->tail == TAIL_CALL && fn->typed_plain_packet) {
                for (int j = 0; j < op->callee->arguments; ++j) {
                    if (typed_text_take_argument(op->callee, j)) {
                        ranges[op->a + j].text_use = true;
                        text_slot_width(fn, ranges, op->a + j, (unsigned)text_width(packet_argument_type(op->callee, j)));
                    } else touch(&ranges[op->a + j], pc, block, weight, false);
                }
            } else if (op->op == INVOKE && !op->callee->typed_arguments &&
                       op->callee->native_frame_register_result) {
                pin(ranges, op->a, call_inputs(op));
                if (op->dst) touch(&ranges[op->dst], pc, block + 1, weight, true);
            } else if (op->op == INVOKE && op->callee->typed_arguments) {
                unsigned outgoing = (unsigned)typed_argument_packet_bytes(typed_pair_arguments(op->callee),
                                                                          (size_t)op->callee->arguments);
                if (fn->call_stack_bytes < outgoing) fn->call_stack_bytes = outgoing;
                for (int j = 0; j < op->callee->arguments; ++j) {
                    if (typed_text_argument(op->callee, j)) {
                        ranges[op->a + j].text_use = true;
                        text_slot_width(fn, ranges, op->a + j, (unsigned)text_width(packet_argument_type(op->callee, j)));
                    }
                    else if (typed_list_argument(op->callee, j) || typed_table_argument(op->callee, j)) ranges[op->a + j].pinned = true;
                    else touch(&ranges[op->a + j], pc, block, weight, false);
                }
                if (op->native_product_forward) {
                    // The callee writes directly into our caller's packet.
                    // There is no result range in this frame.
                } else if (word_result_call(op)) {
                    Record *record_type = record(op->callee->result);
                    outgoing += (unsigned)typed_argument_packet_bytes(op->callee->typed_product_lists, (unsigned)op->callee->results);
                    if (fn->call_stack_bytes < outgoing) fn->call_stack_bytes = outgoing;
                    for (int j = 0; j < op->callee->results; ++j) {
                        int slot = op->dst + j;
                        if (op->callee->typed_product_text & (UINT64_C(1) << j)) {
                            Range *r = &ranges[slot];
                            text_slot_width(fn, ranges, slot, (unsigned)text_width(record_type->flat[j]));
                            bool owned = (op->callee->typed_product_owned & (UINT64_C(1) << j)) != 0;
                            r->text_use = true;
                            if (owned) r->text_owned = true;
                            else r->text_literal = true;
                            if ((r->text_owned && r->text_literal) || r->scalar || r->pinned) r->pinned = true;
                            else fn->storage[slot].text_home = owned ? TEXT_HOME_OWNED : TEXT_HOME_STATIC;
                        } else if (op->callee->typed_product_lists & (UINT64_C(1) << j))
                            ranges[slot].pinned = true;
                        else touch(&ranges[slot], pc, block + 1, weight, true);
                    }
                } else if (op->dst && (op->callee->typed_plain_packet || op->callee->native_frame_register_result) && op->callee->typed_register_result) {
                    touch(&ranges[op->dst], pc, block + 1, weight, true);
                } else if (op->dst && op->callee->typed_text_result) {
                    text_slot_width(fn, ranges, op->dst, (unsigned)text_width(op->callee->result));
                    Range *r = &ranges[op->dst];
                    r->text_use = true;
                    bool owned = op->callee->typed_text_result == TEXT_HOME_OWNED || op->callee->typed_text_result == TEXT_HOME_SLICE || r->text_slice;
                    if (owned) r->text_owned = true;
                    else r->text_literal = true;
                    if ((r->text_owned && r->text_literal) || r->scalar || r->pinned) r->pinned = true;
                    else fn->storage[op->dst].text_home = owned ? TEXT_HOME_OWNED : TEXT_HOME_STATIC;
                } else if (op->dst) pin(ranges, op->dst, call_outputs(op));
            } else if (op->op == FINISH && typed_product_result_mask(fn) && op->a) {
                Record *record_type = record(fn->result);
                for (int j = 0; j < fn->results; ++j) {
                    int slot = op->a + j;
                    if (fn->typed_product_text & (UINT64_C(1) << j)) {
                        ranges[slot].text_use = true;
                        text_slot_width(fn, ranges, slot, (unsigned)text_width(record_type->flat[j]));
                    } else if (fn->typed_product_lists & (UINT64_C(1) << j)) ranges[slot].pinned = true;
                    else touch(&ranges[slot], pc, block, weight, false);
                }
            } else if (op->op == FINISH && fn->typed_piece_result && op->a) {
                ranges[op->a].pinned = true;
            } else if ((whole_owner || (fn->worker_owned_text_slots && fn->worker_owned_text_slots[op->a])) &&
                       op->op == FINISH && fn->typed_text_result && op->a) {
                ranges[op->a].text_use = true;
            } else if (whole_text && (op->op == VIEW || text_trim_shape(op))) {
                if (ranges[op->dst].text_view) {
                    ranges[op->dst].text_use = ranges[op->a].text_use = true;
                    if (ranges[op->dst].text_slice) {
                        ranges[op->dst].text_owned = true;
                        fn->storage[op->dst].text_home = TEXT_HOME_OWNED;
                    } else {
                        ranges[op->dst].text_literal = true;
                        fn->storage[op->dst].text_home = TEXT_HOME_STATIC;
                    }
                } else ranges[op->dst].pinned = ranges[op->a].pinned = true;
                if (text_trim_shape(op)) {
                    if (op->b) {
                        if (ranges[op->dst].text_view) ranges[op->b].text_use = true;
                        else ranges[op->b].pinned = true;
                    }
                } else for (int j = 0; j < 2; ++j) {
                    Range *bound = &ranges[op->b + j];
                    touch(bound, pc, block, weight, false);
                    if (op->b + j > fn->arguments) bound->compact_word = true;
                }
            } else if (typed_unit_scale(op) || typed_scalar_kernel(op)) {
                touch(&ranges[op->a], pc, block, weight, false);
                touch(&ranges[op->b], pc, block, weight, false);
                touch(&ranges[op->c], pc, block, weight, false);
                touch(&ranges[op->dst], pc, block + 1, weight, true);
            } else if (typed_runtime_scalar(op)) {
                if (op->a) touch(&ranges[op->a], pc, block, weight, false);
                if (op->dst) touch(&ranges[op->dst], pc, block + 1, weight, true);
            } else if (typed_integer_input(op)) {
                if (op->a) {
                    if (whole_text) ranges[op->a].text_use = true;
                    else ranges[op->a].pinned = true;
                }
                if (op->b) {
                    if (whole_text) ranges[op->b].text_use = true;
                    else ranges[op->b].pinned = true;
                }
                touch(&ranges[op->dst], pc, block + 1, weight, true);
            } else if (packed_comparison(op)) {
                ranges[op->a].pinned = ranges[op->b].pinned = true;
                touch(&ranges[op->dst], pc, block + 1, weight, true);
            } else if (whole_owner && packed_lists && packed_extension(op)) {
                ranges[op->a].pinned = ranges[op->dst].pinned = true;
            } else if (whole_owner && packed_lists && packed_mutation_list(op)) {
                ranges[packed_mutation_list(op)].pinned = true;
                if (op->op == REMOVE || op->op == INSERT) touch(&ranges[op->b], pc, block, weight, false);
                if (op->op == INSERT) touch(&ranges[op->a], pc, block, weight, false);
                if (op->op == POP || op->op == REMOVE) touch(&ranges[op->dst], pc, block + 1, weight, true);
            } else if (packed_search_list(op)) {
                ranges[packed_search_list(op)].pinned = true;
                touch(&ranges[packed_search_needle(op)], pc, block, weight, false);
                touch(&ranges[op->dst], pc, block + 1, weight, true);
            } else if (packed_reduction(op)) {
                ranges[op->a].pinned = true;
                touch(&ranges[op->dst], pc, block + 1, weight, true);
            } else if ((op->op == GET || op->op == POP || op->op == REMOVE) &&
                       native_nested_list_home(fn->storage[op->a])) {
                ranges[op->dst].pinned = ranges[op->a].pinned = true;
                if (op->b) touch(&ranges[op->b], pc, block, weight, false);
            } else if (nested_scalar_path(op) && native_nested_list_home(fn->storage[op->dst])) {
                ranges[op->dst].pinned = true;
                if (op->op == EXTEND) ranges[op->a].pinned = true;
                else touch(&ranges[op->a], pc, block, weight, false);
                touch(&ranges[op->c], pc, block, weight, false);
                if (op->b) touch(&ranges[op->b], pc, block, weight, false);
                if (op->op != EXTEND && fn->call_stack_bytes < 32) fn->call_stack_bytes = 32;
            } else if (nested_list_store_operand(op) && native_nested_list_home(fn->storage[op->dst])) {
                int source = nested_list_store_operand(op), index = op->op == INSERT ? op->a : op->b;
                ranges[op->dst].pinned = ranges[source].pinned = true;
                if (index) touch(&ranges[index], pc, block, weight, false);
            } else if (op->op == GET && fn->storage[op->a].view_list_home) {
                ranges[op->dst].pinned = ranges[op->a].pinned = true;
                touch(&ranges[op->b], pc, block, weight, false);
            } else if (op->op == VIEW && op->row_slice_plan) {
                ranges[op->dst].pinned = ranges[op->a].pinned = true;
                for (int j = 0; j < 2; ++j) touch(&ranges[op->b + j], pc, block, weight, false);
                unsigned outgoing = op->row_slice_plan == SLICE_COPY && row_anchor_home(fn->storage[op->a]) ? 32 : 16;
                if (fn->call_stack_bytes < outgoing) fn->call_stack_bytes = outgoing;
            } else if ((op->op == ROW_APPEND || op->op == ROW_SET || op->op == ROW_INSERT) && unique_row_home(fn->storage[op->dst])) {
                ranges[op->dst].pinned = true;
                unsigned count = (unsigned)row_slots(op, 1);
                for (unsigned j = 0; j < count; ++j)
                    touch(&ranges[op->a + (int)j], pc, block, weight, false);
                if (op->b) touch(&ranges[op->b], pc, block, weight, false);
                unsigned outgoing = (unsigned)typed_argument_bytes(count);
                if (fn->call_stack_bytes < outgoing) fn->call_stack_bytes = outgoing;
            } else if ((op->op == ROW_GET || op->op == ROW_REMOVE) && native_row_home(fn->storage[op->a])) {
                ranges[op->a].pinned = true;
                if (op->b) touch(&ranges[op->b], pc, block, weight, false);
                unsigned count = (unsigned)row_slots(op, 0);
                for (unsigned j = 0; j < count; ++j)
                    touch(&ranges[op->dst + (int)j], pc, block + 1, weight, true);
                unsigned outgoing = (unsigned)typed_argument_bytes(count) +
                    (row_anchor_home(fn->storage[op->a]) ? 16 : 0);
                if (fn->call_stack_bytes < outgoing) fn->call_stack_bytes = outgoing;
            } else if (op->op == GET && fn->storage[op->a].header_list_home) {
                ranges[op->a].pinned = true;
                Range *r = &ranges[op->dst];
                r->text_use = r->text_literal = true;
                text_slot_width(fn, ranges, op->dst, (unsigned)text_width(element(instruction_type(op->imm))));
                touch(&ranges[op->b], pc, block, weight, false);
            } else if (header_search_list(op) && fn->storage[header_search_list(op)].header_list_home) {
                int list = header_search_list(op), query = list == op->a ? op->b : op->a;
                ranges[list].pinned = true;
                ranges[query].text_use = true;
                text_slot_width(fn, ranges, query, (unsigned)text_width(element(instruction_type(op->imm))));
                touch(&ranges[op->dst], pc, block + 1, weight, true);
            } else if ((op->op == POP || op->op == REMOVE) && fn->storage[op->a].header_list_home) {
                ranges[op->a].pinned = true;
                Range *r = &ranges[op->dst];
                r->text_use = true;
                if (fn->storage[op->a].header_list_static) r->text_literal = true;
                else r->text_owned = true;
                text_slot_width(fn, ranges, op->dst, (unsigned)text_width(element(instruction_type(op->imm))));
                if (op->b) touch(&ranges[op->b], pc, block, weight, false);
            } else if ((op->op == APPEND || op->op == SET || op->op == INSERT) && fn->storage[op->dst].header_list_home) {
                int source = op->op == INSERT ? op->b : op->a;
                int index = op->op == INSERT ? op->a : op->b;
                ranges[op->dst].pinned = true;
                ranges[source].text_use = true;
                text_slot_width(fn, ranges, source, (unsigned)text_width(element(instruction_type(op->imm))));
                if (index) touch(&ranges[index], pc, block, weight, false);
            } else if (whole_owner && op->op == STRING_OP && (op->imm & 255) == JOIN &&
                       (fn->storage[op->a].view_list_home || fn->storage[op->a].header_list_home)) {
                Range *r = &ranges[op->dst];
                unsigned width = (unsigned)text_width((op->imm >> 8) & ~LIST);
                text_slot_width(fn, ranges, op->dst, width);
                text_slot_width(fn, ranges, op->b, width);
                ranges[op->a].pinned = true;
                ranges[op->b].text_use = true;
                r->text_owned = r->text_use = true;
                if (r->text_literal || r->scalar || r->pinned) r->pinned = true;
                else fn->storage[op->dst].text_home = TEXT_HOME_OWNED;
            } else if (whole_owner && op->op == STRING_OP && fn->storage[op->dst].view_list_home) {
                ranges[op->dst].pinned = true;
                ranges[op->a].text_use = true;
                text_slot_width(fn, ranges, op->a, (unsigned)text_width(op->imm >> 8));
                if (op->b) {
                    ranges[op->b].text_use = true;
                    text_slot_width(fn, ranges, op->b, (unsigned)text_width(op->imm >> 8));
                }
                if (op->c) touch(&ranges[op->c], pc, block, weight, false);
            } else if (text_predicate_shape(fn, op) &&
                       (whole_owner || fn->storage[op->a].text_home == TEXT_HOME_OWNED ||
                        fn->storage[op->b].text_home == TEXT_HOME_OWNED ||
                        (fn->outcome_text_slots &&
                                       (fn->outcome_text_slots[op->a] || fn->outcome_text_slots[op->b])) ||
                        fn->storage[op->a].text_home == TEXT_HOME_BORROWED_HEADER ||
                        fn->storage[op->b].text_home == TEXT_HOME_BORROWED_HEADER)) {
                ranges[op->a].text_use = ranges[op->b].text_use = true;
                touch(&ranges[op->dst], pc, block + 1, weight, true);
                combined_text = true;
            } else if ((whole_owner || (fn->outcome_text_slots && fn->outcome_text_slots[op->dst] &&
                                        !(op->imm & GROW_TEXT))) && whole_join_parts(fn, op)) {
                Range *r = &ranges[op->dst];
                Storage *slot = &fn->storage[op->dst];
                r->text_use = true;
                for (unsigned j = 0; j < whole_join_parts(fn, op); ++j) ranges[op->a + (int)j].text_use = true;
                if (!(op->imm & GROW_TEXT)) {
                    r->text_owned = true;
                    if (r->text_literal || r->scalar || r->pinned) r->pinned = true;
                    else slot->text_home = TEXT_HOME_OWNED;
                }
                unsigned outgoing = whole_join_stack(fn, op);
                if (fn->native_reason_span_slots)
                    for (unsigned j = 0; j < whole_join_parts(fn, op); ++j)
                        if (fn->native_reason_span_slots[op->a + (int)j])
                            outgoing = (unsigned)typed_argument_bytes(2 * whole_join_parts(fn, op));
                if (fn->call_stack_bytes < outgoing) fn->call_stack_bytes = outgoing;
                combined_text = true;
            } else if ((whole_owner || (fn->outcome_text_slots && fn->outcome_text_slots[op->dst] &&
                                        op->op == CONCAT)) && whole_text_operation(fn, op)) {
                Range *r = &ranges[op->dst];
                Storage *slot = &fn->storage[op->dst];
                r->text_use = ranges[op->a].text_use = ranges[op->b].text_use = true;
                if (op->op == CONCAT) {
                    if (fn->native_reason_span_slots && (fn->native_reason_span_slots[op->a] || fn->native_reason_span_slots[op->b]) &&
                        fn->call_stack_bytes < 32) fn->call_stack_bytes = 32;
                    r->text_owned = true;
                    if (r->text_literal || r->scalar || r->pinned) r->pinned = true;
                    else slot->text_home = TEXT_HOME_OWNED;
                }
                combined_text = true;
            } else if (whole_owner && native_replace(fn, op)) {
                Range *r = &ranges[op->dst];
                r->text_use = r->text_owned = ranges[op->a].text_use =
                    ranges[op->b].text_use = ranges[op->c].text_use = true;
                if (r->text_literal || r->scalar || r->pinned) r->pinned = true;
                else fn->storage[op->dst].text_home = TEXT_HOME_OWNED;
                combined_text = true;
            } else if ((whole_owner || (fn->outcome_text_slots && fn->outcome_text_slots[op->dst])) &&
                       native_repeat(fn, op)) {
                Range *r = &ranges[op->dst];
                r->text_use = r->text_owned = ranges[op->a].text_use = true;
                if (r->text_literal || r->scalar || r->pinned) r->pinned = true;
                else fn->storage[op->dst].text_home = TEXT_HOME_OWNED;
                touch(&ranges[op->b], pc, block, weight, false);
                combined_text = true;
            } else if (whole_owner && native_text_edit(fn, op)) {
                text_edits = true;
                ranges[op->dst].text_use = true;
                touch(&ranges[op->a], pc, block, weight, false);
                touch(&ranges[op->b], pc, block, weight, false);
                combined_text = true;
            } else if ((whole_owner || (fn->outcome_text_slots && fn->outcome_text_slots[op->dst])) &&
                       native_text_transform(fn, op)) {
                Range *r = &ranges[op->dst];
                r->text_use = r->text_owned = ranges[op->a].text_use = true;
                if (r->text_literal || r->scalar || r->pinned) r->pinned = true;
                else fn->storage[op->dst].text_home = TEXT_HOME_OWNED;
                combined_text = true;
            } else if (whole_copy(fn, op) && (whole_owner ||
                       fn->storage[op->a].text_home == TEXT_HOME_LITERAL ||
                       fn->storage[op->a].text_home == TEXT_HOME_STATIC ||
                       (worker_literals && text_origin_marked(worker_literals, op->dst)) ||
                       (fn->worker_owned_text_slots && fn->worker_owned_text_slots[op->dst]) ||
                       (fn->outcome_text_slots && fn->outcome_text_slots[op->dst]))) {
                Range *r = &ranges[op->dst];
                Storage *slot = &fn->storage[op->dst];
                r->text_use = ranges[op->a].text_use = true;
                if (r->scalar || r->pinned) r->pinned = true;
                else if (slot->text_home != TEXT_HOME_OWNED && slot->text_home != TEXT_HOME_BORROWED_HEADER)
                    slot->text_home = TEXT_HOME_STATIC;
                link_layout(ranges, op->dst, op->a);
                copied_text = true;
            } else if ((whole_owner || (fn->outcome_text_slots && fn->outcome_text_slots[op->dst]) ||
                        (fn->worker_owned_text_slots && fn->worker_owned_text_slots[op->dst])) &&
                       op->dst > fn->arguments && native_format_words(op)) {
                Range *r = &ranges[op->dst];
                bool fixed = op->imm >> 16;
                r->text_use = true;
                if (fixed) r->text_literal = true;
                else r->text_owned = true;
                if ((r->text_literal && r->text_owned) || r->scalar || r->pinned) r->pinned = true;
                else fn->storage[op->dst].text_home = fixed ? TEXT_HOME_STATIC : TEXT_HOME_OWNED;
                for (unsigned j = 0; j < (op->imm & TEXT_PARTS); ++j) {
                    Range *input = &ranges[op->a + (int)j];
                    Type type=(unsigned char)op->text[j];
                    if (byte_string(type)) input->text_use = true;
                    else if (format_scalar_list(type)) {
                        input->pinned=true;
                        extend_range(input,pc,block,weight,false);
                    } else touch(input,pc,block,weight,false);
                }
                unsigned outgoing = (unsigned)typed_argument_bytes(native_format_words(op));
                if (fn->call_stack_bytes < outgoing) fn->call_stack_bytes = outgoing;
                combined_text = true;
            } else if ((whole_owner || (fn->outcome_text_slots && fn->outcome_text_slots[op->dst])) &&
                       op->dst > fn->arguments && typed_scalar_format(op)) {
                Range *r = &ranges[op->dst];
                r->text_use = r->text_owned = true;
                if (r->text_literal || r->scalar || r->pinned) r->pinned = true;
                else fn->storage[op->dst].text_home = TEXT_HOME_OWNED;
                touch(&ranges[op->a], pc, block, weight, false);
            } else if (whole_text && op->dst > fn->arguments &&
                       (((op->op == TEXT || op->op == TEXT16) && !op->target && !op->reasons) ||
                        ((whole_owner || (fn->outcome_text_slots && fn->outcome_text_slots[op->dst])) &&
                         op->op == INPUT && !op->a && !op->b && !op->c))) {
                Range *r = &ranges[op->dst];
                Storage *slot = &fn->storage[op->dst];
                r->text_use = true;
                if (r->scalar || r->pinned) r->pinned = true;
                else if (op->op == TEXT || op->op == TEXT16) {
                    r->text_literal = true;
                    if (r->text_owned) r->pinned = true;
                    else if (slot->text_home == TEXT_HOME_VALUE) {
                        slot->text_home = TEXT_HOME_LITERAL;
                        slot->literal = op;
                    } else slot->text_home = TEXT_HOME_STATIC;
                } else {
                    if (r->text_literal) r->pinned = true;
                    slot->text_home = TEXT_HOME_OWNED;
                    r->text_owned = true;
                }
            } else if (whole_text && op->op == PRINT && string((Type)op->imm))
                ranges[op->a].text_use = true;
            else if (whole_text && op->op == DROP) ranges[op->dst].text_use = true;
            else fixed(ranges, op, false);
            ++block;
            continue;
        }
        if (op->op == STACK_ARGS || op->op == ARRAY_STORAGE) {
            ranges[op->dst].pinned = true;
            unsigned count = op->op == STACK_ARGS ? stack_count(op->imm) :
                             array_mode(op->imm) == ARRAY_VALUES ? (unsigned)(op->imm >> 32) : 0;
            for (unsigned j = 0; j < count; ++j)
                touch(&ranges[op->a + (int)j], pc, block, weight, false);
            continue;
        }
        if (op->op == POINTER_ADDRESS) pin(ranges, op->a, value_slots(op->imm));
        else if (op->op == POINTER_VIEW && op->native_cell) ranges[op->a].pinned = true;
        else if (op->op == POINTER_SET && op->native_cell) {
            touch(&ranges[op->dst], pc, block, weight, false);
            touch(&ranges[op->a], pc, block, weight, false);
        }
        else if (whole_text && (op->op == LENGTH || text_read_shape(op) ||
                                (op->op == COUNT && !op->b && byte_string(instruction_type(op->imm)))))
            ranges[op->a].text_use = true;
        else if (op->op == LENGTH || op->op == COUNT || op->op == GET || op->op == ROW_GET || op->op == CHECK_INDEX || op->op == PREFETCH ||
            op->op == ITER_BEGIN || op->op == ITER_END || op->op == ITER_LOAD || op->op == ITER_NEXT)
            ranges[op->a].pinned = true;
        else if (op->a) touch(&ranges[op->a], pc, block, weight, false);
        if (op->b) touch(&ranges[op->b], pc, block, weight, false);
        if (op->c && (op->op == ATOMIC_ADDRESS || (op->op == ATOMIC_OP && !(op->imm & ATOMIC_INDIRECT))))
            ranges[op->c].pinned = true;
        else if (op->c) touch(&ranges[op->c], pc, block, weight, false);
        if (op->op == APPEND || op->op == SET || op->op == PAR_STORE || op->op == ROW_SET) ranges[op->dst].pinned = true;
        else if (op->op == POINTER_SET && op->native_cell) { /* pointer already read above */ }
        else if (op->dst) {
            Range *dst = &ranges[op->dst];
            dst->narrow = (!dst->writes || dst->narrow) && narrow_result(op);
            if (op->op == COPY && !op->target && !op->reasons) dst->affinity = op->a;
            touch(dst, pc, block, weight, true);
        }
        if (op->op == CONSTANT) {
            ranges[op->dst].constant = true;
            fn->storage[op->dst].immediate = op->imm;
        }
        if (op->op == APPEND || op->op == SET || op->op == ROW_SET || op->op == IF_TRUE || op->op == IF_FALSE ||
            op->op == IF_COMPARE || op->op == FINISH) ++block;
    }
    if (loops) {
        for (int j = n; j > 0; --j)
            loops[j].last = loops[loops[j].last].last;
    }
    for (int j = 1; whole_text && j < fn->slots; ++j) {
        Range *r = &ranges[j];
        Storage *slot = &fn->storage[j];
        if (!r->text_use) continue;
        if (!slot->text_home || r->pinned || r->scalar || r->group ||
            (j <= fn->arguments && !typed_text_argument(fn, j - 1))) {
            r->pinned = true;
            slot->text_home = TEXT_HOME_VALUE;
        }
    }
    for (int j = fn->typed_text_arguments ? 1 : fn->arguments + 1; copied_text && j < fn->slots; ++j) {
        Range *r = &ranges[j];
        if (!r->text_group) continue;
        Range *root = &ranges[layout_root(ranges, j)];
        if (r->text_owned) root->text_owned = true;
        if (r->text_literal) root->text_literal = true;
        if (r->pinned || !fn->storage[j].text_home) root->pinned = true;
    }
    for (int j = fn->typed_text_arguments ? 1 : fn->arguments + 1; copied_text && j < fn->slots; ++j) {
        Range *r = &ranges[j];
        if (!r->text_group) continue;
        Range *root = &ranges[layout_root(ranges, j)];
        if (root->pinned || root->text_owned == root->text_literal) {
            r->pinned = true;
            fn->storage[j].text_home = TEXT_HOME_VALUE;
        } else if (root->text_owned) fn->storage[j].text_home = TEXT_HOME_OWNED;
    }
    if (text_edits)
        for (Instruction *op = fn->first; op; op = op->next)
            if (native_text_edit(fn, op) && fn->storage[op->dst].text_home != TEXT_HOME_OWNED) {
                ranges[op->dst].pinned = true;
                fn->storage[op->dst].text_home = TEXT_HOME_VALUE;
                if (ranges[op->dst].text_group)
                    ranges[layout_root(ranges, op->dst)].pinned = true;
            }
    if (combined_text) {
        for (Instruction *op = fn->first; op; op = op->next) {
            if (native_replace(fn, op)) {
                if (fn->storage[op->dst].text_home != TEXT_HOME_OWNED) ranges[op->dst].pinned = true;
                continue;
            }
            if (native_text_transform(fn, op)) {
                layout_root(ranges, op->a);
                layout_root(ranges, op->dst);
                if (fn->storage[op->dst].text_home != TEXT_HOME_OWNED) ranges[op->dst].pinned = true;
                continue;
            }
            if (native_repeat(fn, op)) {
                link_layout(ranges, op->dst, op->a);
                if (fn->storage[op->dst].text_home != TEXT_HOME_OWNED ||
                    ((op->imm & REPEAT_OWNED_SOURCE) &&
                     fn->storage[op->a].text_home != TEXT_HOME_OWNED)) ranges[op->dst].pinned = true;
                continue;
            }
            if (native_format_words(op)) {
                for (unsigned j = 0; j < (op->imm & TEXT_PARTS); ++j)
                    if (byte_string((unsigned char)op->text[j]) &&
                        !(fn->native_reason_span_slots && fn->native_reason_span_slots[op->a + (int)j]))
                        link_layout(ranges, op->dst, op->a + (int)j);
                unsigned home = op->imm >> 16 ? TEXT_HOME_STATIC : TEXT_HOME_OWNED;
                if (fn->storage[op->dst].text_home != home) ranges[op->dst].pinned = true;
                continue;
            }
            unsigned parts = whole_join_parts(fn, op);
            if (parts) {
                for (unsigned j = 0; j < parts; ++j)
                    if (!(fn->native_reason_span_slots && fn->native_reason_span_slots[op->a + (int)j]))
                        link_layout(ranges, op->dst, op->a + (int)j);
                if (fn->storage[op->dst].text_home != TEXT_HOME_OWNED) ranges[op->dst].pinned = true;
                continue;
            }
            if (!whole_text_operation(fn, op)) continue;
            if (!(fn->native_reason_span_slots && fn->native_reason_span_slots[op->a])) link_layout(ranges, op->dst, op->a);
            if (!(fn->native_reason_span_slots && fn->native_reason_span_slots[op->b])) link_layout(ranges, op->dst, op->b);
            if (fn->storage[op->dst].text_home != TEXT_HOME_OWNED) ranges[op->dst].pinned = true;
        }
        for (int j = fn->typed_text_arguments ? 1 : fn->arguments + 1; j < fn->slots; ++j) {
            Range *r = &ranges[j];
            if (r->text_group && (r->pinned || !fn->storage[j].text_home))
                ranges[layout_root(ranges, j)].pinned = true;
        }
        close_text_transform_blocks(fn, ranges);
        for (int j = fn->typed_text_arguments ? 1 : fn->arguments + 1; j < fn->slots; ++j) {
            Range *r = &ranges[j];
            if (r->text_group && ranges[layout_root(ranges, j)].pinned) {
                r->pinned = true;
                fn->storage[j].text_home = TEXT_HOME_VALUE;
            }
        }
        for (Instruction *op = fn->first; op; op = op->next) {
            if (native_repeat(fn, op) && fn->storage[op->dst].text_home != TEXT_HOME_OWNED)
                ranges[op->b].pinned = true;
        }
    }
    if (text_edits)
        for (Instruction *op = fn->first; op; op = op->next)
            if (native_text_edit(fn, op) && fn->storage[op->dst].text_home != TEXT_HOME_OWNED)
                ranges[op->a].pinned = ranges[op->b].pinned = true;
    if (whole_owner)
        for (Instruction *op = fn->first; op; op = op->next) {
            bool scalar_format = typed_scalar_format(op);
            unsigned words = native_format_words(op);
            if (!scalar_format && !words) continue;
            unsigned home = words && (op->imm >> 16) ? TEXT_HOME_STATIC : TEXT_HOME_OWNED;
            if (fn->storage[op->dst].text_home == home) continue;
            if (scalar_format) ranges[op->a].pinned = true;
            else
                for (unsigned j = 0; j < (op->imm & TEXT_PARTS); ++j)
                    if (!byte_string((unsigned char)op->text[j])) ranges[op->a + (int)j].pinned = true;
        }
    if (whole_text && (fn->typed_text_spans || text_views || slice_results)) {
        borrowed_text_homes(fn, ranges);
        if (whole_owner && (text_views || slice_results)) borrow_local_text_views(fn, n, piece_anchors);
    }
    if (whole_owner) project_borrowed_packets(fn, ranges, packed_lists, whole_text);
    if (whole_text) {
        for (Instruction *op = fn->first; op; op = op->next) {
            if (op->op != VIEW) continue;
            bool compact = op->b > fn->arguments;
            for (int j = 0; j < 2; ++j) {
                Range *r = &ranges[op->b + j];
                compact &= r->compact_word && !r->pinned && !r->group && r->scalar;
            }
            if (!compact)
                for (int j = 0; j < 2; ++j) ranges[op->b + j].compact_word = false;
        }
        for (Instruction *op = fn->first; op; op = op->next) {
            if (op->op != VIEW) continue;
            bool compact = true;
            for (int j = 0; j < 2; ++j) compact &= ranges[op->b + j].compact_word;
            for (int j = 0; j < 2; ++j) {
                Range *r = &ranges[op->b + j];
                r->compact_word = compact;
                r->pinned = true;
            }
            op->scratch = compact;
            if (text_range_home(fn->storage[op->dst]) && !compact && fn->call_stack_bytes < 16)
                fn->call_stack_bytes = 16;
        }
    }
    if ((whole_owner || thread_span_source_frame(fn)) && packed_lists) {
        packed_list_homes(fn, ranges);
        for (Instruction *op = fn->first; op; op = op->next) {
            if (op->op == STACK_ARGS && fn->storage[op->dst].borrowed_list)
                op->native = true;
            if (op->op == VIEW && (fn->storage[op->dst].borrowed_list || op->slice_plan == SLICE_COPY) &&
                !op->scratch && fn->call_stack_bytes < 16)
                fn->call_stack_bytes = 16;
            int mutated = packed_mutation_list(op);
            if (mutated && !compact_list_storage(&fn->storage[mutated])) {
                if (op->op == POP || op->op == REMOVE) ranges[op->dst].pinned = true;
                if (op->op == REMOVE || op->op == INSERT) ranges[op->b].pinned = true;
                if (op->op == INSERT) ranges[op->a].pinned = true;
            }
        }
    }
    thread_rest_span_homes(fn, ranges);
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        Range *r = &ranges[j];
        r->available = 0;
        int origin = r->origin;
        bool local = origin > fn->arguments && origin < j;
        if (!fn->storage[j].slice_home && !fn->storage[j].borrowed_list && !unique_row_home(fn->storage[j]))
            fn->storage[j].packed = fn->storage[j].list_home || origin == CREATED_LIST || (local && fn->storage[origin].packed);
        fn->storage[j].inherited_layout = !fn->storage[j].borrowed_list &&
            (origin == RETURNED_LIST || (local && fn->storage[origin].inherited_layout));
    }
    return vectors;
}

void inherit_layout(Instance *fn) {
    bool any = false, packed = (fn->result & LIST) && scalar(element(fn->result));
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == FINISH) {
            any = true;
            packed &= op->a && fn->storage[op->a].packed;
        } else if (op->dst && fn->storage[op->dst].inherited_layout) {
            Storage *dst = fn->storage + op->dst;
            if (op->op == INVOKE && !op->dispatch) dst->packed = op->callee->packed_result;
            else if (op->op == COPY) dst->packed = fn->storage[op->a].packed;
        }
    }
    fn->packed_result = any && packed;
}

static int vector_count(Type type, unsigned profile, bool capped) {
    unsigned features = profile_features(profile);
    unsigned width = (features & CPU_HAS_AVX512F) && !capped ? 64 : features & CPU_HAS_AVX ? 32 : 16;
    return (int)((vector_bytes(type) + width - 1) / width);
}

static void vector_registers(Instance *fn, Range *ranges, bool leaf, unsigned cpu) {
    for (int j = 1; j < fn->slots; ++j) {
        if (!ranges[j].vector) continue;
        int count = vector_lanes(ranges[j].vector);
        bool separate = j <= fn->arguments;
        for (int k = 0; k < count; ++k) separate |= ranges[j + k].pinned || ranges[j + k].scalar;
        fn->storage[j].vector = !separate;
    }
    int pc = 0, fixed = 0, last[8] = {0};
    bool capped = false, seen = false;
    if (leaf) {
        for (Instruction *op = fn->first; op; op = op->next) {
            if (!vector_op(op)) continue;
            if (seen && capped_vector(op->encoding) != capped) {
                leaf = false;
                break;
            }
            seen = true;
            capped = capped_vector(op->encoding);
        }
    }
    if (leaf) {
        unsigned profile = fn->profile ? fn->profile : cpu;
        while (fixed < 6) {
            int best = 0;
            for (int j = 1; j < fn->slots; ++j) {
                Storage loc = fn->storage[j];
                Range *r = &ranges[j];
                if (!loc.vector || loc.vector_reg || r->block >= 0 || r->weight < 3) continue;
                if (fixed + vector_count(r->vector, profile, capped) > 6) continue;
                if (!best || r->weight > ranges[best].weight) best = j;
            }
            if (!best) break;
            fn->storage[best].vector_reg = (uint8_t)(8 + fixed);
            int count = vector_count(ranges[best].vector, profile, capped);
            if (vector_bytes(ranges[best].vector) > 16) fn->preserve_ymm = true;
            fixed += count;
        }
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op == VECTOR_REDUCE) op->narrow = !fn->storage[op->a].vector;
        int j = op->dst;
        if (!fn->storage[j].vector) continue;
        Range *r = &ranges[j];
        if (r->first != pc || r->block < 0) continue;
        int count = vector_count(r->vector, op->profile ? op->profile : cpu, capped_vector(op->encoding));
        for (int k = fixed; k + count <= 8; ++k) {
            bool busy = false;
            for (int n = 0; n < count; ++n) busy |= last[k + n] >= pc;
            if (busy) continue;
            for (int n = 0; n < count; ++n) last[k + n] = r->last;
            fn->storage[j].vector_reg = (uint8_t)(8 + k);
            break;
        }
    }
    if (!fixed) return;
    pc = 0;
    for (Instruction *op = fn->first; op && op->next; op = op->next) {
        ++pc;
        Instruction *copy = op->next;
        if (!vector_op(op) || copy->op != COPY || !vector_type(copy->imm) || copy->a != op->dst) continue;
        Range *r = &ranges[op->dst];
        if (r->first != pc || r->last != pc + 1 || r->writes != 1 || !fn->storage[op->dst].vector) continue;
        unsigned reg = fn->storage[copy->dst].vector_reg;
        if (reg && ranges[copy->dst].block < 0) fn->storage[op->dst].vector_reg = (uint8_t)reg;
    }
}

static bool memory_operand(Instruction *load, Range *r, int pc) {
    Instruction *op = load->next;
    if (!op || op->form || load->op != ITER_LOAD || r->last != pc + 1 || r->writes != 1 ||
        load->target || load->reasons || op->profile != load->profile || op->a == op->b ||
        (op->a != load->dst && op->b != load->dst)) return false;
    Type type = unqualified(element(instruction_type(load->imm))) & ~WRAP;
    if (!integer(type) || width(type) < 32 || type != (unqualified(op->imm & 255) & ~WRAP)) return false;
    unsigned kind = op->imm >> 8;
    if (op->op == INTRINSIC && kind >= CHECKED_ADD && kind <= CHECKED_MUL) kind -= CHECKED_ADD;
    else if (op->op != MATH) return false;
    return kind == ADD || kind == MUL || (kind == SUB && op->b == load->dst) ||
           kind == BIT_AND || kind == BIT_OR || kind == BIT_XOR;
}

enum { LOCAL_FIRST = DI, LOCAL_LAST = 11, LEAF_FIRST = 8, LEAF_COUNT = LOCAL_LAST - LEAF_FIRST + 1 };

enum { PLAN_SLOTS = 32, PLAN_NARROW = 32 };

static bool scalar_plan(Instance *fn) {
    if (!independent_body(fn->function) || fn->slots > PLAN_SLOTS || fn->arguments >= fn->slots ||
        fn->resources || fn->directives || fn->has_cold || fn->arrays || fn->pin_slots) return false;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->target || op->callee || op->dispatch || op->profile || op->form || op->pins || op->split_result)
            return false;
        switch (op->op) {
        case CONSTANT: case COPY: case CONVERT: case COMPARE: case MATH: case FINISH:
            if (!direct(op)) return false;
            break;
        default:
            return false;
        }
    }
    return true;
}

static bool scalar_register(unsigned reg, bool argument, bool narrow) {
    if (reg == IMMEDIATE) return !narrow && !argument;
    return reg ? reg >= LOCAL_FIRST && reg <= LOCAL_LAST : argument && !narrow;
}

void save_leaf_layout(Instance *fn, Buffer *out) {
    unsigned char plan[PLAN_SLOTS];
    unsigned homes = (unsigned)fn->arguments + 1;
    bool compact = !fn->typed_arguments && fn->full_slots == homes && fn->frame_bytes == homes * SLOT_SIZE && !fn->saved &&
                   !fn->preserve_ymm && scalar_plan(fn);
    for (int j = 1; compact && j < fn->slots; ++j) {
        Storage slot = fn->storage[j];
        bool arg = j <= fn->arguments;
        compact = slot.offset == (arg ? (unsigned)j * SLOT_SIZE : 0) && !slot.length_reg && !slot.vector_reg &&
                  !slot.packed && !slot.vector && !slot.inherited_layout && !slot.memory_operand &&
                  scalar_register(slot.reg, arg, slot.narrow);
        plan[j - 1] = (unsigned char)(slot.reg | (slot.narrow ? PLAN_NARROW : 0));
    }
    put_blob(out, plan, compact ? (size_t)fn->slots - 1 : 0);
}

bool restore_leaf_layout(Instance *fn, Buffer plan) {
    if (!plan.size) return true;
    if (plan.size != (size_t)fn->slots - 1 || !scalar_plan(fn)) return false;
    uint32_t immediate = 0;
    for (int j = 1; j < fn->slots; ++j) {
        unsigned packed = plan.data[j - 1], reg = packed & ~PLAN_NARROW;
        if (!scalar_register(reg, j <= fn->arguments, packed & PLAN_NARROW)) return false;
        if (reg == IMMEDIATE) immediate |= 1u << j;
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == CONSTANT) immediate &= ~(1u << op->dst);
    }
    if (immediate) return false;
    fn->storage = allocate((size_t)fn->slots * sizeof(Storage));
    for (int j = 1; j < fn->slots; ++j) {
        unsigned packed = plan.data[j - 1];
        fn->storage[j].reg = (uint8_t)(packed & ~PLAN_NARROW);
        fn->storage[j].narrow = (packed & PLAN_NARROW) != 0;
        if (j <= fn->arguments) fn->storage[j].offset = (unsigned)j * SLOT_SIZE;
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        op->native = true;
        if (op->op == CONSTANT) fn->storage[op->dst].immediate = op->imm;
    }
    fn->full_slots = (unsigned)fn->arguments + 1;
    fn->frame_bytes = fn->full_slots * SLOT_SIZE;
    fn->no_calls = true;
    fn->reads_cpu = entry_cpu(fn);
    return true;
}

static void callee_saved(Instance *fn, unsigned reg) {
    unsigned count = reg == BP ? 1 : reg == 14 ? 2 : reg == 15 ? 3 : 0;
    if (fn->saved < count) fn->saved = count;
}

static unsigned fixed_registers(Instance *fn, Range *ranges) {
    unsigned mask = 0;
    if (!fn->pin_slots) return 0;
    for (unsigned k = 0; k < PIN_COUNT; ++k) {
        int slot = fn->pin_slots[k];
        if (!slot) continue;
        unsigned reg = physical_register(k);
        ranges[slot].pinned = true;
        ranges[slot].shared = true;
        ranges[slot].narrow = false;
        fn->storage[slot].reg = (uint8_t)reg;
        mask |= 1u << reg;
        callee_saved(fn, reg);
    }
    return mask;
}

static void local_registers(Instance *fn, Range *ranges, unsigned blocked) {
    int last[LOCAL_LAST + 1] = {0};
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        int j = op->dst;
        Range *r = &ranges[j];
        if (r->group || r->pinned || r->first != pc || j <= fn->arguments) continue;
        if (memory_operand(op, r, pc)) {
            fn->storage[j].memory_operand = true;
            fn->storage[j].address.base = op->b;
            fn->storage[j].address.displacement = op->cursor_bytes;
            continue;
        }
        if (r->constant && r->writes == 1) {
            fn->storage[j].reg = IMMEDIATE;
            continue;
        }
        if (r->block < 0) continue;
        if (op->op == COPY || op->op == MATH || op->op == CONVERT ||
            op->op == COMPARE || op->op == INTRINSIC) {
            unsigned left = fn->storage[op->a].reg;
            if (left >= LOCAL_FIRST && left <= LOCAL_LAST && last[left] == pc) {
                fn->storage[j].reg = left;
                last[left] = r->last;
                continue;
            }
        }
        for (unsigned reg = LOCAL_FIRST; reg <= LOCAL_LAST; ++reg) {
            if ((blocked & (1u << reg)) || last[reg] >= pc) continue;
            last[reg] = r->last;
            fn->storage[j].reg = reg;
            break;
        }
    }
}

static int first_use(const void *a, const void *b) {
    const Candidate *x = a, *y = b;
    return x->first == y->first ? x->slot - y->slot : x->first - y->first;
}

static bool reusable(Candidate active, int pc, int source) {
    return !active.slot || active.last < pc || (active.slot == source && active.last == pc);
}

static void persistent_registers(Instance *fn, Range *ranges, LoopWindow *loops, bool leaf, unsigned blocked) {
    static const unsigned saved[] = {BP, 14, 15};
    enum { SAVED = sizeof(saved) / sizeof(*saved), LIMIT = LEAF_COUNT + SAVED };
    Candidate small[16], *items = small;
    size_t count = 0;
    unsigned used = blocked;
    for (int j = 1; j < fn->slots; ++j) {
        Range *r = &ranges[j];
        Storage slot = fn->storage[j];
        if (slot.reg >= LEAF_FIRST && slot.reg <= LOCAL_LAST) used |= 1u << slot.reg;
        if (r->list_projection || r->text_projection || borrowed_fixed_count(slot) || slot.slice_home || (slot.packed && r->length_mutated) || r->group || (r->pinned && !slot.packed) ||
            slot.reg || slot.memory_operand ||
            (r->weight < 3 && (!leaf || j > fn->arguments)) || !r->first) continue;
        if (count == sizeof(small) / sizeof(*small)) {
            items = allocate(sizeof(*items) * (size_t)fn->slots);
            memcpy(items, small, sizeof(small));
        }
        int first = j <= fn->arguments ? 0 : loops ? loops[r->first].first : r->first;
        int last = loops ? loops[r->last].last : r->last;
        items[count++] = (Candidate){first, last, j};
    }
    if (!count) return;
    if (count > 1) qsort(items, count, sizeof(*items), first_use);
    unsigned registers[LIMIT], scratch = 0;
    if (leaf) {
        for (unsigned reg = LEAF_FIRST; reg <= LOCAL_LAST; ++reg)
            if (!(used & (1u << reg))) registers[scratch++] = reg;
    }
    unsigned total = scratch;
    for (unsigned k = 0; k < SAVED; ++k)
        if (!(blocked & (1u << saved[k]))) registers[total++] = saved[k];
    Candidate active[LIMIT] = {0};
    for (size_t n = 0; n < count; ++n) {
        Candidate item = items[n];
        Range *r = ranges + item.slot;
        unsigned limit = r->weight >= 3 ? total : scratch;
        if (!limit) continue;
        int source = r->writes == 1 && item.first == r->first ? r->affinity : 0;
        unsigned best = 0;
        for (unsigned k = 0; k < limit; ++k) {
            if (reusable(active[k], item.first, source)) {
                best = k;
                break;
            }
            if (ranges[active[k].slot].weight < ranges[active[best].slot].weight) best = k;
        }
        Candidate prior = active[best];
        if (!reusable(prior, item.first, source)) {
            if (ranges[prior.slot].weight >= r->weight) continue;
            fn->storage[prior.slot].reg = fn->storage[prior.slot].length_reg = 0;
            ranges[prior.slot].shared = false;
            r->available = ranges[prior.slot].available;
        } else r->available = prior.last;
        if (fn->storage[item.slot].packed) fn->storage[item.slot].length_reg = registers[best];
        else fn->storage[item.slot].reg = registers[best];
        r->shared = true;
        active[best] = item;
        callee_saved(fn, registers[best]);
    }
}

static void coalesce_copies(Instance *fn, Range *ranges) {
    Storage *slots = fn->storage;
    int pc = 0, prior = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        int dst = op->dst;
        if (op->op == CONSTANT && slots[dst].reg == IMMEDIATE) continue;
        unsigned reg = slots[dst].reg;
        if (prior && op->op == COPY && op->native && !op->target && !op->reasons && op->a != prior &&
            reg >= LOCAL_FIRST && reg <= LOCAL_LAST && reg == slots[op->a].reg) continue;
        int source = prior && op->a == prior && ranges[prior].last == pc ? prior : 0;
        prior = 0;
        if (!op->native || !dst || op->target || op->reasons) continue;
        if (op->op == COPY && reg && ranges[dst].shared) {
            while (source && ranges[source].first > ranges[dst].available) {
                slots[source].reg = reg;
                Range *r = &ranges[source];
                if (r->second == reg || r->third == reg) break;
                source = r->affinity;
            }
        } else if (!ranges[dst].shared && reg >= LOCAL_FIRST && reg <= LOCAL_LAST &&
                   ranges[dst].writes == 1 && ranges[dst].block >= 0) {
            ranges[dst].second = slots[op->b].reg;
            ranges[dst].third = slots[op->c].reg;
            ranges[dst].affinity = source;
            prior = dst;
        }
    }
}

static void coalesce_tail(Instance *fn, Range *ranges) {
    if (!fn->tail_loop || fn->pin_slots || !fn->arguments) return;
    Storage *slots = fn->storage;
    Instruction **definition = allocate((size_t)fn->slots * sizeof(*definition));
    int last[IMMEDIATE + 1] = {0}, barrier = 0, pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (!op->native || op->target || op->form ||
            (op->op != CONSTANT && ((op->op != MATH && op->op != COPY) || !integer(op->imm & 255))) ||
            slots[op->a].memory_operand || slots[op->b].memory_operand) {
            barrier = pc;
            continue;
        }
        unsigned reg = slots[op->dst].reg;
        if (op->op == COPY && op->dst <= fn->arguments && reg && ranges[op->dst].shared) {
            int at = pc;
            for (int source = op->a; source > fn->arguments;) {
                Range *r = ranges + source;
                unsigned old = slots[source].reg;
                if (r->first <= barrier || r->first < last[reg] || r->last != at || r->writes != 1 ||
                    r->block < 0 || r->shared || old < LOCAL_FIRST || old > LOCAL_LAST) break;
                slots[source].reg = reg;
                if (definition[source]->op != COPY) break;
                at = r->first;
                source = definition[source]->a;
            }
        }
        last[slots[op->a].reg] = pc;
        last[slots[op->b].reg] = pc;
        last[reg] = pc;
        definition[op->dst] = op;
    }
}

void argument_storage(Instance *fn) {
    unsigned tail = uses_pin(fn, PIN_STATE) || uses_pin(fn, PIN_RESULT) ? 16 : 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        bool fixed = op->op == ARRAY_STORAGE;
        if (op->op != STACK_ARGS && !fixed) continue;
        if (fixed && (op->imm & PACK_OWNED)) continue;
        size_t capacity = op->imm >> 32;
        if (capacity >= INT32_MAX)
            error(op->token, "mixed spread length is unbounded, build a list first");
        const RowLayout *layout = (const RowLayout *)op->pack_layout;
        size_t bytes = fixed ? array_payload(layout, stack_type(op), capacity) :
                       layout ? row_payload(layout, capacity) : capacity * element_bytes(element(stack_type(op)));
        if (fixed) {
            fn->arrays = true;
            if (fn->storage[op->dst].fixed_array) {
                if (fn->storage[op->dst].fixed_origin != op) {
                    op->scratch = fn->storage[op->dst].fixed_origin->scratch;
                    continue;
                }
                if (!direct_array_bytes(capacity, element_bytes(element(stack_type(op))), &bytes))
                    error(op->token, "fixed storage exceeds the stack limit");
            } else {
                if (bytes > MAX_STACK - ALLOCATION_ALIGNMENT)
                    error(op->token, "fixed storage exceeds the stack limit");
                bytes += ALLOCATION_ALIGNMENT;
            }
        }
        if (!capacity && op->contract) bytes = MANAGED_PREFIX;
        // A native spread copy saves the two string-instruction registers
        // in the same accounted stack frame, after its element payload.
        if (!fixed && op->spreads && fn->storage[op->dst].borrowed_list) {
            size_t saved;
            if (!mixed_rest_pack_bytes(capacity, element_bytes(element(stack_type(op))), &saved, &bytes))
                error(op->token, "argument pack exceeds the stack limit, build a list first");
        }
        if (bytes <= MAX_STACK) bytes = (bytes + 15) & ~(size_t)15;
        if (bytes > MAX_STACK || fn->frame_bytes > MAX_STACK - bytes) {
            if (fixed) error(op->token, "fixed storage exceeds the stack limit");
            error(op->token, "argument pack exceeds the stack limit, build a list first");
        }
        op->scratch = fn->frame_bytes - tail;
        fn->frame_bytes += (unsigned)bytes;
    }
    if (!fn->format_bounds) return;
    Function *f = fn->function;
    unsigned limit = f->stack && f->stack_limit < MAX_STACK ? f->stack_limit : MAX_STACK;
    unsigned reasons = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (pending_format(op)) {
            unsigned blocks = op->scratch;
            op->scratch = 0;
            if (frame_size(fn) < limit && blocks <= (limit - frame_size(fn)) / 16) {
                op->imm |= (uint64_t)blocks << 16;
                op->scratch = fn->frame_bytes - tail;
                fn->frame_bytes += blocks * 16;
                op->discharged |= 1u << E_MEMORY;
                op->reasons &= ~(1u << E_MEMORY);
            }
        }
        reasons |= op->reasons & ~op->handled;
    }
    if (!(reasons & (1u << E_MEMORY))) fn->reason_mask &= ~(1u << E_MEMORY);
}

static bool whole_storage(Instance *fn, int slot) {
    return slot > 0 && fn->storage[slot].text_home;
}

static bool fixed_array_origin(Instance *fn, Instruction *op) {
    return op->op == ARRAY_STORAGE && (op->native || op->native_lazy_fixed) && !op->contract &&
           !(op->imm & PACK_OWNED) && (!(op->imm & PACK_LAZY) || op->native_lazy_fixed) &&
           scalar_list_type(instruction_type(op->imm)) &&
           (array_mode(op->imm) == ARRAY_ZERO || array_mode(op->imm) == ARRAY_VALUES) &&
           op->dst > fn->arguments && op->dst < fn->slots && !op->inactive && !op->pins;
}

static bool fixed_array_copy(Instance *fn, Instruction *op) {
    bool ordinary = op->op == COPY && scalar_list_type((Type)op->imm) && !op->native;
    bool fixed = op->op == ARRAY_STORAGE && array_mode(op->imm) == ARRAY_COPY &&
                 !(op->imm & (PACK_OWNED | PACK_LAZY)) && !op->contract &&
                 scalar_list_type(instruction_type(op->imm));
    return (ordinary || fixed) &&
           op->a > fn->arguments && op->a < fn->slots && op->dst > fn->arguments &&
           op->dst < fn->slots && op->a != op->dst && !op->b && !op->c &&
           !fn->storage[op->dst].borrowed_list && !op->target && !op->reasons && !op->inactive && !op->pins;
}

static bool fixed_array_transfer(Instance *fn, Instruction *op) {
    Instruction *drop = op->next;
    return op->op == COPY && fixed_array_copy(fn, op) && drop && drop->op == DROP && drop->dst == op->a &&
           !drop->target && !drop->reasons && !drop->inactive && !drop->pins && op->profile == drop->profile;
}

static void fixed_block_range(TextOrigin *groups, int slots, int first, int count) {
    if (!first || !count) return;
    if (first < 0 || first >= slots || count < 0 || count > slots - first) {
        for (int j = 1; j < slots; ++j) groups[j].blocked = true;
        return;
    }
    for (int j = first; j < first + count; ++j)
        groups[text_origin_root(groups, j)].blocked = true;
}

static bool code_reason_copy(Instruction *op) {
    return op->op == COPY && op->dst > 0 && byte_string((Type)op->imm) && text_alias_shape(op) &&
           !op->resource && !op->pins && !op->contract;
}

static bool custom_reason_failure(Instruction *op) {
    return op->op == FAIL && !typed_outcome_payload(op) &&
           ((uint32_t)op->imm == E_CUSTOM || (uint32_t)op->imm == P_CUSTOM);
}

/* A header that originates only from locally defined literals and has
 * no generic use keeps its native static home at failure emission.
 * Keep this proof independent of provisional argument layouts. */
static bool static_failure_headers(Instance *i) {
    if (i->pointers || i->resources || i->needs_cleanup || i->receiver_result || i->function->receiver ||
        i->directives || i->external_imports || i->tail_slots || i->tail_loop || i->pin_slots ||
        i->function->inlining == INLINE_CALL) return false;
    TextOrigin *origins=NULL;
    for (Instruction *op=i->first;op;op=op->next) {
        if (op->resource || op->tail || op->pins || inline_call(op) || op->op == PIN || op->op == UNPIN ||
            (op->op == LABEL && expand_loop(op->target))) return false;
        if (custom_reason_failure(op) && !whole_reason_slot(i,op,&origins,false))
            return false;
    }
    if (!origins) return true;
    for (Instruction *op=i->first;op;op=op->next) {
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE || code_reason_copy(op)) continue;
        bool read=op->a && !op->b && !op->c &&
            (custom_reason_failure(op) || (op->op == PRINT && byte_string((Type)op->imm)) ||
             op->op == LENGTH || (op->op == COUNT && byte_string(instruction_type(op->imm))));
        if (!read) fixed_block_range(origins,i->slots,op->a,instruction_input_slots(op));
        int other=op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                  op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op,2) : 1;
        int third=path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op,3) : 1;
        fixed_block_range(origins,i->slots,op->b,other);
        fixed_block_range(origins,i->slots,op->c,third);
    }
    for (Instruction *op=i->first;op;op=op->next) if (custom_reason_failure(op)) {
        if (!text_origin_whole(origins,op->a)) return false;
        int root=text_origin_root(origins,op->a);
        // Proven immortal parameters only use a header-producing
        // diagnostic ABI if the finalized call graph selected that home.
        for (int j=1;j<=i->arguments;++j)
            if (text_origin_root(origins,j) == root &&
                (!i->typed_arguments || !typed_text_argument(i,j-1) || typed_text_span_argument(i,j-1)))
                return false;
    }
    return true;
}

/* Built-in reason names and proven static custom headers both point
 * into immutable executable data. Inspect all producers rather than
 * trusting reason masks that may not include transitive calls yet. */
static uint8_t reason_span_program_mode(Program *p) {
    // The closed managed-outcome graph may need no diagnostic buffer
    // when every field is borrowed or immortal. It still has native
    // reason semantics, and the same verified static legacy origins.
    bool native = p->has_native_diagnostics || p->has_native_managed_outcomes;
    if (p->arch != ARCH_AMD64 || p->library || p->cpu_regions ||
        (!native && (p->coverage || p->testing || p->trials ||
        p->contexts || p->has_context || p->has_tasks || p->threaded))) return REASON_SPANS_NONE;
    const unsigned custom=(1u << E_CUSTOM) | (1u << P_CUSTOM);
    bool caught=false, possible_custom=false, static_custom=false;
    for (Instance *i=p->instances;i;i=i->next) {
        if (i->external_imports || i->external_variant || i->exported || (!native && (i->resources || i->needs_cleanup))) return REASON_SPANS_NONE;
        possible_custom |= ((i->reason_mask | i->function->reason_mask) & custom) != 0;
        bool producer=false;
        for (Instruction *op=i->first;op;op=op->next) {
            if (!native && (op->op == ACQUIRE || op->op == ENTER_SCOPE || op->op == EXIT_SCOPE ||
                op->op == SCHED_OPEN || op->op == GROUP_ENTER || op->op == UNWIND_DUTIES)) return REASON_SPANS_NONE;
            possible_custom |= (op->reasons & custom) != 0;
            producer |= custom_reason_failure(op);
            caught |= op->op == CATCH && op->dst && !typed_outcome_payload(op);
        }
        if (producer) {
            if (!static_failure_headers(i)) return REASON_SPANS_NONE;
            static_custom=true;
        }
    }
    if (native && caught) return REASON_SPANS_NATIVE_HEADERS;
    return caught && (!possible_custom || static_custom) ?
        (static_custom ? REASON_SPANS_HEADERS : REASON_SPANS_CODES) : REASON_SPANS_NONE;
}

static TextOrigin *static_reason_span_groups(Instance *fn, Program *p);

void prepare_reason_spans(Program *p) {
    uint8_t previous=p->reason_span_mode;
    p->reason_span_mode=reason_span_program_mode(p);
    if (p->reason_span_mode == REASON_SPANS_NATIVE_HEADERS)
        for (Instance *i = p->instances; i; i = i->next) {
            TextOrigin *groups = static_reason_span_groups(i, p);
            i->native_reason_span_slots = NULL;
            if (!groups) continue;
            i->native_reason_span_slots = allocate((size_t)i->slots * sizeof(bool));
            text_origin_finish(groups, i->slots);
            for (int j = i->arguments + 1; j < i->slots; ++j)
                i->native_reason_span_slots[j] = text_origin_whole(groups, j);
        }
    if (p->reason_span_mode != REASON_SPANS_NATIVE_HEADERS)
        for (Instance *i=p->instances;i;i=i->next) i->native_reason_span_slots = NULL;
    if (previous == p->reason_span_mode) return;
    // A later closed-call proof can admit or reject native reason spans.
    // Invalidate affected frames before selecting final register results.
    for (Instance *i=p->instances;i;i=i->next)
        for (Instruction *op=i->first;op;op=op->next)
            if (op->op == CATCH && op->dst && !typed_outcome_payload(op)) {
                reset_argument_storage(i);
                break;
            }
}

/* A caught reason component is an ordinary pointer/count view of static
 * text. Every definition must be a catch or transparent copy, every
 * use a local read or drop. Unsupported escapes keep their old layout. */
static TextOrigin *static_reason_span_groups(Instance *fn, Program *p) {
    if (!p->reason_span_mode || fn->pointers || fn->resources || fn->needs_cleanup ||
        fn->receiver_result || fn->directives || fn->pin_slots || fn->tail_slots || fn->tail_loop) return NULL;
    bool any=false;
    for (Instruction *op=fn->first;op;op=op->next)
        any |= op->op == CATCH && op->dst && !typed_outcome_payload(op);
    if (!any) return NULL;
    TextOrigin *groups=allocate((size_t)fn->slots*sizeof(*groups));
    for (int j=0;j<fn->slots;++j) groups[j].parent=j;
    for (Instruction *op=fn->first;op;op=op->next)
        if (code_reason_copy(op)) text_origin_link(groups,op->a,op->dst);
    for (int j=1;j<=fn->arguments;++j) groups[j].blocked=true;
    for (Instruction *op=fn->first;op;op=op->next) {
        if (op->op == DROP || op->op == IF_REASON || op->op == IF_TAG || op->op >= KEEP_ALIVE) continue;
        if (code_reason_copy(op)) { groups[op->dst].defined=true; continue; }
        if (op->op == CATCH && op->dst && !typed_outcome_payload(op) && !op->resource && !op->pins) {
            groups[op->dst].defined=true;
            text_origin_mark(groups,op->dst);
            continue;
        }
        if (op->dst) fixed_block_range(groups,fn->slots,op->dst,instruction_output_slots(op));
        bool read=op->a && !op->b && !op->c &&
            ((op->op == PRINT && byte_string((Type)op->imm)) ||
             op->op == LENGTH ||
             (op->op == COUNT && byte_string(instruction_type(op->imm))));
        if (p->reason_span_mode == REASON_SPANS_NATIVE_HEADERS && native_format_shape_words(op)) {
            for (unsigned j = 0; j < (op->imm & TEXT_PARTS); ++j)
                if (!byte_string((unsigned char)op->text[j]))
                    fixed_block_range(groups, fn->slots, op->a + (int)j, 1);
            read = true;
        }
        bool join_read = p->reason_span_mode == REASON_SPANS_NATIVE_HEADERS && !(op->imm & WIDE_TEXT) &&
            ((whole_join_parts(fn, op) && !(op->imm & GROW_TEXT)) ||
             (op->op == CONCAT && whole_text_operation(fn, op)));
        if (!read && !join_read) fixed_block_range(groups,fn->slots,op->a,instruction_input_slots(op));
        int other=op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                  op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op,2) : 1;
        int third=path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op,3) : 1;
        if (!join_read) fixed_block_range(groups,fn->slots,op->b,other);
        fixed_block_range(groups,fn->slots,op->c,third);
    }
    return groups;
}

static void select_static_reason_spans(Instance *fn, Range *ranges, Program *p) {
    if (p->reason_span_mode == REASON_SPANS_NATIVE_HEADERS) {
        if (fn->native_reason_span_slots)
            for (int j = fn->arguments + 1; j < fn->slots; ++j)
                if (fn->native_reason_span_slots[j]) {
                    Range *r = &ranges[j];
                    fn->storage[j].text_home = TEXT_HOME_SPAN;
                    r->pinned = r->text_use = r->text_literal = r->literal_span = true;
                    r->text_width = 1;
                }
        return;
    }
    TextOrigin *groups = static_reason_span_groups(fn, p);
    if (!groups) return;
    for (int j=fn->arguments+1;j<fn->slots;++j) {
        Range *r=&ranges[j];
        Storage *slot=&fn->storage[j];
        if (r->scalar || r->compact_word || r->group || r->packet_home || r->text_owned ||
            (r->text_width && r->text_width != 1) || slot->text_home || slot->reg ||
            slot->fixed_array || compact_list_storage(slot) || slot->header_list_home || slot->view_list_home)
            groups[j].blocked=true;
    }
    text_origin_finish(groups,fn->slots);
    for (int j=fn->arguments+1;j<fn->slots;++j)
        if (text_origin_whole(groups,j)) {
            Range *r=&ranges[j];
            fn->storage[j].text_home=TEXT_HOME_SPAN;
            r->pinned=r->text_use=r->text_literal=r->literal_span=true;
            r->text_width=1;
        }
}

static void fixed_use_range(FixedLifetime *lives, int slots, int first, int count, int pc) {
    if (!lives || first <= 0 || first >= slots || count <= 0 || count > slots - first) return;
    for (int j = first; j < first + count; ++j) fixed_lifetime_use(lives + j, pc);
}

static bool fixed_loop_lifetimes(Instance *fn, TextOrigin *groups, const bool *repeated,
                                const FixedLifetime *lives, int operations) {
    size_t base = 1;
    while (base <= (size_t)operations) base *= 2;
    FixedEntries *tree = allocate(2 * base * sizeof(*tree));
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (!op->target || op->op == LABEL) continue;
        size_t to = op->target->position;
        if (!to || to > (size_t)operations) return false;
        tree[base + to] = fixed_entries_join(tree[base + to], (FixedEntries){pc, pc});
    }
    for (size_t j = base - 1; j; --j)
        tree[j] = fixed_entries_join(tree[2 * j], tree[2 * j + 1]);
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        int root = text_origin_root(groups, j);
        if (!repeated[root] || groups[root].blocked) continue;
        FixedLifetime life = lives[j];
        FixedEntries entries = {0};
        if (life.definition > 0 && life.last > life.definition)
            entries = fixed_entries_between(tree, base, life.definition + 1, life.last);
        if (!fixed_lifetime_admits(life, entries)) groups[root].blocked = true;
    }
    return true;
}

static bool fixed_read_alias_range(const bool *aliases, int slots, int start, int count) {
    if (!start || !count) return false;
    if (start < 0 || start >= slots || count < 0 || count > slots - start) return true;
    for (int j = start; j < start + count; ++j)
        if (aliases[j]) return true;
    return false;
}

/* A fixed-array alias with a closed read interval does not prevent
 * writes before its formation or after its final read. In particular
 * a rest pack copies its source cells at formation; print temporaries
 * use the same static lifetime rule. */
static bool fixed_read_interval(Instance *fn, TextOrigin *groups, Instruction *copy) {
    if (copy->op != COPY || copy->a == copy->dst || copy->resource || copy->pins) return false;
    int root = text_origin_root(groups, copy->a);
    bool *aliases = allocate((size_t)fn->slots), *live = allocate((size_t)fn->slots);
    aliases[copy->dst] = true;
    // Follow the ordinary staging copies into call/print packets. Their
    // drops end aliases, not the underlying fixed stack allocation.
    bool formed = false;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op == copy) { formed = true; continue; }
        if (!formed || op->op != COPY || !fixed_array_copy(fn, op) || !aliases[op->a]) continue;
        if (op->dst == copy->a || aliases[op->dst]) return false;
        aliases[op->dst] = true;
    }
    size_t formation = 0, last = 0, pc = 0;
    bool read = false;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op == LABEL) op->target->position = pc;
        if (op == copy) {
            formation = pc;
            live[copy->dst] = true;
            continue;
        }
        if (op->op == DROP) {
            if (aliases[op->dst]) live[op->dst] = false;
            continue;
        }
        if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        if (op->op == COPY && fixed_array_copy(fn, op) && aliases[op->a] && aliases[op->dst]) {
            if (!formation || !live[op->a] || live[op->dst]) return false;
            live[op->dst] = true;
            last = pc;
            continue;
        }
        int second = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                     op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        if (fixed_read_alias_range(aliases, fn->slots, op->dst, instruction_output_slots(op)) ||
            fixed_read_alias_range(aliases, fn->slots, op->b, second) ||
            fixed_read_alias_range(aliases, fn->slots, op->c, third)) return false;
        int input = instruction_input_slots(op);
        if (!fixed_read_alias_range(aliases, fn->slots, op->a, input)) continue;
        if (op->a <= 0 || op->a >= fn->slots || input > fn->slots - op->a || input < 0) return false;
        for (int j = op->a; j < op->a + input; ++j) {
            if (!aliases[j]) continue;
            unsigned offset = (unsigned)(j - op->a);
            bool spread = op->op == STACK_ARGS && fn->storage[op->dst].borrowed_list &&
                !op->contract && offset < 64 && (op->spreads & (UINT64_C(1) << offset)) &&
                scalar_list_type(instruction_type(op->imm));
            bool cursor = op->op == ITER_BEGIN || op->op == ITER_END || op->op == ITER_LOAD || op->op == ITER_NEXT;
            bool thread_copy = op->op == THREAD_START && native_thread_span_packet(op->callee) &&
                               typed_list_argument(op->callee, (int)offset);
            if (!formation || !live[j] || cursor || (!spread && !thread_copy && !list_read_operation(op, j))) return false;
            read = true;
            last = pc;
        }
    }
    if (!formation || !read) return false;
    pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->target && op->op != LABEL && !rest_result_edge_safe(formation, last, pc, op->target->position))
            return false;
        if (pc <= formation || pc >= last || op->op >= KEEP_ALIVE || op->op == IF_TAG || op->op == IF_REASON)
            continue;
        if ((op->op == COPY && aliases[op->a] && aliases[op->dst] && fixed_array_copy(fn, op)) ||
            (op->op == DROP && aliases[op->dst])) continue;
        if (op->op == INVOKE || op->op == POINTER_SET || op->op == TASK_SPAWN || op->op == THREAD_START) return false;
        // No definition, mutation or destruction of the original
        // fixed source is permitted until the last derived read.
        int mutation = packed_mutation_list(op);
        if (mutation > 0 && text_origin_root(groups, mutation) == root) return false;
        int count = instruction_output_slots(op);
        for (int j = op->dst; j > 0 && j < fn->slots && j - op->dst < count; ++j)
            if (text_origin_root(groups, j) == root) return false;
    }
    return true;
}

static void remember_layout_discharge(Instance *fn, Instruction *op, Program *program) {
    unsigned reasons = op->reasons & (1u << E_MEMORY);
    if (!reasons || !program->incremental || fn->restored) return;
    LayoutDischarge *proof = allocate(sizeof(*proof));
    *proof = (LayoutDischarge){fn->layout_discharges, op, op->target, reasons};
    fn->layout_discharges = proof;
}

static void select_fixed_arrays(Instance *fn, Range *ranges, Program *program, bool dry) {
    if (!fn->arrays || ((fn->resources || fn->needs_cleanup) && !thread_span_source_frame(fn)) ||
        (fn->pointers && !fn->native_cell_pointers) || fn->directives || fn->tail_slots || fn->tail_loop ||
        program->arch != ARCH_AMD64 || program->coverage || program->testing || program->has_tasks ||
        program->contexts || program->cpu_regions) return;
    TextOrigin *groups = allocate((size_t)fn->slots * sizeof(*groups));
    Instruction **origin = allocate((size_t)fn->slots * sizeof(*origin));
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = j;
    int operations = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++operations;
        if (fixed_array_copy(fn, op)) text_origin_link(groups, op->a, op->dst);
    }
    bool *mutated = NULL, *shared_payload = NULL;
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == SET || op->op == REVERSE || op->op == SORT || parallel_output_owner(op)) {
            int owner = parallel_output_owner(op) ? parallel_output_owner(op) : op->dst;
            if (owner <= fn->arguments) continue;
            if (!mutated) mutated = allocate((size_t)fn->slots);
            mutated[text_origin_root(groups, owner)] = true;
        }
    for (Instruction *op = fn->first; mutated && op; op = op->next) {
        if (!fixed_array_copy(fn, op) || fixed_array_transfer(fn, op)) continue;
        int root = text_origin_root(groups, op->a);
        if (!mutated[root] || fixed_read_interval(fn, groups, op)) continue;
        if (!shared_payload) shared_payload = allocate((size_t)fn->slots);
        shared_payload[root] = true;
    }
    int *rewind = allocate((size_t)(operations + 1) * sizeof(*rewind));
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->target && op->op != LABEL && op->target->position < (size_t)pc)
            rewind[op->target->position] = pc;
    }
    text_loan_rewinds(rewind, operations);
    pc = 0;
    bool *repeated = NULL;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (!fixed_array_origin(fn, op)) continue;
        int root = text_origin_root(groups, op->dst);
        if (origin[root]) groups[root].blocked = true;
        else origin[root] = op;
        if (rewind[pc] >= pc) {
            if (!repeated) repeated = allocate((size_t)fn->slots * sizeof(*repeated));
            repeated[root] = true;
        }
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op != ARRAY_STORAGE || !fixed_array_copy(fn, op)) continue;
        int root = text_origin_root(groups, op->a);
        Instruction *source = origin[root];
        if (source && ((source->imm >> 32) != (op->imm >> 32) ||
                       instruction_type(source->imm) != instruction_type(op->imm))) groups[root].blocked = true;
    }
    FixedLifetime *lives = repeated ? allocate((size_t)fn->slots * sizeof(*lives)) : NULL;
    int *comparisons = NULL;
    pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op >= KEEP_ALIVE || op->op == IF_TAG || op->op == IF_REASON) continue;
        if (fixed_array_copy(fn, op)) {
            if (lives) {
                fixed_lifetime_define(lives + op->dst, pc);
                fixed_lifetime_use(lives + op->a, pc);
            }
            continue;
        }
        int output = instruction_output_slots(op), input = instruction_input_slots(op);
        int other = op->op == DB_WRITE ? (int)op->imm :
                    op->op == VIEW ? 2 : op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        bool origin_definition = fixed_array_origin(fn, op);
        bool drop = op->op == DROP && !op->target && !op->reasons && !op->pins;
        int parallel_owner = parallel_output_owner(op);
        int write_slot = parallel_owner ? parallel_owner : op->dst;
        bool write = parallel_owner || ((((op->op == SET && op->native) || op->op==REVERSE || op->op==SORT) &&
                     !op->contract && !path_indices(op) && !op->c) && scalar_list_type(instruction_type(op->imm)));
        if (write && shared_payload && shared_payload[text_origin_root(groups, write_slot)]) write = false;
        if (parallel_owner && !write) fixed_block_range(groups, fn->slots, parallel_owner, 1);
        int searched = packed_search_list(op);
        bool packet_borrow = op->op == COPY && ranges[op->dst].list_projection &&
                             fn->storage[op->dst].borrowed_list;
        if (lives) {
            if (origin_definition) fixed_lifetime_define(lives + op->dst, pc);
            else if (write) fixed_lifetime_use(lives + write_slot, pc);
            fixed_use_range(lives, fn->slots, op->a, input, pc);
            fixed_use_range(lives, fn->slots, op->b, other, pc);
            fixed_use_range(lives, fn->slots, op->c, third, pc);
        }
        bool compare = false;
        if (packed_comparison(op) && input == 1 && other == 1 &&
            op->a > 0 && op->a < fn->slots && op->b > 0 && op->b < fn->slots) {
            int left = text_origin_root(groups, op->a), right = text_origin_root(groups, op->b);
            compare = (origin[left] || compact_list_storage(&fn->storage[op->a])) &&
                      (origin[right] || compact_list_storage(&fn->storage[op->b]));
            if (compare && origin[left] && origin[right]) {
                if (!comparisons) comparisons = allocate((size_t)fn->slots * sizeof(*comparisons));
                link_dependency(comparisons, left, right);
            }
        }
        bool read = (op->native && !op->c && (op->op == GET || op->op == CHECK_INDEX ||
                     op->op == PREFETCH || op->op == LENGTH || op->op == ITER_BEGIN ||
                     op->op == ITER_END || op->op == ITER_LOAD || op->op == ITER_NEXT)) ||
                    packed_reduction(op) || (searched && searched == op->a) || packet_borrow || compare ||
                    (op->op == POINTER_VIEW && op->native_cell) ||
                    (op->op == VIEW && op->slice_plan) ||
                    (op->op == PRINT && !(op->imm & END_PRINT) && scalar_list_type(instruction_type(op->imm))) ||
                    (op->op == COPY && op->cell_read_alias && fn->storage[op->dst].borrowed_list);
        if (!origin_definition && !drop && !write) fixed_block_range(groups, fn->slots, op->dst, output);
        if ((borrowed_argument_edge(op) || parallel_output_edge(op) ||
             (op->op == THREAD_START && native_thread_span_packet(op->callee))) &&
            op->callee->typed_arguments && op->callee->typed_list_arguments &&
            op->a > 0 && op->a < fn->slots && input <= fn->slots - op->a) {
            for (int j = 0; j < input; ++j)
                if (!typed_list_argument(op->callee, j)) fixed_block_range(groups, fn->slots, op->a + j, 1);
        } else if (op->op == STACK_ARGS && op->spreads && !op->contract &&
                   fn->storage[op->dst].borrowed_list && scalar_list_type(instruction_type(op->imm))) {
            for (unsigned j = 0; j < stack_count(op->imm); ++j)
                if (j >= 64 || !(op->spreads & (UINT64_C(1) << j)))
                    fixed_block_range(groups, fn->slots, op->a + (int)j, 1);
        } else if (native_format_words(op) && fn->storage[op->dst].text_home ==
                   (op->imm >> 16 ? TEXT_HOME_STATIC : TEXT_HOME_OWNED) &&
                   op->a>0 && input<=fn->slots-op->a) {
            for (int j=0;j<input;++j)
                if (!format_scalar_list((unsigned char)op->text[j]))
                    fixed_block_range(groups,fn->slots,op->a+j,1);
        } else if (!read) fixed_block_range(groups, fn->slots, op->a, input);
        if (!compare && (!searched || searched != op->b)) fixed_block_range(groups, fn->slots, op->b, other);
        fixed_block_range(groups, fn->slots, op->c, third);
    }
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        int root = text_origin_root(groups, j);
        if (!origin[root] || groups[root].blocked) continue;
        Storage *slot = fn->storage + j;
        if (slot->text_home || slot->list_home || slot->slice_home || slot->reg || ranges[j].group ||
            ranges[j].scalar || ranges[j].compact_word || ranges[j].packet_home)
            groups[root].blocked = true;
    }
    if (repeated && !fixed_loop_lifetimes(fn, groups, repeated, lives, operations))
        for (int j = 1; j < fn->slots; ++j)
            if (repeated[j]) groups[j].blocked = true;
    if (comparisons) {
        bool *blocked = allocate((size_t)fn->slots * sizeof(*blocked));
        for (int j = fn->arguments + 1; j < fn->slots; ++j)
            if (origin[j] && groups[j].blocked) blocked[dependency_root(comparisons, j)] = true;
        for (int j = fn->arguments + 1; j < fn->slots; ++j)
            if (origin[j] && blocked[dependency_root(comparisons, j)]) groups[j].blocked = true;
    }
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        int root = text_origin_root(groups, j);
        if (!origin[root] || groups[root].blocked) continue;
        fn->storage[j].fixed_array = fn->storage[j].packed = true;
        fn->storage[j].fixed_origin = origin[root];
        ranges[j].pinned = true;
    }
    if (dry) return;
    bool removed=false;
    unsigned kept=0;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == ARRAY_STORAGE && fn->storage[op->dst].fixed_array &&
            fn->storage[op->dst].fixed_origin != op) op->native = true;
        if ((op->op==REVERSE || op->op==SORT) && fn->storage[op->dst].fixed_array) {
            // Native unique fixed payloads need no ownership copy. The
            // scalar sort may try scratch but falls back on reservation
            // failure, so neither operation propagates an allocation error.
            remember_layout_discharge(fn, op, program);
            removed |= (op->reasons & (1u<<E_MEMORY))!=0;
            op->discharged |= op->reasons & (1u<<E_MEMORY);
            op->reasons &= ~(1u<<E_MEMORY);
            if (!op->reasons) op->target=NULL;
        }
        kept |= op->reasons & ~op->handled;
    }
    if (removed && !(kept & (1u<<E_MEMORY)) && !fn->resources && !fn->needs_cleanup)
        fn->reason_mask &= ~(1u<<E_MEMORY);
}

static bool descriptor_free_frame(Instance *fn, const Range *ranges) {
    if ((fn->arguments && !fn->typed_arguments) || fn->tail_slots || fn->tail_loop || fn->resources || fn->needs_cleanup ||
        fn->pin_slots || fn->directives || fn->receiver_result != UNKNOWN) return false;
    for (int j = 1; j < fn->slots; ++j)
        if (ranges[j].pinned && !ranges[j].compact_word && !fn->storage[j].fixed_array && fn->storage[j].text_home != TEXT_HOME_SPAN &&
            !compact_list_storage(&fn->storage[j]) && !fn->storage[j].header_list_home) return false;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->pins || op->resource || (op->callee && !op->callee->compact_call) || op->dispatch || op->tail || path_indices(op)) return false;
        switch (op->op) {
        case LABEL: case JUMP: case PROPAGATE: case CHECK_SCOPE: case IF_CPU: case IF_TAG: case IF_REASON:
            break;
        case INVOKE:
            if (!op->callee->compact_call) return false;
            break;
        case FAIL:
            if (typed_outcome_payload(op)) break;
            if (op->a && (op->imm == P_CUSTOM || op->imm == E_CUSTOM) &&
                fn->storage[op->a].text_home == TEXT_HOME_OWNED) break;
            if (op->a || !op->imm || op->imm >= R_COUNT || op->imm == P_CUSTOM || op->imm == E_CUSTOM) return false;
            break;
        case CATCH:
            if (typed_outcome_payload(op)) break;
            if (op->dst && fn->storage[op->dst].text_home != TEXT_HOME_SPAN) return false;
            break;
        case TEXT: case TEXT16: case DROP:
            if (!whole_storage(fn, op->dst) && !(op->op == DROP && (compact_list_storage(&fn->storage[op->dst]) || fn->storage[op->dst].header_list_home || fn->storage[op->dst].fixed_array))) return false;
            break;
        case ARRAY_STORAGE:
            if (!fn->storage[op->dst].fixed_array) return false;
            break;
        case TABLE_NEW: case TABLE_PUT: case TABLE_CLEAR: case TABLE_REPLACE:
        case TABLE_GET: case TABLE_REMOVE: case TABLE_STEP: case TABLE_READ:
        case TABLE_EQUAL: case TABLE_UPDATE: case TABLE_COMBINE: case TABLE_COLLECT:
            if (!native_table_operation(fn->storage, op)) return false;
            break;
        case ROW_NEW: case ROW_APPEND: case ROW_CLEAR: case ROW_REVERSE: case ROW_SET: case ROW_INSERT:
            if (!unique_row_home(fn->storage[op->dst])) return false;
            break;
        case ROW_GET: case ROW_REMOVE:
            if (!native_row_home(fn->storage[op->a])) return false;
            break;
        case ROW_CLONE: case ROW_EXTEND:
            if (!unique_row_home(fn->storage[op->dst]) || !unique_row_home(fn->storage[op->a])) return false;
            break;
        case ROW_ORDER:
            if (!unique_row_home(fn->storage[op->a]) || !fn->storage[op->dst].unique_owner) return false;
            break;
        case ROW_SORT:
            if (!unique_row_home(fn->storage[op->dst]) || !fn->storage[op->a].unique_owner) return false;
            break;
        case NEW_LIST:
            if (!compact_list_storage(&fn->storage[op->dst]) && !fn->storage[op->dst].header_list_home) return false;
            break;
        case APPEND: case SET:
            if (native_text_edit(fn, op) && fn->storage[op->dst].text_home == TEXT_HOME_OWNED) break;
            if (!compact_list_storage(&fn->storage[op->dst]) && !fn->storage[op->dst].header_list_home && !fn->storage[op->dst].fixed_array) return false;
            break;
        case POINTER_VIEW:
            if (!op->native_cell || (!compact_list_storage(&fn->storage[op->a]) && !fn->storage[op->a].fixed_array)) return false;
            break;
        case POINTER_GET: case POINTER_SET: case POINTER_EQUAL:
            if (!op->native_cell) return false;
            break;
        case POP: case REMOVE: case INSERT: case REVERSE: case SORT:
            if ((op->op==REVERSE || op->op==SORT) && fn->storage[op->dst].fixed_array) break;
            if (((op->op == POP || op->op == REMOVE) && native_nested_list_home(fn->storage[op->a])) ||
                ((op->op == INSERT || op->op == REVERSE) && native_nested_list_home(fn->storage[op->dst]))) break;
            if (!packed_mutation_list(op) || !compact_list_storage(&fn->storage[packed_mutation_list(op)])) return false;
            break;
        case VIEW:
            if (native_nested_list_home(fn->storage[op->a]) && native_nested_list_home(fn->storage[op->dst])) break;
            if (op->row_slice_plan && native_row_home(fn->storage[op->a]) && native_row_home(fn->storage[op->dst])) break;
            if (op->slice_plan && (compact_list_storage(&fn->storage[op->a]) ||
                fn->storage[op->a].fixed_array) && compact_list_storage(&fn->storage[op->dst])) break;
            if (text_range_home(fn->storage[op->dst]) && whole_storage(fn, op->a)) break;
            if (fn->storage[op->dst].borrowed_list && fn->storage[op->a].borrowed_list) break;
            if (!op->scratch || !fn->storage[op->dst].slice_home || !compact_list_storage(&fn->storage[op->a])) return false;
            break;
        case CLONE:
            if (fn->storage[op->dst].header_list_static && fn->storage[op->a].header_list_static &&
                !fn->storage[op->dst].header_list_alias) break;
            if (text_clone_shape(op) && native_text_transform(fn, op) &&
                fn->storage[op->dst].text_home == TEXT_HOME_OWNED && whole_storage(fn, op->a)) break;
            if (!compact_list_storage(&fn->storage[op->dst]) || !compact_list_storage(&fn->storage[op->a])) return false;
            break;
        case EXTEND:
            if (!packed_extension(op) || !compact_list_storage(&fn->storage[op->a]) ||
                !compact_list_storage(&fn->storage[op->dst])) return false;
            break;
        case REDUCE:
            if (!packed_reduction(op) || (!compact_list_storage(&fn->storage[op->a]) && !fn->storage[op->a].header_list_home && !fn->storage[op->a].fixed_array)) return false;
            break;
        case GET: case CHECK_INDEX: case PREFETCH: case ITER_BEGIN: case ITER_END: case ITER_LOAD: case ITER_NEXT:
            if (op->op == GET && native_nested_list_home(fn->storage[op->a]) &&
                (fn->storage[op->dst].borrowed_list || fn->storage[op->dst].unique_owner)) break;
            if (text_read_shape(op) && op->native && whole_storage(fn, op->a)) break;
            if ((!compact_list_storage(&fn->storage[op->a]) && !fn->storage[op->a].header_list_home && !fn->storage[op->a].fixed_array) || !op->native) return false;
            break;
        case TEXT_REPEAT:
            if (!native_repeat(fn, op) || fn->storage[op->dst].text_home != TEXT_HOME_OWNED ||
                !whole_storage(fn, op->a)) return false;
            break;
        case TRANSCODE:
            if (!native_text_transform(fn, op) || fn->storage[op->dst].text_home != TEXT_HOME_OWNED ||
                !whole_storage(fn, op->a)) return false;
            break;
        case TEXT_FORMAT:
            if (!native_format_words(op) || fn->storage[op->dst].text_home !=
                (op->imm >> 16 ? TEXT_HOME_STATIC : TEXT_HOME_OWNED)) return false;
            for (unsigned j = 0; j < (op->imm & TEXT_PARTS); ++j) {
                Type part=(unsigned char)op->text[j];
                Storage source=fn->storage[op->a+(int)j];
                if (byte_string(part) && !whole_storage(fn,op->a+(int)j)) return false;
                if (format_scalar_list(part) && !compact_list_storage(&source) && !source.fixed_array) return false;
            }
            break;
        case FORMAT:
            if (!typed_scalar_format(op) || fn->storage[op->dst].text_home != TEXT_HOME_OWNED) return false;
            break;
        case INPUT:
            if (!op->dst || fn->storage[op->dst].text_home != TEXT_HOME_OWNED) return false;
            break;
        case INPUT_INT:
            break;
        case UNIT_SCALE:
            if (!typed_unit_scale(op)) return false;
            break;
        case POWER_MOD: case CPU_HERE: case THREAD_AVAILABLE: case RANDOM_VALUE: case TIME_SLOT:
            break;
        case PARSE_INT:
            if (!whole_storage(fn, op->a) || (op->b && !whole_storage(fn, op->b))) return false;
            break;
        case TEXT_JOIN: {
            unsigned parts = whole_join_parts(fn, op);
            if (!parts || fn->storage[op->dst].text_home != TEXT_HOME_OWNED) return false;
            for (unsigned j = 0; j < parts; ++j)
                if (!whole_storage(fn, op->a + (int)j)) return false;
            break;
        }
        case CONCAT: case TEXT_EXTEND:
            if (fn->storage[op->dst].text_home != TEXT_HOME_OWNED ||
                !whole_storage(fn, op->a) || !whole_storage(fn, op->b)) return false;
            break;
        case PRINT:
            if (!typed_scalar_print(op) && !whole_storage(fn, op->a) && !compact_list_storage(&fn->storage[op->a]) &&
                !fn->storage[op->a].header_list_home && !fn->storage[op->a].fixed_array) return false;
            break;
        case LENGTH:
            if (!whole_storage(fn, op->a) && !compact_list_storage(&fn->storage[op->a]) && !fn->storage[op->a].header_list_home && !fn->storage[op->a].fixed_array) return false;
            break;
        case COPY:
            if ((fn->storage[op->dst].fixed_array || fn->storage[op->dst].borrowed_list) &&
                fn->storage[op->a].fixed_array) break;
            if (whole_storage(fn, op->a) && whole_storage(fn, op->dst)) break;
            if (fn->storage[op->a].header_list_home && fn->storage[op->dst].header_list_home) break;
            if (compact_list_storage(&fn->storage[op->a]) && compact_list_storage(&fn->storage[op->dst])) break;
            if (!op->native || vector_op(op)) return false;
            break;
        case COMPARE: case STRING_OP: case FIND: case COUNT: case SUBSTRING:
            if (op->op == STRING_OP && (op->imm & 255) == JOIN && fn->storage[op->a].header_list_home &&
                fn->storage[op->dst].text_home == TEXT_HOME_OWNED && whole_storage(fn, op->b)) break;
            if (native_replace(fn, op) && fn->storage[op->dst].text_home == TEXT_HOME_OWNED &&
                whole_storage(fn, op->a) && whole_storage(fn, op->b) && whole_storage(fn, op->c)) break;
            if (text_trim_shape(op) && text_range_home(fn->storage[op->dst]) && whole_storage(fn, op->a) &&
                (!op->b || whole_storage(fn, op->b))) break;
            if (native_validation(op) && whole_storage(fn, op->a) && whole_storage(fn, op->dst)) break;
            if (native_unary_text_shape(op) && native_text_transform(fn, op) &&
                fn->storage[op->dst].text_home == TEXT_HOME_OWNED && whole_storage(fn, op->a)) break;
            if (packed_comparison(op) && (compact_list_storage(&fn->storage[op->a]) || fn->storage[op->a].fixed_array) &&
                (compact_list_storage(&fn->storage[op->b]) || fn->storage[op->b].fixed_array)) break;
            if (packed_search_list(op) && (compact_list_storage(&fn->storage[packed_search_list(op)]) ||
                fn->storage[packed_search_list(op)].fixed_array)) break;
            if (text_predicate_shape(fn, op) && whole_storage(fn, op->a) && whole_storage(fn, op->b)) break;
            if (!op->native || vector_op(op)) return false;
            break;
        case CONSTANT: case MATH: case CONVERT: case IF_TRUE: case IF_FALSE:
            if (!op->native || vector_op(op)) return false;
            break;
        case IF_COMPARE:
            if (!op->native || tag_arm(op)) return false;
            break;
        case FINISH:
            if (op->a && fn->typed_text_result && whole_storage(fn, op->a)) break;
            if (op->a && fn->typed_list_result && fn->storage[op->a].list_home &&
                fn->storage[op->a].borrowed_list == fn->typed_list_borrowed_result) break;
            if (op->a && fn->typed_table_result && native_table_home(fn->storage[op->a]) && fn->storage[op->a].unique_owner) break;
            if (op->a && (!op->native || op->split_result || !scalar(instruction_type(op->imm)))) return false;
            break;
        default:
            return false;
        }
    }
    return true;
}

static bool word_packet_slot(Storage slot, size_t offset) {
    return !slot.reg && !slot.memory_operand && (slot.offset || slot.zero_offset) && slot.offset == offset;
}

bool whole_join_direct(Instance *i, Instruction *op) {
    unsigned count = whole_join_parts(i, op);
    if (!count) return false;
    Storage *first = i->storage + op->a;
    for (unsigned j = 0; j < count; ++j) {
        Storage slot = first[j];
        if (!slot.text_home || slot.text_home == TEXT_HOME_LITERAL || text_range_home(slot) ||
            !word_packet_slot(slot, first->offset + typed_argument_offset(j))) return false;
    }
    return true;
}

bool typed_argument_direct(Instance *i, Instruction *op) {
    if (!op->callee->typed_arguments || !op->a || op->callee->typed_table_arguments ||
        op->callee->typed_list_take_arguments) return false;
    Storage *first = i->storage + op->a;
    for (int j = 0; j < op->callee->arguments; ++j) {
        Storage slot = first[j];
        if (!word_packet_slot(slot, first->offset + typed_argument_packet_offset(typed_pair_arguments(op->callee), (size_t)j)) ||
            (typed_text_argument(op->callee, j) && (!slot.text_home || slot.text_home == TEXT_HOME_LITERAL ||
             (slot.text_home == TEXT_HOME_SPAN) != typed_text_span_argument(op->callee, j) ||
             slot.text_home == TEXT_HOME_SLICE)) ||
            (typed_list_argument(op->callee, j) && (!slot.list_home || !slot.borrowed_list || slot.slice_home ||
              borrowed_fixed_count(slot) != fixed_parameter_count(op->callee, j)))) return false;
    }
    return true;
}

static bool raw_task_range(const bool *raw, int slots, int first, int count) {
    if (first <= 0 || first >= slots) return false;
    for (int j = 0; j < count && j < slots - first; ++j)
        if (raw[first + j]) return true;
    return false;
}

static void select_raw_task_handles(Instance *fn, Range *ranges, Program *p) {
    if (!p->has_tasks) return;
    bool *raw = NULL;
    for (Instruction *op = fn->first; op; op = op->next) {
        bool spawn = op->op == TASK_SPAWN;
        bool await = op->op == TASK_AWAIT;
        if (!spawn && !await) continue;
        if (!raw) raw = allocate((size_t)fn->slots * sizeof(*raw));
        if (spawn) raw[op->dst] = true;
        if (await) raw[op->a] = true;
    }
    if (!raw) return;
    TextOrigin *aliases = allocate((size_t)fn->slots * sizeof(*aliases));
    for (int j = 0; j < fn->slots; ++j) aliases[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == COPY && op->a && op->dst && !op->b && !op->c && value_slots(op->imm) == 1)
            text_origin_link(aliases, op->a, op->dst);
    for (int j = 1; j < fn->slots; ++j) if (raw[j]) text_origin_mark(aliases, j);
    for (int j = 1; j < fn->slots; ++j) raw[j] = text_origin_marked(aliases, j);
    for (int j = 1; j < fn->slots; ++j) {
        if (!raw[j]) continue;
        Storage slot = fn->storage[j];
        if (j <= fn->arguments || ranges[j].group || ranges[j].compact_word ||
            slot.reg || slot.text_home || compact_list_storage(&slot) || slot.fixed_array || slot.memory_operand)
            fatal("native task handle has incompatible storage in %s (slot %d)", fn->function->name->text, j);
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == IF_TAG || op->op == IF_REASON) continue;
        bool spawn = op->op == TASK_SPAWN;
        bool await = op->op == TASK_AWAIT;
        bool copy = op->op == COPY && raw[op->a] && raw[op->dst] && value_slots(op->imm) == 1;
        bool drop = op->op == DROP && raw[op->dst];
        if ((spawn || copy || drop) && instruction_output_slots(op) == 1 &&
            (!spawn || !raw_task_range(raw, fn->slots, op->a, instruction_input_slots(op))) &&
            !op->b && !op->c) continue;
        if (await && instruction_input_slots(op) == 1 &&
            !raw_task_range(raw, fn->slots, op->dst, instruction_output_slots(op)) && !op->b && !op->c) continue;
        int other = op->op == DB_WRITE ? (int)op->imm :
                    op->op == VIEW ? 2 : op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        if (raw_task_range(raw, fn->slots, op->dst, instruction_output_slots(op)) ||
            raw_task_range(raw, fn->slots, op->a, instruction_input_slots(op)) ||
            raw_task_range(raw, fn->slots, op->b, other) ||
            raw_task_range(raw, fn->slots, op->c, third))
            fatal("native task handle has incompatible operation %u in %s", (unsigned)op->op, fn->function->name->text);
    }
    for (int j = 1; j < fn->slots; ++j) {
        if (!raw[j]) continue;
        ranges[j].pinned = ranges[j].compact_word = true;
        fn->storage[j].raw_handle = true;
    }
}

static int thread_handle_slot(Instruction *op) {
    if (op->op == THREAD_START) return op->dst;
    if (op->op == THREAD_JOIN || op->op == GROUP_ADD ||
        (op->op == ACQUIRE && op->resource->record->worker)) return op->a;
    return 0;
}

static bool native_thread_parameter(Instance *fn, int slot) {
    return fn->typed_arguments && slot > 0 && slot <= fn->arguments &&
           thread_word_type(packet_argument_type(fn, slot - 1));
}

static bool native_thread_return(Instance *fn) {
    return (fn->typed_plain_packet || fn->thread_borrow_relay) && thread_word_type(fn->result);
}

static bool native_thread_function(Instance *fn) {
    if (!fn->typed_arguments && !fn->typed_plain_packet) return false;
    if (native_thread_return(fn)) return true;
    for (int j = 1; j <= fn->arguments; ++j)
        if (native_thread_parameter(fn, j)) return true;
    return false;
}

static bool native_thread_call(Instruction *op) {
    return direct_argument_edge(op) && native_thread_function(op->callee);
}

static void block_thread_handles(TextOrigin *aliases, int slots, int first, int count, int allowed) {
    if (first <= 0 || first >= slots) return;
    for (int j = 0; j < count && j < slots - first; ++j)
        if (first + j != allowed) {
            TextOrigin *root = aliases + text_origin_root(aliases, first + j);
            if (root->whole) root->blocked = true;
        }
}

static void select_raw_thread_handles(Instance *fn, Range *ranges) {
    bool any = native_thread_function(fn);
    for (Instruction *op = fn->first; op && !any; op = op->next)
        any = thread_handle_slot(op) || native_thread_call(op);
    if (!any) return;
    TextOrigin *aliases = allocate((size_t)fn->slots * sizeof(*aliases));
    for (int j = 0; j < fn->slots; ++j) aliases[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == COPY && op->a && op->dst && !op->b && !op->c && value_slots(op->imm) == 1)
            text_origin_link(aliases, op->a, op->dst);
    for (int j = 1; j <= fn->arguments; ++j)
        if (native_thread_parameter(fn, j)) text_origin_mark(aliases, j);
    for (Instruction *op = fn->first; op; op = op->next) {
        int slot = thread_handle_slot(op);
        if (slot) text_origin_mark(aliases, slot);
        if (op->op == FINISH && op->a && native_thread_return(fn)) text_origin_mark(aliases, op->a);
        if (native_thread_call(op)) {
            if (op->dst && native_thread_return(op->callee)) text_origin_mark(aliases, op->dst);
            for (int j = 1; j <= op->callee->arguments; ++j)
                if (native_thread_parameter(op->callee, j)) text_origin_mark(aliases, op->a + j - 1);
        }
    }
    for (int j = 1; j < fn->slots; ++j) {
        TextOrigin *root = aliases + text_origin_root(aliases, j);
        if (!root->whole) continue;
        Storage slot = fn->storage[j];
        if ((j <= fn->arguments && !native_thread_parameter(fn, j)) || ranges[j].group || ranges[j].compact_word ||
            slot.reg || slot.text_home || compact_list_storage(&slot) || slot.fixed_array || slot.memory_operand)
            root->blocked = true;
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == IF_TAG || op->op == IF_REASON) continue;
        int output = 0, input = 0;
        int outputs = op->op == DROP ? value_slots(op->imm) : instruction_output_slots(op);
        if (outputs < 1) outputs = 1;
        if (op->op == THREAD_START || (op->op == DROP && outputs == 1)) output = op->dst;
        else input = thread_handle_slot(op);
        if (op->op == FINISH && native_thread_return(fn)) input = op->a;
        bool call = native_thread_call(op);
        if (call && native_thread_return(op->callee)) output = op->dst;
        if (op->op == COPY && op->a && op->dst && !op->b && !op->c && value_slots(op->imm) == 1) {
            output = op->dst;
            input = op->a;
        }
        int other = op->op == DB_WRITE ? (int)op->imm :
                    op->op == VIEW ? 2 : op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        block_thread_handles(aliases, fn->slots, op->dst, outputs, output);
        if (call) {
            for (int j = 1; j <= op->callee->arguments; ++j) {
                int slot = op->a + j - 1;
                block_thread_handles(aliases, fn->slots, slot, 1,
                                     native_thread_parameter(op->callee, j) ? slot : 0);
            }
        } else block_thread_handles(aliases, fn->slots, op->a, instruction_input_slots(op), input);
        block_thread_handles(aliases, fn->slots, op->b, other, 0);
        block_thread_handles(aliases, fn->slots, op->c, third, 0);
    }
    for (int j = 1; j < fn->slots; ++j) {
        if (!text_origin_whole(aliases, j)) continue;
        ranges[j].pinned = ranges[j].compact_word = true;
        fn->storage[j].raw_handle = true;
    }
}

static void outgoing_frames(Instance *fn) {
    if (!fn->call_stack_bytes) return;
    unsigned maximum = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        unsigned bytes = 0;
        unsigned parts = text_span_parts(fn, op);
        if (parts) bytes = (unsigned)typed_argument_bytes(2 * parts);
        else if (op->op == COV_SAMPLE) bytes = (unsigned)typed_argument_bytes(op->imm);
        else if (op->native_fixed_owner && array_mode(op->imm) == ARRAY_VALUES)
            bytes = (unsigned)typed_argument_bytes(op->imm >> 32);
        else if (native_format_words(op) && fn->storage[op->dst].text_home ==
                 (op->imm >> 16 ? TEXT_HOME_STATIC : TEXT_HOME_OWNED))
            bytes = (unsigned)typed_argument_bytes(native_format_words(op));
        else if (op->op == VIEW && op->row_slice_plan)
            bytes = op->row_slice_plan == SLICE_COPY && row_anchor_home(fn->storage[op->a]) ? 32 : 16;
        else if (op->op == VIEW && native_nested_list_home(fn->storage[op->dst])) bytes = 16;
        else if (nested_scalar_path(op) && op->op != EXTEND && native_nested_list_home(fn->storage[op->dst])) bytes = 32;
        else if (op->op == VIEW && (fn->storage[op->dst].borrowed_list || op->slice_plan == SLICE_COPY ||
                                      text_range_home(fn->storage[op->dst])) && !op->scratch) bytes = 16;
        else if (op->op == TEXT_JOIN && fn->storage[op->dst].text_home == TEXT_HOME_OWNED && !whole_join_direct(fn, op))
            bytes = whole_join_stack(fn, op);
        else if ((op->op == ROW_APPEND || op->op == ROW_INSERT || (op->op == ROW_SET && !op->native)) && unique_row_home(fn->storage[op->dst]))
            bytes = (unsigned)typed_argument_bytes((unsigned)row_slots(op, 1));
        else if ((op->op == ROW_REMOVE || (op->op == ROW_GET && !op->native)) && native_row_home(fn->storage[op->a]))
            bytes = (unsigned)typed_argument_bytes((unsigned)row_slots(op, 0)) +
                    (row_anchor_home(fn->storage[op->a]) ? 16 : 0);
        else if (op->op == PAR_FOR && op->callee->parallel_word_packet)
            bytes = (unsigned)typed_argument_bytes(parallel_packet_words(op) + parallel_output_words(op));
        else if (op->op == THREAD_START)
            bytes = (op->callee->thread_word_packet ? (unsigned)typed_argument_bytes(thread_packet_words(op->callee)) : 0) +
                    (op->b ? THREAD_OPTIONS_BYTES : 0) +
                    ((native_thread_owned_result(op->callee) || thread_native_diagnostics(op->callee)) ? THREAD_RESULT_ENTRY_BYTES : 0);
        else if (op->op == TASK_SPAWN && op->callee->task_word_packet)
            bytes = (unsigned)typed_argument_packet_bytes(0, (size_t)op->callee->arguments) +
                    ((op->callee->typed_text_unique_result || task_native_diagnostics(op->callee)) && sim_threads(fn) ? THREAD_RESULT_ENTRY_BYTES : 0);
        else if (op->dst && ((op->op == TASK_AWAIT && op->callee->task_word_packet && op->callee->results > 1) ||
                            (op->op == THREAD_JOIN && op->callee->thread_word_packet && !native_thread_owned_result(op->callee))))
            bytes = (unsigned)typed_argument_packet_bytes(0, worker_packet_results(op->callee));
        else if (op->op == INVOKE && op->callee->compact_call) bytes = scalar_call_stack(op->callee);
        else if (op->op == INVOKE && op->tail == TAIL_CALL && fn->typed_plain_packet) bytes = 0;
        else if (op->op == INVOKE && op->callee->typed_arguments && !typed_argument_direct(fn, op))
            bytes = (unsigned)typed_argument_packet_bytes(typed_pair_arguments(op->callee), (size_t)op->callee->arguments);
        if (word_result_call(op)) bytes += (unsigned)typed_argument_packet_bytes(op->callee->typed_product_lists, (unsigned)op->callee->results);
        if (maximum < bytes) maximum = bytes;
    }
    fn->call_stack_bytes = maximum;
}

static bool packet_word(Instance *fn, Range *ranges, Instruction *op, int index) {
    int j = op->a + index;
    Storage slot = fn->storage[j];
    Range *r = ranges + j;
    if (r->packet_home || r->group || r->compact_word || slot.reg || slot.memory_operand || slot.vector ||
        typed_table_argument(op->callee, index)) return false;
    if (typed_list_argument(op->callee, index)) return slot.list_home && slot.borrowed_list && !slot.slice_home &&
        borrowed_fixed_count(slot) == fixed_parameter_count(op->callee, index);
    if (typed_text_span_argument(op->callee, index)) return slot.text_home == TEXT_HOME_SPAN;
    if (r->pinned || compact_list_storage(&slot)) return false;
    if (typed_text_argument(op->callee, index)) return !typed_text_take_argument(op->callee,index) && slot.text_home == TEXT_HOME_STATIC;
    return r->scalar && !slot.text_home;
}

static void place_argument_packets(Instance *fn, Range *ranges) {
    if (!fn->call_stack_bytes) return;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op != INVOKE || !op->callee->typed_arguments || op->a <= fn->arguments || op->a >= fn->slots) continue;
        int count = op->callee->arguments;
        if (count < 2 || count > fn->slots - op->a) continue;
        int j = 0;
        while (j < count && packet_word(fn, ranges, op, j)) ++j;
        if (j != count) continue;
        for (j = 0; j < count; ++j) {
            ranges[op->a + j].packet_home = true;
            ranges[op->a + j].available = 0;
        }
        ranges[op->a].available = count;
    }
}

static bool view_list_type(Type type) {
    return (type & LIST) && string(element(type));
}

static bool view_list_producer(Instance *fn, Instruction *op) {
    if (op->op != STRING_OP || op->dst <= fn->arguments || direct(op) || path_indices(op)) return false;
    unsigned method = op->imm & 255;
    return method == SPLIT || method == LINES;
}

static bool view_list_copy(Instance *fn, Instruction *op) {
    return op->op == COPY && !direct(op) && view_list_type(instruction_type(op->imm)) &&
           value_slots(op->imm) == 1 && op->a > fn->arguments && op->dst > fn->arguments &&
           !op->b && !op->c && !op->target && !op->reasons;
}

static bool view_list_homes(Instance *fn, Range *ranges, Storage *layout) {
    bool producers = false;
    for (Instruction *op = fn->first; op; op = op->next)
        if (view_list_producer(fn, op) || piece_result_call(op)) producers = true;
    if (!producers || fn->pointers || fn->resources) return false;
    TextOrigin local_groups[32], *groups = local_groups;
    size_t size = (size_t)fn->slots * sizeof(*groups);
    if (fn->slots > 32) groups = allocate(size);
    else memset(groups, 0, size);
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if (view_list_copy(fn, op)) text_origin_link(groups, op->dst, op->a);
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == DROP || op->op >= KEEP_ALIVE || op->op == IF_TAG || op->op == IF_REASON) continue;
        if (view_list_copy(fn, op)) {
            groups[op->dst].defined = true;
            continue;
        }
        if (piece_result_call(op)) {
            if (op->dst <= fn->arguments || op->dst >= fn->slots) return false;
            groups[op->dst].defined = groups[op->dst].whole = true;
            fixed_block_range(groups, fn->slots, op->a, instruction_input_slots(op));
            continue;
        }
        if (view_list_producer(fn, op)) {
            groups[op->dst].defined = groups[op->dst].whole = true;
            fixed_block_range(groups, fn->slots, op->a, 1);
            fixed_block_range(groups, fn->slots, op->b, 1);
            fixed_block_range(groups, fn->slots, op->c, 1);
            continue;
        }
        bool length = op->op == LENGTH && direct(op);
        bool check = op->op == CHECK_INDEX && direct(op);
        bool get = op->op == GET && !direct(op) && view_list_type(instruction_type(op->imm));
        bool join = op->op == STRING_OP && (op->imm & 255) == JOIN && !direct(op);
        bool result = fn->typed_piece_result && op->op == FINISH && op->a && instruction_input_slots(op) == 1;
        bool read = (length || check || get || join || result) && !path_indices(op) && !op->c;
        int second = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                     op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        fixed_block_range(groups, fn->slots, op->dst, instruction_output_slots(op));
        if (!read) fixed_block_range(groups, fn->slots, op->a, instruction_input_slots(op));
        fixed_block_range(groups, fn->slots, op->b, second);
        fixed_block_range(groups, fn->slots, op->c, third);
    }
    for (int j = 1; j < fn->slots; ++j)
        if (j <= fn->arguments || ranges[j].group || ranges[j].scalar || ranges[j].compact_word ||
            layout[j].text_home || compact_list_storage(&layout[j]) || layout[j].fixed_array)
            groups[j].blocked = true;
    text_origin_finish(groups, fn->slots);
    bool selected = false;
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        if (!text_origin_whole(groups, j)) continue;
        layout[j].view_list_home = true;
        ranges[j].pinned = selected = true;
    }
    return selected;
}

static bool view_span_get(Instance *fn, Instruction *op) {
    return op->op == GET && !op->native && !path_indices(op) && !op->c &&
           fn->storage[op->a].view_list_home && op->dst > fn->arguments &&
           view_list_type(instruction_type(op->imm));
}

static bool view_span_copy(Instance *fn, Instruction *op) {
    return op->op == COPY && !op->native && text_alias_shape(op) &&
           op->a > fn->arguments && op->dst > fn->arguments;
}

static void view_span_use(TextOrigin *groups, LocalTextLoan *loans, int slot, int pc) {
    if (!slot) return;
    LocalTextLoan *loan = &loans[text_origin_root(groups, slot)];
    if (!loan->first) loan->first = pc;
    loan->last = pc;
}

enum { VIEW_LIST_STATIC_SOURCE = 1, VIEW_LIST_OWNED_SOURCE = 2, VIEW_LIST_OTHER_SOURCE = 4, VIEW_LIST_BORROWED_SPAN_SOURCE = 8 };

static void view_list_source_kinds(Instance *fn, const Range *ranges, unsigned char *kinds, int *roots, int *anchors) {
    TextOrigin local_groups[32], *groups = local_groups;
    size_t slots = (size_t)fn->slots;
    if (slots > 32) groups = allocate(slots * sizeof(*groups));
    else memset(groups, 0, slots * sizeof(*groups));
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if (view_list_copy(fn, op) && fn->storage[op->dst].view_list_home)
            text_origin_link(groups, op->a, op->dst);
    for (Instruction *op = fn->first; op; op = op->next) {
        if (piece_result_call(op) && fn->storage[op->dst].view_list_home) {
            uint64_t bits = piece_result_sources(op);
            unsigned char kind = bits ? 0 : VIEW_LIST_STATIC_SOURCE;
            for (; bits; bits &= bits - 1) {
                int source = op->a + (int)__builtin_ctzll(bits);
                kind |= ranges[source].literal_span ? VIEW_LIST_STATIC_SOURCE :
                        ranges[source].piece_span ? VIEW_LIST_BORROWED_SPAN_SOURCE :
                        VIEW_LIST_OTHER_SOURCE;
            }
            kinds[text_origin_root(groups, op->dst)] |= kind;
            continue;
        }
        if (!view_list_producer(fn, op) || !fn->storage[op->dst].view_list_home) continue;
        unsigned home = fn->storage[op->a].text_home;
        unsigned char kind = home == TEXT_HOME_OWNED ? VIEW_LIST_OWNED_SOURCE :
                             home == TEXT_HOME_STATIC || home == TEXT_HOME_LITERAL ||
                             (home == TEXT_HOME_SPAN && ranges[op->a].literal_span) ? VIEW_LIST_STATIC_SOURCE :
                             home == TEXT_HOME_SPAN && ranges[op->a].piece_span ? VIEW_LIST_BORROWED_SPAN_SOURCE :
                             VIEW_LIST_OTHER_SOURCE;
        int root = text_origin_root(groups, op->dst);
        kinds[root] |= kind;
        if (!anchors[root]) anchors[root] = op->a;
        else if (anchors[root] != op->a) anchors[root] = -1;
    }
    for (int j = 1; j < fn->slots; ++j) {
        if (!fn->storage[j].view_list_home) continue;
        roots[j] = text_origin_root(groups, j);
        kinds[j] = kinds[roots[j]];
    }
}

static bool unique_list_result_edge(Instruction *op) {
    return (direct_argument_edge(op) || (op->op == THREAD_JOIN && native_thread_list_result(op->callee))) &&
           op->callee->typed_list_unique_result && !op->pins && !op->resource && !inline_call(op);
}

static bool local_packed_owner(Storage slot) {
    return slot.list_home && !slot.borrowed_list && !slot.slice_home && slot.packed && !native_table_home(slot) && !native_nested_list_home(slot);
}

static bool packed_owner_transfer(Instruction *op) {
    Instruction *drop = op->next;
    return op->a == op->dst || (!op->native && drop && drop->op == DROP && drop->dst == op->a &&
           op->profile == drop->profile && !op->target && !drop->target && !op->reasons && !drop->reasons &&
           !op->inactive && !drop->inactive && owned_type(op->imm) &&
           ((!op->pins && !drop->pins) || (scalar_list_type((Type)op->imm) && op->pins==drop->pins)));
}

/* Native element addresses are a closed representation choice. At this
 * stage every projected origin must be a scalar cell of local storage,
 * and the borrow checker has already proved no structural invalidation.
 * Prove that no shared snapshot/escaping alias can cause an implicit
 * allocation move while a raw address is live. */
static bool scalar_snapshot_platform(Program *p) {
    // Local scalar owners do not acquire a different representation merely
    // because another function uses a thread or a task. The instance and
    // operand proof below still rejects any escape into a worker packet.
    return p->arch==ARCH_AMD64 && !p->coverage && !p->testing && !p->library &&
           !p->cpu_regions;
}

static bool snapshot_platform(Program *p) {
    return scalar_snapshot_platform(p) && !p->has_tasks && !p->threaded && !p->contexts;
}

bool native_scalar_slice_result_candidates(Program *p) {
    if (!scalar_snapshot_platform(p)) return false;
    for (Instance *i=p->instances;i;i=i->next) {
        if (!i->has_scalar_slices || i->external_imports || i->external_variant ||
            i->exported || i->function->inlining==INLINE_CALL) continue;
        if (list_result_signature(i) || (snapshot_platform(p) && product_list_mask(i))) return true;
        for (int j=0;j<i->arguments;++j)
            if (scalar_list_type(packet_argument_type(i,j))) return true;
        for (Instruction *op=i->first;op;op=op->next)
            if (direct_argument_edge(op) && op->dst && list_result_signature(op->callee)) return true;
    }
    return false;
}

void prepare_native_scalar_slice_results(Program *p) {
    if (!native_scalar_slice_result_candidates(p)) return;
    for (Instance *i=p->instances;i;i=i->next) {
        if (!i->has_scalar_slices || i->external_imports ||
            i->external_variant || i->exported || i->function->inlining==INLINE_CALL ||
            i->directives || i->pin_slots) continue;
        TextOrigin *groups=allocate((size_t)i->slots*sizeof(*groups));
        for (int j=0;j<i->slots;++j) groups[j].parent=j;
        for (Instruction *op=i->first;op;op=op->next)
            if (op->op==COPY && scalar_list_type((Type)op->imm) && op->a && op->dst && !op->b && !op->c &&
                !op->reasons && !op->target) text_origin_link(groups,op->a,op->dst);
        bool *arguments=allocate((size_t)i->slots),*writes=allocate((size_t)i->slots);
        for (int j=1;j<=i->arguments;++j)
            if (scalar_list_type(packet_argument_type(i,j-1))) arguments[text_origin_root(groups,j)]=true;
        for (Instruction *op=i->first;op;op=op->next) {
            int mutated=packed_mutation_list(op);
            if (list_preserving_mutation(op)) mutated=op->dst;
            if (mutated) writes[text_origin_root(groups,mutated)]=true;
            if (list_result_signature(i) && op->op==FINISH && op->a>i->arguments && scalar_list_type((Type)op->imm))
                text_origin_mark(groups,op->a);
            if (i->typed_product_lists && op->op==FINISH && op->a>i->arguments &&
                instruction_input_slots(op)==i->results && i->results<=i->slots-op->a)
                for (uint64_t bits=i->typed_product_lists;bits;bits&=bits-1)
                    text_origin_mark(groups,op->a+(int)__builtin_ctzll(bits));
            if (direct_argument_edge(op) && op->dst && list_result_signature(op->callee))
                groups[text_origin_root(groups,op->dst)].result=true;
        }
        // A read-only intermediate subview can carry the caller's span
        // to a later independently mutated range. Do not propagate the
        // borrowed origin through any destination already needing its own
        // value, including a returned or a written slice.
        int *parents=NULL;
        for (Instruction *op=i->first;op;op=op->next) {
            if (op->op!=VIEW || !op->a || !op->dst || op->contract ||
                !scalar_list_type(instruction_type(op->imm))) continue;
            int source=text_origin_root(groups,op->a),destination=text_origin_root(groups,op->dst);
            if (source==destination || writes[destination] || text_origin_marked(groups,op->dst)) continue;
            if (!parents) parents=allocate((size_t)i->slots*sizeof(*parents));
            link_dependency(parents,source,destination);
        }
        if (parents) {
            bool *anchored=allocate((size_t)i->slots);
            for (int j=1;j<i->slots;++j)
                if (arguments[j]) anchored[dependency_root(parents,j)]=true;
            for (int j=1;j<i->slots;++j)
                if (text_origin_root(groups,j)==j && anchored[dependency_root(parents,j)]) arguments[j]=true;
        }
        for (Instruction *op=i->first;op;op=op->next) {
            if (op->op!=VIEW || !op->a || !scalar_list_type(instruction_type(op->imm)) || op->contract) continue;
            if (groups[text_origin_root(groups,op->a)].result) op->native_slice_call_source=true;
            int source=text_origin_root(groups,op->a),destination=text_origin_root(groups,op->dst);
            // Writes to a logical slice of a caller's read-only span need
            // independent storage at formation, not mutation of that span
            // or a generic retained view. The finalized packet and owner
            // proofs below must both admit this provisional candidate.
            if (!i->has_handlers && source!=destination && arguments[source] && writes[destination]) {
                op->native_slice_argument_copy=true;
                op->slice_plan=SLICE_COPY;
            }
            if (!text_origin_marked(groups,op->dst)) continue;
            // A product may carry independent snapshots of a dying local
            // owner. For caller-origin fields, do not force a copy merely
            // to match this owning packet: a read-only caller may keep
            // the original source alive without allocating. That needs
            // a distinct closed borrowed-product proof.
            if (i->typed_product_lists && arguments[source]) continue;
            // A returned range is independent of either a local source
            // or a caller's read-only argument. The closed typed argument
            // and result proofs must both accept the resulting packet.
            op->native_slice_result=true;
            op->slice_plan=SLICE_COPY;
        }
    }
}

bool projected_cell_candidates(Program *p) {
    bool native = snapshot_platform(p), scalar_native=scalar_snapshot_platform(p);
    for (Instance *i = p->instances; i; i = i->next) {
        // A restored IR may contain a native local snapshot decision.
        // Re-prove or clear it for the current build configuration.
        if (i->has_scalar_slices && (scalar_native || i->restored)) return true;
        if (native && i->has_row_slices) return true;
        if (native && i->pointers)
            for (Instruction *op = i->first; op; op = op->next)
                if (op->op == POINTER_VIEW) return true;
    }
    return false;
}

static bool cell_group_range(TextOrigin *groups, int slots, int start, int count) {
    if (!start || count <= 0) return false;
    if (start < 0 || start >= slots || count > slots - start) return true;
    for (int j = start; j < start + count; ++j)
        if (text_origin_marked(groups, j)) return true;
    return false;
}

static bool cell_source_copy(Instruction *op) {
    return op->op == COPY && (scalar_list_type((Type)op->imm) || row_record((Type)op->imm)) &&
           op->dst && op->a && !op->b && !op->c;
}

/* A non-owning print temporary reads a scalar list and is dropped
 * without escaping. The owner must not be changed, moved or destroyed
 * between formation and the final read. Track the exact source group,
 * not merely the temporary binding's last source-level reference. */
static bool cell_print_alias(Instance *fn, TextOrigin *groups, Instruction *copy) {
    bool scalar_pins=fn->pin_slots && scalar_list_type((Type)copy->imm);
    if (copy->dst <= fn->arguments || fn->has_handlers || fn->tail_loop || fn->tail_slots ||
        fn->directives || copy->target || copy->reasons || (!scalar_pins && copy->pins)) return false;
    int source = text_origin_root(groups, copy->a), alias = copy->dst;
    bool formed = false, read = false, ended = false;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op == copy) { formed = true; continue; }
        int input = instruction_input_slots(op), output = instruction_output_slots(op);
        bool uses = (op->a > 0 && op->a <= alias && alias - op->a < input) ||
            (op->dst > 0 && op->dst <= alias && alias - op->dst < output) ||
            (op->b > 0 && op->b <= alias && alias - op->b < (op->op == VIEW ? 2 : 1)) ||
            op->c == alias;
        if (uses) {
            if (!formed || ended) return false;
            if (op->op == PRINT && op->a == alias) read = true;
            else if (op->op == DROP && op->dst == alias && read) ended = true;
            else return false;
        }
        if (!formed || ended) continue;
        if (op->target || op->op == LABEL || op->op == JUMP || op->op == IF_TAG || op->op == IF_REASON ||
            (!scalar_pins && op->pins) || (scalar_pins && op->pins!=copy->pins) ||
            op->resource || op->tail || op->op == PIN || op->op == UNPIN || inline_call(op)) return false;
        int changed = packed_mutation_list(op);
        if (row_mutation(op->op)) changed = op->dst;
        if (op->op == ROW_REMOVE) changed = op->a;
        if (op->op == APPEND || op->op == SET || op->op == EXTEND || op->op == NEW_LIST ||
            op->op == ARRAY_STORAGE || op->op == COPY || op->op == DROP) changed = op->dst;
        if ((changed && text_origin_root(groups, changed) == source && changed != alias) ||
            op->op == POINTER_SET || (op->op == INVOKE && op->callee->pointers && op->callee->pointers->writes))
            return false;
    }
    return formed && read && ended;
}

static bool scalar_alias_read(Instruction *op, int slot) {
    if (op->op == COPY && op->a == slot && scalar_list_type((Type)op->imm)) return true;
    if (op->op == CLONE && op->a == slot && scalar_list_type((Type)op->imm)) return true;
    if (op->op == VIEW && op->a == slot && scalar_list_type(instruction_type(op->imm))) return true;
    if (op->op == INVOKE && op->callee && !op->dispatch && op->a && op->a <= slot &&
        slot-op->a < call_inputs(op)) return typed_list_argument(op->callee,slot-op->a) &&
                                                  !typed_list_take_argument(op->callee,slot-op->a);
    if (native_format_words(op) && op->a>0 && slot>=op->a &&
        slot-op->a<instruction_input_slots(op))
        return format_scalar_list((unsigned char)op->text[slot-op->a]);
    if (packed_search_list(op) == slot || (packed_reduction(op) && op->a == slot)) return true;
    if (packed_comparison(op) && scalar_list_type(instruction_type(op->imm)) &&
        (op->a == slot || op->b == slot)) return true;
    if (op->a != slot) return false;
    switch (op->op) {
    case LENGTH: case GET: case CHECK_INDEX: case PREFETCH:
    case ITER_BEGIN: case ITER_END: case ITER_LOAD: case ITER_NEXT: case PRINT:
        return true;
    default: return false;
    }
}

/* Read-only argument and print packets can cross failure diamonds. Prove
 * their actual reachable uses rather than rejecting an unrelated cleanup
 * on the linear instruction list. Unlike a slice, an alias never needs
 * independent bytes, so an inconclusive graph falls back to the explicit
 * owner-drop scheduling proof below. */
static bool scalar_alias_cfg_unchanged(Instance *fn,TextOrigin *groups,Instruction *copy,
                                       const bool *aliases,size_t n,size_t *budget) {
    int *binding=allocate((size_t)fn->slots*sizeof(*binding));
    size_t m=0;
    for (int j=0;j<fn->slots;++j) binding[j]=aliases[j]?(int)m++:-1;
    if (!m || n>MAX_TOKENS || n>*budget/m/2) return false;
    size_t states=2*n*m;
    *budget-=states;
    SnapshotNode *graph=allocate(n*sizeof(*graph));
    Instruction **ops=allocate(n*sizeof(*ops));
    unsigned char *seen=allocate(states);
    size_t *queue=allocate(states*sizeof(*queue));
    size_t pc=0,formation=n;
    int root=text_origin_root(groups,copy->a);
    for (Instruction *op=fn->first;op;op=op->next,++pc) {
        if (pc>=n) return false;
        ops[pc]=op;
        if (op==copy) formation=pc;
        if (op->op==LABEL) op->target->position=pc+1;
    }
    if (pc!=n || formation==n) return false;
    for (pc=0;pc<n;++pc) {
        Instruction *op=ops[pc];
        SnapshotNode *node=&graph[pc];
        *node=(SnapshotNode){.next=pc+1<n?(int)(pc+1):-1,.branch=-1,
                             .move_from=-1,.move_to=-1,.destroy=-1};
        if (op->op==FINISH || op->op==JUMP || op->op==FAIL || op->op==PROPAGATE) node->next=-1;
        if (op->target && op->op!=LABEL) {
            if (!op->target->position || op->target->position>n) return false;
            node->branch=(int)op->target->position-1;
        }
        if (op->op==IF_TAG || op->op==IF_REASON || op->op>=KEEP_ALIVE) continue;
        int changed=packed_mutation_list(op);
        if (op->op==APPEND || op->op==SET || op->op==EXTEND || op->op==NEW_LIST ||
            op->op==ARRAY_STORAGE || op->op==CLONE) changed=op->dst;
        if (cell_source_copy(op) && !aliases[op->dst]) changed=op->dst;
        node->invalidates=(changed>0 && changed<fn->slots && text_origin_root(groups,changed)==root) ||
            op->op==POINTER_SET || (op->op==INVOKE && op->callee && op->callee->pointers && op->callee->pointers->writes);
        if (op->op==DROP && op->dst>0 && op->dst<fn->slots) {
            if (binding[op->dst]>=0) node->destroy=binding[op->dst];
            else if (text_origin_root(groups,op->dst)==root) node->invalidates=true;
            continue;
        }
        int starts[]={op->a,op->b,op->c};
        int counts[]={instruction_input_slots(op),op->op==DB_WRITE?(int)op->imm:
            op->op==VIEW?2:op->b && vector_op(op)?vector_slots(op,2):1,
            path_indices(op)?(int)path_indices(op):op->c && vector_op(op)?vector_slots(op,3):1};
        for (unsigned k=0;k<3;++k)
            for (int j=starts[k];j>0 && j<fn->slots && j-starts[k]<counts[k];++j)
                if (aliases[j]) node->read=true;
        if (cell_source_copy(op) && binding[op->dst]>=0) {
            if (binding[op->a]>=0) {
                node->move_from=binding[op->a];
                node->move_to=binding[op->dst];
                node->shares=!packed_owner_transfer(op);
            } else node->destroy=binding[op->dst];
        }
    }
    // Check that the source slot has a current initialized generation at
    // every reachable formation, including branches that clean up and
    // propagate without reaching the copy. Failure edges do not publish a
    // new output into the slot.
    unsigned char *events=allocate(n);
    for(pc=0;pc<n;++pc) {
        Instruction *op=ops[pc];
        if (op->op!=IF_TAG && op->op!=IF_REASON && op->op<KEEP_ALIVE &&
            op->dst>0 && op->dst<=copy->a && copy->a-op->dst<instruction_output_slots(op))
            events[pc]=op->op==DROP?SNAPSHOT_DESTROY:SNAPSHOT_DEFINE;
        if (op->target && (op->reasons || op->op==INVOKE || op->callee)) events[pc]|=SNAPSHOT_FAILURE_EDGE;
    }
    bool reached=snapshot_source_live_at(graph,events,n,formation,false,seen,queue);
    return reached && !snapshot_graph_requires_copy(graph,n,m,
        formation+1<n?(int)(formation+1):-1,binding[copy->dst],seen,queue);
}

static bool scalar_list_read_alias(Instance *fn, TextOrigin *groups, Instruction *copy,
                                  int operations, TextDropPlan *drops, const int *rewind, size_t *budget) {
    if (!scalar_list_type((Type)copy->imm) || copy->dst <= fn->arguments ||
        copy->target || copy->reasons || (copy->pins && !fn->pin_slots) || copy->inactive ||
        (size_t)operations > *budget) return false;
    *budget -= (size_t)operations;
    bool *aliases = allocate((size_t)fn->slots);
    aliases[copy->dst] = true;
    int root = text_origin_root(groups,copy->a), owner = copy->a;
    int pc = 0, formation = 0, last = 0, write = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op == copy) { formation = pc; continue; }
        if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        int outputs=instruction_output_slots(op);
        if (!formation && op->dst && op->dst <= owner && owner-op->dst < outputs)
            write = op->op == DROP ? 0 : pc;
        if (formation && cell_source_copy(op) && op->a && aliases[op->a]) {
            if (op->dst <= fn->arguments || op->dst == owner || op->pins!=copy->pins || op->resource ||
                op->target || op->reasons || !scalar_list_type((Type)op->imm)) return false;
            aliases[op->dst] = true;
        }
    }
    pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op == copy || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        int output=instruction_output_slots(op);
        for (int j=op->dst; j && j<fn->slots && j-op->dst<output; ++j)
            if (aliases[j] && op->op != DROP && !(cell_source_copy(op) && aliases[op->a])) return false;
        int starts[] = {op->a,op->b,op->c};
        int counts[] = {instruction_input_slots(op), op->op == DB_WRITE ? (int)op->imm :
            op->op == VIEW ? 2 : op->b && vector_op(op) ? vector_slots(op,2) : 1,
            path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op,3) : 1};
        for (unsigned k=0;k<3;++k)
            for (int j=starts[k]; j>0 && j<fn->slots && j-starts[k]<counts[k]; ++j) {
                if (!aliases[j]) continue;
                if (pc < formation || !scalar_alias_read(op,j)) return false;
                last=pc;
            }
    }
    if (!formation || !last) return false;
    if (!write) goto cfg;
    int endpoint=text_loan_closing_position(last,rewind[last]);
    if (rewind[formation]>=formation && rewind[formation]!=rewind[last]) goto cfg;
    pc=0;
    Instruction *previous=NULL, *destruction=NULL;
    int drop_pc=0, owner_write=write;
    for (Instruction *op=fn->first; op; previous=op,op=op->next) {
        ++pc;
        if (pc<=formation || pc>endpoint || op->op==IF_TAG || op->op==IF_REASON || op->op>=KEEP_ALIVE) continue;
        if (op->pins!=copy->pins || op->resource || op->tail || op->op==PIN ||
            op->op==UNPIN || inline_call(op)) goto cfg;
        if (cell_source_copy(op) && op->a==owner && packed_owner_transfer(op)) {
            if (destruction || aliases[op->dst] || rewind[pc]>=pc) goto cfg;
            int edge=0;
            for (Instruction *q=fn->first;q;q=q->next) {
                ++edge;
                if (q->target && q->op!=LABEL && edge<pc && q->target->position>(size_t)pc &&
                    q->target->position<=(size_t)endpoint) goto cfg;
            }
            owner=op->dst;
            owner_write=pc;
            continue;
        }
        if (op->op==DROP && op->dst==owner) {
            if (destruction || op->target || op->reasons || op->inactive) goto cfg;
            destruction=op;
            drop_pc=pc;
            continue;
        }
        int changed=packed_mutation_list(op);
        if (op->op==APPEND || op->op==SET || op->op==EXTEND || op->op==NEW_LIST || op->op==ARRAY_STORAGE || op->op==CLONE)
            changed=op->dst;
        if (changed && text_origin_root(groups,changed)==root) goto cfg;
        if (op->op==DROP && !aliases[op->dst] && text_origin_root(groups,op->dst)==root &&
            !(previous && cell_source_copy(previous) && previous->a==op->dst && packed_owner_transfer(previous))) goto cfg;
        if (op->op==POINTER_SET || (op->op==INVOKE && op->callee && op->callee->pointers && op->callee->pointers->writes))
            goto cfg;
    }
    if (destruction) {
        MultiTextLoan loan={.owner=owner,.owners=1,.first=owner_write>=formation?owner_write+1:formation,
                            .last=last,.pieces=endpoint>last};
        MultiTextLoan generation={.write=owner_write,.drop=drop_pc,.interference=true};
        if (loan.pieces || !plan_text_owner_drop(fn,owner,&loan,generation,rewind,NULL,copy->dst,drops,fn->pin_slots!=NULL)) goto cfg;
    }
    return true;
cfg:
    return scalar_alias_cfg_unchanged(fn,groups,copy,aliases,(size_t)operations,budget);
}

typedef struct {
    Instruction *view;
    int source, position, last;
    bool copy, required_copy;
} CellSlice;

static int snapshot_operand_root(TextOrigin *groups, int slots, int slot) {
    return slot > 0 && slot < slots ? text_origin_root(groups, slot) : -1;
}

static bool snapshot_group_access(TextOrigin *groups, int slots, int first, int count, int root) {
    if (first <= 0 || first >= slots || count <= 0 || count > slots - first) return false;
    for (int j = first; j < first + count; ++j)
        if (text_origin_root(groups, j) == root) return true;
    return false;
}

static bool snapshot_owner_copy(Instruction *op) {
    return cell_source_copy(op) || (op->op == COPY && nested_scalar_list_type((Type)op->imm) &&
                                   op->dst && op->a && !op->b && !op->c);
}

static bool snapshot_cfg_copy(Instance *fn, TextOrigin *groups, int destination, int source,
                              Instruction *formation, Instruction *deferred_drop, size_t *remaining) {
    size_t n = 0, m = 0;
    for (Instruction *op = fn->first; op; op = op->next) ++n;
    int *binding = allocate((size_t)fn->slots * sizeof(*binding));
    for (int j = 0; j < fn->slots; ++j) {
        binding[j] = -1;
        if (j && text_origin_root(groups, j) == destination) binding[j] = (int)m++;
    }
    // Bound compiler workspace without shifting a lifetime decision to the
    // runtime. A large/uncertain graph conservatively selects a unique copy.
    if (!n || !m || n > MAX_TOKENS || m > MAX_SLOTS || n > *remaining / m / 2) return true;
    size_t states = 2 * n * m;
    SnapshotNode *graph = allocate(n * sizeof(*graph));
    unsigned char *seen = allocate(states);
    size_t *queue = allocate(states * sizeof(*queue));
    size_t pc = 0;
    uint8_t *definitions=allocate((size_t)fn->slots);
    for (Instruction *op = fn->first; op; op = op->next, ++pc) {
        if (op->op == LABEL) op->target->position = pc + 1;
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        int outputs=instruction_output_slots(op);
        for (int j=op->dst; j && j<fn->slots && j-op->dst<outputs; ++j)
            if (definitions[j]<2) ++definitions[j];
    }
    bool *read_alias = allocate((size_t)fn->slots);
    for (Instruction *op=fn->first; op; op=op->next)
        if (snapshot_owner_copy(op) && definitions[op->dst]==1 &&
            (op->cell_read_alias || read_alias[op->a]))
            read_alias[op->dst]=true;
    pc = 0;
    Instruction *previous = NULL;
    for (Instruction *op = fn->first; op; previous = op, op = op->next, ++pc) {
        SnapshotNode *node = &graph[pc];
        *node = (SnapshotNode){.next = pc + 1 < n ? (int)(pc + 1) : -1, .branch = -1,
                              .move_from = -1, .move_to = -1, .destroy = -1};
        if (op->op == FINISH || op->op == JUMP || op->op == FAIL || op->op == PROPAGATE) node->next = -1;
        if (op->target && op->op != LABEL) {
            if (!op->target->position || op->target->position > n) return true;
            node->branch = (int)op->target->position - 1;
        }
        if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        int changed = packed_mutation_list(op);
        if (op->op == APPEND || op->op == SET || op->op == EXTEND || row_mutation(op->op) || (op->op == PAR_FOR && (op->imm & LIST)) || op->op == PAR_UNIQUE) changed = op->dst;
        if (nested_scalar_list_type(instruction_type(op->imm))) {
            if (op->op == INSERT || op->op == REVERSE || op->op == SORT) changed = op->dst;
            if (op->op == POP || op->op == REMOVE) changed = op->a;
        }
        if (parallel_output_owner(op)) changed = parallel_output_owner(op);
        if (op->op == ROW_REMOVE) changed = op->a;
        bool slice_write = changed && snapshot_operand_root(groups, fn->slots, changed) == destination;
        bool source_write = changed && snapshot_operand_root(groups, fn->slots, changed) == source;
        bool transfer = snapshot_owner_copy(op) && packed_owner_transfer(op);
        if ((op->op == NEW_LIST || op->op == ARRAY_STORAGE || op->op == ROW_NEW || op->op == ROW_CLONE || snapshot_owner_copy(op)) &&
            snapshot_operand_root(groups, fn->slots, op->dst) == source) {
            bool fresh_alias = snapshot_owner_copy(op) && op->dst > fn->arguments && definitions[op->dst] == 1;
            if (!fresh_alias && (!snapshot_owner_copy(op) || transfer || !cell_print_alias(fn, groups, op)))
                source_write = true;
        }
        bool dropped = op->op == DROP && !(previous && snapshot_owner_copy(previous) &&
            previous->a == op->dst && packed_owner_transfer(previous));
        if (dropped && op != deferred_drop && !read_alias[op->dst] &&
            snapshot_operand_root(groups, fn->slots, op->dst) == source) source_write = true;
        bool indirect = op->op == POINTER_SET ||
                        (op->op == INVOKE && op->callee->pointers && op->callee->pointers->writes);
        node->invalidates = source_write || slice_write || indirect;
        node->read = slice_write || (op->op != DROP &&
            (snapshot_group_access(groups, fn->slots, op->a, instruction_input_slots(op), destination) ||
             snapshot_group_access(groups, fn->slots, op->b, op->op == VIEW ? 2 :
                 op->b && vector_op(op) ? vector_slots(op, 2) : 1, destination) ||
             snapshot_group_access(groups, fn->slots, op->c, path_indices(op) ? (int)path_indices(op) :
                 op->c && vector_op(op) ? vector_slots(op, 3) : 1, destination)));
        if (op->op == DROP && op->dst && binding[op->dst] >= 0) node->destroy = binding[op->dst];
        else if (snapshot_owner_copy(op) && op->dst && binding[op->dst] >= 0) {
            if (binding[op->a] >= 0 && (transfer || row_record((Type)op->imm) || scalar_list_type((Type)op->imm) ||
                 nested_scalar_list_type((Type)op->imm))) {
                node->move_from = binding[op->a];
                node->move_to = binding[op->dst];
                node->shares = !transfer;
            } else node->destroy = binding[op->dst];
        } else if ((op->op == VIEW || op->op == NEW_LIST || op->op == ARRAY_STORAGE || op->op == CLONE || op->op == ROW_NEW || op->op == ROW_CLONE) &&
                   op->dst && binding[op->dst] >= 0) node->destroy = binding[op->dst];
    }
    pc = 0;
    for (Instruction *op = fn->first; op; op = op->next, ++pc)
        if (op->op == VIEW && snapshot_operand_root(groups, fn->slots, op->dst) == destination &&
            (formation ? op == formation : snapshot_operand_root(groups, fn->slots, op->a) == source)) {
            if (states > *remaining) return true;
            *remaining -= states;
            if (snapshot_graph_requires_copy(graph, n, m, pc + 1 < n ? (int)pc + 1 : -1,
                                            binding[op->dst], seen, queue)) return true;
        }
    return false;
}

/* For a closed straight-line local owner group, the exact def/use interval
 * establishes whether the semantic snapshot may borrow its source. An
 * intervening source write, source final drop or any slice write means
 * the snapshot must own its bytes from the point of formation. */
static CellSlice *plan_cell_slices(Instance *fn, TextOrigin *groups, const bool *borrowed, bool *valid, unsigned budget, bool nested_allowed, bool scalar_pins) {
    bool any = false;
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == VIEW && scalar_list_type(instruction_type(op->imm)) &&
            text_origin_marked(groups, op->a)) any = true;
    if (!any) return NULL;
    if (fn->tail_loop || fn->tail_slots || fn->directives) { *valid = false; return NULL; }
    CellSlice *plans = allocate((size_t)fn->slots * sizeof(*plans));
    bool *roots = allocate((size_t)fn->slots * sizeof(*roots));
    int *selected = allocate((size_t)fn->slots * sizeof(*selected));
    size_t count = 0;
    bool control_flow = false, nested = false;
    unsigned *formations = allocate((size_t)fn->slots * sizeof(*formations));
    for (int j = 1; j < fn->slots; ++j) roots[j] = text_origin_marked(groups, j);
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        bool branch = op->target || op->op == LABEL || op->op == JUMP || op->op == IF_COMPARE ||
                      op->op == IF_TRUE || op->op == IF_FALSE || op->op == IF_TAG || op->op == IF_REASON;
        control_flow |= branch;
        if ((!scalar_pins && (op->pins || op->op == PIN || op->op == UNPIN)) ||
            op->resource || op->tail || op->profile || inline_call(op) ||
            (op->op == LABEL && (expand_loop(op->target) || op->target->hoist))) { *valid = false; return NULL; }
        if (op->op != VIEW || !scalar_list_type(instruction_type(op->imm)) || !roots[op->a]) continue;
        int src = text_origin_root(groups, op->a), dst = text_origin_root(groups, op->dst);
        // A branch can select spans from different caller-owned
        // arguments. All anchors survive the call and the typed argument
        // graph forbids writes/escapes, so no owner selector is needed.
        bool caller_join=borrowed && borrowed[dst] && borrowed[src] && plans[dst].view &&
                         borrowed[plans[dst].source] && !op->native_slice_result && !op->native_slice_argument_copy;
        // Every formation of a required independent snapshot owns its
        // bytes, regardless of which source the control-flow arm reads.
        bool owning_join=plans[dst].view && plans[dst].required_copy &&
                         (op->native_slice_result || op->native_slice_argument_copy);
        if (op->dst <= fn->arguments || (!nested_allowed && roots[op->dst]) ||
            (!nested_allowed && src == dst) || (plans[dst].view && plans[dst].source != src &&
                                               !caller_join && !owning_join)) {
            *valid = false; return NULL;
        }
        nested |= roots[op->dst];
        ++formations[dst];
        if (!plans[dst].view) {
            plans[dst] = (CellSlice){.view = op, .source = src, .position = pc, .last = pc,
                                      .copy = src == dst || op->native_slice_result || op->native_slice_argument_copy,
                                      .required_copy = op->native_slice_result || op->native_slice_argument_copy};
            selected[count++] = dst;
        }
        if (op->native_slice_result || op->native_slice_argument_copy) plans[dst].copy=plans[dst].required_copy=true;
        text_origin_mark(groups, op->dst);
    }
    // A binding that may also contain an independently allocated list
    // requires the uniform owning shape, even before the first slice
    // is assigned to it. Never join owned and borrowed layouts by a
    // runtime ownership discriminator.
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == NEW_LIST || op->op == ARRAY_STORAGE || op->op == CLONE) {
            int root = text_origin_root(groups, op->dst);
            if (plans[root].view) plans[root].copy = true;
        }
    // Nested scalar views follow the same static anchor rule as row
    // snapshots. The intermediate pointer is needed at formation only;
    // its descendants must prove the original owner's lifetime through
    // their own final use. A conflict chooses an independent native copy
    // at that formation, not a retained owner or runtime discriminator.
    if (nested) {
        int *anchors = allocate((size_t)fn->slots * sizeof(*anchors));
        // A uniform owning group has its own physical anchor from the
        // start, including a self-rebound owner whose later range
        // formation appears after earlier borrowed child formations.
        for (size_t k=0;k<count;++k) if (plans[selected[k]].copy)
            anchors[selected[k]]=selected[k];
        size_t remaining = (size_t)budget * 16;
        for (size_t k = 0; k < count; ++k) {
            int j = selected[k], source = plans[j].source;
            CellSlice *plan = &plans[j];
            // Rebinding an owning list from its own range must preserve a
            // single owning layout across every generation and backedge.
            // Materialize the selected range before replacing the old
            // owner; no retained subview or runtime discriminator.
            if (source == j || plan->copy) { anchors[j] = j; continue; }
            if (borrowed && borrowed[j]) { anchors[j]=j; continue; }
            if (plans[source].view && !anchors[source]) {
                *valid = false;
                return NULL;
            }
            int anchor = snapshot_owner_anchor(source, anchors[source], plans[source].view && !plans[source].copy);
            if (!plan->copy) {
                if (formations[j]==1 || anchor==source)
                    plan->copy=snapshot_cfg_copy(fn,groups,j,anchor,
                        formations[j]==1?plan->view:NULL,NULL,&remaining);
                else
                    for (Instruction *op=fn->first;op && !plan->copy;op=op->next)
                        if (op->op==VIEW && op->dst && text_origin_root(groups,op->dst)==j)
                            plan->copy=snapshot_cfg_copy(fn,groups,j,anchor,op,NULL,&remaining);
            }
            anchors[j] = plan->copy ? j : anchor;
        }
        return plans;
    }
    // Local fixed arrays and local heap-backed scalar lists share the
    // same slice span shape.
    if (control_flow) {
        size_t remaining = (size_t)budget * 16;
        for (size_t k = 0; k < count; ++k) {
            int j = selected[k];
            if (!plans[j].copy) plans[j].copy = snapshot_cfg_copy(fn, groups, j, plans[j].source, NULL, NULL, &remaining);
        }
        return plans;
    }
    pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op == DROP) continue;
        int starts[] = {op->dst, op->a, op->b, op->c};
        int sizes[] = {instruction_output_slots(op), instruction_input_slots(op),
            op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
            op->b && vector_op(op) ? vector_slots(op, 2) : 1,
            path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1};
        for (unsigned k = 0; k < 4; ++k)
            if (starts[k] > 0 && starts[k] < fn->slots && sizes[k] > 0 && sizes[k] <= fn->slots - starts[k])
                for (int j = starts[k]; j < starts[k]+sizes[k]; ++j) {
                    CellSlice *plan = &plans[text_origin_root(groups, j)];
                    if (plan->view) plan->last = pc;
                }
    }
    pc = 0;
    bool *live = allocate((size_t)fn->slots * sizeof(*live));
    Instruction *previous = NULL;
    for (Instruction *op = fn->first; op; previous = op, op = op->next) {
        ++pc;
        int changed = packed_mutation_list(op);
        if (op->op == APPEND || op->op == SET || op->op == EXTEND || (op->op == PAR_FOR && (op->imm & LIST)) || op->op == PAR_UNIQUE) changed = op->dst;
        if (parallel_output_owner(op)) changed = parallel_output_owner(op);
        if (op->op == NEW_LIST || op->op == ARRAY_STORAGE) changed = op->dst;
        if (cell_source_copy(op)) {
            if (live[op->dst]) changed = op->dst;
            // A transfer into a fresh slot moves the owner but not its
            // allocation. A read-only print loan also cannot relocate it.
            else if (!packed_owner_transfer(op) && !cell_print_alias(fn, groups, op)) changed = op->dst;
            live[op->dst] = true;
        } else if (op->op == NEW_LIST || op->op == ARRAY_STORAGE || op->op == VIEW)
            live[op->dst] = true;
        else if (op->op == DROP) live[op->dst] = false;
        int mutation = changed ? text_origin_root(groups, changed) : 0;
        int dropped = op->op == DROP && !(previous && cell_source_copy(previous) &&
            previous->a == op->dst && packed_owner_transfer(previous)) ? text_origin_root(groups, op->dst) : 0;
        bool indirect_write = op->op == POINTER_SET;
        if (op->op == INVOKE && op->callee->pointers && op->callee->pointers->writes) indirect_write = true;
        for (size_t k = 0; k < count; ++k) {
            int j = selected[k];
            CellSlice *plan = &plans[j];
            bool slice_write = mutation == j && !cell_source_copy(op);
            if (snapshot_lifetime_conflict(plan->position, plan->last, pc,
                slice_write || mutation == plan->source || dropped == plan->source || indirect_write))
                plan->copy = true;
        }
    }
    return plans;
}

static bool snapshot_tree_access(TextOrigin *groups, const bool *tree, int slots, int first, int count) {
    for (int j=first;j>0 && j<slots && j-first<count;++j)
        if (tree[text_origin_root(groups,j)]) return true;
    return false;
}

static void refine_scalar_slice_loans(Instance *fn, TextOrigin *groups, CellSlice *slices,
                                       int operations, const int *rewind, TextDropPlan *drops, size_t *remaining) {
    size_t n=(size_t)fn->slots;
    bool *aliases=allocate(n), *tree=allocate(n);
    int *definitions=allocate(n*sizeof(*definitions)), *formations=allocate(n*sizeof(*formations));
    bool *other_owner=allocate(n);
    bool straight=true;
    for (Instruction *op=fn->first; op; op=op->next) {
        if (op->target || op->op==LABEL || op->op==JUMP || op->op==IF_COMPARE ||
            op->op==IF_TRUE || op->op==IF_FALSE || op->op==IF_TAG || op->op==IF_REASON) straight=false;
        if (op->op==DROP || op->op==IF_TAG || op->op==IF_REASON || op->op>=KEEP_ALIVE) continue;
        int output=instruction_output_slots(op);
        for (int j=op->dst; j && j<fn->slots && j-op->dst<output; ++j) ++definitions[j];
        if (op->dst && op->op==VIEW) ++formations[text_origin_root(groups,op->dst)];
        if (op->dst && (op->op==NEW_LIST || op->op==ARRAY_STORAGE || op->op==CLONE))
            other_owner[text_origin_root(groups,op->dst)]=true;
    }
    for (Instruction *op=fn->first; op; op=op->next)
        if (cell_source_copy(op) && definitions[op->dst]==1 && (op->cell_read_alias || aliases[op->a]))
            aliases[op->dst]=true;
    for (Instruction *formation=fn->first; formation; formation=formation->next) {
        if (formation->op!=VIEW || !formation->dst) continue;
        int j=text_origin_root(groups,formation->dst);
        CellSlice *plan=&slices[j];
        if (plan->view!=formation || !plan->copy || plan->required_copy || (size_t)operations>*remaining) continue;
        *remaining-=(size_t)operations;
        int anchor=plan->source, depth=0;
        while (slices[anchor].view && !slices[anchor].copy && ++depth<fn->slots)
            anchor=slices[anchor].source;
        if (depth>=fn->slots || anchor==j) continue;
        memset(tree,0,n);
        tree[j]=true;
        for (Instruction *op=formation->next;op;op=op->next)
            if (op->op==VIEW && op->dst) {
                int child=text_origin_root(groups,op->dst);
                if (slices[child].view && tree[slices[child].source]) tree[child]=true;
            }
        bool valid=true;
        for (int k=1;k<fn->slots;++k)
            if (tree[k] && (formations[k]!=1 || other_owner[k] || slices[k].required_copy)) { valid=false; break; }
        if (!valid) continue;
        int pc=0,last=plan->position;
        for (Instruction *op=fn->first; op; op=op->next) {
            ++pc;
            if (op->op==DROP || op->op==IF_TAG || op->op==IF_REASON || op->op>=KEEP_ALIVE) continue;
            int second=op->op==VIEW?2:op->b && vector_op(op)?vector_slots(op,2):1;
            int third=path_indices(op)?(int)path_indices(op):op->c && vector_op(op)?vector_slots(op,3):1;
            if (snapshot_tree_access(groups,tree,fn->slots,op->a,instruction_input_slots(op)) ||
                snapshot_tree_access(groups,tree,fn->slots,op->dst,instruction_output_slots(op)) ||
                snapshot_tree_access(groups,tree,fn->slots,op->b,second) ||
                snapshot_tree_access(groups,tree,fn->slots,op->c,third)) last=pc;
        }
        Instruction *drop=NULL,*previous=NULL;
        int owner=0,destruction=0;
        pc=0;
        for (Instruction *op=fn->first;op;previous=op,op=op->next) {
            ++pc;
            if (pc<plan->position || pc>last || op->op!=DROP || aliases[op->dst] ||
                text_origin_root(groups,op->dst)!=anchor ||
                (previous && cell_source_copy(previous) && previous->a==op->dst && packed_owner_transfer(previous))) continue;
            if (drop) { valid=false; break; }
            drop=op;
            owner=op->dst;
            destruction=pc;
        }
        // In an unbranched frame the latest definition dominates the
        // view. Earlier generations cannot affect the scheduled drop.
        if (!valid || (drop && definitions[owner]!=1 && !straight)) continue;
        for (int k=1;k<fn->slots;++k)
            if (tree[k] && snapshot_cfg_copy(fn,groups,k,anchor,slices[k].view,drop,remaining)) {
                valid=false; break;
            }
        if (!valid) continue;
        if (drop) {
            int write=0;
            pc=0;
            for (Instruction *op=fn->first;op;op=op->next) {
                ++pc;
                if (op->op!=DROP && op->op!=IF_TAG && op->op!=IF_REASON && op->op<KEEP_ALIVE &&
                    op->dst && op->dst<=owner && owner-op->dst<instruction_output_slots(op)) write=pc;
            }
            if (!write || write>=plan->position) continue;
            MultiTextLoan loan={.owner=owner,.owners=1,.first=plan->position,.last=last};
            MultiTextLoan generation={.write=write,.drop=destruction,.interference=true};
            if (!plan_text_owner_drop(fn,owner,&loan,generation,rewind,NULL,plan->view->dst,drops,fn->pin_slots!=NULL)) continue;
        }
        for (int k=1;k<fn->slots;++k) if (tree[k]) slices[k].copy=false;
    }
}

static bool native_projected_row_cell(Instruction *op) {
    const RowLayout *layout = (const RowLayout *)op->text;
    unsigned slot = (unsigned)op->imm & 65535, width = projected_width(op->imm);
    if (!layout || !width || layout->managed || layout->inline_bytes ||
        slot >= layout->slots || width > layout->slots - slot || !op->cell_extent) return false;
    if (op->contract) {
        // Only ordinary physically contiguous AoS has the native whole-record layout.
        if (layout->block != 1 || slot || width != layout->slots ||
            layout->pitch != op->cell_extent || op->scratch) return false;
    } else {
        RowLeaf leaf = row_leaves(layout)[slot];
        if (leaf.column >= layout->count ||
            op->cell_extent > layout->columns[leaf.column].width ||
            op->scratch > layout->columns[leaf.column].width - op->cell_extent) return false;
        for (unsigned j = slot; j < slot + width; ++j) {
            RowLeaf cell = row_leaves(layout)[j];
            if (cell.column != leaf.column || cell.offset < op->scratch ||
                cell.offset - op->scratch > op->cell_extent ||
                element_bytes(cell.type) > op->cell_extent - (cell.offset - op->scratch)) return false;
        }
    }
    for (unsigned j = slot; j < slot + width; ++j) {
        RowLeaf cell = row_leaves(layout)[j];
        if (cell.shape || cell.column >= layout->count ||
            (!integer(cell.type) && !floating(cell.type) && unqualified(cell.type) != BOOL)) return false;
    }
    return true;
}

/* An initial read-only scalar alias consumed solely by a slice is not
 * a second owning value. Forward the source before representation
 * groups are formed, so a later rebinding of that local can have an
 * independently owning layout. The source must survive the entire
 * unbranched setup; no handler may observe the eliminated binding. */
static void forward_scalar_slice_aliases(Instance *fn, size_t budget) {
    if (fn->has_handlers || fn->tail_loop || fn->tail_slots || fn->directives) return;
    size_t n=0;
    for (Instruction *op=fn->first;op;op=op->next) {
        ++n;
        if (op->op==LABEL) op->target->position=n;
    }
    if (!n || n>budget) return;
    Instruction **ops=allocate((n+1)*sizeof(*ops));
    bool *defined=allocate((size_t)fn->slots);
    int *rewind=allocate((n+1)*sizeof(*rewind));
    size_t i=0;
    for (Instruction *op=fn->first;op;op=op->next) {
        ops[++i]=op;
        if (op->target && op->op!=LABEL && op->target->position<i)
            rewind[op->target->position]=(int)i;
    }
    text_loan_rewinds(rewind,(int)n);
    Instruction **link=&fn->first;
    for (i=1;i<=n;++i) {
        Instruction *copy=ops[i];
        if (!copy) continue;
        if (copy->op==IF_TAG || copy->op==IF_REASON || copy->op>=KEEP_ALIVE) {
            link=&copy->next; continue;
        }
        bool first=copy->dst>fn->arguments && copy->dst<fn->slots && !defined[copy->dst];
        for(int j=copy->dst;j>0 && j<fn->slots && j-copy->dst<instruction_output_slots(copy);++j)
            defined[j]=true;
        if (!first || !cell_source_copy(copy) || !scalar_list_type((Type)copy->imm) ||
            packed_owner_transfer(copy) || copy->native || copy->target || copy->reasons ||
            copy->pins || copy->resource || copy->inactive || rewind[i]>=(int)i ||
            copy->a==copy->dst) { link=&copy->next; continue; }
        int alias=copy->dst, source=copy->a;
        size_t j=i+1;
        for (;j<=n && j-i<=32;++j) {
            Instruction *q=ops[j];
            if (q->op==VIEW) break;
            if (!(q->op==CONSTANT || q->op==COPY || q->op==MATH || q->op==CONVERT) ||
                (q->op!=CONSTANT && !abi_scalar(instruction_type(q->imm))) || q->target || q->reasons ||
                q->pins || q->resource || q->inactive || q->profile!=copy->profile ||
                q->dst==source || q->dst==alias || q->a==alias || q->b==alias || q->c==alias) break;
        }
        if (j>=n || j-i>32 || ops[j]->op!=VIEW) { link=&copy->next; continue; }
        Instruction *view=ops[j], *drop=ops[j+1];
        if (view->a!=alias || view->dst==alias || view->dst==source ||
            !scalar_list_type(instruction_type(view->imm)) || view->target ||
            view->pins || view->resource || view->inactive || view->profile!=copy->profile ||
            drop->op!=DROP || drop->dst!=alias || drop->target || drop->reasons ||
            drop->pins || drop->inactive || drop->profile!=copy->profile) { link=&copy->next; continue; }
        if (*link!=copy) fatal("lost scalar slice alias formation");
        *link=copy->next;
        view->a=source;
        view->next=drop->next;
        if (fn->last==drop) fn->last=view;
        ops[j+1]=NULL;
    }
}

static bool cell_sources_stable(Instance *fn, bool slices_only, unsigned budget, bool scalar_pins, bool fixed_owner,
                                bool stream_owners) {
    if (slices_only)
        for (Instruction *op = fn->first; op; op = op->next) op->native_fixed_owner = false;
    bool found = false, row_cells = false;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (slices_only) {
            if (op->op != VIEW || !scalar_list_type(instruction_type(op->imm))) continue;
            if (op->contract || (op->a <= fn->arguments && !candidate_list_slot(fn,op->a)) || op->dst <= fn->arguments ||
                (op->pins && !scalar_pins) || op->resource) return false;
        } else {
            if (op->op != POINTER_VIEW) continue;
            if (op->a <= fn->arguments || op->pins || op->resource) return false;
            if (projected_width(op->imm)) {
                if (!native_projected_row_cell(op)) return false;
                row_cells = true;
            } else if (op->contract || !scalar_list_type((Type)(op->imm & 65535u))) return false;
        }
        found = true;
    }
    if (!found) return true;
    if (fn->resources || fn->needs_cleanup || fn->receiver_result || (fn->pin_slots && !scalar_pins) ||
        fn->function->inlining == INLINE_CALL || fn->external_imports || fn->external_variant) return false;
    if (slices_only) forward_scalar_slice_aliases(fn,(size_t)budget*16);
    if (row_cells)
        for (Instruction *op = fn->first; op; op = op->next)
            if (op->op == PIN || op->op == UNPIN || inline_call(op) ||
                (op->op == LABEL && loop_directive(op->target))) return false;
    TextOrigin *groups = allocate((size_t)fn->slots * sizeof(*groups));
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if (cell_source_copy(op)) text_origin_link(groups, op->a, op->dst);
    for (Instruction *op = fn->first; op; op = op->next)
        if (slices_only ? (op->op == VIEW && scalar_list_type(instruction_type(op->imm))) :
                          op->op == POINTER_VIEW)
            text_origin_mark(groups, op->a);
    bool *borrowed=NULL;
    for (int j = 1; j <= fn->arguments; ++j) {
        if (!text_origin_marked(groups,j)) continue;
        if (!slices_only || !candidate_list_slot(fn,j)) return false;
        if (!borrowed) borrowed=allocate((size_t)fn->slots);
        int root=text_origin_root(groups,j);
        borrowed[root]=true;
        groups[root].defined=true;
    }
    // The selected typed argument graph proves each ordinary subview
    // and copy in a parameter's component is read-only for the call.
    // Closing this relation does not merge their physical slice homes:
    // each still has its own pointer/count, anchored in the caller.
    if (borrowed) {
        bool candidate=false;
        for (Instruction *op=fn->first;op;op=op->next)
            candidate |= op->native_slice_result || op->native_slice_argument_copy;
        if (!candidate) return false;
        int *parents=allocate((size_t)fn->slots*sizeof(*parents));
        for (Instruction *op=fn->first;op;op=op->next)
            if (borrowed_list_view(fn,op))
                link_dependency(parents,text_origin_root(groups,op->a),text_origin_root(groups,op->dst));
        bool *anchored=allocate((size_t)fn->slots);
        for (int j=1;j<fn->slots;++j)
            if (borrowed[j]) anchored[dependency_root(parents,j)]=true;
        for (int j=1;j<fn->slots;++j)
            if (text_origin_root(groups,j)==j && anchored[dependency_root(parents,j)]) borrowed[j]=true;
        for (Instruction *op=fn->first;op;op=op->next)
            if (op->op==VIEW && borrowed[text_origin_root(groups,op->a)] &&
                !op->native_slice_result && !op->native_slice_argument_copy && !borrowed_list_view(fn,op)) return false;
    }
    // A returned range of a heap-backed fixed scalar array can use an
    // ordinary native allocation instead of a generic Value-backed
    // fixed array. Only source groups of provisional returned ranges
    // may select this representation; the final unique-home check below
    // validates the producer and both sides of the result ABI.
    bool *fixed_sources = NULL;
    if (slices_only && fixed_owner && fn->typed_list_result && !fn->typed_product_lists)
        for (Instruction *op = fn->first; op; op = op->next)
            if (op->op == VIEW && op->native_slice_result && op->a > fn->arguments) {
                if (!fixed_sources) fixed_sources = allocate((size_t)fn->slots);
                fixed_sources[text_origin_root(groups, op->a)] = true;
            }
    bool valid = true;
    CellSlice *slices = plan_cell_slices(fn, groups, borrowed, &valid, budget, slices_only, scalar_pins);
    if (!valid) return false;
    if (borrowed && slices)
        for (int j=1;j<fn->slots;++j)
            if (borrowed[j] && slices[j].view) {
                if (slices[j].required_copy) return false;
                // Ending a temporary span in the callee does not end the
                // caller-owned allocation. The argument proof excludes
                // writes and escapes of this entire borrowed component.
                slices[j].copy=false;
            }
    if (slices_only && slices) {
        // Couple only representation choices, never physical ownership.
        // A dependency component validates all connected extension
        // and explicit clone operands, including their downstream users.
        // Otherwise an unsupported clone consumer could strand a native
        // slice producer with a generic physical home.
        int *parents=NULL;
        for (Instruction *op=fn->first;op;op=op->next) {
            bool clone = op->op == CLONE && !op->b && !op->c;
            if ((!packed_extension(op) && !clone) || !scalar_list_type(instruction_type(op->imm))) continue;
            if (!parents) parents=allocate((size_t)fn->slots*sizeof(*parents));
            link_dependency(parents,text_origin_root(groups,op->a),text_origin_root(groups,op->dst));
        }
        if (parents) {
            bool *needed=allocate((size_t)fn->slots);
            for (int j=1;j<fn->slots;++j)
                if (groups[j].parent==j && text_origin_marked(groups,j))
                    needed[dependency_root(parents,j)]=true;
            for (int j=1;j<fn->slots;++j)
                if (groups[j].parent==j && needed[dependency_root(parents,j)]) text_origin_mark(groups,j);
        }
    }
    int operations=0;
    for (Instruction *op=fn->first;op;op=op->next) {
        ++operations;
        if (op->op==LABEL) op->target->position=(size_t)operations;
    }
    TextDropPlan *alias_drops=slices_only?allocate(((size_t)operations+1)*sizeof(*alias_drops)):NULL;
    int *rewind=slices_only?allocate(((size_t)operations+1)*sizeof(*rewind)):NULL;
    if (rewind) {
        int pc=0;
        for (Instruction *op=fn->first;op;op=op->next) {
            ++pc;
            if (op->target && op->op!=LABEL && op->target->position<(size_t)pc)
                rewind[op->target->position]=pc;
        }
        text_loan_rewinds(rewind,operations);
    }
    size_t alias_budget=(size_t)budget*16;
    if (scalar_pins)
        for (unsigned j=0;j<PIN_COUNT;++j)
            if (fn->pin_slots[j] && text_origin_marked(groups,fn->pin_slots[j])) return false;
    for (int j = 1; j <= fn->arguments; ++j)
        if (text_origin_marked(groups,j) && (!borrowed || !borrowed[text_origin_root(groups,j)])) return false;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        bool dst = cell_group_range(groups, fn->slots, op->dst, instruction_output_slots(op));
        bool a = cell_group_range(groups, fn->slots, op->a, instruction_input_slots(op));
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        bool b = cell_group_range(groups, fn->slots, op->b, bn);
        bool c = cell_group_range(groups, fn->slots, op->c, path_indices(op) ? (int)path_indices(op) :
                                 op->c && vector_op(op) ? vector_slots(op, 3) : 1);
        if (!dst && !a && !b && !c) continue;
        if ((op->pins && !scalar_pins) || op->resource || path_indices(op)) return false;
        if (slices && op->op == VIEW && dst && a && !b && !c) {
            int root = text_origin_root(groups, op->dst);
            int source=text_origin_root(groups,op->a);
            bool owning_join=slices[root].required_copy && slices[root].copy &&
                             (op->native_slice_result || op->native_slice_argument_copy);
            if (!slices[root].view || (slices[root].source != source && !owning_join &&
                !(borrowed && borrowed[root] && borrowed[source] && !slices[root].copy))) return false;
            groups[root].defined = true;
            continue;
        }
        if (cell_source_copy(op) && dst && a && !b && !c) {
            int root = text_origin_root(groups,op->dst);
            if (borrowed && borrowed[root] && borrowed_list_copy(fn,op)) continue;
            if (slices && slices[root].view && !slices[root].copy) continue;
            if (!packed_owner_transfer(op)) {
                if (!cell_print_alias(fn, groups, op) &&
                    !(slices_only && scalar_list_read_alias(fn,groups,op,operations,alias_drops,rewind,&alias_budget)))
                    return false;
                // Row owners still use their existing representation.
                // The transient print is proven finished before writes;
                // only scalar home layouts are migrated in this step.
                op->cell_read_alias = scalar_list_type((Type)op->imm);
            }
            continue;
        }
        bool fresh = (op->op == NEW_LIST && scalar_list_type(instruction_type(op->imm))) ||
                     (op->op == ROW_NEW && op->contract && row_cells) ||
                     (op->op == ARRAY_STORAGE && scalar_list_type(instruction_type(op->imm)) && !op->contract &&
                      !(op->imm & PACK_LAZY) &&
                      (!(op->imm & PACK_OWNED) || (heap_fixed_scalar(op) && fixed_sources &&
                         fixed_sources[text_origin_root(groups, op->dst)])) &&
                      (array_mode(op->imm) == ARRAY_VALUES || array_mode(op->imm) == ARRAY_ZERO));
        if (op->op == CLONE && scalar_list_type((Type)op->imm) && !b && !c) {
            if (dst) groups[text_origin_root(groups, op->dst)].defined = true;
            continue;
        }
        if (fresh && dst && !a && !b && !c) {
            groups[text_origin_root(groups, op->dst)].defined = true;
            continue;
        }
        if (op->op == DROP && dst && !a && !b && !c) continue;
        if (slices_only && fn->typed_list_result && op->op==FINISH && a && !dst && !b && !c &&
            instruction_input_slots(op)==1 && scalar_list_type((Type)op->imm)) continue;
        if (slices_only && fn->typed_product_lists && op->op==FINISH && a && !dst && !b && !c &&
            instruction_input_slots(op)==fn->results && op->a>0 && fn->results<=fn->slots-op->a) {
            bool product_valid=true;
            for (int j=0;j<fn->results;++j)
                if (text_origin_marked(groups,op->a+j) &&
                    !(fn->typed_product_lists & (UINT64_C(1)<<j))) product_valid=false;
            if (!product_valid) return false;
            continue;
        }
        if (slices_only && !dst && a && !b && !c && fixed_list_format_read(fn,op)) {
            for (int j=0;j<instruction_input_slots(op);++j)
                if (text_origin_marked(groups,op->a+j) &&
                    !format_scalar_list((unsigned char)op->text[j])) return false;
            continue;
        }
        if (slices_only && !dst && !c && packed_comparison(op) &&
            scalar_list_type(instruction_type(op->imm))) continue;
        if (slices_only && dst && a && !b && !c && packed_extension(op) &&
            scalar_list_type(instruction_type(op->imm))) continue;
        if (slices_only && direct_argument_edge(op) && op->callee->typed_arguments && !b && !c) {
            // The native packet borrows a pointer/count from each scalar
            // list. No callee owns, mutates, or retains that allocation.
            if (dst) {
                if (!list_result_call(op) || instruction_output_slots(op)!=1 ||
                    !scalar_list_type(op->callee->result)) return false;
                groups[text_origin_root(groups,op->dst)].defined=true;
            }
            bool typed = true;
            for (int j = 0; j < instruction_input_slots(op); ++j)
                if (text_origin_marked(groups,op->a+j) && !typed_list_argument(op->callee,j)) typed=false;
            if (typed) continue;
        }
        if (!dst && !c && packed_search_list(op) && text_origin_marked(groups,packed_search_list(op))) continue;
        if (a && !dst && !b && !c) {
            switch (op->op) {
            case POINTER_VIEW: case LENGTH: case GET: case CHECK_INDEX: case PREFETCH:
            case ROW_GET: case ROW_ORDER:
            case ITER_BEGIN: case ITER_END: case ITER_LOAD: case ITER_NEXT: case PRINT:
                continue;
            case REDUCE: if (packed_reduction(op)) continue; break;
            default: break;
            }
        }
        if (!b && !c && (op->op == APPEND || op->op == SET) && dst && !a &&
            scalar_list_type(instruction_type(op->imm)) && !op->contract &&
            (!(op->imm & STREAM_STORE) || (stream_owners && stream_type(instruction_type(op->imm))))) continue;
        if (row_cells && !b && !c) {
            if (dst && !a && row_mutation(op->op)) continue;
            if (a && !dst && (op->op == ROW_REMOVE || op->op == ROW_EXTEND)) continue;
        }
        int mutated = packed_mutation_list(op);
        if (!b && !c && mutated && text_origin_marked(groups, mutated) &&
            ((dst && !a && mutated == op->dst) || (a && !dst && mutated == op->a))) continue;
        return false;
    }
    for (int j = fn->arguments + 1; j < fn->slots; ++j)
        if (groups[j].parent == j && groups[j].whole && !groups[j].defined) return false;
    if (slices && slices_only) refine_scalar_slice_loans(fn,groups,slices,operations,rewind,alias_drops,&alias_budget);
    if (slices)
        for (Instruction *op = fn->first; op; op = op->next)
            if (op->op == VIEW && scalar_list_type(instruction_type(op->imm))) {
                CellSlice *plan = &slices[text_origin_root(groups, op->dst)];
                int root=text_origin_root(groups,op->dst),source=text_origin_root(groups,op->a);
                bool owning_join=plan->required_copy && plan->copy &&
                                 (op->native_slice_result || op->native_slice_argument_copy);
                if (plan->view && (plan->source==source || owning_join ||
                    (borrowed && borrowed[root] && borrowed[source] && !plan->copy)))
                    op->slice_plan = plan->copy ? SLICE_COPY : SLICE_BORROW;
            }
    if (fixed_sources)
        for (Instruction *op = fn->first; op; op = op->next)
            if (heap_fixed_scalar(op) && fixed_sources[text_origin_root(groups, op->dst)])
                op->native_fixed_owner = true;
    if (stream_owners)
        for (Instruction *op = fn->first; op; op = op->next)
            if (op->op == SET && (op->imm & STREAM_STORE) &&
                text_origin_marked(groups, op->dst)) op->native_stream_owner = true;
    if (alias_drops) apply_text_owner_drops(fn,alias_drops,operations,false);
    if (slices_only && slices) {
        bool *heap=allocate((size_t)fn->slots), *blocked=allocate((size_t)fn->slots);
        for (Instruction *op=fn->first;op;op=op->next) {
            if (!op->dst || (op->op!=NEW_LIST && op->op!=ARRAY_STORAGE && !cell_source_copy(op))) continue;
            int root=text_origin_root(groups,op->dst);
            if (op->op==NEW_LIST && scalar_list_type(instruction_type(op->imm))) heap[root]=true;
            if (op->op==ARRAY_STORAGE || (cell_source_copy(op) && !packed_owner_transfer(op)))
                blocked[root]=true;
        }
        // A complete range of a dead heap owner is the same value. For
        // a self-rebound owning group, move rather than allocate/copy the
        // entire payload. Only select after all loans' drops were placed.
        for (Instruction *op=fn->first;op;op=op->next) {
            if (op->op!=VIEW || op->slice_plan!=SLICE_COPY || op->native_slice_result || op->native_slice_argument_copy ||
                (op->imm & (OMIT_START|OMIT_END))!=(OMIT_START|OMIT_END)) continue;
            int root=text_origin_root(groups,op->dst);
            if (root!=text_origin_root(groups,op->a) || !heap[root] || blocked[root] ||
                op->pins || op->inactive || op->resource ||
                (op->reasons & ~((1u<<P_INDEX)|(1u<<E_MEMORY)))) continue;
            Instruction *drop=op->next;
            if (op->a!=op->dst && (!drop || drop->op!=DROP || drop->dst!=op->a ||
                drop->target || drop->reasons || drop->inactive || drop->pins || drop->profile!=op->profile)) continue;
            op->op=COPY;
            op->imm=instruction_type(op->imm);
            op->b=op->c=0;
            op->target=NULL;
            op->discharged|=op->reasons;
            op->reasons=0;
            op->native=false;
            op->slice_plan=SLICE_LEGACY;
        }
    }
    return true;
}

static void clear_snapshot_plan(Instance *i);

/* Streaming stores must never fall through to a compact shared
 * mutation helper (which would be a cached store, not movnti). Admit
 * this representation only if the same closed layout proof selects
 * a unique owner or inline array for every marked streaming store. */
static bool scalar_stream_plan_valid(Instance *i) {
    bool any = false;
    for (Instruction *op = i->first; op; op = op->next) any |= op->native_stream_owner;
    if (!any) return true;
    Storage *layout = unique_list_result_layout(i);
    bool valid = layout != NULL;
    for (Instruction *op = i->first; valid && op; op = op->next)
        if (op->native_stream_owner) {
            Storage home = layout[op->dst];
            valid = home.fixed_array || (home.list_home && home.packed && home.unique_owner &&
                                         !home.borrowed_list && !home.slice_home);
        }
    reset_argument_storage(i);
    return valid;
}

/* Inline expansion and unrolling expose real local owner groups that
 * are not visible at the original call sites. Re-run the same static
 * slice analysis on that final instruction graph before frame layout.
 * Leave pointer and resource bodies to their dedicated analyses; scalar pins retain their exact masks. */
bool select_expanded_scalar_slices(Program *p, Instance *body) {
    if (!scalar_snapshot_platform(p) || body->pointers || body->resources || body->needs_cleanup) return false;
    bool scalar_pins=body->pin_slots!=NULL;
    bool any=false;
    for (Instruction *op=body->first;op;op=op->next) {
        if (op->op==VIEW && scalar_list_type(instruction_type(op->imm))) any=true;
        if ((!scalar_pins && (op->pins || op->op==PIN || op->op==UNPIN)) || op->resource ||
            op->op==POINTER_VIEW || op->op==POINTER_GET || op->op==POINTER_SET ||
            op->op==ACQUIRE || op->op==ENTER_SCOPE || op->op==EXIT_SCOPE ||
            op->op==SCHED_OPEN || op->op==GROUP_ENTER || op->op==OPEN_NODES) return false;
    }
    if (!any) return false;
    if (!cell_sources_stable(body,true,p->proof_budget,scalar_pins,false,!scalar_pins) ||
        !scalar_stream_plan_valid(body)) {
        clear_snapshot_plan(body);
        return false;
    }
    bool changed=false;
    for (Instruction *op=body->first;op;op=op->next) {
        if (op->slice_plan==SLICE_COPY) {
            op->reasons|=1u<<E_MEMORY;
            body->reason_mask|=op->reasons & ~op->handled;
        }
        changed|=op->slice_plan!=SLICE_LEGACY;
    }
    body->has_scalar_slices=changed;
    return changed;
}

static bool pointer_packet_type(Type type) {
    return pointer_type(type) || borrowed_record(type);
}

static bool pointer_packet(Instance *i) {
    if (pointer_packet_type(i->result) || (i->function->captures && i->pointers)) return true;
    for (int j = 0; j < i->function->count; ++j)
        if (pointer_packet_type(i->args[j])) return true;
    OutcomeRow rows[] = {i->function->outcome_row, i->outcome_result};
    for (unsigned k = 0; k < sizeof(rows) / sizeof(rows[0]); ++k)
        for (size_t j = 0; j < rows[k].count; ++j)
            if (pointer_packet_type(rows[k].items[j].payload)) return true;
    return false;
}

static bool pointer_cells_eligible(Program *p, Instance *i) {
    if (i->pointers && (i->external_imports || i->external_variant || i->exported)) return false;
    for (Instruction *op = i->first; op; op = op->next)
        if (op->op == POINTER_VIEW && projected_width(op->imm)) { plan_rows(i); break; }
    if (!cell_sources_stable(i, false, p->proof_budget, false, false, false)) return false;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op == OPEN_NODES || op->op == CLOSE_NODES || op->op == POOL_NEW ||
            op->op == ARENA_RESET || (op->op >= NODE_NEW && op->op <= NODE_WRITE_VALUE)) return false;
        if ((op->op == POINTER_GET || op->op == POINTER_SET) && !op->cell_type) return false;
        if (op->op == POINTER_EQUAL && (op->imm >> 31) && (op->imm & (1u << 30)) &&
            (!(op->divisor >> 32) || !(uint32_t)op->divisor)) return false;
        if (op->op == POINTER_OFFSET && op->cell_extent == UINT32_MAX) return false;
    }
    return true;
}

static void select_pointer_cells(Program *p) {
    size_t capacity = (size_t)p->instance_count + 1;
    Instance **instances = allocate(capacity * sizeof(*instances));
    unsigned *ordinals = allocate(capacity * sizeof(*ordinals));
    int *parents = allocate(capacity * sizeof(*parents));
    bool *blocked = allocate(capacity * sizeof(*blocked));
    bool *eligible = allocate(capacity * sizeof(*eligible));
    unsigned count = 0;
    // Decide local addressability before temporarily assigning component
    // indices; the analysis may itself inspect stable instance ordinals.
    for (Instance *i = p->instances; i; i = i->next) {
        if (++count >= capacity) fatal("invalid native pointer instance count");
        instances[count] = i;
        ordinals[count] = i->ordinal;
        eligible[count] = pointer_cells_eligible(p, i);
    }
    for (unsigned j = 1; j <= count; ++j) instances[j]->ordinal = j;
    // A raw pointer and a legacy projected pointer are different ABIs.
    // Every direct, virtual or worker edge carrying a pointer (including
    // a borrowed aggregate) forces both endpoints to make the same
    // selection. Scalar-only calls do not couple unrelated lifetimes.
    for (unsigned j = 1; j <= count; ++j)
        for (Instruction *op = instances[j]->first; op; op = op->next)
            for (size_t k = 0; k < target_count(op); ++k) {
                Instance *target = target_at(op, k);
                if (!pointer_packet(target)) continue;
                unsigned n = target->ordinal;
                if (!n || n > count || instances[n] != target) eligible[j] = false;
                else link_dependency(parents, (int)j, (int)n);
            }
    for (unsigned j = 1; j <= count; ++j) {
        instances[j]->ordinal = ordinals[j];
        blocked[dependency_root(parents, (int)j)] |= !eligible[j];
    }
    for (unsigned j = 1; j <= count; ++j) {
        Instance *i = instances[j];
        if (blocked[dependency_root(parents, (int)j)]) {
            // No speculative local lifetime or ownership decision survives
            // a rejected component.
            for (Instruction *op = i->first; op; op = op->next) {
                op->slice_plan = SLICE_LEGACY;
                op->cell_read_alias = false;
            }
            continue;
        }
        // Forwarding a pointer is also one native word, even when the
        // function does not itself form or dereference that pointer.
        i->native_cell_pointers = i->pointers != NULL;
        unsigned kept = 0;
        bool removed_allocation = false;
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->op == POINTER_VIEW || op->op == POINTER_GET || op->op == POINTER_SET ||
                (op->op == POINTER_OFFSET && op->cell_extent) ||
                op->op == POINTER_EQUAL) {
                op->native_cell = i->native_cell_pointers = true;
                if (op->op == POINTER_SET) {
                    removed_allocation |= (op->reasons & (1u << E_MEMORY)) != 0;
                    op->discharged |= op->reasons & (1u << E_MEMORY);
                    op->reasons &= ~(1u << E_MEMORY);
                    if (!op->reasons) op->target = NULL;
                }
            }
            if (op->slice_plan == SLICE_COPY) {
                op->reasons |= 1u << E_MEMORY;
                i->reason_mask |= op->reasons & ~op->handled;
            }
            kept |= op->reasons & ~op->handled;
        }
        // The call graph later propagates the remaining callees' effects.
        // Do not erase an implicit cleanup obligation.
        if (removed_allocation && !(kept & (1u << E_MEMORY)) && !i->resources && !i->needs_cleanup)
            i->reason_mask &= ~(1u << E_MEMORY);
    }
    // These ordinary non-owning parameters use the existing word-packet
    // ABI. The direct register selection later removes packets entirely
    // for small leaf signatures; no Value argument is needed.
    for (Instance *i = p->instances; i; i = i->next) {
        Function *f = i->function;
        if (!i->native_cell_pointers || i == p->main || !i->arguments || i->arguments > MAX_ARGS ||
            i->compact_call || i->scalar_locals || i->exported || i->external_variant || i->entry_dispatch ||
            i->thread_entry || i->profile || i->recursive || i->tail_loop || i->tail_slots ||
            i->receiver_result || i->resources || i->needs_cleanup || f->receiver || f->test ||
            f->inlining == INLINE_CALL || i->arguments != f->count) continue;
        bool valid = true, pointer = false;
        for (int j = 0; j < f->count; ++j) {
            Type type = i->args[j];
            pointer |= native_pointer_word(i, type);
            valid &= abi_scalar(type) || native_pointer_word(i, type);
        }
        if (valid && pointer) i->typed_arguments = true;
    }
    for (Instance *i = p->instances; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next) {
            if (direct_argument_edge(op)) continue;
            for (size_t j = 0; j < target_count(op); ++j) {
                Instance *target = target_at(op, j);
                if (target->native_cell_pointers) target->typed_arguments = false;
            }
        }
}

static void clear_snapshot_plan(Instance *i) {
    unsigned kept = 0;
    bool removed = false;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->slice_plan == SLICE_COPY) {
            removed |= (op->reasons & (1u << E_MEMORY)) != 0;
            op->reasons &= ~(1u << E_MEMORY);
        }
        op->slice_plan = SLICE_LEGACY;
        op->cell_read_alias = false;
        op->native_stream_owner = false;
        op->native_fixed_owner = false;
        kept |= op->reasons & ~op->handled;
    }
    if (removed && !(kept & (1u << E_MEMORY)) && !i->resources && !i->needs_cleanup)
        i->reason_mask &= ~(1u << E_MEMORY);
}

static void select_native_row_slices(Program *p);

void select_native_cells(Program *p) {
    for (Instance *i = p->instances; i; i = i->next) {
        if (i->restored && i->has_scalar_slices) clear_snapshot_plan(i);
        for (Instruction *op=i->first;op;op=op->next)
            if (op->native_slice_result) {
                // Keep an unselected provisional result marked until the
                // closed ABI rejection pass. The argument-only graph may
                // already rely on this snapshot being independent; clearing
                // it here would leave a borrowed packet with generic VIEW.
                op->slice_plan=(i->typed_list_result || i->typed_product_lists)?SLICE_COPY:SLICE_LEGACY;
            } else if (op->native_slice_argument_copy) {
                op->slice_plan=i->typed_list_arguments?SLICE_COPY:SLICE_LEGACY;
            }
    }
    if (!scalar_snapshot_platform(p)) return;
    bool aggregate_pointers=snapshot_platform(p),pointers = false;
    for (Instance *i = p->instances; i && !pointers && aggregate_pointers; i = i->next)
        if (i->pointers)
            for (Instruction *op = i->first; op; op = op->next)
                if (op->op == POINTER_VIEW) { pointers = true; break; }
    if (pointers) select_pointer_cells(p);
    // A slice does not need a pointer-taking program to benefit. The
    // same source/def-use proof is independently applied to local scalar
    // owners without projected pointers; one unrelated row/legacy
    // pointer elsewhere cannot suppress this safe layout decision.
    for (Instance *i = p->instances; i; i = i->next) {
        if (i->pointers || !i->has_scalar_slices || i->resources || i->needs_cleanup ||
            i->external_imports || i->external_variant || i->exported) continue;
        bool scoped=false;
        for (Instruction *op=i->first;op;op=op->next)
            if (op->op==ACQUIRE || op->op==ENTER_SCOPE || op->op==EXIT_SCOPE ||
                op->op==SCHED_OPEN || op->op==GROUP_ENTER || op->op==OPEN_NODES) {scoped=true;break;}
        if (scoped) continue;
        if (!cell_sources_stable(i, true, p->proof_budget, false, aggregate_pointers, true) ||
            !scalar_stream_plan_valid(i)) { clear_snapshot_plan(i); continue; }
        for (Instruction *op = i->first; op; op = op->next)
            if (op->slice_plan == SLICE_COPY) {
                op->reasons |= 1u << E_MEMORY;
                i->reason_mask |= op->reasons & ~op->handled;
            }
    }
    if (aggregate_pointers) select_native_row_slices(p);
}

bool reject_unproved_scalar_slice_results(Program *p) {
    bool rejected=false;
    for (Instance *i=p->instances;i;i=i->next) {
        bool fail=false, sources=false, argument_copies=false, product_copies=false, fixed_owners=false;
        for (Instruction *op=i->first;op;op=op->next) {
            fixed_owners |= op->native_fixed_owner;
            if (op->native_slice_result) {
                if (i->typed_product_lists) product_copies=true;
                if ((!i->typed_product_lists && (!i->typed_list_result || !i->typed_list_unique_result)) ||
                    op->slice_plan!=SLICE_COPY) fail=true;
            }
            if (op->native_slice_argument_copy) {
                argument_copies=true;
                if (!i->typed_list_arguments || op->slice_plan!=SLICE_COPY) fail=true;
            }
            if (op->native_slice_call_source) {
                sources=true;
                if (op->slice_plan==SLICE_LEGACY) fail=true;
            }
        }
        if ((argument_copies || product_copies || fixed_owners) && !fail) {
            Storage *layout=unique_list_result_layout(i);
            for (Instruction *op=i->first;op;op=op->next)
                if ((op->native_fixed_owner || op->native_slice_argument_copy ||
                    (product_copies && op->native_slice_result)) &&
                    !unique_list_result_home(layout,op->dst)) fail=true;
            if (fixed_owners && !fail) {
                Storage *old = i->storage;
                i->storage = layout;
                size_t budget = (size_t)p->proof_budget * 16;
                for (Instruction *op = i->first; op && !fail; op = op->next)
                    if (op->native_slice_result && !native_snapshot_move_available(i, op, &budget))
                        fail = true;
                i->storage = old;
            }
            reset_argument_storage(i);
        }
        if (sources && !fail) {
            TextOrigin *groups=allocate((size_t)i->slots*sizeof(*groups));
            for (int j=0;j<i->slots;++j) groups[j].parent=j;
            for (Instruction *op=i->first;op;op=op->next)
                if (cell_source_copy(op)) text_origin_link(groups,op->a,op->dst);
            for (Instruction *op=i->first;op;op=op->next)
                if (op->native_slice_call_source) text_origin_mark(groups,op->a);
            for (Instruction *op=i->first;op;op=op->next)
                if (direct_argument_edge(op) && op->dst && list_result_signature(op->callee) &&
                    text_origin_marked(groups,op->dst) && !op->callee->typed_list_unique_result) fail=true;
        }
        if (!fail) continue;
        if (product_copies) i->typed_product_text=i->typed_product_owned=i->typed_product_lists=0;
        for (Instruction *op=i->first;op;op=op->next)
            op->native_slice_result=op->native_slice_call_source=op->native_slice_argument_copy=false;
        clear_snapshot_plan(i);
        rejected=true;
    }
    return rejected;
}

/* A read-only scalar list assignment may borrow an existing owner instead
 * of retaining it. This first plan deliberately accepts only straight-line,
 * single-definition alias chains. Ownership can move before the first loan;
 * after that the original owner's storage must survive every alias read.
 * All decisions are compiler metadata, never a runtime mode. */
typedef struct {
    int owner, born, end, first_loan, last_loan;
    unsigned width;
    bool alias, blocked, mutation_conflict;
} PackedLoan;

static void packed_loan_use(PackedLoan *loans, int slot, int pc) {
    PackedLoan *loan = &loans[slot];
    if (!loan->alias) return;
    PackedLoan *owner = &loans[loan->owner];
    if (!owner->first_loan) owner->first_loan = pc;
    owner->last_loan = pc;
}

static PackedLoan *scalar_packed_loans(Instance *fn, TextOrigin *groups) {
    bool aliases = false;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->target || op->inactive || op->op == LABEL || op->op == JUMP ||
            op->op == IF_TAG || op->op == IF_REASON || op->tail) return NULL;
        if (op->op == COPY && local_packed_owner(fn->storage[op->a]) &&
            local_packed_owner(fn->storage[op->dst]) && !packed_owner_transfer(op)) aliases = true;
    }
    if (!aliases) return NULL;
    PackedLoan *loans = allocate((size_t)fn->slots * sizeof(*loans));
    for (int j = 1; j <= fn->arguments; ++j)
        if (typed_list_take_argument(fn, j - 1))
            loans[j] = (PackedLoan){.owner = j, .born = 1, .width = typed_list_width(fn, j - 1)};
    bool *attempted = allocate((size_t)fn->slots * sizeof(*attempted));
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == COPY && local_packed_owner(fn->storage[op->a]) &&
            local_packed_owner(fn->storage[op->dst]) && !packed_owner_transfer(op))
            attempted[text_origin_root(groups, op->dst)] = true;
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        bool a = local_packed_owner(fn->storage[op->a]), dst = local_packed_owner(fn->storage[op->dst]);
        if (op->op == DROP) {
            if (dst && !loans[op->dst].alias && !loans[op->dst].end) loans[op->dst].end = pc;
            continue;
        }
        if (op->op == COPY && a && dst && (op->imm & LIST)) {
            if (op->a == op->dst) continue;
            PackedLoan *source = &loans[op->a], *destination = &loans[op->dst];
            if (destination->born || !source->born || source->end) {
                loans[op->dst].blocked = true;
                continue;
            }
            destination->born = pc;
            destination->width = source->width;
            if (source->alias || !packed_owner_transfer(op)) {
                destination->alias = true;
                destination->owner = source->alias ? source->owner : op->a;
                packed_loan_use(loans, op->dst, pc);
            } else {
                destination->owner = op->dst;
                source->end = pc;
            }
            continue;
        }
        if ((op->op == NEW_LIST && dst && !op->c) || (op->native_fixed_owner && dst) ||
            (op->op == CLONE && (a || fn->storage[op->a].borrowed_list) && dst && !op->c) ||
            (op->op == VIEW && op->slice_plan == SLICE_COPY && dst) ||
            (unique_list_result_edge(op) && dst)) {
            if (loans[op->dst].born) {
                loans[op->dst].blocked = true;
                continue;
            }
            if (op->op == CLONE || op->op == VIEW) packed_loan_use(loans, op->a, pc);
            if (unique_list_result_edge(op))
                for (int j = 0; j < instruction_input_slots(op); ++j) packed_loan_use(loans, op->a + j, pc);
            loans[op->dst] = (PackedLoan){.owner = op->dst, .born = pc,
                .width = element_bytes(element(unique_list_result_edge(op) ? op->callee->result : instruction_type(op->imm)))};
            continue;
        }
        int mutated = packed_mutation_list(op);
        if (op->op == APPEND || op->op == SET || op->op == EXTEND) mutated = op->dst;
        if (parallel_output_owner(op)) mutated = parallel_output_owner(op);
        if (mutated && local_packed_owner(fn->storage[mutated])) {
            PackedLoan *loan = &loans[mutated];
            if (loan->alias || !loan->born || loan->end) loans[mutated].blocked = true;
        }
        if (packed_extension(op) && a && loans[op->a].alias) loans[op->a].blocked = true;
        if ((op->op == ITER_BEGIN || op->op == ITER_END || op->op == ITER_LOAD || op->op == ITER_NEXT) &&
            a && loans[op->a].alias) loans[op->a].blocked = true;
        packed_loan_use(loans, op->a, pc);
        if (op->op == STACK_ARGS && fn->storage[op->dst].borrowed_list && op->spreads)
            for (unsigned j = 0; j < stack_count(op->imm) && j < 64; ++j)
                if (op->spreads & (UINT64_C(1) << j)) packed_loan_use(loans, op->a + (int)j, pc);
        if (((borrowed_argument_edge(op) || parallel_output_edge(op) ||
              (op->op == THREAD_START && native_thread_span_packet(op->callee))) && op->callee->typed_arguments) ||
            (native_format_words(op) && fn->storage[op->dst].text_home ==
                (op->imm>>16?TEXT_HOME_STATIC:TEXT_HOME_OWNED)))
            for (int j = 1; j < instruction_input_slots(op); ++j) packed_loan_use(loans, op->a + j, pc);
        packed_loan_use(loans, op->b, pc);
        packed_loan_use(loans, op->c, pc);
    }
    // Check every mutation against the completed interval. A mutation
    // after the last alias read cannot invalidate an earlier loan; using
    // only the final mutation would miss an intervening conflicting write.
    pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        int mutated = packed_mutation_list(op);
        if (op->op == APPEND || op->op == SET || op->op == EXTEND) mutated = op->dst;
        if (parallel_output_owner(op)) mutated = parallel_output_owner(op);
        if (!mutated || !local_packed_owner(fn->storage[mutated])) continue;
        PackedLoan *owner = &loans[mutated];
        if (packed_loan_mutation_conflicts(owner->first_loan, owner->last_loan, pc))
            owner->mutation_conflict = true;
    }
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        PackedLoan *loan = &loans[j];
        if (!loan->alias) continue;
        PackedLoan *owner = &loans[loan->owner];
        if (!loan->width || owner->mutation_conflict ||
            !packed_loan_interval(owner->first_loan, owner->last_loan, owner->born, owner->end, 0))
            loan->blocked = true;
    }
    for (int j = 1; j < fn->slots; ++j)
        if (attempted[text_origin_root(groups, j)] && loans[j].blocked)
            groups[j].blocked = true;
    return loans;
}

/* A scalar alias can feed a new owner directly as a span. If the
 * clone's destination has an incompatible layout, keep the alias's
 * entire producer group on the existing representation instead. Carry
 * that rejection backwards through clone dependencies in linear time. */
static void close_clone_alias_layouts(Instance *fn, TextOrigin *groups, PackedLoan *loans) {
    if (!loans) return;
    size_t count = 0, slots = (size_t)fn->slots;
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == CLONE && loans[op->a].alias) ++count;
    if (!count) return;
    int *heads = allocate(slots * sizeof(*heads)), *queue = allocate(slots * sizeof(*queue));
    SliceEdge *edges = allocate((count + 1) * sizeof(*edges));
    size_t used = 0, begin = 0, end = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op != CLONE || !loans[op->a].alias) continue;
        int source = text_origin_root(groups, op->a), destination = text_origin_root(groups, op->dst);
        if (source == destination) continue;
        edges[++used] = (SliceEdge){source, heads[destination]};
        heads[destination] = (int)used;
    }
    for (int j = 1; j < fn->slots; ++j)
        if (groups[j].parent == j && !text_origin_whole(groups, j)) {
            groups[j].blocked = true;
            queue[end++] = j;
        }
    while (begin < end) {
        int j = queue[begin++];
        for (int k = heads[j]; k; k = edges[k].next) {
            int source = edges[k].destination;
            if (groups[source].blocked) continue;
            groups[source].blocked = true;
            queue[end++] = source;
        }
    }
}

static void unique_scalar_list_homes(Instance *fn, Range *ranges, bool dry) {
    bool thread_sources = thread_span_source_frame(fn);
    if (((fn->needs_cleanup || fn->resources) && !thread_sources) ||
        (fn->pointers && !fn->native_cell_pointers) || fn->has_handlers) return;
    bool any = fn->typed_list_take_arguments != 0;
    for (int j = fn->arguments + 1; j < fn->slots; ++j) any |= local_packed_owner(fn->storage[j]);
    if (!any || (!dry && native_frame(fn) != FULL_FRAME)) return;
    for (Instruction *op = fn->first; op; op = op->next)
        if ((op->pins && !(fn->has_scalar_slices && fn->pin_slots)) ||
            ((op->resource || op->op == ACQUIRE) && !(thread_sources && op->resource && op->resource->record->worker)) ||
            op->op == ENTER_SCOPE || op->op == EXIT_SCOPE || op->op == SCHED_OPEN ||
            op->op == GROUP_ENTER || op->op == OPEN_NODES) return;
    TextOrigin local[32], *groups = local;
    size_t size = (size_t)fn->slots * sizeof(*groups);
    if (fn->slots > 32) groups = allocate(size);
    else memset(groups, 0, size);
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == COPY && local_packed_owner(fn->storage[op->a]) && local_packed_owner(fn->storage[op->dst]))
            text_origin_link(groups, op->a, op->dst);
    for (int j = 1; j <= fn->arguments; ++j)
        if (typed_list_take_argument(fn, j - 1))
            groups[j].defined = groups[j].whole = true;
    PackedLoan *loans = scalar_packed_loans(fn, groups);
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        bool a = local_packed_owner(fn->storage[op->a]), dst = local_packed_owner(fn->storage[op->dst]);
        if (op->op == COPY && a && dst && (op->imm & LIST)) {
            groups[op->dst].defined = true;
            if (!packed_owner_transfer(op) && (!loans || !loans[op->dst].alias))
                groups[op->dst].blocked = true;
            continue;
        }
        if (op->op == COPY && (op->cell_read_alias || ranges[op->dst].list_projection) &&
            a && fn->storage[op->dst].borrowed_list) continue;
        if (op->op == FINISH && fn->typed_product_lists && op->a) continue;
        if (op->op == FINISH && a && fn->typed_list_unique_result) continue;
        if (op->op == THREAD_JOIN && native_thread_list_result(op->callee) && dst) {
            groups[op->dst].defined = groups[op->dst].whole = true;
            continue;
        }
        if (op->op == THREAD_START && native_thread_span_packet(op->callee)) {
            // This is a synchronous read/copy of the caller span, not
            // transfer of the caller's allocation into another heap.
            for (int j = 0; j < instruction_input_slots(op); ++j)
                if (!typed_list_argument(op->callee, j)) fixed_block_range(groups, fn->slots, op->a + j, 1);
            fixed_block_range(groups, fn->slots, op->dst, instruction_output_slots(op));
            fixed_block_range(groups, fn->slots, op->b, op->b ? 3 : 1);
            fixed_block_range(groups, fn->slots, op->c, 1);
            continue;
        }
        if (op->op == VIEW && op->slice_plan == SLICE_BORROW && a && fn->storage[op->dst].borrowed_list) continue;
        if ((op->op == NEW_LIST && dst && !op->c) || (op->native_fixed_owner && dst) ||
            (op->op == CLONE && (a || fn->storage[op->a].borrowed_list) && dst && !op->c) ||
            (op->op == TABLE_COLLECT && dst && native_table_operation(fn->storage, op)) ||
            (op->op == VIEW && op->slice_plan == SLICE_COPY && dst)) {
            groups[op->dst].defined = groups[op->dst].whole = true;
            continue;
        }
        Type type = instruction_type(op->imm);
        bool plain = scalar_list_type(type);
        bool read = op->op == LENGTH || op->op == CHECK_INDEX || op->op == PREFETCH ||
                    op->op == ITER_BEGIN || op->op == ITER_END || op->op == ITER_LOAD || op->op == ITER_NEXT ||
                    op->op == GET || op->op == PRINT || op->op == FIND || op->op == COUNT ||
                    op->op == REDUCE || op->op == COMPARE || (op->op == POINTER_VIEW && op->native_cell) ||
                    (native_format_words(op) && fn->storage[op->dst].text_home ==
                        (op->imm>>16?TEXT_HOME_STATIC:TEXT_HOME_OWNED));
        int nested_store = nested_list_store_operand(op);
        if (nested_store && native_nested_list_home(fn->storage[op->dst]) &&
            local_packed_owner(fn->storage[nested_store])) continue;
        if (parallel_output_owner(op)) continue;
        bool mutation = plain && !op->c && ((op->native && (op->op == APPEND || op->op == SET)) ||
                        packed_mutation_list(op) || parallel_output_edge(op));
        bool extension = packed_extension(op) && dst &&
            (a || fn->storage[op->a].borrowed_list || fn->storage[op->a].fixed_array);
        if ((read && !dst) || mutation || extension) continue;
        if (op->op == STACK_ARGS && plain && fn->storage[op->dst].borrowed_list && !op->contract) {
            // A native rest pack copies each spread's cells into its
            // own frame extent. It never retains or moves the source.
            for (unsigned j = 0; j < stack_count(op->imm); ++j)
                if (local_packed_owner(fn->storage[op->a + (int)j]) &&
                    (j >= 64 || !(op->spreads & (UINT64_C(1) << j))))
                    groups[op->a + (int)j].blocked = true;
            continue;
        }
        if (borrowed_argument_edge(op) && op->callee->typed_arguments) {
            if (product_result_call(op)) {
                for (int j = 0; j < op->callee->results; ++j) {
                    if (op->callee->typed_product_lists & (UINT64_C(1) << j))
                        groups[op->dst + j].defined = groups[op->dst + j].whole = true;
                    else fixed_block_range(groups, fn->slots, op->dst + j, 1);
                }
            } else if (dst && unique_list_result_edge(op))
                groups[op->dst].defined = groups[op->dst].whole = true;
            else fixed_block_range(groups, fn->slots, op->dst, instruction_output_slots(op));
            for (int j = 0; j < instruction_input_slots(op); ++j)
                if (local_packed_owner(fn->storage[op->a + j]) && !typed_list_argument(op->callee, j))
                    groups[op->a + j].blocked = true;
            if (op->b && local_packed_owner(fn->storage[op->b])) groups[op->b].blocked = true;
            if (op->c && local_packed_owner(fn->storage[op->c])) groups[op->c].blocked = true;
            continue;
        }
        int second = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                     op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        fixed_block_range(groups, fn->slots, op->dst, instruction_output_slots(op));
        fixed_block_range(groups, fn->slots, op->a, instruction_input_slots(op));
        fixed_block_range(groups, fn->slots, op->b, second);
        fixed_block_range(groups, fn->slots, op->c, third);
    }
    text_origin_finish(groups, fn->slots);
    close_clone_alias_layouts(fn, groups, loans);
    for (int j = fn->typed_list_take_arguments ? 1 : fn->arguments + 1; j < fn->slots; ++j)
        if (local_packed_owner(fn->storage[j]) && text_origin_whole(groups, j)) {
            if (loans && loans[j].alias) borrowed_list_layout(&fn->storage[j], loans[j].width);
            else fn->storage[j].unique_owner = true;
        }
}

static bool local_whole_owner(Instance *fn, int slot) {
    return slot > fn->arguments && fn->storage[slot].text_home == TEXT_HOME_OWNED;
}

static bool unique_text_producer(Instance *fn, Instruction *op) {
    return op->op == INPUT || typed_scalar_format(op) ||
           (native_format_words(op) && !(op->imm >> 16)) ||
           whole_join_parts(fn, op) || whole_text_operation(fn, op) || native_text_transform(fn, op) ||
           native_replace(fn, op) || native_repeat(fn, op);
}

static bool whole_text_read(Instance *fn, Instruction *op) {
    return native_trial_text_read(op) || op->op == LENGTH || op->op == PRINT || op->op == PARSE_INT ||
           (op->op == COUNT && !op->b && string(instruction_type(op->imm))) ||
           (op->native && text_read_shape(op)) || text_predicate_shape(fn, op);
}

static void whole_text_borrow_homes(Instance *fn) {
    if (!fn->whole_text_borrows && !fn->worker_borrowed_text_slots) return;
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        if (!(fn->whole_text_borrows && fn->whole_text_borrows[j]) &&
            !(fn->worker_borrowed_text_slots && fn->worker_borrowed_text_slots[j])) continue;
        if (fn->storage[j].text_home != TEXT_HOME_OWNED) fatal("whole-text borrow escaped its header layout");
        fn->storage[j].text_home = TEXT_HOME_BORROWED_HEADER;
    }
}

static void unique_view_list_homes(Instance *fn) {
    if (fn->needs_cleanup || fn->resources || fn->pointers || fn->has_handlers) return;
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->pins || op->resource || op->op == ACQUIRE || op->op == ENTER_SCOPE || op->op == EXIT_SCOPE ||
            op->op == SCHED_OPEN || op->op == GROUP_ENTER || op->op == OPEN_NODES) return;
    bool any = false;
    for (int j = fn->arguments + 1; j < fn->slots; ++j)
        any |= fn->storage[j].view_list_home && fn->storage[j].view_list_borrowed_source;
    if (!any || native_frame(fn) != FULL_FRAME) return;
    TextOrigin local_groups[32], *groups = local_groups;
    size_t slots = (size_t)fn->slots;
    if (slots > 32) groups = allocate(slots * sizeof(*groups));
    else memset(groups, 0, slots * sizeof(*groups));
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if (view_list_copy(fn, op) && fn->storage[op->dst].view_list_home)
            text_origin_link(groups, op->a, op->dst);
    for (Instruction *op = fn->first; op; op = op->next) {
        if (!view_list_copy(fn, op) || !fn->storage[op->dst].view_list_home || op->a == op->dst) continue;
        Instruction *drop = op->next;
        if (!drop || drop->op != DROP || drop->dst != op->a || op->native ||
            op->profile != drop->profile || op->target || drop->target || op->reasons || drop->reasons ||
            op->inactive || drop->inactive || op->pins || drop->pins || !owned_type(op->imm))
            groups[text_origin_root(groups, op->dst)].blocked = true;
    }
    LocalTextLoan local_loans[32], *loans = local_loans;
    if (slots > 32) loans = allocate(slots * sizeof(*loans));
    else memset(loans, 0, slots * sizeof(*loans));
    int operations = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++operations;
        if ((!view_list_producer(fn, op) && !piece_result_call(op)) || !fn->storage[op->dst].view_list_home) continue;
        LocalTextLoan *loan = &loans[text_origin_root(groups, op->dst)];
        if (loan->owner) loan->blocked = true;
        loan->owner = op->dst;
        loan->write = operations;
    }
    int local_rewind[128], *rewind = local_rewind;
    size_t rewind_bytes = ((size_t)operations + 1) * sizeof(*rewind);
    if (operations >= 128) rewind = allocate(rewind_bytes);
    else memset(rewind, 0, rewind_bytes);
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->target && op->op != LABEL && op->target->position < (size_t)pc)
            rewind[op->target->position] = pc;
        if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        if (op->op == DROP) {
            if (fn->storage[op->dst].view_list_home) {
                LocalTextLoan *loan = &loans[text_origin_root(groups, op->dst)];
                if (loan->owner == op->dst && !loan->drop) loan->drop = pc;
            }
            continue;
        }
        if (op->dst && fn->storage[op->dst].view_list_home) {
            LocalTextLoan *loan = &loans[text_origin_root(groups, op->dst)];
            if (loan->owner == op->dst && loan->write != pc) loan->blocked = true;
        }
        if (op->a && fn->storage[op->a].view_list_home) {
            LocalTextLoan *loan = &loans[text_origin_root(groups, op->a)];
            if (!loan->first) loan->first = pc;
            loan->last = pc;
        }
    }
    text_loan_rewinds(rewind, operations);
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        Storage *slot = &fn->storage[j];
        if (!slot->view_list_home || !slot->view_list_borrowed_source) continue;
        int root = text_origin_root(groups, j);
        LocalTextLoan *loan = &loans[root];
        if (!loan->blocked && loan->owner &&
            text_loan_interval(loan->first, loan->last, loan->write, loan->drop,
                               rewind[loan->write], rewind[loan->last])) {
            if (loan->owner == j) slot->view_list_unique = true;
            else slot->view_list_alias = true;
        } else if (!groups[root].blocked) slot->view_list_unique = true;
    }
}

static void view_list_spans(Instance *fn, Range *ranges) {
    bool any = false;
    int operations = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++operations;
        if (view_span_get(fn, op) || ((op->op == STRING_OP || piece_result_call(op)) &&
                                     fn->storage[op->dst].view_list_home)) any = true;
    }
    if (!any) return;
    size_t slots = (size_t)fn->slots;
    TextOrigin local_groups[32], *groups = local_groups;
    LocalTextLoan local_loans[32], local_owners[32], local_lists[32];
    LocalTextLoan *loans = local_loans, *owners = local_owners, *lists = local_lists;
    unsigned char local_widths[32], local_list_kinds[32], local_sources[32], local_safe[32];
    unsigned char *widths = local_widths, *list_kinds = local_list_kinds, *sources = local_sources, *safe = local_safe;
    int local_roots[32], local_anchors[32], local_view_roots[32];
    int *roots = local_roots, *anchors = local_anchors, *view_roots = local_view_roots;
    int local_rewind[128], *rewind = local_rewind;
    if (slots > 32) {
        groups = allocate(slots * sizeof(*groups));
        loans = allocate(slots * sizeof(*loans));
        owners = allocate(slots * sizeof(*owners));
        lists = allocate(slots * sizeof(*lists));
        widths = allocate(slots);
        list_kinds = allocate(slots);
        sources = allocate(slots);
        safe = allocate(slots);
        roots = allocate(slots * sizeof(*roots));
        anchors = allocate(slots * sizeof(*anchors));
        view_roots = allocate(slots * sizeof(*view_roots));
    } else {
        memset(groups, 0, slots * sizeof(*groups));
        memset(loans, 0, slots * sizeof(*loans));
        memset(owners, 0, slots * sizeof(*owners));
        memset(lists, 0, slots * sizeof(*lists));
        memset(widths, 0, slots);
        memset(list_kinds, 0, slots);
        memset(sources, 0, slots);
        memset(safe, 0, slots);
        memset(roots, 0, slots * sizeof(*roots));
        memset(anchors, 0, slots * sizeof(*anchors));
        memset(view_roots, 0, slots * sizeof(*view_roots));
    }
    view_list_source_kinds(fn, ranges, list_kinds, roots, anchors);
    size_t rewind_bytes = ((size_t)operations + 1) * sizeof(*rewind);
    if (operations >= 128) rewind = allocate(rewind_bytes);
    else memset(rewind, 0, rewind_bytes);
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if (view_span_copy(fn, op)) text_origin_link(groups, op->dst, op->a);
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->target && op->op != LABEL && op->target->position < (size_t)pc)
            rewind[op->target->position] = pc;
        if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        if (op->op == DROP) {
            if ((fn->storage[op->dst].view_list_home || fn->storage[op->dst].text_home == TEXT_HOME_OWNED) &&
                !owners[op->dst].drop) owners[op->dst].drop = pc;
            continue;
        }
        if (op->dst) for (int j = 0; j < instruction_output_slots(op); ++j) {
            int slot = op->dst + j;
            if (fn->storage[slot].view_list_home || fn->storage[slot].text_home == TEXT_HOME_OWNED) {
                LocalTextLoan *owner = &owners[slot];
                if (owner->write) owner->blocked = true;
                owner->write = pc;
            }
            if (roots[slot]) {
                LocalTextLoan *loan = &lists[roots[slot]];
                if (!loan->first) loan->first = pc;
                loan->last = pc;
            }
        }
        if (roots[op->a]) lists[roots[op->a]].last = pc;
        if (roots[op->b]) lists[roots[op->b]].last = pc;
        if (roots[op->c]) lists[roots[op->c]].last = pc;
        if (view_span_get(fn, op)) {
            int root = text_origin_root(groups, op->dst);
            LocalTextLoan *loan = &loans[root];
            if (loan->owner && loan->owner != op->a) loan->blocked = true;
            loan->owner = op->a;
            unsigned width = text_width(element(instruction_type(op->imm)));
            if (widths[root] && widths[root] != width) groups[root].blocked = true;
            widths[root] = (unsigned char)width;
            sources[root] |= list_kinds[op->a];
            if (!view_roots[root]) view_roots[root] = roots[op->a];
            else if (view_roots[root] != roots[op->a]) view_roots[root] = -1;
            groups[op->dst].defined = groups[op->dst].whole = true;
            view_span_use(groups, loans, op->dst, pc);
            fixed_block_range(groups, fn->slots, op->a, 1);
            fixed_block_range(groups, fn->slots, op->b, 1);
            continue;
        }
        if (view_span_copy(fn, op)) {
            groups[op->dst].defined = true;
            view_span_use(groups, loans, op->dst, pc);
            continue;
        }
        int second = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                     op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        fixed_block_range(groups, fn->slots, op->dst, instruction_output_slots(op));
        TextKernel kernel = text_kernel(op), wide_kernel = wide_text_kernel(op);
        bool predicate = kernel >= TEXT_FIND && kernel <= TEXT_AFFIX && !op->native && op->a && op->b && !op->c;
        bool wide_predicate = wide_kernel >= TEXT_FIND && wide_kernel <= TEXT_AFFIX && !op->native &&
                              op->a && op->b && !op->c;
        bool read = (op->op == LENGTH && op->native) ||
                    (op->native && text_read_shape(op)) ||
                    (op->op == PRINT && string((Type)op->imm) && !op->b && !op->c) ||
                    (op->op == COUNT && op->native && !op->b && byte_string(instruction_type(op->imm))) ||
                    (op->op == PARSE_INT && !op->b && !op->c) ||
                    (native_text_transform(fn, op) && fn->storage[op->dst].text_home == TEXT_HOME_OWNED);
        if ((read || predicate || (wide_predicate && fn->storage[op->b].text_home)) && instruction_input_slots(op) == 1)
            view_span_use(groups, loans, op->a, pc);
        else fixed_block_range(groups, fn->slots, op->a, instruction_input_slots(op));
        if ((predicate || (wide_predicate && fn->storage[op->a].text_home)) && second == 1)
            view_span_use(groups, loans, op->b, pc);
        else fixed_block_range(groups, fn->slots, op->b, second);
        fixed_block_range(groups, fn->slots, op->c, third);
    }
    for (int j = 1; j < fn->slots; ++j)
        if (j <= fn->arguments || ranges[j].group || ranges[j].scalar || ranges[j].compact_word ||
            fn->storage[j].text_home || compact_list_storage(&fn->storage[j]) ||
            fn->storage[j].view_list_home || fn->storage[j].fixed_array)
            groups[j].blocked = true;
    text_origin_finish(groups, fn->slots);
    text_loan_rewinds(rewind, operations);
    for (Instruction *op = fn->first; op; op = op->next) {
        if (!roots[op->a]) continue;
        if (op->op == STRING_OP && (op->imm & 255) == JOIN && fn->storage[op->dst].text_home != TEXT_HOME_OWNED)
            lists[roots[op->a]].blocked = true;
        if (op->op != GET) continue;
        int list = roots[op->a];
        LocalTextLoan *loan = &lists[list];
        if (!view_span_get(fn, op)) {
            loan->blocked = true;
            continue;
        }
        int root = text_origin_root(groups, op->dst);
        if (!text_origin_whole(groups, op->dst) || view_roots[root] != list) loan->blocked = true;
        else if (loans[root].last > loan->last) loan->last = loans[root].last;
    }
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        if (roots[j] != j || lists[j].blocked) continue;
        if (list_kinds[j] && !(list_kinds[j] & ~(VIEW_LIST_STATIC_SOURCE | VIEW_LIST_BORROWED_SPAN_SOURCE))) {
            safe[j] = true;
            continue;
        }
        if (list_kinds[j] != VIEW_LIST_OWNED_SOURCE || anchors[j] <= 0) continue;
        LocalTextLoan *loan = &lists[j], *owner = &owners[anchors[j]];
        safe[j] = !loan->blocked && !owner->blocked &&
                  text_loan_interval(loan->first, loan->last, owner->write, owner->drop,
                                     rewind[owner->write], rewind[loan->last]);
    }
    for (int j = fn->arguments + 1; j < fn->slots; ++j)
        if (roots[j] && safe[roots[j]]) fn->storage[j].view_list_borrowed_source = true;
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        if (!text_origin_whole(groups, j)) continue;
        int root = text_origin_root(groups, j);
        LocalTextLoan *loan = &loans[root];
        if (!loan->owner) continue;
        LocalTextLoan *owner = &owners[loan->owner];
        bool borrowed = !loan->blocked && !owner->blocked &&
                        text_loan_interval(loan->first, loan->last, owner->write, owner->drop,
                                           rewind[owner->write], rewind[loan->last]);
        if (borrowed || sources[root] == VIEW_LIST_STATIC_SOURCE || (view_roots[root] > 0 && safe[view_roots[root]]))
            fn->storage[j].text_home = TEXT_HOME_SPAN;
        else continue;
        fn->storage[j].text_wide = widths[root] == 2;
        ranges[j].pinned = true;
    }
}

typedef struct {
    Instruction *definition;
    unsigned definitions, uses;
    int position, first, last;
    bool other_reads, alias;
} HeaderUse;

static void header_use_range(HeaderUse *uses, int slots, int first, int count, bool read_only, int pc) {
    if (!first) return;
    for (int j = first; j < slots && j - first < count; ++j) {
        if (!uses[j].uses) uses[j].first = pc;
        ++uses[j].uses;
        uses[j].last = pc;
        uses[j].other_reads |= !read_only;
    }
}

static bool header_list_copy(Instance *fn, Instruction *op) {
    return op->op == COPY && native_header_list_type(op->imm) && value_slots(op->imm) == 1 &&
           op->a > fn->arguments && op->dst > fn->arguments && !op->b && !op->c &&
           !op->target && !op->reasons;
}

static bool header_list_clone(Instance *fn, Instruction *op) {
    return op->op == CLONE && native_header_list_type((Type)op->imm) &&
           op->a > fn->arguments && op->dst > fn->arguments && op->a != op->dst &&
           !op->b && !op->c && !op->inactive && !op->pins;
}

enum { HEADER_DYNAMIC = 1, HEADER_STATIC = 2 };

static unsigned header_store_source(Instance *fn, const HeaderUse *uses, Instruction *op) {
    bool append = op->op == APPEND && op->owned_text_elements && !op->b;
    bool set = op->op == SET && native_header_list_type(instruction_type(op->imm)) && op->b;
    bool insert = op->op == INSERT && native_header_list_type(instruction_type(op->imm)) && op->a && op->b;
    int source = insert ? op->b : op->a;
    if ((!append && !set && !insert) || source <= fn->arguments || op->c ||
        op->inactive || op->pins || path_indices(op)) return false;
    Instruction *drop = op->next;
    if (!drop || drop->op != DROP || drop->dst != source || drop->target || drop->pins ||
        drop->inactive || drop->profile != op->profile) return false;
    const HeaderUse *u = uses + source;
    if (u->definitions != 1 || u->uses != 1) return false;
    Instruction *from = u->definition;
    if (from->inactive) return 0;
    if (from->op == TEXT || from->op == TEXT16) return HEADER_STATIC;
    return (typed_scalar_format(from) || native_replace(fn, from) ||
            (from->op == INPUT && !from->a && !from->b && !from->c)) ? HEADER_DYNAMIC : 0;
}

static bool header_index_shape(Instance *fn, Instruction *op) {
    return op->op == GET && op->a > fn->arguments && op->a < fn->slots &&
        op->dst > fn->arguments && op->dst < fn->slots && op->b > 0 && op->b < fn->slots &&
        !op->c && !path_indices(op) && native_header_list_type(instruction_type(op->imm));
}

static bool header_take_shape(Instance *fn, Instruction *op) {
    return (op->op == POP || op->op == REMOVE) && op->a > fn->arguments && op->a < fn->slots &&
        op->dst > fn->arguments && op->dst < fn->slots && !op->c && !path_indices(op) &&
        (op->op == POP ? !op->b : op->b > 0 && op->b < fn->slots) &&
        native_header_list_type(instruction_type(op->imm));
}

static bool header_text_copy(Instance *fn, Instruction *op) {
    return op->op == COPY && text_alias_shape(op) && !text_view_type((Type)op->imm) &&
        op->dst > fn->arguments && op->dst < fn->slots &&
        op->a > fn->arguments && op->a < fn->slots && !op->inactive && !op->pins;
}

static void header_read_plans(Instance *fn, const HeaderUse *uses, TextOrigin *texts, LocalTextLoan *loans) {
    for (int j = 1; j < fn->slots; ++j) {
        LocalTextLoan *loan = &loans[text_origin_root(texts, j)];
        if (j <= fn->arguments || uses[j].definitions != 1 || uses[j].other_reads) {
            loan->blocked = true;
            continue;
        }
        Instruction *definition = uses[j].definition;
        if (header_index_shape(fn, definition) || header_take_shape(fn, definition)) {
            if (loan->owner) loan->blocked = true;
            loan->owner = j;
            loan->write = uses[j].position;
        } else if (!header_text_copy(fn, definition)) loan->blocked = true;
        if (loan->last < uses[j].last) loan->last = uses[j].last;
    }
    for (int j = 1; j < fn->slots; ++j) {
        LocalTextLoan *loan = &loans[text_origin_root(texts, j)];
        if (loan->blocked || !loan->owner) continue;
        int parent = j == loan->owner ? 0 : uses[uses[j].definition->a].position;
        if (!header_read_alias_order(loan->write, uses[j].position, parent, uses[j].first, uses[j].last) ||
            (j != loan->owner && header_take_shape(fn, uses[loan->owner].definition) &&
             !packed_owner_transfer(uses[j].definition)))
            loan->blocked = true;
    }
}

/* A removed header is a new unique owner of the same allocation.
 * Permit a live element loan across removal only if the actual selected
 * owner and its last-use moves remain live until the loan's final read.
 * The ordinary outer-owner interval check proves the other possibility. */
static bool header_removed_owner_alive(Instance *fn, TextOrigin *texts,
                                       const LocalTextLoan *loans, Instruction *remove,
                                       int pc, int last) {
    if (!header_take_shape(fn, remove)) return false;
    int owner = remove->dst, root = text_origin_root(texts, owner);
    const LocalTextLoan *loan = &loans[root];
    if (loan->blocked || loan->owner != owner) return false;
    for (Instruction *op = remove->next; op && pc < last; op = op->next) {
        ++pc;
        if (op->op == LABEL || op->op == JUMP || op->op == IF_TRUE || op->op == IF_FALSE ||
            op->op == IF_COMPARE || op->op == IF_TAG || op->op == IF_REASON) return false;
        if (op->op == COPY && op->a == owner && op->dst != owner &&
            text_origin_root(texts, op->dst) == root && packed_owner_transfer(op)) {
            owner = op->dst;
            continue;
        }
        if (op->dst && owner >= op->dst && owner - op->dst < instruction_output_slots(op))
            return false;
    }
    return pc >= last;
}

/* Single-definition integer indices, including copies introduced by
 * argument lowering, can establish that removal selects the borrowed
 * cell. Do not equate relative and absolute positions. */
static bool header_index_constant(const HeaderUse *uses, int slots, int slot,
                                  int before, uint64_t *value) {
    for (int steps = 0; steps < slots && slot > 0 && slot < slots; ++steps) {
        const HeaderUse *use = &uses[slot];
        if (use->definitions != 1 || use->position >= before) return false;
        Instruction *op = use->definition;
        if (op->op == CONSTANT) {
            *value = op->imm;
            return true;
        }
        if (op->op != COPY || !integer(op->imm) || op->a == slot) return false;
        before = use->position;
        slot = op->a;
    }
    return false;
}

static int header_absolute_index(Instance *fn, const HeaderUse *uses, Instruction *op,
                                 int slot, int pc) {
    uint64_t value;
    return !(op->imm & RELATIVE) && header_index_constant(uses, fn->slots, slot, pc, &value) &&
           value <= MAX_LENGTH ? (int)value : -1;
}

static bool header_same_position(Instance *fn, const HeaderUse *uses, Instruction *get,
                                 Instruction *remove, int read_pc, int remove_pc) {
    if (remove->op != REMOVE || ((get->imm ^ remove->imm) & RELATIVE)) return false;
    int first = get->b, second = remove->b;
    if (first == second && (!uses[first].definitions ||
        (uses[first].definitions == 1 && uses[first].position < read_pc))) return true;
    int left = header_absolute_index(fn, uses, get, first, read_pc);
    return left >= 0 && left == header_absolute_index(fn, uses, remove, second, remove_pc);
}

static bool header_index_read(Instance *fn, const HeaderUse *uses, TextOrigin *groups, TextOrigin *texts,
                              const LocalTextLoan *loans, Instruction *get, TextDropPlan *drops, int *ends,
                              const unsigned char *kinds) {
    if (!texts || !header_index_shape(fn, get)) return false;
    const LocalTextLoan *loan = &loans[text_origin_root(texts, get->dst)];
    if (loan->blocked || loan->owner != get->dst || loan->last <= loan->write) return false;
    int root = text_origin_root(groups, get->a);
    int index = header_absolute_index(fn, uses, get, get->b, loan->write);
    int pc = loan->write;
    bool same_symbolic = true;
    Instruction *deferred = NULL, *after = NULL;
    for (Instruction *op = get->next; op && pc < loan->last; op = op->next) {
        ++pc;
        if (op->op == LABEL || op->op == JUMP || op->op == IF_TRUE || op->op == IF_FALSE ||
            op->op == IF_COMPARE || op->op == IF_TAG || op->op == IF_REASON) return false;
        if (deferred) {
            if (op->target || op->resource || op->pins || op->tail || op->profile != deferred->profile ||
                (op->op != PRINT && op->op != DROP && op->op != CONSTANT && op->op != TEXT &&
                 op->op != TEXT16 && op->op != LENGTH && !text_predicate_shape(fn, op) &&
                 !(op->op == COPY && integer(op->imm)) &&
                 !(op->op >= KEEP_ALIVE && op->op <= END_BINDING)))
                return false;
            if (op->op < KEEP_ALIVE &&
                ((op->a && text_origin_root(groups, op->a) == root) ||
                 (op->b && text_origin_root(groups, op->b) == root)))
                return false;
            after = op;
        }
        if (drops && op->op == DROP && op->dst == get->a && !op->target && !op->inactive &&
            !op->pins && !op->resource && !op->tail && !deferred) {
            if (kinds[root] == HEADER_STATIC) continue;
            deferred = op;
            continue;
        }
        bool removal = op->op == POP || op->op == REMOVE;
        if (removal && text_origin_root(groups, op->a) == root) {
            if (!header_take_shape(fn, op)) return false;
            int removed = op->op == REMOVE ? header_absolute_index(fn, uses, op, op->b, pc) : -1;
            if (list_loan_survives_store(index, removed)) {
                index = list_loan_after_distinct_remove(index, removed);
            } else {
                if (!header_removed_owner_alive(fn, texts, loans, op, pc, loan->last)) return false;
                if ((index >= 0 && index == removed) ||
                    (same_symbolic && header_same_position(fn, uses, get, op, loan->write, pc)))
                    return true;
                index = -1;
            }
            same_symbolic = false;
        }
        if (op->dst && text_origin_root(groups, op->dst) == root &&
            !op->c && !op->contract && !path_indices(op) && native_header_list_type(instruction_type(op->imm))) {
            // The borrowed header points to the independently allocated
            // string, not to the movable cell in the backing packet.
            if (op->op == APPEND) {
                if (get->imm & RELATIVE) same_symbolic = false;
                continue;
            }
            if (op->op == INSERT) {
                int inserted = header_absolute_index(fn, uses, op, op->a, pc);
                index = list_loan_after_insert(index, inserted);
                same_symbolic = false;
                continue;
            }
            if (op->op == REVERSE || op->op == SORT) {
                index = -1;
                same_symbolic = false;
                continue;
            }
            if (op->op == SET) {
                int written = header_absolute_index(fn, uses, op, op->b, pc);
                if (list_loan_survives_store(index, written)) continue;
                return false;
            }
        }
        for (int j = op->dst; j && j < fn->slots && j - op->dst < instruction_output_slots(op); ++j)
            if (text_origin_root(groups, j) == root) return false;
    }
    if (pc < loan->last) return false;
    if (deferred) {
        if (!after || (drops[get->a].drop && drops[get->a].drop != deferred)) return false;
        if (ends[get->a] < loan->last) {
            drops[get->a] = (TextDropPlan){.drop = deferred, .after = after};
            ends[get->a] = loan->last;
        }
    }
    return true;
}

static bool header_take_result(Instance *fn, TextOrigin *texts, const LocalTextLoan *loans, Instruction *op) {
    if (!texts || !header_take_shape(fn, op)) return false;
    const LocalTextLoan *loan = &loans[text_origin_root(texts, op->dst)];
    return !loan->blocked && loan->owner == op->dst;
}

static bool header_list_join(const HeaderUse *uses, Instruction *op) {
    if (op->op != STRING_OP || (op->imm & 255) != JOIN || !op->a || !op->b || !op->dst || op->c ||
        path_indices(op) || op->inactive || op->pins) return false;
    const HeaderUse *separator = uses + op->b, *result = uses + op->dst;
    return separator->definitions == 1 && separator->uses == 1 &&
        (separator->definition->op == TEXT || separator->definition->op == TEXT16) &&
        !separator->definition->inactive && result->definitions == 1 && !result->other_reads;
}

/* A print/read snapshot may borrow the list's packet until its final
 * read. A transfer, list mutation or control-flow edge in that interval
 * invalidates this local proof. The borrowed slot has no cleanup. */
static bool header_read_alias(Instance *fn, const HeaderUse *uses, Instruction *copy) {
    if (copy->a >= fn->slots || copy->dst >= fn->slots) return false;
    const HeaderUse *alias = uses + copy->dst, *owner = uses + copy->a;
    if (alias->definitions != 1 || !alias->uses || alias->other_reads ||
        copy->a == copy->dst || copy->inactive || copy->pins ||
        (owner->definitions == 1 && owner->definition->op == COPY && !packed_owner_transfer(owner->definition)))
        return false;
    int pc = alias->position;
    for (Instruction *op = copy->next; op && pc < alias->last; op = op->next) {
        ++pc;
        if (op->op == LABEL || op->op == JUMP || op->op == IF_TRUE || op->op == IF_FALSE ||
            op->op == IF_COMPARE || op->op == IF_TAG || op->op == IF_REASON) return false;
        int count = instruction_output_slots(op);
        int changed = op->op == POP || op->op == REMOVE ? op->a : packed_mutation_list(op);
        if (changed == copy->a ||
            (op->dst && copy->a >= op->dst && copy->a - op->dst < count)) return false;
    }
    return true;
}

/* Native owning text cells may be selected only when all construction,
 * transfers and reads use the same physical home. No per-cell ownership
 * discriminator is introduced. Initially fresh direct text temporaries are
 * consumed, and only native length and nonescaping native join reads are
 * accepted. Other groups are left unchanged until their lifetime plan exists. */
static bool header_list_homes(Instance *fn, Range *ranges) {
    bool outcome = fn->outcome_header_slots != NULL;
    if (!outcome && (fn->needs_cleanup || fn->resources || fn->pointers || fn->has_handlers ||
        fn->tail_slots || fn->tail_loop)) return false;
    bool any = outcome, indexed = false;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (!outcome && (op->resource || op->tail || op->pins || op->op == ACQUIRE || op->op == ENTER_SCOPE ||
            op->op == EXIT_SCOPE || op->op == GROUP_ENTER || op->op == SCHED_OPEN ||
            op->op == UNWIND_DUTIES || op->op == OPEN_NODES)) return false;
        any |= op->op == NEW_LIST && op->owned_text_elements && op->dst > fn->arguments;
        indexed |= header_index_shape(fn, op) || header_take_shape(fn, op);
    }
    if (!any) return false;
    HeaderUse local_uses[32], *uses = local_uses;
    TextOrigin local_groups[32], *groups = local_groups, local_texts[32], *texts = NULL;
    LocalTextLoan local_loans[32], *loans = NULL;
    unsigned char local_kinds[32] = {0}, *kinds = local_kinds;
    size_t n = (size_t)fn->slots;
    if (n > 32) {
        uses = allocate(n * sizeof(*uses));
        groups = allocate(n * sizeof(*groups));
        kinds = allocate(n);
    } else {
        memset(uses, 0, n * sizeof(*uses));
        memset(groups, 0, n * sizeof(*groups));
    }
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = j;
    if (indexed) {
        texts = n > 32 ? allocate(n * sizeof(*texts)) : local_texts;
        loans = n > 32 ? allocate(n * sizeof(*loans)) : local_loans;
        if (n <= 32) {
            memset(texts, 0, n * sizeof(*texts));
            memset(loans, 0, n * sizeof(*loans));
        }
        for (int j = 0; j < fn->slots; ++j) texts[j].parent = j;
    }
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        if (header_list_copy(fn, op) || header_list_clone(fn, op)) text_origin_link(groups, op->dst, op->a);
        bool alias = indexed && header_text_copy(fn, op);
        if (alias) text_origin_link(texts, op->dst, op->a);
        int output = instruction_output_slots(op);
        for (int j = op->dst; j && j < fn->slots && j - op->dst < output; ++j) {
            ++uses[j].definitions;
            uses[j].definition = op;
            uses[j].position = pc;
        }
        bool predicate = text_predicate_shape(fn, op) || header_search_list(op);
        bool simple_read = op->op == LENGTH || op->op == CHECK_INDEX || header_index_shape(fn, op) || predicate || alias ||
            text_read_shape(op) || (op->op == COUNT && !op->b && byte_string(instruction_type(op->imm))) ||
            (op->op == PARSE_INT && !op->b && !op->c) ||
            (op->op == PRINT && (string(instruction_type(op->imm)) || native_header_list_type(instruction_type(op->imm)))) ||
            (op->op == STRING_OP && (op->imm & 255) == JOIN);
        int second = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                     op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        header_use_range(uses, fn->slots, op->a, instruction_input_slots(op), simple_read, pc);
        header_use_range(uses, fn->slots, op->b, second, predicate, pc);
        header_use_range(uses, fn->slots, op->c, third, false, pc);
    }
    if (indexed) header_read_plans(fn, uses, texts, loans);
    TextDropPlan *drops = indexed ? allocate(n * sizeof(*drops)) : NULL;
    int *ends = drops ? allocate(n * sizeof(*ends)) : NULL;
    if (outcome) for (int j = 1; j < fn->slots; ++j) {
        unsigned mode = fn->outcome_header_slots[j];
        if (!mode) continue;
        kinds[text_origin_root(groups, j)] |= mode == OUTCOME_TEXT_STATIC ? HEADER_STATIC : HEADER_DYNAMIC;
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == DROP || op->op >= KEEP_ALIVE || op->op == IF_TAG || op->op == IF_REASON) continue;
        Type payload = typed_outcome_payload(op);
        if (outcome && payload && (op->op == FAIL || (op->op == CATCH && op->dst))) {
            Record *r = record(payload);
            int base = op->op == FAIL ? op->a : op->dst;
            for (int j = 0; j < value_slots(payload); ++j) {
                if (native_header_list_type(r->flat[j])) {
                    if (op->op == CATCH) groups[base+j].defined = groups[base+j].whole = true;
                } else fixed_block_range(groups, fn->slots, base+j, 1);
            }
            continue;
        }
        if (header_list_clone(fn, op)) {
            groups[op->dst].defined = true;
            continue;
        }
        if (header_list_copy(fn, op)) {
            groups[op->dst].defined = true;
            if (!packed_owner_transfer(op)) {
                if (header_read_alias(fn, uses, op)) uses[op->dst].alias = true;
                else groups[op->dst].blocked = true;
            }
            continue;
        }
        if (op->op == NEW_LIST && op->owned_text_elements && !op->a && !op->b && !op->c &&
            op->dst > fn->arguments && !op->inactive && !op->contract) {
            groups[op->dst].defined = groups[op->dst].whole = true;
            continue;
        }
        unsigned kind = header_store_source(fn, uses, op);
        if (kind) {
            kinds[text_origin_root(groups, op->dst)] |= kind;
            fixed_block_range(groups, fn->slots, op->a, 1);
            if (op->op == INSERT) fixed_block_range(groups, fn->slots, op->b, 1);
            continue;
        }
        if ((op->op == REVERSE || op->op == SORT) && !op->a && !op->b && !op->c && native_header_list_type(instruction_type(op->imm)))
            continue;
        int search = header_search_list(op);
        if (search) {
            fixed_block_range(groups, fn->slots, op->dst, instruction_output_slots(op));
            fixed_block_range(groups, fn->slots, search == op->a ? op->b : op->a, 1);
            continue;
        }
        bool read = op->op == LENGTH || op->op == CHECK_INDEX || header_list_join(uses, op) ||
                    header_index_read(fn, uses, groups, texts, loans, op, drops, ends, kinds) ||
                    header_take_result(fn, texts, loans, op) ||
                    (op->op == PRINT && native_header_list_type(instruction_type(op->imm)) && !(op->imm & END_PRINT));
        int second = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                     op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        fixed_block_range(groups, fn->slots, op->dst, instruction_output_slots(op));
        if (!read) fixed_block_range(groups, fn->slots, op->a, instruction_input_slots(op));
        fixed_block_range(groups, fn->slots, op->b, second);
        fixed_block_range(groups, fn->slots, op->c, third);
    }
    for (int j = 1; j < fn->slots; ++j)
        if (j <= fn->arguments || fn->storage[j].view_list_home || fn->storage[j].text_home ||
            compact_list_storage(&fn->storage[j]) || fn->storage[j].fixed_array)
            groups[j].blocked = true;
    text_origin_finish(groups, fn->slots);
    bool selected = false;
    for (int j = fn->arguments + 1; j < fn->slots; ++j)
        if (text_origin_whole(groups, j) && (!outcome || fn->outcome_header_slots[j]) && kinds[text_origin_root(groups, j)] != (HEADER_STATIC | HEADER_DYNAMIC)) {
            fn->storage[j].header_list_home = true;
            fn->storage[j].header_list_static = kinds[text_origin_root(groups, j)] == HEADER_STATIC;
            fn->storage[j].header_list_alias = uses[j].alias;
            ranges[j].pinned = selected = true;
        }
    if (outcome) for (int j = 1; j < fn->slots; ++j) {
        unsigned mode = fn->outcome_header_slots[j];
        if (mode && (!fn->storage[j].header_list_home ||
            fn->storage[j].header_list_static != (mode == OUTCOME_TEXT_STATIC)))
            unsupported(fn->function->name, "typed string-list outcome field lacks a proven native owner");
    }
    if (outcome && selected) for (Instruction *op = fn->first; op; op = op->next) {
        if (!op->dst || !fn->storage[op->dst].header_list_home) continue;
        unsigned kind = header_store_source(fn, uses, op);
        if (!kind) continue;
        int source = op->op == INSERT ? op->b : op->a;
        if (kind == HEADER_DYNAMIC && !typed_scalar_format(uses[source].definition) &&
            uses[source].definition->op != INPUT)
            unsupported(fn->function->name, "typed string-list element requires a proven unique header producer");
        if (!fn->outcome_text_slots) fn->outcome_text_slots = allocate(n);
        fn->outcome_text_slots[source] = kind == HEADER_STATIC ? OUTCOME_TEXT_STATIC : OUTCOME_TEXT_OWNED;
    }
    if (selected && indexed) for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        LocalTextLoan *loan = &loans[text_origin_root(texts, j)];
        if (loan->blocked || !loan->owner) continue;
        Instruction *get = uses[loan->owner].definition;
        if (fn->storage[get->a].header_list_home)
            fn->storage[j].text_home = get->op == GET ? TEXT_HOME_BORROWED_HEADER :
                fn->storage[get->a].header_list_static ? TEXT_HOME_STATIC : TEXT_HOME_OWNED;
    }
    if (drops) {
        for (int j = 1; j < fn->slots; ++j)
            if (!fn->storage[j].header_list_home) drops[j].drop = NULL;
        apply_text_owner_drops(fn, drops, fn->slots - 1, false);
    }
    return selected;
}

typedef struct {
    Instruction *producer, *consumer, *last_read;
    Type type;
    int born, last, parent;
    unsigned reads;
    bool blocked, dropped, take, fresh;
} NestedItemUse;

static bool nested_item_read(Instruction *op, Type type) {
    return op->op == LENGTH || op->op == CHECK_INDEX ||
           (op->op == GET && instruction_type(op->imm) == type && !op->c) ||
           (packed_reduction(op) && instruction_type(op->imm) == type) ||
           (op->op == PRINT && instruction_type(op->imm) == type && !(op->imm & END_PRINT));
}

static void nested_item_uses(NestedItemUse *items, int slots, int first, int count,
                             Instruction *op, int pc, bool primary) {
    for (int j = first; j && j < slots && j - first < count; ++j) {
        NestedItemUse *item = &items[j];
        if (!item->producer) continue;
        if (!item->born || item->dropped || count != 1) {
            item->blocked = true;
            continue;
        }
        if (item->fresh) {
            bool transfer = primary && op->op == COPY && op->dst != j &&
                            items[op->dst].parent == j && packed_owner_transfer(op);
            bool store = nested_list_store_operand(op) == j &&
                         primary == (op->op != INSERT) && element(instruction_type(op->imm)) == item->type;
            if (item->consumer) item->blocked = true;
            else if (transfer || store) item->consumer = op;
            else if (!primary || !nested_item_read(op, item->type)) item->blocked = true;
        } else {
            bool extension = primary && op->op == EXTEND && nested_scalar_path(op);
            bool snapshot = primary && op->op == VIEW && !op->c && !op->contract &&
                            instruction_type(op->imm) == item->type;
            if (item->consumer || !primary || (!nested_item_read(op, item->type) && !extension && !snapshot))
                item->blocked = true;
            if (extension || snapshot) item->consumer = op;
        }
        ++item->reads;
        item->last_read = op;
        item->last = pc;
    }
}

static bool nested_clean_drop(Instruction *drop, int slot, Instruction *previous) {
    return drop && drop->op == DROP && drop->dst == slot && !drop->target && !drop->inactive &&
           !drop->pins && !drop->reasons && drop->profile == previous->profile;
}

/* Every named step is a compiler-proven last-use move of the same
 * allocation. An alias, second definition, or unclosed transfer blocks
 * the entire chain rather than silently retaining a reference. */
static bool nested_fresh_chain(NestedItemUse *items, int slot, Instruction *consumer) {
    for (;;) {
        NestedItemUse *item = &items[slot];
        if (!item->fresh || item->blocked || item->consumer != consumer ||
            !nested_clean_drop(consumer->next, slot, consumer)) return false;
        if (!item->parent) return item->producer->op == NEW_LIST;
        consumer = item->producer;
        slot = item->parent;
    }
}

/* A direct child read used solely by extension can keep the address of
 * the child cell instead of a possibly stale payload pointer. The
 * destination reserve updates that actual cell before reading the
 * source, so equal and unequal dynamic indices use the same operation.
 * The outer allocation must remain live and stationary through use. */
static unsigned nested_path_extension_plan(TextOrigin *groups, bool cross_owners,
                                           NestedItemUse *item, Instruction *extend) {
    Instruction *get = item->producer;
    if (item->blocked || item->reads != 1 || !get || get->op != GET ||
        item->last_read != extend || !nested_scalar_path(extend) || extend->op != EXTEND ||
        get->dst != extend->a || element(instruction_type(get->imm)) != instruction_type(extend->imm) ||
        !nested_clean_drop(extend->next, get->dst, extend)) return NESTED_EXTENSION_NONE;
    if (get->a == extend->dst) return NESTED_EXTENSION_CELL;
    /* Distinct closed origin groups have distinct child allocations.
     * The layout dependency below selects both native homes or neither;
     * it does not merge their ownership or lifetime graph. */
    return cross_owners && text_origin_root(groups, get->a) != text_origin_root(groups, extend->dst) ?
        NESTED_EXTENSION_CELL : NESTED_EXTENSION_NONE;
}

/* A nested child view borrows the actual outer owner, not a temporary
 * child projection. Use the CFG to decide whether every derived read
 * remains within that lifetime or needs an independent value. Close
 * all destination uses (including last-use moves) before selecting
 * its layout; reject escaping or unplanned aggregate uses. */
static unsigned nested_child_slice_plan(Instance *fn, TextOrigin *aliases, NestedItemUse *item,
                                        Instruction *view, int outer_anchor, size_t *budget) {
    Instruction *get = item->producer;
    if (item->blocked || !get || get->op != GET || item->last_read != view || view->op != VIEW ||
        get->dst != view->a || view->dst <= fn->arguments || view->a <= fn->arguments ||
        view->inactive || view->resource || view->pins || view->contract || view->c ||
        !view->b || view->b >= fn->slots - 1 || view->native_slice_result ||
        view->native_slice_argument_copy || view->native_slice_call_source ||
        !nested_clean_drop(view->next, get->dst, view)) return false;
    int source = text_origin_root(aliases, view->a), dest = text_origin_root(aliases, view->dst);
    int parent = text_origin_root(aliases, outer_anchor ? outer_anchor : get->a);
    if (source == dest || parent == dest) return SLICE_LEGACY;
    bool parent_observed = false, mutated = false;
    for (Instruction *op = view->next; op; op = op->next) {
        if (op->op == DROP || op->op >= KEEP_ALIVE || op->op == IF_TAG || op->op == IF_REASON) continue;
        parent_observed |= snapshot_group_access(aliases, fn->slots, op->a, instruction_input_slots(op), parent) ||
                           ((op->op == APPEND || op->op == SET || op->op == EXTEND || op->op == INSERT ||
                             op->op == REVERSE || op->op == SORT) && op->dst &&
                             text_origin_root(aliases, op->dst) == parent);
    }
    bool formed = false;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op == view) { formed = true; continue; }
        if (op->op >= KEEP_ALIVE || op->op == IF_TAG || op->op == IF_REASON) continue;
        bool d = snapshot_group_access(aliases, fn->slots, op->dst, instruction_output_slots(op), dest);
        bool a = snapshot_group_access(aliases, fn->slots, op->a, instruction_input_slots(op), dest);
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        bool b = snapshot_group_access(aliases, fn->slots, op->b, bn, dest);
        bool c = snapshot_group_access(aliases, fn->slots, op->c, cn, dest);
        if (!d && !a && !b && !c) continue;
        if (!formed || op->contract || op->pins || op->resource || op->inactive || b || c) return false;
        if (d && !a && op->op == DROP) continue;
        if (d && a && cell_source_copy(op) && (Type)op->imm == item->type && packed_owner_transfer(op)) continue;
        if (d && !a && (op->op == SET || op->op == APPEND) && direct(op) &&
            instruction_type(op->imm) == item->type && !(op->imm & STREAM_STORE)) {
            mutated = true;
            continue;
        }
        if (d && !a && (op->op == REVERSE || op->op == SORT) && packed_mutation_list(op) == op->dst) {
            mutated = true;
            continue;
        }
        if (a && !d && nested_item_read(op, item->type)) continue;
        return false;
    }
    size_t before = *budget;
    // The temporary child span ending does not end the child owner.
    // Trace the *outer owner's* logical binding through every use of
    // the resulting scalar slice, including all last-use moves.
    bool copy = snapshot_cfg_copy(fn, aliases, dest, parent, view, NULL, budget);
    if (before == *budget) return SLICE_LEGACY;
    if (copy) return parent_observed ? SLICE_COPY : SLICE_LEGACY;
    return mutated ? SLICE_LEGACY : SLICE_BORROW;
}

static bool nested_read_closed(Instance *fn, TextOrigin *groups, bool cross_owners,
                               Instruction **child_snapshots, bool *borrowed, NestedItemUse *item, Instruction *get) {
    if (item->blocked || item->producer != get) return false;
    if (get->op == POP || get->op == REMOVE) {
        item->take = true;
        return item->last > item->born || nested_clean_drop(get->next, get->dst, get);
    }
    // Some nested mutations perform a checked projection before
    // evaluating their RHS. The unused temporary simply validates
    // the outer index; an immediate drop needs no ownership transfer.
    if (item->last <= item->born) return nested_clean_drop(get->next, get->dst, get);
    bool extend = item->last_read->op == EXTEND && nested_scalar_path(item->last_read);
    bool snapshot = item->last_read->op == VIEW;
    if (extend && !nested_path_extension_plan(groups, cross_owners, item, item->last_read)) return false;
    if (snapshot && (!child_snapshots || child_snapshots[item->last_read->dst] != item->last_read)) return false;
    bool take = !extend && !snapshot && !(borrowed && borrowed[get->a]) &&
                nested_clean_drop(get->next, get->a, get) &&
                nested_clean_drop(item->last_read->next, get->dst, item->last_read);
    int root = text_origin_root(groups, get->a), pc = item->born;
    for (Instruction *op = get->next; op && pc < item->last; op = op->next) {
        ++pc;
        if (op->op == LABEL || op->op == JUMP || op->op == IF_TRUE || op->op == IF_FALSE ||
            op->op == IF_COMPARE || op->op == IF_TAG || op->op == IF_REASON) return false;
        if (take || (extend && op == item->last_read)) continue;
        if (op->op == DROP && borrowed && borrowed[op->dst]) continue;
        if ((op->op == POP || op->op == REMOVE) && text_origin_root(groups, op->a) == root) return false;
        for (int j = op->dst; j && j < fn->slots && j - op->dst < instruction_output_slots(op); ++j)
            if (text_origin_root(groups, j) == root) return false;
    }
    item->take = take;
    return true;
}

static bool typed_nested_payloads(Instance *fn) {
    for (Instruction *op = fn->first; op; op = op->next) {
        Type type = typed_outcome_payload(op);
        if (!type || (op->op != FAIL && (op->op != CATCH || !op->dst))) continue;
        Record *r = record(type);
        for (int j = 0; j < value_slots(type); ++j)
            if (nested_scalar_list_type(r->flat[j])) return true;
    }
    return false;
}

/* Only materialize a nested snapshot when the CFG requires a
 * different value and the old source still has an observed use. A
 * last-use source is a separate move opportunity, not a reason to
 * introduce an independent allocation. Couple the layouts, not the
 * ownership generations, once that semantic copy is proved. */
static Instruction **nested_snapshot_candidates(Instance *fn, unsigned proof_budget) {
    bool any = false;
    for (Instruction *op = fn->first; op && !any; op = op->next)
        any = op->op == VIEW && nested_scalar_list_type(instruction_type(op->imm));
    if (!any) return NULL;
    size_t n = (size_t)fn->slots;
    TextOrigin *aliases = allocate(n * sizeof(*aliases));
    Instruction **selected = allocate(n * sizeof(*selected));
    bool *ambiguous = allocate(n);
    for (int j = 0; j < fn->slots; ++j) aliases[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == COPY && nested_scalar_list_type((Type)op->imm) && op->a && op->dst && !op->b && !op->c)
            text_origin_link(aliases, op->a, op->dst);
    size_t budget = (size_t)proof_budget * 16;
    for (Instruction *view = fn->first; view; view = view->next) {
        if (view->op != VIEW || !nested_scalar_list_type(instruction_type(view->imm)) ||
            view->a <= fn->arguments || view->dst <= fn->arguments || view->contract ||
            view->pins || view->resource || view->inactive || !view->b || view->b >= fn->slots - 1 || view->c) continue;
        int source = text_origin_root(aliases, view->a), destination = text_origin_root(aliases, view->dst);
        if (source == destination || ambiguous[view->dst]) continue;
        bool live_source = false;
        for (Instruction *op = view->next; op; op = op->next) {
            if (op->op >= KEEP_ALIVE || op->op == DROP || op->op == IF_TAG || op->op == IF_REASON) continue;
            if (snapshot_group_access(aliases, fn->slots, op->a, instruction_input_slots(op), source) ||
                ((op->op == APPEND || op->op == EXTEND || op->op == SET || op->op == INSERT ||
                  op->op == REVERSE || op->op == SORT) && op->dst &&
                 text_origin_root(aliases, op->dst) == source)) {
                live_source = true;
                break;
            }
        }
        if (!live_source) continue;
        size_t before = budget;
        if (!snapshot_cfg_copy(fn, aliases, destination, source, view, NULL, &budget) || before == budget) continue;
        if (selected[view->dst]) {
            selected[view->dst] = NULL;
            ambiguous[view->dst] = true;
        } else selected[view->dst] = view;
    }
    return selected;
}

/* A nested borrow is a separate logical binding with a native cell
 * pointer/count. Do not retain the outer owner, or treat a borrowed
 * child as a movable child owner. Chained views all prove their own
 * last use against the same original owner, never the lifetime of an
 * intermediate borrowed binding. Copies from a borrowed outer still
 * need their own independent-child transfer plan. */
static Instruction **nested_borrow_candidates(Instance *fn, Instruction **snapshots,
                                              unsigned proof_budget, bool **borrowed_slots, int **borrow_anchors) {
    if (!snapshots) return NULL;
    size_t n = (size_t)fn->slots;
    TextOrigin *aliases = allocate(n * sizeof(*aliases));
    Instruction **selected = allocate(n * sizeof(*selected));
    bool *borrowed = allocate(n), *roots = allocate(n);
    int *root_owner = allocate(n * sizeof(*root_owner)), *anchors = allocate(n * sizeof(*anchors));
    for (int j = 0; j < fn->slots; ++j) aliases[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == COPY && nested_scalar_list_type((Type)op->imm) && op->a && op->dst && !op->b && !op->c)
            text_origin_link(aliases, op->a, op->dst);
    size_t budget = (size_t)proof_budget * 16;
    for (Instruction *view = fn->first; view; view = view->next) {
        if (view->op != VIEW || !nested_scalar_list_type(instruction_type(view->imm)) ||
            snapshots[view->dst] == view || view->a <= fn->arguments || view->dst <= fn->arguments ||
            view->contract || view->pins || view->resource || view->inactive ||
            !view->b || view->b >= fn->slots - 1 || view->c) continue;
        int source = text_origin_root(aliases, view->a), destination = text_origin_root(aliases, view->dst);
        if (source == destination || roots[destination]) continue;
        int owner = roots[source] ? root_owner[source] : source;
        bool proved_borrow = false;
        if (roots[source]) {
            // A suffix that must diverge from a borrowed outer value
            // snapshots exactly its selected children while the
            // original owner is still alive. Do not copy if a
            // last-use transfer could instead satisfy the lifetime.
            size_t before = budget;
            bool copy = snapshot_cfg_copy(fn, aliases, destination, owner, view, NULL, &budget);
            if (before == budget) continue;
            if (copy) {
                bool observed = false;
                for (Instruction *op = view->next; op; op = op->next) {
                    if (op->op == DROP || op->op >= KEEP_ALIVE || op->op == IF_TAG || op->op == IF_REASON) continue;
                    observed |= snapshot_group_access(aliases, fn->slots, op->a, instruction_input_slots(op), owner) ||
                                ((op->op == APPEND || op->op == SET || op->op == EXTEND || op->op == INSERT ||
                                  op->op == REVERSE || op->op == SORT) && op->dst &&
                                  text_origin_root(aliases, op->dst) == owner);
                }
                if (observed) snapshots[view->dst] = view;
                continue;
            }
            proved_borrow = true;
        }
        bool closed = true;
        for (Instruction *op = fn->first; op && closed; op = op->next) {
            if (op == view || op->op >= KEEP_ALIVE || op->op == IF_TAG || op->op == IF_REASON) continue;
            bool d = snapshot_group_access(aliases, fn->slots, op->dst, instruction_output_slots(op), destination);
            bool a = snapshot_group_access(aliases, fn->slots, op->a, instruction_input_slots(op), destination);
            if (!a && !d) continue;
            if (op->op == DROP && d && !a) continue;
            if (op->op == COPY && d && a && nested_scalar_list_type((Type)op->imm) && packed_owner_transfer(op)) continue;
            if (a && !d && (op->op == GET || op->op == LENGTH || op->op == CHECK_INDEX ||
                (op->op == PRINT && !(op->imm & END_PRINT)) ||
                ((op->op == VIEW || op->op == CLONE) && nested_scalar_list_type(instruction_type(op->imm))))) continue;
            closed = false;
        }
        if (!closed) continue;
        if (!proved_borrow) {
            size_t before = budget;
            if (snapshot_cfg_copy(fn, aliases, destination, owner, view, NULL, &budget) || before == budget) continue;
        }
        selected[view->dst] = view;
        roots[destination] = true;
        root_owner[destination] = owner;
    }
    for (int j = 1; j < fn->slots; ++j) {
        int root = text_origin_root(aliases,j);
        borrowed[j] = roots[root];
        anchors[j] = root_owner[root];
    }
    *borrowed_slots = borrowed;
    *borrow_anchors = anchors;
    return selected;
}

/* A native cross-owner extension reads a cell from one outer home and
 * mutates another. If either layout cannot be closed, leave the whole
 * connected component on its old representation. This union-find
 * graph is for layout compatibility only, never an alias proof. */
static void close_nested_extension_layouts(Instance *fn, TextOrigin *groups, NestedItemUse *items) {
    TextOrigin *dependencies = NULL;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op != EXTEND || op->nested_extension_plan != NESTED_EXTENSION_CELL) continue;
        int source = text_origin_root(groups, items[op->a].producer->a);
        int dest = text_origin_root(groups, op->dst);
        if (source == dest) continue;
        if (!dependencies) {
            dependencies = allocate((size_t)fn->slots * sizeof(*dependencies));
            for (int j = 0; j < fn->slots; ++j) dependencies[j].parent = j;
        }
        text_origin_link(dependencies, source, dest);
    }
    if (!dependencies) return;
    for (int j = 1; j < fn->slots; ++j)
        if (text_origin_root(groups, j) == j && !text_origin_whole(groups, j))
            text_origin_block(dependencies, j);
    for (int j = 1; j < fn->slots; ++j)
        if (text_origin_root(groups, j) == j && dependencies[text_origin_root(dependencies, j)].blocked)
            groups[j].blocked = true;
}

static void nested_list_homes(Instance *fn, Range *ranges, unsigned proof_budget) {
    bool outcome = typed_nested_payloads(fn);
    if (!outcome && (fn->needs_cleanup || fn->resources || fn->pointers || fn->has_handlers ||
        fn->tail_slots || fn->tail_loop)) return;
    bool any = outcome, child_views = false;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == GET || op->op == EXTEND) op->nested_extension_plan = NESTED_EXTENSION_NONE;
        child_views |= op->op == VIEW && scalar_list_type(instruction_type(op->imm));
        if (!outcome && (op->resource || op->tail || op->pins || op->op == ACQUIRE || op->op == ENTER_SCOPE ||
            op->op == EXIT_SCOPE || op->op == GROUP_ENTER || op->op == SCHED_OPEN ||
            op->op == UNWIND_DUTIES || op->op == OPEN_NODES)) return;
        any |= op->op == NEW_LIST && nested_scalar_list_type(instruction_type(op->imm));
    }
    if (!any) return;
    size_t n = (size_t)fn->slots;
    Instruction **snapshots = !outcome ? nested_snapshot_candidates(fn, proof_budget) : NULL;
    bool *borrowed = NULL;
    int *borrow_anchors = NULL;
    Instruction **borrows = nested_borrow_candidates(fn, snapshots, proof_budget, &borrowed, &borrow_anchors);
    TextOrigin *groups = allocate(n * sizeof(*groups));
    NestedItemUse *items = allocate(n * sizeof(*items));
    Type *types = allocate(n * sizeof(*types));
    bool *required = outcome ? allocate(n) : NULL;
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next) {
        Type type = instruction_type(op->imm);
        if (((op->op == COPY || op->op == CLONE) ||
             (op->op == VIEW && ((snapshots && snapshots[op->dst] == op) ||
                                 (borrows && borrows[op->dst] == op)))) &&
            nested_scalar_list_type(type) && op->a > fn->arguments && op->dst > fn->arguments)
            text_origin_link(groups, op->a, op->dst);
        if (op->dst <= fn->arguments) continue;
        bool fresh = op->op == NEW_LIST && scalar_list_type(type);
        bool move = op->op == COPY && scalar_list_type(type) && op->a > fn->arguments &&
                    op->a != op->dst && items[op->a].fresh && items[op->a].type == type &&
                    packed_owner_transfer(op);
        if (fresh || move ||
            ((op->op == GET || op->op == POP || op->op == REMOVE) && nested_scalar_list_type(type) &&
             op->a > fn->arguments && !op->c)) {
            NestedItemUse *item = &items[op->dst];
            if (item->producer) item->blocked = true;
            else {
                item->producer = op;
                item->type = fresh || move ? type : element(type);
                item->fresh = fresh || move;
                item->parent = move ? op->a : 0;
            }
        }
    }
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        if (op->op == DROP) {
            if (items[op->dst].born) items[op->dst].dropped = true;
            continue;
        }
        for (int j = op->dst; j && j < fn->slots && j - op->dst < instruction_output_slots(op); ++j) {
            NestedItemUse *item = &items[j];
            if (!item->producer) continue;
            if (item->producer == op) {
                if (op->inactive || op->contract || item->born) item->blocked = true;
                item->born = pc;
            } else if (!item->fresh || op->op != APPEND ||
                       instruction_type(op->imm) != item->type || op->b || op->c || op->contract ||
                       !item->born || item->consumer || item->dropped) item->blocked = true;
        }
        int bn = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        nested_item_uses(items, fn->slots, op->a, instruction_input_slots(op), op, pc, true);
        nested_item_uses(items, fn->slots, op->b, bn, op, pc, false);
        nested_item_uses(items, fn->slots, op->c, cn, op, pc, false);
    }
    Instruction **child_snapshots = NULL;
    unsigned char *child_modes = NULL;
    if (child_views && !outcome) {
        TextOrigin *aliases = allocate(n * sizeof(*aliases));
        child_snapshots = allocate(n * sizeof(*child_snapshots));
        child_modes = allocate(n);
        for (int j = 0; j < fn->slots; ++j) aliases[j].parent = j;
        for (Instruction *op = fn->first; op; op = op->next)
            if ((cell_source_copy(op) && scalar_list_type((Type)op->imm)) ||
                (op->op == COPY && nested_scalar_list_type((Type)op->imm) && op->a && op->dst && !op->b && !op->c))
                text_origin_link(aliases, op->a, op->dst);
        size_t budget = (size_t)proof_budget * 16;
        for (Instruction *op = fn->first; op; op = op->next) {
            if (op->op != VIEW || !scalar_list_type(instruction_type(op->imm)) ||
                !items[op->a].producer || items[op->a].producer->op != GET) continue;
            if (!op->native_slice_result && !op->native_slice_argument_copy && !op->native_slice_call_source)
                op->slice_plan = SLICE_LEGACY;
            int outer_anchor = borrow_anchors ? borrow_anchors[items[op->a].producer->a] : 0;
            unsigned mode = nested_child_slice_plan(fn, aliases, &items[op->a], op, outer_anchor, &budget);
            if (mode) {
                child_snapshots[op->dst] = op;
                child_modes[op->dst] = (unsigned char)mode;
            }
        }
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        Type payload = typed_outcome_payload(op);
        if (outcome && payload && (op->op == FAIL || (op->op == CATCH && op->dst))) {
            Record *r = record(payload);
            int base = op->op == FAIL ? op->a : op->dst;
            for (int j = 0; j < value_slots(payload); ++j) {
                Type leaf = r->flat[j];
                if (!nested_scalar_list_type(leaf)) {
                    fixed_block_range(groups, fn->slots, base + j, 1);
                    continue;
                }
                int root = text_origin_root(groups, base + j);
                required[root] = true;
                if (types[root] && types[root] != leaf) groups[root].blocked = true;
                types[root] = leaf;
                if (op->op == CATCH) groups[base + j].defined = groups[base + j].whole = true;
            }
            continue;
        }
        Type type = instruction_type(op->imm);
        bool nested = nested_scalar_list_type(type);
        if (nested && (op->op == COPY || op->op == CLONE) && op->a > fn->arguments && op->dst > fn->arguments &&
            !op->b && !op->c && (op->op == CLONE || packed_owner_transfer(op))) {
            groups[op->dst].defined = true;
            continue;
        }
        if (nested && op->op == VIEW && ((snapshots && snapshots[op->dst] == op) ||
                                       (borrows && borrows[op->dst] == op))) {
            groups[op->dst].defined = true;
            fixed_block_range(groups, fn->slots, op->b, 2);
            continue;
        }
        if (nested && op->op == NEW_LIST && op->dst > fn->arguments && !op->inactive &&
            !op->contract && !op->a && !op->b && !op->c) {
            groups[op->dst].whole = groups[op->dst].defined = true;
            int root = text_origin_root(groups, op->dst);
            if (types[root] && types[root] != type) groups[root].blocked = true;
            types[root] = type;
            continue;
        }
        int source = nested_list_store_operand(op);
        if (source > fn->arguments && nested_fresh_chain(items, source, op)) continue;
        if (nested_scalar_path(op) && op->dst > fn->arguments &&
            (op->op != EXTEND || (op->nested_extension_plan =
                nested_path_extension_plan(groups, !outcome, &items[op->a], op)))) {
            int root = text_origin_root(groups, op->dst);
            Type outer = instruction_type(op->imm) + LIST_LEVEL;
            if (types[root] && types[root] != outer) groups[root].blocked = true;
            types[root] = outer;
            fixed_block_range(groups, fn->slots, op->a, 1);
            fixed_block_range(groups, fn->slots, op->b, 1);
            fixed_block_range(groups, fn->slots, op->c, 1);
            continue;
        }
        if (nested && op->op == REVERSE && !op->a && !op->b && !op->c) continue;
        bool read = op->op == LENGTH || op->op == CHECK_INDEX ||
                    (nested && op->op == PRINT && !(op->imm & END_PRINT)) ||
                    (nested && (op->op == GET || op->op == POP || op->op == REMOVE) &&
                     nested_read_closed(fn, groups, !outcome, child_snapshots, borrowed, &items[op->dst], op));
        int bn = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        fixed_block_range(groups, fn->slots, op->dst, instruction_output_slots(op));
        if (!read) fixed_block_range(groups, fn->slots, op->a, instruction_input_slots(op));
        fixed_block_range(groups, fn->slots, op->b, bn);
        fixed_block_range(groups, fn->slots, op->c, cn);
    }
    for (int j = 1; j < fn->slots; ++j)
        if (j <= fn->arguments || fn->storage[j].header_list_home || fn->storage[j].view_list_home ||
            fn->storage[j].text_home || compact_list_storage(&fn->storage[j]) || fn->storage[j].fixed_array)
            groups[j].blocked = true;
    text_origin_finish(groups, fn->slots);
    close_nested_extension_layouts(fn, groups, items);
    for (int j = fn->arguments + 1; j < fn->slots; ++j)
        if (text_origin_whole(groups, j) && (!outcome || required[text_origin_root(groups, j)])) {
        fn->storage[j].list_home = fn->storage[j].packed = true;
        fn->storage[j].borrowed_list = borrowed && borrowed[j];
        fn->storage[j].unique_owner = !fn->storage[j].borrowed_list;
        fn->storage[j].nested_list_home = true;
        fn->storage[j].table_kind = types[text_origin_root(groups, j)];
        ranges[j].pinned = true;
    }
    if (snapshots)
        for (Instruction *op = fn->first; op; op = op->next)
            if (op->op == VIEW && snapshots[op->dst] == op &&
                native_nested_list_home(fn->storage[op->a]) && native_nested_list_home(fn->storage[op->dst])) {
                op->reasons |= 1u << E_MEMORY;
                fn->reason_mask |= op->reasons & ~op->handled;
            }
    if (outcome)
        for (Instruction *op = fn->first; op; op = op->next) {
            Type payload = typed_outcome_payload(op);
            if (!payload || (op->op != FAIL && (op->op != CATCH || !op->dst))) continue;
            int base = op->op == FAIL ? op->a : op->dst;
            Record *r = record(payload);
            for (int j = 0; j < value_slots(payload); ++j)
                if (nested_scalar_list_type(r->flat[j]) &&
                    native_nested_list_home(fn->storage[base + j]) != r->flat[j])
                    unsupported(op->token, "typed nested list outcome field lacks a proven unique owner");
        }
    for (Instruction *op = fn->first; op; op = op->next)
        if (native_text_transform(fn, op) && fn->storage[op->dst].text_home != TEXT_HOME_OWNED &&
            fn->storage[op->a].text_home)
            fatal("generic text transform escaped its contiguous source layout");
    for (Instruction *op = fn->first; op; op = op->next) {
        int source = nested_list_store_operand(op);
        if (source && native_nested_list_home(fn->storage[op->dst])) {
            for (int j = source; j; j = items[j].parent) {
                Storage *child = &fn->storage[j];
                child->list_home = child->unique_owner = child->packed = true;
                child->slice_width = element_bytes(element(items[j].type));
                ranges[j].pinned = true;
            }
        } else if ((op->op == GET || op->op == POP || op->op == REMOVE) &&
                   native_nested_list_home(fn->storage[op->a])) {
            Storage *child = &fn->storage[op->dst];
            unsigned width = element_bytes(element(items[op->dst].type));
            if (items[op->dst].take) {
                child->list_home = child->unique_owner = child->packed = true;
                child->slice_width = width;
            } else borrowed_list_layout(child, width);
            Instruction *consumer = items[op->dst].last_read;
            if (op->op == GET && consumer && consumer->op == EXTEND &&
                consumer->nested_extension_plan == NESTED_EXTENSION_CELL &&
                native_nested_list_home(fn->storage[consumer->dst]))
                op->nested_extension_plan = NESTED_EXTENSION_CELL;
            ranges[op->dst].pinned = true;
        }
    }
    if (child_snapshots)
        for (Instruction *op = fn->first; op; op = op->next)
            if (op->op == VIEW && child_snapshots[op->dst] == op &&
                fn->storage[op->a].borrowed_list) {
                op->slice_plan = child_modes[op->dst];
                if (op->slice_plan == SLICE_COPY) {
                    op->reasons |= 1u << E_MEMORY;
                    fn->reason_mask |= op->reasons & ~op->handled;
                }
            }
}

/* An explicitly typed small-result leaf can return the exact payload and
 * tag directly. No scratch outcome packet, allocation/lifetime runtime,
 * or shared diagnostic payload is necessary. All accepted instructions
 * are scalar machine operations or terminating typed outcomes. */
static bool typed_outcome_leaf(Instance *fn, Program *p) {
    if (!fn->outcome_register || fn->diagnostic_stride || p->arch != ARCH_AMD64 || p->coverage || p->testing ||
        fn->resources || fn->needs_cleanup || fn->recursive || fn->pin_slots || fn->pointers ||
        fn->tail_loop || fn->tail_slots || fn->function->stack || fn->function->heap || fn->function->recursion)
        return false;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->pins || op->resource || op->tail || op->profile) return false;
        if (op->op == DROP || op->op == LABEL || op->op == JUMP || op->op >= KEEP_ALIVE) continue;
        if (op->op == FAIL) {
            if (op->target || (!typed_outcome_payload(op) && op->a)) return false;
            continue;
        }
        if (op->op == FINISH) continue;
        if (!direct(op) || vector_op(op)) return false;
        switch (op->op) {
        case CONSTANT: case COPY: case CONVERT: case MATH: case COMPARE:
        case IF_TRUE: case IF_FALSE: case IF_COMPARE: case INTRINSIC:
            break;
        default: return false;
        }
    }
    return true;
}

/* A closed local plain-row owner can use the same two-word ownership
 * home as scalar lists. Only a statically known layout and ownership
 * transfers are admitted; representation cannot change on a CFG edge. */
static bool plain_row_layout(const RowLayout *layout) {
    if (!layout || layout->managed || layout->inline_bytes || !layout->slots || !layout->pitch) return false;
    const RowLeaf *leaves = row_leaves(layout);
    for (unsigned j = 0; j < layout->slots; ++j) {
        RowLeaf leaf = leaves[j];
        if (leaf.shape || !(integer(leaf.type) || floating(leaf.type) || unqualified(leaf.type) == BOOL))
            return false;
    }
    return true;
}

static bool row_owner_copy(Instruction *op) {
    return op->op == COPY && row_record((Type)op->imm) && op->a && op->dst && !op->b && !op->c;
}

/* Lower the explicit copy(x) temporary directly from the original
 * source. That temporary has no independently observable owner before
 * its immediately adjacent clone. No alias packet or retain is needed. */
static bool adjacent_row_clone(Instance *fn, Instruction *copy) {
    Instruction *clone = copy->next;
    if (fn->has_handlers || copy->dst <= fn->arguments || copy->dst == copy->a ||
        copy->target || copy->reasons || copy->pins || copy->resource || copy->inactive ||
        !clone || clone->op != ROW_CLONE || clone->dst != copy->dst || clone->a != copy->dst ||
        clone->pins || clone->resource || clone->inactive) return false;
    Instruction *after = clone->next;
    // The compiler-created result is immediately transferred; no old
    // owning generation can survive a loop backedge into this temporary.
    if (!after || !row_owner_copy(after) || after->a != copy->dst || !packed_owner_transfer(after)) return false;
    for (Instruction *op = fn->first; op; op = op->next)
        if (op != copy && op != clone && op->op != DROP &&
            op->dst <= copy->dst && op->dst && copy->dst - op->dst < instruction_output_slots(op)) return false;
    return true;
}

/* A read-only row temporary may cross a loop (for example print's
 * generated row traversal). Require one lexical definition, only
 * read-only element uses, no incoming edge past formation, and no source
 * invalidation anywhere in its use interval. The existing front-end
 * ownership checks still establish that the source is live at formation. */
typedef struct {
    Instruction *source_drop, *loan_drop;
} RowLoanEnd;

static bool row_read_loan(Instance *fn, TextOrigin *groups, Instruction *copy, RowLoanEnd *end) {
    if (fn->has_handlers || copy->dst <= fn->arguments || copy->dst == copy->a ||
        copy->target || copy->reasons || copy->pins || copy->resource || copy->inactive) return false;
    int alias = copy->dst, root = text_origin_root(groups, copy->a);
    size_t first = 0, last = 0, dropped = 0, pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op == LABEL) op->target->position = pc;
        if (op == copy) { first = pc; continue; }
        bool dst = op->dst && op->dst <= alias && alias - op->dst < instruction_output_slots(op);
        bool a = op->a && op->a <= alias && alias - op->a < instruction_input_slots(op);
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        if ((op->b && op->b <= alias && alias - op->b < bn) ||
            (op->c && op->c <= alias && alias - op->c < cn)) return false;
        if (!dst && !a) continue;
        if (dst && !a && op->op == DROP && first && !dropped) {
            dropped = pc;
            end->loan_drop = op;
            continue;
        }
        if (dst || !first || dropped || op->a != alias ||
            (op->op != LENGTH && op->op != CHECK_INDEX && op->op != ROW_GET)) return false;
        last = pc;
    }
    if (!first || !last || !dropped || dropped < last) return false;
    pc = 0;
    bool straight = true;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        bool inside = pc > first && pc < dropped;
        if (!inside && op != copy && op->target && op->op != LABEL &&
            op->target->position > first && op->target->position < dropped) return false;
        if (!inside) continue;
        if (op->pins || op->resource || op->tail || op->op == PIN || op->op == UNPIN ||
            inline_call(op) || (op->op == LABEL && loop_directive(op->target))) return false;
        if (op->op == POINTER_SET || (op->callee && op->callee->pointers && op->callee->pointers->writes)) return false;
        if (op->op == LABEL || (op->target && !op->reasons)) straight = false;
        if (op->op == DROP && op->dst == copy->a && straight && !end->source_drop &&
            !op->target && !op->reasons && !op->inactive && op->profile == copy->profile) {
            // A last direct source use may precede its loan's last use.
            // Extend its static destruction point, not its reference count.
            end->source_drop = op;
            continue;
        }
        bool source_dst = snapshot_group_access(groups, fn->slots, op->dst, instruction_output_slots(op), root);
        bool source_a = snapshot_group_access(groups, fn->slots, op->a, instruction_input_slots(op), root);
        if (source_dst || (source_a && (op->op == COPY || op->op == ROW_REMOVE || op->op == ROW_CLONE))) return false;
        if (source_a && op->op != LENGTH && op->op != CHECK_INDEX && op->op != ROW_GET) return false;
    }
    if (end->source_drop) {
        bool after = false;
        for (Instruction *op = fn->first; op; op = op->next) {
            if (op == end->source_drop) { after = true; continue; }
            if (op == end->loan_drop) break;
            if (!after) continue;
            if (op->op == FINISH || op->op == PROPAGATE ||
                (op->target && op->op != LABEL && !op->reasons &&
                 (op->target->position <= first || op->target->position >= dropped))) return false;
            if (snapshot_group_access(groups, fn->slots, op->a, instruction_input_slots(op), root) &&
                op->a != alias) return false;
        }
    }
    return true;
}

typedef struct {
    bool *slots;
    Instruction **swaps;
    size_t count;
} NativeOrder;

static bool index_list_copy(Instruction *op) {
    return op && op->op == COPY && op->imm == (LIST | I32) &&
           op->dst && op->a && !op->b && !op->c && !op->target && !op->reasons &&
           !op->pins && !op->resource && !op->inactive;
}

static Instruction *next_index_move(Instruction *op) {
    if (!op) return NULL;
    return packed_owner_transfer(op) && op->next && op->next->op == DROP ? op->next->next : op->next;
}

static bool index_swap(Instruction *op) {
    Instruction *next = next_index_move(op), *last = next_index_move(next);
    return index_list_copy(op) && index_list_copy(next) && index_list_copy(last) &&
           op->dst != op->a && next->a != op->a && next->a != op->dst &&
           next->dst == op->a && last->dst == next->a && last->a == op->dst &&
           op->profile == next->profile && op->profile == last->profile;
}

/* The stable row sort emits two equal-length private index buffers and
 * a three-copy exchange of their owners. Prove that each buffer family
 * has only the generated scalar reads/writes and exchange; no sharing
 * or refcount is then necessary. */
static NativeOrder native_order_plan(Instance *fn, TextOrigin *rows) {
    NativeOrder plan = {0};
    bool found = false;
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == ROW_ORDER && text_origin_marked(rows, op->a)) { found = true; break; }
    if (!found) return plan;
    TextOrigin *groups = allocate((size_t)fn->slots * sizeof(*groups));
    int *source = allocate((size_t)fn->slots * sizeof(*source));
    int *first_buffer = allocate((size_t)fn->slots * sizeof(*first_buffer));
    int *second_buffer = allocate((size_t)fn->slots * sizeof(*second_buffer));
    unsigned char *exchanges = allocate((size_t)fn->slots);
    unsigned char *creates = allocate((size_t)fn->slots), *sorts = allocate((size_t)fn->slots);
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if (index_list_copy(op)) text_origin_link(groups, op->a, op->dst);
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op != ROW_ORDER || !text_origin_marked(rows, op->a)) continue;
        int root = text_origin_root(groups, op->dst);
        if (op->imm == 1) {
            Instruction *scratch = op->next;
            if (!scratch || scratch->op != ROW_ORDER || scratch->imm || scratch->a != op->a ||
                text_origin_root(groups, scratch->dst) != root) return (NativeOrder){0};
            if (creates[root]) return (NativeOrder){0};
            creates[root] = 1;
            first_buffer[root] = op->dst;
            second_buffer[root] = scratch->dst;
            source[root] = op->a;
            groups[root].whole = true;
        } else {
            if (creates[root] != 1 || source[root] != op->a) return (NativeOrder){0};
            creates[root] = 2;
        }
    }
    for (int j = 1; j <= fn->arguments; ++j)
        if (text_origin_marked(groups, j)) return (NativeOrder){0};
    plan.slots = allocate((size_t)fn->slots * sizeof(*plan.slots));
    plan.swaps = allocate((size_t)fn->slots * sizeof(*plan.swaps));
    unsigned *members = allocate((size_t)fn->slots * sizeof(*members));
    for (int j = 1; j < fn->slots; ++j) {
        plan.slots[j] = text_origin_marked(groups, j);
        if (plan.slots[j]) ++members[text_origin_root(groups, j)];
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        bool dst = cell_group_range(groups, fn->slots, op->dst, instruction_output_slots(op));
        bool a = cell_group_range(groups, fn->slots, op->a, instruction_input_slots(op));
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        bool b = cell_group_range(groups, fn->slots, op->b, bn);
        bool c = cell_group_range(groups, fn->slots, op->c, path_indices(op) ? (int)path_indices(op) :
                                 op->c && vector_op(op) ? vector_slots(op, 3) : 1);
        if (!dst && !a && !b && !c) continue;
        if (op->pins || op->resource || b || c || path_indices(op)) return (NativeOrder){0};
        if (dst && a && index_swap(op)) {
            int root = text_origin_root(groups, op->a);
            Instruction *next = next_index_move(op), *last = next_index_move(next);
            if (plan.count >= (size_t)fn->slots || exchanges[root]++ ||
                op->a != first_buffer[root] || next->a != second_buffer[root] ||
                members[root] != 3) return (NativeOrder){0};
            plan.swaps[plan.count++] = op;
            op = last;
            continue;
        }
        if (dst && !a) {
            int root = text_origin_root(groups, op->dst);
            if (op->op == DROP) continue;
            if (op->op == ROW_ORDER && source[root] == op->a &&
                ((op->imm == 1 && op->dst == first_buffer[root]) ||
                 (!op->imm && op->dst == second_buffer[root]))) continue;
            if (op->op == SET && op->dst == second_buffer[root] &&
                instruction_type(op->imm) == (LIST | I32)) continue;
        }
        if (a && !dst && op->op == GET && instruction_type(op->imm) == (LIST | I32) &&
            op->a == first_buffer[text_origin_root(groups, op->a)]) continue;
        if (a && !dst && op->op == ROW_SORT) {
            int root = text_origin_root(groups, op->a);
            if (source[root] != op->dst || op->a != first_buffer[root] || sorts[root]++) return (NativeOrder){0};
            continue;
        }
        return (NativeOrder){0};
    }
    for (int j = 1; j < fn->slots; ++j)
        if (groups[j].parent == j && groups[j].whole && (creates[j] != 2 || sorts[j] != 1 || exchanges[j] != 1)) return (NativeOrder){0};
    return plan;
}

/* On a simple local view, the front-end may have emitted DROP at
 * the owner's last direct read even though the view is still live.
 * Prove that the allocation can instead live to the final view DROP.
 * No source mutation, rebind or escaping use is permitted in between;
 * the old retained-reference implementation kept exactly this lifetime. */
static RowLoanEnd row_snapshot_anchor(Instance *fn, TextOrigin *groups, Instruction *view,
                                      int source, int destination) {
    RowLoanEnd plan = {0};
    // Do not move a destruction point also being considered by a
    // distinct retained-reference elimination in the same owner group.
    for (Instruction *op = fn->first; op; op = op->next)
        if (row_owner_copy(op) && !packed_owner_transfer(op) &&
            (text_origin_root(groups, op->a) == source || text_origin_root(groups, op->dst) == source))
            return plan;
    size_t pc = 0, first = 0, last = 0, source_drop = 0;
    bool straight = true;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op == LABEL) op->target->position = pc;
        if (op == view) { first = pc; continue; }
        bool dst = snapshot_group_access(groups, fn->slots, op->dst, instruction_output_slots(op), destination);
        bool a = snapshot_group_access(groups, fn->slots, op->a, instruction_input_slots(op), destination);
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        bool other = snapshot_group_access(groups, fn->slots, op->b, bn, destination) ||
                     snapshot_group_access(groups, fn->slots, op->c, cn, destination);
        if (!dst && !a && !other) continue;
        if (!first || other) return (RowLoanEnd){0};
        if (dst && !a && op->op == DROP) plan.loan_drop = op;
        else if ((a && !dst && (op->op == LENGTH || op->op == CHECK_INDEX || op->op == ROW_GET)) ||
                 (dst && a && row_owner_copy(op))) plan.loan_drop = NULL;
        else return (RowLoanEnd){0};
        last = pc;
    }
    if (!first || !last || !plan.loan_drop) return (RowLoanEnd){0};
    pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        bool inside = pc > first && pc < last;
        if (!inside && op != view && op->target && op->op != LABEL &&
            op->target->position > first && op->target->position < last) return (RowLoanEnd){0};
        if (!inside) continue;
        if (op->op == LABEL || (op->target && !op->reasons)) straight = false;
        if (op->pins || op->resource || op->tail || op->profile != view->profile ||
            op->op == POINTER_SET || (op->callee && op->callee->pointers && op->callee->pointers->writes)) return (RowLoanEnd){0};
        bool dst = snapshot_group_access(groups, fn->slots, op->dst, instruction_output_slots(op), source);
        bool a = snapshot_group_access(groups, fn->slots, op->a, instruction_input_slots(op), source);
        if (dst && !a && op->op == DROP && op->dst == view->a && straight && !plan.source_drop &&
            !op->target && !op->reasons && !op->inactive) {
            plan.source_drop = op;
            source_drop = pc;
            continue;
        }
        if (dst || (a && (source_drop || (op->op != LENGTH && op->op != CHECK_INDEX && op->op != ROW_GET)))) return (RowLoanEnd){0};
        if (source_drop && (op->op == FINISH || op->op == PROPAGATE ||
            (op->target && op->op != LABEL && !op->reasons &&
             (op->target->position <= first || op->target->position >= last)))) return (RowLoanEnd){0};
    }
    if (!plan.source_drop) return (RowLoanEnd){0};
    return plan;
}

static void unique_row_homes(Instance *fn, Range *ranges, unsigned proof_budget, bool allow_views) {
    if (fn->resources || fn->needs_cleanup || fn->receiver_result || fn->pin_slots ||
        fn->external_imports || fn->external_variant || fn->function->inlining == INLINE_CALL) return;
    bool found = false;
    size_t instructions = 0, remaining = proof_budget;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++instructions;
        if (op->op == PIN || op->op == UNPIN || inline_call(op) ||
            (op->op == LABEL && loop_directive(op->target))) return;
        found |= op->op == ROW_NEW && plain_row_layout((const RowLayout *)row_bytes(op));
    }
    if (!found) return;
    TextOrigin *groups = allocate((size_t)fn->slots * sizeof(*groups));
    const RowLayout **layouts = allocate((size_t)fn->slots * sizeof(*layouts));
    bool *loans = allocate((size_t)fn->slots * sizeof(*loans));
    RowLoanEnd *ends = allocate((size_t)fn->slots * sizeof(*ends));
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if (row_owner_copy(op) || op->op == ROW_CLONE) text_origin_link(groups, op->a, op->dst);
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op != ROW_NEW) continue;
        const RowLayout *layout = (const RowLayout *)row_bytes(op);
        int root = text_origin_root(groups, op->dst);
        if (!plain_row_layout(layout)) return;
        const RowLayout *old = layouts[root];
        if (old && (old->slots != layout->slots || old->count != layout->count ||
                    memcmp(old, layout, row_layout_size(layout->count, layout->slots)))) return;
        layouts[root] = layout;
        groups[root].whole = true;
    }
    Instruction **views = NULL;
    unsigned char *view_kind = NULL;
    int *anchors = NULL;
    RowLoanEnd *snapshot_ends = NULL;
    if (allow_views) {
        if (fn->has_handlers) return;
        views = allocate((size_t)fn->slots * sizeof(*views));
        view_kind = allocate((size_t)fn->slots);
        anchors = allocate((size_t)fn->slots * sizeof(*anchors));
        snapshot_ends = allocate((size_t)fn->slots * sizeof(*snapshot_ends));
        unsigned *children = allocate((size_t)fn->slots * sizeof(*children));
        bool any = false;
        for (Instruction *op = fn->first; op; op = op->next) {
            if (op->op != VIEW || !text_origin_marked(groups, op->a)) continue;
            int source = text_origin_root(groups, op->a), root = text_origin_root(groups, op->dst);
            // One snapshot generation per selected group, with a closed
            // statically known source shape.
            if (source == root || layouts[root] || !layouts[source]) return;
            views[root] = op;
            ++children[source];
            layouts[root] = layouts[source];
            groups[root].whole = true;
            any = true;
        }
        if (!any) return;
        // Process in formation order. A borrowed parent contributes its
        // original static owner; check descendant uses against that owner,
        // not only the lifetime of the intermediate window binding.
        for (Instruction *op = fn->first; op; op = op->next) {
            if (op->op != VIEW || !text_origin_marked(groups, op->dst)) continue;
            int root = text_origin_root(groups, op->dst);
            if (views[root] != op) return;
            int source = text_origin_root(groups, op->a);
            if (views[source] && !view_kind[source]) return;
            int anchor = snapshot_owner_anchor(op->a, anchors[source], view_kind[source] == SLICE_BORROW);
            int anchor_root = text_origin_root(groups, anchor);
            if (!views[source] && children[source] == 1 && !children[root] && instructions <= remaining / 3) {
                remaining -= 3 * instructions;
                snapshot_ends[root] = row_snapshot_anchor(fn, groups, op, source, root);
            }
            bool copy = snapshot_cfg_copy(fn, groups, root, anchor_root, op, snapshot_ends[root].source_drop, &remaining);
            if (copy) snapshot_ends[root] = (RowLoanEnd){0};
            view_kind[root] = copy ? SLICE_COPY : SLICE_BORROW;
            anchors[root] = copy ? op->dst : anchor;
        }
    }
    for (int j = 1; j <= fn->arguments; ++j)
        if (text_origin_marked(groups, j)) return;
    NativeOrder order = native_order_plan(fn, groups);
    for (Instruction *op = fn->first; op; op = op->next) {
        bool dst = cell_group_range(groups, fn->slots, op->dst, instruction_output_slots(op));
        bool a = cell_group_range(groups, fn->slots, op->a, instruction_input_slots(op));
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        bool b = cell_group_range(groups, fn->slots, op->b, bn);
        bool c = cell_group_range(groups, fn->slots, op->c, path_indices(op) ? (int)path_indices(op) :
                                 op->c && vector_op(op) ? vector_slots(op, 3) : 1);
        if (!dst && !a && !b && !c) continue;
        if (op->pins || op->resource || b || c || path_indices(op)) return;
        if (view_kind) {
            int dr = op->dst ? text_origin_root(groups, op->dst) : 0;
            int ar = op->a ? text_origin_root(groups, op->a) : 0;
            bool dspan = dst && view_kind[dr] == SLICE_BORROW;
            bool aspan = a && view_kind[ar] == SLICE_BORROW;
            if (op->op == VIEW && dst && a && views[dr] == op) continue;
            if (dspan || aspan) {
                if (dspan && aspan && row_owner_copy(op)) continue;
                if (dspan && !a && op->op == DROP) continue;
                if (aspan && !dst && (op->op == LENGTH || op->op == CHECK_INDEX || op->op == ROW_GET)) continue;
                return;
            }
        }
        if (dst && a && row_owner_copy(op)) {
            if (packed_owner_transfer(op)) continue;
            // Loan/clone interval checks are bounded compiler work.
            if (instructions > remaining / 4) return;
            remaining -= 4 * instructions;
            if (adjacent_row_clone(fn, op)) continue;
            if (row_read_loan(fn, groups, op, ends + op->dst)) { loans[op->dst] = true; continue; }
            return;
        }
        if (dst && a && op->op == ROW_CLONE) continue;
        if (dst && a && op->op == ROW_EXTEND) {
            const RowLayout *out = layouts[text_origin_root(groups, op->dst)], *in = layouts[text_origin_root(groups, op->a)];
            if (out->count != in->count || out->slots != in->slots ||
                (out->block == 1 && in->block == 1 && out->pitch != in->pitch)) return;
            for (unsigned j = 0; j < out->count; ++j)
                if (out->columns[j].width != in->columns[j].width ||
                    out->columns[j].first != in->columns[j].first || out->columns[j].slots != in->columns[j].slots) return;
            if (memcmp(row_leaves(out), row_leaves(in), out->slots * sizeof(RowLeaf))) return;
            continue;
        }
        if (dst && !a) {
            switch (op->op) {
            case ROW_NEW: case ROW_APPEND: case ROW_CLEAR: case ROW_REVERSE: case ROW_INSERT: case ROW_SET: case DROP: continue;
            case ROW_SORT: if (order.slots && order.slots[op->a]) continue; break;
            default: break;
            }
        } else if (a && !dst) {
            switch (op->op) {
            case LENGTH: case CHECK_INDEX: continue;
            case ROW_GET: case ROW_REMOVE: continue;
            case ROW_ORDER: if (order.slots && order.slots[op->dst]) continue; break;
            case POINTER_VIEW: if (op->native_cell && projected_width(op->imm)) continue; break;
            default: break;
            }
        }
        return;
    }
    if (snapshot_ends) for (int j = 1; j < fn->slots; ++j) {
        Instruction *drop = snapshot_ends[j].source_drop, *after = snapshot_ends[j].loan_drop;
        if (!drop) continue;
        Instruction **link = &fn->first;
        while (*link && *link != drop) link = &(*link)->next;
        if (!*link) fatal("lost statically extended row slice source");
        *link = drop->next;
        drop->next = after->next;
        after->next = drop;
        if (fn->last == after) fn->last = drop;
    }
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        if (!loans[j] || !ends[j].source_drop) continue;
        Instruction *drop = ends[j].source_drop, *after = ends[j].loan_drop;
        Instruction **link = &fn->first;
        while (*link && *link != drop) link = &(*link)->next;
        if (!*link) fatal("lost statically extended row source");
        *link = drop->next;
        drop->next = after->next;
        after->next = drop;
        if (fn->last == after) fn->last = drop;
    }
    for (Instruction **link = &fn->first; *link;) {
        Instruction *op = *link;
        if (row_owner_copy(op) && text_origin_marked(groups, op->dst) &&
            !packed_owner_transfer(op) && adjacent_row_clone(fn, op)) {
            op->next->a = op->a;
            *link = op->next;
        } else link = &op->next;
    }
    RowBorrow **borrows = views ? allocate((size_t)fn->slots * sizeof(*borrows)) : NULL;
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        if (!text_origin_marked(groups, j)) continue;
        int root = text_origin_root(groups, j);
        bool span = view_kind && view_kind[root] == SLICE_BORROW;
        fn->storage[j].list_home = true;
        fn->storage[j].unique_owner = !loans[j] && !span;
        fn->storage[j].borrowed_list = loans[j] || span;
        fn->storage[j].slice_home = span;
        if (span) {
            if (!borrows[root]) {
                borrows[root] = allocate(sizeof(RowBorrow));
                *borrows[root] = (RowBorrow){layouts[root], anchors[root]};
            }
            fn->storage[j].row_borrow = borrows[root];
        } else fn->storage[j].row_layout = (const char *)layouts[root];
        ranges[j].pinned = ranges[j].length_mutated = true;
    }
    if (views)
        for (int j = 1; j < fn->slots; ++j)
            if (views[j]) views[j]->row_slice_plan = view_kind[j];
    if (order.slots) {
        for (int j = fn->arguments + 1; j < fn->slots; ++j) {
            if (!order.slots[j]) continue;
            fn->storage[j].list_home = fn->storage[j].unique_owner = fn->storage[j].packed = true;
            ranges[j].pinned = ranges[j].length_mutated = true;
        }
        for (size_t j = 0; j < order.count; ++j) {
            Instruction *op = order.swaps[j];
            Instruction *next = next_index_move(op), *last = next_index_move(next);
            op->native_owner_move = next->native_owner_move = last->native_owner_move = true;
        }
    }
}

static void select_native_row_slices(Program *p) {
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->has_row_slices || i->restored || i->storage || i->resources ||
            i->needs_cleanup || i->external_variant || i->exported) continue;
        Storage *plan = allocate((size_t)i->slots * sizeof(*plan));
        Range *ranges = allocate((size_t)i->slots * sizeof(*ranges));
        i->storage = plan;
        unique_row_homes(i, ranges, p->proof_budget, true);
        i->storage = NULL;
        bool selected = false;
        for (Instruction *op = i->first; op; op = op->next) {
            if (!op->row_slice_plan) continue;
            selected = true;
            if (op->row_slice_plan == SLICE_COPY) {
                op->reasons |= 1u << E_MEMORY;
                i->reason_mask |= op->reasons & ~op->handled;
            }
        }
        if (selected) i->row_plan = plan;
    }
}

/* A temporary print snapshot can borrow its original native table only
 * when it has a single read-only use interval without owner mutation.
 * Fallible output edges leave the function (handlers are excluded). */
typedef struct { Instruction *source_drop, *loan_drop; } TableLoanEnd;

static bool native_collection_print_loan(Instance *fn, Instruction *copy, TableLoanEnd *end) {
    if (copy->dst <= fn->arguments || copy->a == copy->dst || copy->target ||
        copy->reasons || copy->pins || copy->resource || copy->inactive) return false;
    int source = copy->a, alias = copy->dst;
    bool formed = false, read = false, ended = false;
    Instruction *previous = NULL;
    for (Instruction *op = fn->first; op; previous = op, op = op->next) {
        if (op == copy) {formed = true; continue;}
        if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) {
            if (formed && !ended && op->op < KEEP_ALIVE) return false;
            continue;
        }
        int input = instruction_input_slots(op), output = instruction_output_slots(op);
        bool uses = (op->a > 0 && op->a <= alias && alias - op->a < input) ||
            (op->dst > 0 && op->dst <= alias && alias - op->dst < output) ||
            (op->b > 0 && op->b <= alias && alias - op->b < (op->op == VIEW ? 2 : 1)) || op->c == alias;
        if (uses) {
            if (!formed || ended) return false;
            if (op->op == PRINT && op->a == alias) read = true;
            else if (op->op == DROP && op->dst == alias && read) {
                ended = true;
                end->loan_drop = op;
            }
            else return false;
        }
        if (!formed || ended) continue;
        if ((op->target && !op->reasons) || op->op == LABEL || op->op == JUMP ||
            op->pins || op->resource || op->tail || op->op == PIN || op->op == UNPIN ||
            op->op == FINISH || op->op == PROPAGATE || inline_call(op)) return false;
        // A source's last direct use can precede its last borrowed use.
        // Move that one destruction after the final print-loan DROP.
        // No intervening rebind, transfer or control entry is admissible.
        if (op->op == DROP && op->dst == source) {
            if (end->source_drop || op->target || op->reasons || op->inactive ||
                op->profile != copy->profile || (previous && previous->op == COPY &&
                    previous->a == source && packed_owner_transfer(previous))) return false;
            end->source_drop = op;
            continue;
        }
        if (end->source_drop && (op->a == source || op->b == source || op->c == source)) return false;
        int changed = packed_mutation_list(op);
        switch (op->op) {
        case TABLE_NEW: case TABLE_CLEAR: case TABLE_PUT: case TABLE_REPLACE:
        case TABLE_UPDATE: case TABLE_COMBINE: case COPY: case CLONE: case DROP:
        case NEW_LIST: case APPEND: case SET: case EXTEND: case ARRAY_STORAGE:
            changed = op->dst;
            break;
        case TABLE_REMOVE: changed = op->a; break;
        default: break;
        }
        // Distinct selected owner slots cannot alias an allocation:
        // surviving COPYs are transfers or read-only print loans, and CLONE
        // creates independent storage. The source slot itself must survive.
        if (changed == source || (op->op == COPY && op->a == source && packed_owner_transfer(op)) ||
            op->op == POINTER_SET || (op->op == INVOKE && op->callee->pointers && op->callee->pointers->writes))
            return false;
    }
    return formed && read && ended;
}

typedef struct {
    Instruction *definition, *drop;
    size_t born, died;
} TableLoanMember;

static bool table_loan_range(const TableLoanMember *members, int slots, int first, int count) {
    if (!first || count <= 0) return false;
    if (first < 0 || first >= slots || count > slots - first) return true;
    for (int j = first; j < first + count; ++j)
        if (members[j].definition) return true;
    return false;
}

static bool table_loan_live(const TableLoanMember *members, int slot, size_t pc) {
    return members[slot].born < pc && pc < members[slot].died;
}

/* Read-only binding aliases of a unique table can all share the same
 * compile-time owner slot. Follow the explicit COPY graph, prove each
 * alias's closed read-only interval (including nested aliases), prevent
 * incoming jumps past formation, and keep the owner live through the
 * last borrowed use. No alias packet is required at execution time. */
static bool native_loan_read_call(Instruction *op, int slot, bool text) {
    if (!direct_argument_edge(op) || op->pins || op->resource || inline_call(op) ||
        slot < op->a || slot - op->a >= op->callee->arguments) return false;
    if (!text) return typed_table_argument(op->callee, slot - op->a);
    Instance *callee = op->callee;
    // The native result-span graph independently proved that this exact
    // packet remains live through every returned-view use. A borrowed
    // whole-header alias can therefore use that same closed packet loan;
    // its original owner is kept live through the packet's destruction.
    if (callee->typed_text_result == TEXT_HOME_SPAN &&
        (!callee->text_result_aliases || returned_span_sources(op)))
        return typed_text_argument(callee, slot - op->a);
    if (callee->typed_piece_result &&
        (!callee->text_result_aliases || !op->dst || piece_result_sources(op)))
        return typed_text_argument(callee, slot - op->a);
    // Every product text leaf is an immortal header or a distinct,
    // statically unique owner. No parameter loan escapes this call.
    if (typed_product_result_mask(callee)) return typed_text_argument(callee, slot - op->a);
    // Other view results may extend an unproven loan beyond the packet.
    return typed_text_argument(callee, slot - op->a) && !callee->result_text_view &&
           !callee->text_result_aliases && !text_view_type(callee->result) &&
           (abi_scalar(callee->result) || string(callee->result) || callee->result == VOID || callee->result == NEVER);
}

static bool native_table_read_call(Instruction *op, int slot) {
    return native_loan_read_call(op, slot, false);
}

typedef struct {
    Instruction *definition, *use;
    unsigned definitions, uses;
} TablePeerUse;

typedef struct {
    size_t *last_drop, *next_barrier;
    TablePeerUse *peers;
    size_t branches, copies;
    bool peers_valid;
} TableLoanIndex;

static void table_peer_range(TableLoanIndex *index, int slots, int first, int count,
                             Instruction *op, bool definition) {
    if (!first || !count) return;
    if (first < 0 || first >= slots || count < 0 || count > slots - first) {
        index->peers_valid = false;
        return;
    }
    for (int j = first; j < first + count; ++j) {
        TablePeerUse *use = index->peers + j;
        if (definition) { ++use->definitions; use->definition = op; }
        else { ++use->uses; use->use = op; }
    }
}

/* This is only a batching hint: every member still undergoes the
 * complete loan proof. Limit the batch to call packets formed by a
 * single COPY chain and consumed by a proven native read-only call. */
static size_t table_peer_end(Instance *fn, const TableLoanIndex *index, int slot, unsigned depth) {
    if (!index->peers_valid || slot <= fn->arguments || slot >= fn->slots || depth >= 12) return 0;
    const TablePeerUse *peer = index->peers + slot;
    Instruction *def = peer->definition, *use = peer->use;
    if (peer->definitions != 1 || peer->uses != 1 || !def || !use || def->op != COPY ||
        def->dst != slot || def->b || def->c || def->target || def->reasons ||
        def->resource || def->pins || def->inactive || !index->last_drop[slot]) return 0;
    if (native_table_read_call(use, slot)) return index->last_drop[slot];
    if (use->op != COPY || use->a != slot || use->dst == slot) return 0;
    size_t end = table_peer_end(fn, index, use->dst, depth + 1);
    if (!end) return 0;
    return end > index->last_drop[slot] ? end : index->last_drop[slot];
}

/* Cache lexical DROP positions once when many independent table aliases
 * need the same proof. The exact interval and CFG checks below are
 * unchanged; only their repeated search and proof-work charge differ. */
static bool native_owner_read_loan(Instance *fn, Instruction *copy, bool *loans, int *anchors,
                                   TableLoanEnd *ends, size_t instructions, size_t copy_pc,
                                   TableLoanIndex *index, size_t *budget, bool allow_defer) {
    int source = copy->a, alias = copy->dst;
    bool text = string((Type)copy->imm);
    bool packed = scalar_list_type((Type)copy->imm);
    bool parameter = !text && !packed && source <= fn->arguments && typed_table_argument(fn, source - 1);
    if ((!parameter && (source <= fn->arguments || loans[source])) ||
        alias <= fn->arguments || alias == source ||
        copy->target || copy->reasons || copy->pins || copy->resource || copy->inactive) return false;
    size_t slots = (size_t)fn->slots;
    size_t pc = 0, root_drop = 0;
    if (index->copies > 1) {
        if (!index->last_drop) {
            size_t cost = instructions + slots;
            if (cost > *budget) return false;
            *budget -= cost;
            index->last_drop = allocate(slots * sizeof(*index->last_drop));
            index->peers = allocate(slots * sizeof(*index->peers));
            index->next_barrier = allocate((instructions + 2) * sizeof(*index->next_barrier));
            index->peers_valid = true;
            for (Instruction *op = fn->first; op; op = op->next) {
                ++pc;
                if (op->target || op->op == LABEL) index->next_barrier[pc] = 1;
                if (op->op == DROP && op->dst > 0 && op->dst < fn->slots)
                    index->last_drop[op->dst] = pc;
                if (op->op == DROP || op->op >= KEEP_ALIVE || op->op == IF_TAG || op->op == IF_REASON) continue;
                int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                         op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
                int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
                table_peer_range(index, fn->slots, op->dst, instruction_output_slots(op), op, true);
                table_peer_range(index, fn->slots, op->a, instruction_input_slots(op), op, false);
                table_peer_range(index, fn->slots, op->b, bn, op, false);
                table_peer_range(index, fn->slots, op->c, cn, op, false);
            }
            size_t boundary = instructions + 1;
            for (pc = instructions; pc; --pc) {
                bool barrier = index->next_barrier[pc] != 0;
                index->next_barrier[pc] = boundary;
                if (barrier) boundary = pc;
            }
        }
        root_drop = index->last_drop[alias];
    } else {
        if (instructions > *budget) return false;
        *budget -= instructions;
        for (Instruction *op = fn->first; op; op = op->next) {
            ++pc;
            if (pc > copy_pc && op->op == DROP && op->dst == alias) root_drop = pc;
        }
    }
    if (root_drop <= copy_pc) return false;
    size_t cost = instructions + slots;
    if (cost > *budget) return false;
    *budget -= cost;
    TableLoanMember *members = allocate(slots * sizeof(*members));
    int *ids = allocate(slots * sizeof(*ids));
    size_t count = 0, first = 0, last = 0;
    size_t barrier = index->next_barrier ? index->next_barrier[copy_pc] : 0;
    size_t peer_end = barrier ? table_peer_end(fn, index, alias, 0) : 0;
    bool batch = !text && !packed && peer_end && peer_end < barrier, peer_open = batch;
    pc = 0;
    int last_alias = 0;
    TableLoanEnd end = {0};
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op == LABEL) op->target->position = pc;
        if (op == copy) {
            if (loans[alias]) return false;
            members[alias] = (TableLoanMember){.definition = op, .born = pc};
            ids[count++] = alias;
            first = pc;
            continue;
        }
        if (!first) continue;
        if (peer_open && (pc >= barrier ||
            (op->dst > 0 && op->dst <= source && source - op->dst < instruction_output_slots(op)) ||
            (op->op == TABLE_REMOVE && op->a == source))) peer_open = false;
        bool sibling = false;
        if (peer_open && op->op == COPY && op->a == source && pc >= root_drop) {
            size_t sibling_end = table_peer_end(fn, index, op->dst, 0);
            sibling = sibling_end && sibling_end < barrier;
            if (!sibling && packed_owner_transfer(op)) peer_open = false;
        }
        if (op->op == COPY && op->a && op->dst != op->a &&
            (members[op->a].definition || (op->a == source && (pc < root_drop || sibling)))) {
            if (op->dst <= fn->arguments || op->dst == source || loans[op->dst] ||
                members[op->dst].definition || op->imm != copy->imm || op->target ||
                op->reasons || op->pins || op->resource || op->inactive) return false;
            members[op->dst] = (TableLoanMember){.definition = op, .born = pc};
            ids[count++] = op->dst;
        }
        if (op->op == DROP && op->dst && members[op->dst].definition) {
            TableLoanMember *member = members + op->dst;
            if (op->target || op->reasons || op->pins || op->inactive) return false;
            // A fallible expression may emit DROP on alternative edges.
            // The borrowed slot owns nothing on any edge. Its lexical
            // envelope includes all those endpoints, and the source
            // allocation must survive through every possible read.
            member->drop = op;
            member->died = pc;
            last = pc;
            last_alias = op->dst;
            end.loan_drop = op;
        }
    }
    if (!first || !last || !count) return false;
    // A straight-line batch has no branch target in any member's
    // interior. In other regions charge the complete edge/member bound.
    size_t edges = batch && last < barrier ? 0 : index->branches;
    if (edges > *budget / count) return false;
    size_t checks = edges * count;
    size_t proof_work = checks > instructions ? checks : instructions;
    if (proof_work > *budget) return false;
    *budget -= proof_work;
    for (size_t j = 0; j < count; ++j)
        if (!members[ids[j]].drop) return false;
    pc = 0;
    bool read = false;
    size_t source_drop_pc = 0;
    Instruction *previous = NULL;
    for (Instruction *op = fn->first; op; previous = op, op = op->next) {
        ++pc;
        bool inside = loan_region_inside(first, last, pc);
        if (op->target && op->op != LABEL) {
            size_t target = op->target->position;
            if (op != copy && loan_region_external_entry(first, last, pc, target)) return false;
            if (loan_region_inside(first, last, target))
                for (size_t j = 0; j < count; ++j) {
                    TableLoanMember member = members[ids[j]];
                    if (loan_region_external_entry(member.born, member.died, pc, target)) return false;
                }
        }
        if (op->op != IF_TAG && op->op != IF_REASON && op->op < KEEP_ALIVE) {
            int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                     op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
            int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
            bool d = table_loan_range(members, fn->slots, op->dst, instruction_output_slots(op));
            bool a = table_loan_range(members, fn->slots, op->a, instruction_input_slots(op));
            bool b = table_loan_range(members, fn->slots, op->b, bn);
            bool c = table_loan_range(members, fn->slots, op->c, cn);
            if (d || a || b || c) {
                if (op == copy) {
                    if (!d || a || b || c) return false;
                } else if (op->op == COPY && d && !b && !c && members[op->dst].definition == op &&
                           ((a && table_loan_live(members, op->a, pc)) || (!a && op->a == source))) {
                    // A child borrower may also be formed directly from
                    // the owner, including a last-direct-use move that
                    // this proof replaces with a static loan.
                } else if (op->op == DROP && d && !a && !b && !c && members[op->dst].definition &&
                           members[op->dst].born < pc && pc <= members[op->dst].died) {
                    // End of this lexical alias interval.
                } else if (!d && !b && !c && a && direct_argument_edge(op)) {
                    if (packed || op->a <= 0 || op->a >= fn->slots ||
                        instruction_input_slots(op) > fn->slots - op->a) return false;
                    for (int j = 0; j < instruction_input_slots(op); ++j) {
                        int slot = op->a + j;
                        if (members[slot].definition &&
                            (!table_loan_live(members, slot, pc) || !native_loan_read_call(op, slot, text))) return false;
                    }
                    read = true;
                } else if (text && !d && a && !b && !c &&
                           ((whole_join_parts(fn, op) && !(op->imm & GROW_TEXT)) || native_format_shape_words(op))) {
                    // A join or interpolation reads a contiguous packet
                    // of input headers; a loan need not be its first part.
                    int parts = instruction_input_slots(op);
                    if (op->a <= 0 || op->a >= fn->slots || parts > fn->slots - op->a) return false;
                    for (int j = 0; j < parts; ++j) {
                        int slot = op->a + j;
                        if (members[slot].definition &&
                            (!table_loan_live(members, slot, pc) ||
                             (op->op == TEXT_FORMAT && !byte_string((unsigned char)op->text[j])))) return false;
                    }
                    read = true;
                } else {
                    if (d || c || (a && (!members[op->a].definition || !table_loan_live(members, op->a, pc))) ||
                        (b && (!members[op->b].definition || !table_loan_live(members, op->b, pc)))) return false;
                    bool read_a = op->op == LENGTH || op->op == TABLE_GET || op->op == TABLE_STEP ||
                        op->op == TABLE_READ || op->op == TABLE_EQUAL || op->op == TABLE_COMBINE ||
                        op->op == TABLE_UPDATE || op->op == TABLE_COLLECT || op->op == CLONE || op->op == PRINT ||
                        (native_header_list_type((Type)copy->imm) && op->op == STRING_OP && (op->imm & 255) == JOIN);
                    bool read_b = op->op == TABLE_EQUAL || op->op == TABLE_COMBINE;
                    if (text) {
                        read_a = whole_text_read(fn, op) || native_text_transform(fn, op) ||
                                 whole_text_operation(fn, op);
                        read_b = text_predicate_shape(fn, op) || whole_text_operation(fn, op);
                    }
                    if (packed) {
                        read_a = (list_read_operation(op, op->a) && op->op != ITER_BEGIN &&
                                  op->op != ITER_END && op->op != ITER_NEXT && op->op != ITER_LOAD &&
                                  op->op != PREFETCH) || op->op == CLONE;
                        read_b = false;
                    }
                    if ((a && !read_a) || (b && !read_b)) return false;
                    read = true;
                }
            }
        }
        if (!inside) continue;
        if (op->pins || op->resource || op->tail || op->op == PIN || op->op == UNPIN ||
            inline_call(op) || (op->op == LABEL && loop_directive(op->target)) ||
            op->op == POINTER_SET || (op->callee && op->callee->pointers && op->callee->pointers->writes))
            return false;
        if (parameter && op->op == DROP && op->dst == source) continue;
        if (op->op == DROP && op->dst == source) {
            Instruction *next = op->next;
            // Failure cleanup may destroy the owner on a terminating edge
            // before other (unreached) lexical alias uses. Keep that DROP.
            while (next && (next->op == DROP || next->op >= KEEP_ALIVE)) next = next->next;
            if (next && ((next->op == PROPAGATE && !next->target) || next->op == FINISH)) continue;
        }
        if (op->op == DROP && op->dst == source && !end.source_drop &&
            !op->target && !op->reasons && !op->inactive && op->profile == copy->profile &&
            !(previous && previous->op == COPY && previous->a == source && packed_owner_transfer(previous) &&
              members[previous->dst].definition != previous)) {
            end.source_drop = op;
            source_drop_pc = pc;
            continue;
        }
        if (end.source_drop && (op->op == FINISH || op->op == PROPAGATE)) return false;
        if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        bool writes = op->dst > 0 && op->dst <= source && source - op->dst < instruction_output_slots(op);
        if (packed) {
            int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                     op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
            int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
            if ((op->b && source >= op->b && source - op->b < bn) ||
                (op->c && source >= op->c && source - op->c < cn)) return false;
            if (op->a && source >= op->a && source - op->a < instruction_input_slots(op) &&
                !list_read_operation(op, source) && op->op != CLONE &&
                !(op->op == COPY && op->a == source && members[op->dst].definition == op)) return false;
        }
        bool failure_move = false;
        if (text && op->op == FAIL && typed_outcome_payload(op) && op->a &&
            source >= op->a && source - op->a < value_slots(typed_outcome_payload(op))) {
            unsigned field = (unsigned)(source - op->a);
            failure_move = field >= 64 || !(op->outcome_local_text_loans & (UINT64_C(1) << field));
        }
        if (writes || failure_move || (op->op == TABLE_REMOVE && op->a == source) ||
            (text && (repeat_last_use_shape(op) || validation_last_use_shape(op)) && op->a == source) ||
            (op->op == COPY && op->a == source && packed_owner_transfer(op) &&
             members[op->dst].definition != op)) return false;
        if (end.source_drop && (op->a == source || op->b == source || op->c == source)) return false;
    }
    if (!read) return false;
    if (source_drop_pc) {
        if (!allow_defer || instructions > *budget) return false;
        *budget -= instructions;
        // The precise old-drop-to-last-loan interval must be closed under
        // every explicit branch, including handled fallible edges.
        // The ordinary lexical fallthrough enters at the old drop and
        // exits after the loan. Null failure targets unwind the frame.
        pc = 0;
        for (Instruction *op = fn->first; op; op = op->next) {
            ++pc;
            if (!op->target || op->op == LABEL) continue;
            size_t target = op->target->position;
            if (!loan_drop_edge_closed(source_drop_pc, last, pc, target)) return false;
        }
    }
    for (size_t j = 0; j < count; ++j) {
        int slot = ids[j];
        loans[slot] = true;
        anchors[slot] = source;
    }
    if (end.source_drop) ends[last_alias] = end;
    return true;
}

/* Select ordinary whole strings whose storage never needs a shared
 * allocation reference. Writes use the unique kernel, copies are moves,
 * and read-only native spans are borrowed for their statically checked
 * lifetimes. Unsupported operations keep their explicit legacy lane. */
static void unique_whole_text_homes(Instance *fn, size_t budget) {
    if (fn->needs_cleanup || fn->resources || fn->pointers || fn->has_handlers ||
        native_frame(fn) != FULL_FRAME) return;
    bool any = false;
    for (int j = fn->arguments + 1; j < fn->slots; ++j) any |= local_whole_owner(fn, j);
    if (!any) return;
    size_t instructions = 0;
    bool needs_loans = false;
    TableLoanIndex index = {0};
    for (Instruction *op = fn->first; op; op = op->next) {
        ++instructions;
        if (op->target && op->op != LABEL) ++index.branches;
        if (op->op == COPY && string((Type)op->imm)) {
            ++index.copies;
            needs_loans |= local_whole_owner(fn, op->a) && local_whole_owner(fn, op->dst) &&
                           !packed_owner_transfer(op);
        }
        if (op->pins || op->resource || op->op == ACQUIRE || op->op == ENTER_SCOPE || op->op == EXIT_SCOPE ||
            op->op == SCHED_OPEN || op->op == GROUP_ENTER || op->op == OPEN_NODES) return;
    }
    bool *loans = needs_loans ? allocate((size_t)fn->slots * sizeof(*loans)) : NULL;
    int *anchors = needs_loans ? allocate((size_t)fn->slots * sizeof(*anchors)) : NULL;
    TableLoanEnd *ends = needs_loans ? allocate((size_t)fn->slots * sizeof(*ends)) : NULL;
    TextOrigin local[32], *groups = local;
    size_t bytes = (size_t)fn->slots * sizeof(*groups);
    if (fn->slots > 32) groups = allocate(bytes);
    else memset(groups, 0, bytes);
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if ((op->op == COPY || repeat_last_use_shape(op) || validation_last_use_shape(op)) &&
            local_whole_owner(fn, op->a) && local_whole_owner(fn, op->dst))
            text_origin_link(groups, op->a, op->dst);
    size_t pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        bool a = local_whole_owner(fn, op->a), dst = local_whole_owner(fn, op->dst);
        if (op->op == COPY && fn->whole_text_borrows && fn->whole_text_borrows[op->dst] &&
            fn->storage[op->dst].text_home == TEXT_HOME_BORROWED_HEADER) continue;
        if (op->op == COPY && a && dst && string((Type)op->imm)) {
            groups[op->dst].defined = true;
            if (!packed_owner_transfer(op) && (!loans ||
                (!loans[op->dst] && !native_owner_read_loan(fn, op, loans, anchors, ends,
                    instructions, pc, &index, &budget, false)))) groups[op->dst].blocked = true;
            continue;
        }
        if (a && dst && validation_last_use_shape(op)) {
            groups[op->dst].defined = true;
            continue;
        }
        if (op->op == FINISH && fn->typed_product_owned && op->a) continue;
        if (op->op == FINISH && a && fn->typed_text_unique_result) continue;
        bool producer = dst && (unique_text_producer(fn, op) ||
            (a && repeat_last_use_shape(op)) ||
            (op->op == TABLE_REMOVE && native_table_owned_items(fn->storage[op->a])) ||
            ((op->op == POP || op->op == REMOVE) && fn->storage[op->a].header_list_home &&
             !fn->storage[op->a].header_list_static) ||
            (op->op == STRING_OP && (op->imm & 255) == JOIN &&
             (fn->storage[op->a].header_list_home || fn->storage[op->a].view_list_home)));
        if (producer) {
            groups[op->dst].defined = groups[op->dst].whole = true;
            continue;
        }
        bool read = whole_text_read(fn, op);
        if (header_search_list(op) && fn->storage[header_search_list(op)].header_list_home) continue;
        if ((op->op == TABLE_GET || op->op == TABLE_REMOVE) &&
            native_text_key_table_type(native_table_operation(fn->storage, op)) &&
            local_whole_owner(fn, op->b)) continue;
        if ((op->op == TABLE_NEW || op->op == TABLE_PUT) &&
            native_table_owned_keys(fn->storage[op->dst]) && local_whole_owner(fn, op->a)) continue;
        if (native_table_owned_items(fn->storage[op->dst]) &&
            (((op->op == TABLE_NEW || op->op == TABLE_PUT) && local_whole_owner(fn, op->b)) ||
             (op->op == TABLE_REPLACE && local_whole_owner(fn, op->a)))) continue;
        bool view = a && text_view_shape(op) && fn->storage[op->dst].text_home == TEXT_HOME_SPAN;
        bool pieces = a && view_list_producer(fn, op) && fn->storage[op->dst].view_list_home &&
                      fn->storage[op->dst].view_list_borrowed_source;
        if ((read && !dst) || view || pieces || (dst && native_text_edit(fn, op)) ||
            (a && (op->op == APPEND || op->op == SET) && fn->storage[op->dst].header_list_home) ||
            (op->op == INSERT && fn->storage[op->dst].header_list_home && local_whole_owner(fn, op->b))) continue;
        // Direct typed text arguments borrow their source. A separately
        // proven unique result is a new owner in the caller's home.
        if (op->op == INVOKE && !op->dispatch && !op->tail && op->callee->typed_arguments) {
            if (product_result_call(op)) {
                for (int j = 0; j < op->callee->results; ++j) {
                    if (op->callee->typed_product_owned & (UINT64_C(1) << j))
                        groups[op->dst + j].defined = groups[op->dst + j].whole = true;
                    else fixed_block_range(groups, fn->slots, op->dst + j, 1);
                }
            } else if (dst && op->callee->typed_text_unique_result)
                groups[op->dst].defined = groups[op->dst].whole = true;
            else fixed_block_range(groups, fn->slots, op->dst, call_outputs(op));
            for (int j = 0; j < call_inputs(op); ++j)
                if (local_whole_owner(fn, op->a + j) && !typed_text_argument(op->callee, j))
                    groups[op->a + j].blocked = true;
            if (op->b && local_whole_owner(fn, op->b)) groups[op->b].blocked = true;
            continue;
        }
        int second = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                     op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        fixed_block_range(groups, fn->slots, op->dst, instruction_output_slots(op));
        fixed_block_range(groups, fn->slots, op->a, instruction_input_slots(op));
        fixed_block_range(groups, fn->slots, op->b, second);
        fixed_block_range(groups, fn->slots, op->c, third);
    }
    text_origin_finish(groups, fn->slots);
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        if (!local_whole_owner(fn, j) || !text_origin_whole(groups, j)) continue;
        if (anchors && anchors[j]) {
            if (!fn->whole_text_borrows)
                fn->whole_text_borrows = allocate((size_t)fn->slots * sizeof(*fn->whole_text_borrows));
            fn->whole_text_borrows[j] = anchors[j];
            fn->storage[j].text_home = TEXT_HOME_BORROWED_HEADER;
        } else fn->storage[j].unique_owner = true;
    }
}

static bool local_native_table_type(Type type) {
    return plain_scalar_table_type(type) || native_text_key_table_type(type) || native_text_item_table_type(type);
}

/* Static header origins may flow through any number of local copies and
 * rebindings. Account for every defining instruction and every use of the
 * group before any related table commits to this representation. */
typedef struct {
    TextOrigin *origins;
    unsigned char *width;
    int *table;
    Instruction **read;
    bool *literal, *multiple_reads, *borrowed, *taken;
} StaticTableKeys;

static int table_key_operand(Instruction *op) {
    return op->op == TABLE_NEW || op->op == TABLE_PUT ? op->a :
           op->op == TABLE_GET || op->op == TABLE_REMOVE ? op->b : 0;
}

static int table_item_operand(Instruction *op) {
    return op->op == TABLE_NEW || op->op == TABLE_PUT ? op->b :
           op->op == TABLE_REPLACE ? op->a : 0;
}

static bool table_item_output(Instruction *op) {
    return (op->op == TABLE_READ && (uint32_t)op->imm) ||
           (op->op == TABLE_GET && !(uint32_t)op->imm) || op->op == TABLE_REMOVE;
}

static void table_key_width(StaticTableKeys plan, int slot, unsigned width) {
    int root = text_origin_root(plan.origins, slot);
    if (plan.width[root] && plan.width[root] != width) plan.origins[root].blocked = true;
    plan.width[root] = (unsigned char)width;
}

static StaticTableKeys static_table_keys(Instance *fn, TextOrigin *tables, Type *types,
                                         int *parents, bool copies) {
    size_t slots = (size_t)fn->slots;
    StaticTableKeys plan = {.origins = allocate(slots * sizeof(TextOrigin)),
                            .width = allocate(slots), .table = allocate(slots * sizeof(int)),
                            .read = allocate(slots * sizeof(Instruction *)), .literal = allocate(slots),
                            .multiple_reads = allocate(slots), .borrowed = allocate(slots), .taken = allocate(slots)};
    TextOrigin *origins = plan.origins;
    for (int j = 0; j < fn->slots; ++j) origins[j].parent = j;
    if (copies) for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == COPY && whole_copy(fn, op) && !text_view_type((Type)op->imm) && !op->inactive)
            text_origin_link(origins, op->dst, op->a);
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == DROP || op->op >= KEEP_ALIVE || op->op == IF_TAG || op->op == IF_REASON) continue;
        if (copies && op->op == COPY && whole_copy(fn, op) && !text_view_type((Type)op->imm) && !op->inactive) {
            origins[op->dst].defined = true;
            table_key_width(plan, op->dst, text_width((Type)op->imm));
            continue;
        }
        if ((op->op == TEXT || op->op == TEXT16) && op->dst > fn->arguments &&
            !op->inactive && !op->target && !op->reasons) {
            origins[op->dst].defined = origins[op->dst].whole = true;
            plan.literal[text_origin_root(origins, op->dst)] = true;
            table_key_width(plan, op->dst, op->op == TEXT16 ? 2 : 1);
            continue;
        }
        int key = table_key_operand(op), table = native_table_slot(op);
        bool key_read = false, key_output = false;
        if (table && !op->inactive) {
            int root = text_origin_root(tables, table);
            Type type = types[root];
            bool items = native_text_item_table_type(type);
            if (native_text_key_table_type(type) || items) {
                Type header_type = items ? table_item(type) : table_key(type);
                if (items) key = table_item_operand(op);
                if (key > fn->arguments) {
                    int origin = text_origin_root(origins, key);
                    table_key_width(plan, key, text_width(header_type));
                    if (plan.table[origin]) link_dependency(parents, root, plan.table[origin]);
                    else plan.table[origin] = root;
                    key_read = true;
                }
                if (op->dst > fn->arguments && (items ? table_item_output(op) :
                    ((op->op == TABLE_READ && !(uint32_t)op->imm) ||
                     (op->op == TABLE_REMOVE && !table_item(type))))) {
                    int origin = text_origin_root(origins, op->dst);
                    table_key_width(plan, op->dst, text_width(header_type));
                    if (plan.table[origin]) link_dependency(parents, root, plan.table[origin]);
                    else plan.table[origin] = root;
                    origins[op->dst].defined = origins[op->dst].whole = key_output = true;
                    if (op->op == TABLE_READ || (items && (op->op == TABLE_GET || op->op == TABLE_REMOVE))) {
                        if (plan.read[origin] && plan.read[origin] != op) plan.multiple_reads[origin] = true;
                        else plan.read[origin] = op;
                    }
                }
            }
        }
        if (!key_output) fixed_block_range(origins, fn->slots, op->dst, instruction_output_slots(op));
        bool header_read = op->op == LENGTH || (op->op == PRINT && string((Type)op->imm));
        if (!header_read && !(key_read && key == op->a && instruction_input_slots(op) == 1))
            fixed_block_range(origins, fn->slots, op->a, instruction_input_slots(op));
        int second = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                     op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        if (!(key_read && key == op->b && second == 1))
            fixed_block_range(origins, fn->slots, op->b, second);
        fixed_block_range(origins, fn->slots, op->c, third);
    }
    for (int j = 1; j <= fn->arguments; ++j) origins[j].blocked = true;
    text_origin_finish(origins, fn->slots);
    return plan;
}

static int table_owner_slot(const bool *loans, const int *anchors, int slot) {
    return slot && loans[slot] && anchors[slot] ? anchors[slot] : slot;
}

/* A header borrowed from an owning table must be used only within a
 * closed region that preserves that exact table owner and its entries.
 * A re-entered loop may form a new loan, but cannot skip formation. */
static bool owning_column_loan(Instance *fn, StaticTableKeys plan, int root, bool key,
                               const bool *loans, const int *anchors, TableLoanEnd *end,
                               size_t instructions, size_t *budget) {
    if (!plan.read[root] || plan.multiple_reads[root] || plan.literal[root] ||
        instructions > *budget / 2) return false;
    *budget -= 2 * instructions;
    int source = table_owner_slot(loans, anchors, plan.read[root]->a);
    bool parameter = source > 0 && source <= fn->arguments && typed_table_argument(fn, source - 1);
    if ((!parameter && source <= fn->arguments) || source >= fn->slots) return false;
    size_t first = 0, last = 0, pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op == LABEL) op->target->position = pc;
        if (op == plan.read[root]) first = pc;
        if (op->op == DROP || op->op >= KEEP_ALIVE || op->op == IF_TAG || op->op == IF_REASON) continue;
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        if (snapshot_group_access(plan.origins, fn->slots, op->dst, instruction_output_slots(op), root) ||
            snapshot_group_access(plan.origins, fn->slots, op->a, instruction_input_slots(op), root) ||
            snapshot_group_access(plan.origins, fn->slots, op->b, bn, root) ||
            snapshot_group_access(plan.origins, fn->slots, op->c, cn, root)) {
            if (!first) return false;
            last = pc;
            end->loan_drop = op;
        }
    }
    if (!first || last < first) return false;
    ++last;
    size_t source_drop = 0;
    pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->target && op->op != LABEL && loan_region_external_entry(first, last, pc, op->target->position))
            return false;
        if (!loan_region_inside(first, last, pc) || op->op >= KEEP_ALIVE ||
            op->op == IF_TAG || op->op == IF_REASON) continue;
        if (op->op == POINTER_SET || (op->callee && op->callee->pointers && op->callee->pointers->writes))
            return false;
        int destination = table_owner_slot(loans, anchors, op->dst);
        int a = table_owner_slot(loans, anchors, op->a);
        if (parameter && op->op == DROP && op->dst == source) continue;
        if (op->op == DROP && op->dst == source) {
            Instruction *next = op->next;
            while (next && (next->op == DROP || next->op >= KEEP_ALIVE)) next = next->next;
            if (next && ((next->op == PROPAGATE && !next->target) || next->op == FINISH)) continue;
        }
        if (op->op == DROP && op->dst != source && loans[op->dst]) continue;
        if (op->op == DROP && op->dst == source && !source_drop &&
            !op->target && !op->reasons && !op->pins && !op->inactive &&
            op->profile == plan.read[root]->profile) {
            source_drop = pc;
            end->source_drop = op;
            continue;
        }
        if (source_drop && (op->op == FINISH || op->op == PROPAGATE ||
                           op->a == source || op->b == source || op->c == source)) return false;
        if ((destination == source && (!key || op->op != TABLE_REPLACE) &&
             !(op->op == COPY && op->dst != source && loans[op->dst])) ||
            (a == source && op->op == TABLE_REMOVE) ||
            (a == source && op->op == COPY && packed_owner_transfer(op) && !loans[op->dst]))
            return false;
    }
    if (source_drop) {
        pc = 0;
        for (Instruction *op = fn->first; op; op = op->next) {
            ++pc;
            if (op->target && op->op != LABEL &&
                !loan_drop_edge_closed(source_drop, last, pc, op->target->position)) return false;
        }
    }
    return true;
}

/* Lookup does not store its key. A directly created unique whole string
 * can be borrowed for that call, even when the stored keys are static. */
static bool direct_whole_key_source(Instance *fn, const HeaderUse *uses, int slot,
                                    unsigned width, bool static_ok, unsigned depth) {
    if (depth >= 12 || !uses || slot <= fn->arguments || slot >= fn->slots) return false;
    const HeaderUse *u = uses + slot;
    Instruction *def = u->definition;
    if (u->definitions != 1 || u->uses != 1 || !def || def->inactive) return false;
    if (def->op == TEXT || def->op == TEXT16)
        return static_ok && (def->op == TEXT16 ? 2u : 1u) == width && !def->target && !def->reasons;
    if ((def->op == INPUT && !def->a && !def->b && !def->c) || typed_scalar_format(def)) return width == 1;
    if (def->op == COPY && whole_copy(fn, def) && packed_owner_transfer(def) &&
        !text_view_type((Type)def->imm) && text_width((Type)def->imm) == width)
        return direct_whole_key_source(fn, uses, def->a, width, static_ok, depth + 1);
    if (def->op == TRANSCODE && native_text_transform(fn, def) &&
        text_width((Type)def->imm) == width)
        return direct_whole_key_source(fn, uses, def->a, 3 - width, true, depth + 1);
    if (def->op == CONCAT && whole_text_operation(fn, def) &&
        (def->imm & WIDE_TEXT ? 2u : 1u) == width)
        return direct_whole_key_source(fn, uses, def->a, width, true, depth + 1) &&
               direct_whole_key_source(fn, uses, def->b, width, true, depth + 1);
    if (native_unary_text_shape(def) && native_text_transform(fn, def) &&
        text_width((Type)(def->imm >> 8)) == width)
        return direct_whole_key_source(fn, uses, def->a, width, true, depth + 1);
    return false;
}

static bool borrowed_query_header(Instance *fn, const HeaderUse *uses, int slot,
                                  unsigned width, unsigned depth) {
    if (slot <= 0 || slot >= fn->slots || depth >= 12) return false;
    if (slot <= fn->arguments)
        return typed_text_argument(fn, slot - 1) &&
               text_width(packet_argument_type(fn, slot - 1)) == width;
    if (!uses || uses[slot].definitions != 1 || uses[slot].uses != 1) return false;
    Instruction *def = uses[slot].definition;
    if (!def || def->inactive || def->target || def->reasons) return false;
    if (def->op == TEXT || def->op == TEXT16) return (def->op == TEXT16 ? 2u : 1u) == width;
    return def->op == COPY && whole_copy(fn, def) && !text_view_type((Type)def->imm) &&
           text_width((Type)def->imm) == width &&
           borrowed_query_header(fn, uses, def->a, width, depth + 1);
}

static bool direct_table_query(Instance *fn, const HeaderUse *uses, int slot, Type type, bool whole) {
    unsigned width = text_width(table_key(type));
    return whole && (borrowed_query_header(fn, uses, slot, width, 0) ||
                     direct_whole_key_source(fn, uses, slot, width, false, 0));
}

static HeaderUse *table_header_uses(Instance *fn) {
    HeaderUse *keys = allocate((size_t)fn->slots * sizeof(*keys));
    {
        int pc = 0;
        for (Instruction *op = fn->first; op; op = op->next) {
            ++pc;
            if (op->op == DROP || op->op >= KEEP_ALIVE || op->op == IF_TAG || op->op == IF_REASON) continue;
            int outputs = instruction_output_slots(op);
            for (int j = op->dst; j && j < fn->slots && j - op->dst < outputs; ++j) {
                ++keys[j].definitions;
                keys[j].definition = op;
            }
            int second = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                         op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
            int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
            bool simple_read = op->op == LENGTH || (op->op == PRINT &&
                (string(instruction_type(op->imm)) || native_header_list_type(instruction_type(op->imm)))) ||
                (op->op == STRING_OP && (op->imm & 255) == JOIN);
            header_use_range(keys, fn->slots, op->a, instruction_input_slots(op), simple_read, pc);
            header_use_range(keys, fn->slots, op->b, second, false, pc);
            header_use_range(keys, fn->slots, op->c, third, false, pc);
        }
    }
    return keys;
}

static void unique_table_homes(Instance *fn, Range *ranges, size_t budget, bool plan_only) {
    if (fn->resources || fn->needs_cleanup || fn->receiver_result || fn->pin_slots ||
        fn->external_imports || fn->external_variant || fn->function->inlining == INLINE_CALL ||
        fn->has_handlers || fn->directives) return;
    bool found = fn->typed_table_arguments != 0 || fn->typed_table_result, text_keys = false;
    for (int j = 1; j <= fn->arguments; ++j) if (typed_table_argument(fn, j - 1)) {
        Type type = packet_argument_type(fn, j - 1);
        text_keys |= native_text_key_table_type(type) || native_text_item_table_type(type);
    }
    bool whole_keys = !fn->tail_slots && !fn->tail_loop && !fn->pointers;
    size_t instructions = 0;
    TableLoanIndex loan_index = {0};
    for (Instruction *op = fn->first; op; op = op->next) {
        ++instructions;
        if (op->target && op->op != LABEL) ++loan_index.branches;
        if (op->op == COPY && (table_type((Type)op->imm) || native_header_list_type((Type)op->imm)))
            ++loan_index.copies;
        if (op->pins || op->resource || op->tail || inline_call(op) ||
            op->op == PIN || op->op == UNPIN || op->op == ACQUIRE ||
            (op->op == LABEL && loop_directive(op->target))) return;
        if (op->op == ENTER_SCOPE || op->op == EXIT_SCOPE || op->op == GROUP_ENTER ||
            op->op == SCHED_OPEN || op->op == UNWIND_DUTIES || op->op == OPEN_NODES) whole_keys = false;
        if (table_result_call(op)) {
            found = true;
            text_keys |= native_text_key_table_type(op->callee->result) || native_text_item_table_type(op->callee->result);
        }
        if (op->op == TABLE_NEW || op->op == TABLE_CLEAR) {
            found |= local_native_table_type((Type)op->imm);
            text_keys |= native_text_key_table_type((Type)op->imm) || native_text_item_table_type((Type)op->imm);
        }
    }
    if (!found) return;
    HeaderUse *keys = text_keys ? table_header_uses(fn) : NULL;
    TextOrigin *groups = allocate((size_t)fn->slots * sizeof(*groups));
    Type *types = allocate((size_t)fn->slots * sizeof(*types));
    int *parents = allocate((size_t)fn->slots * sizeof(*parents));
    bool *loans = allocate((size_t)fn->slots * sizeof(*loans));
    int *anchors = allocate((size_t)fn->slots * sizeof(*anchors));
    TableLoanEnd *ends = allocate((size_t)fn->slots * sizeof(*ends));
    TableLoanEnd *column_ends = text_keys ? allocate((size_t)fn->slots * sizeof(*column_ends)) : NULL;
    bool *blocked = allocate((size_t)fn->slots * sizeof(*blocked));
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = parents[j] = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if ((op->op == COPY || (op->op == CLONE && !plain_scalar_table_type((Type)op->imm))) &&
            (table_type((Type)op->imm) || scalar_list_type((Type)op->imm) || native_header_list_type((Type)op->imm)))
            text_origin_link(groups, op->dst, op->a);
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op != TABLE_NEW && op->op != TABLE_CLEAR && op->op != TABLE_COMBINE && op->op != TABLE_COLLECT &&
            !(op->op == CLONE && plain_scalar_table_type((Type)op->imm)) && !table_result_call(op)) continue;
        Type type = table_result_call(op) ? op->callee->result :
                    op->op == TABLE_COMBINE ? (Type)(op->imm >> 32) :
                    op->op == TABLE_COLLECT ? instruction_type(op->imm) : (Type)op->imm;
        int root = text_origin_root(groups, op->dst);
        if (!(op->op == TABLE_COLLECT ? (scalar_list_type(type) || native_header_list_type(type)) : local_native_table_type(type))) {
            groups[root].blocked = true;
            continue;
        }
        if (types[root] && types[root] != type) groups[root].blocked = true;
        types[root] = type;
        groups[root].whole = true;
        groups[op->dst].defined = true;
    }
    for (int j = 1; j <= fn->arguments; ++j) {
        if (!typed_table_argument(fn, j - 1)) continue;
        int root = text_origin_root(groups, j);
        Type type = packet_argument_type(fn, j - 1);
        if (types[root] && types[root] != type) groups[root].blocked = true;
        types[root] = type;
        groups[root].whole = groups[j].defined = true;
        loans[j] = true;
    }
    StaticTableKeys static_keys = text_keys ? static_table_keys(fn, groups, types, parents, whole_keys) :
                                                 (StaticTableKeys){0};
    enum { KEY_STATIC = 1, KEY_OWNED = 2 };
    unsigned char *key_modes = text_keys ? allocate((size_t)fn->slots) : NULL;
    // A read-only parameter may borrow either static or unique text
    // columns. The common layout is a header-pointer column; select the
    // nullable read kernel and prove any header loan within the callee.
    // This compile-time mode never grants destruction rights or travels
    // in the emitted pointer packet.
    if (key_modes) for (int j = 1; j <= fn->arguments; ++j) {
        if (!typed_table_argument(fn, j - 1)) continue;
        int root = text_origin_root(groups, j);
        if (native_text_key_table_type(types[root]) || native_text_item_table_type(types[root]))
            key_modes[root] = KEY_OWNED;
    }
    if (key_modes) for (Instruction *op = fn->first; op; op = op->next) {
        if (!table_result_call(op)) continue;
        int root = text_origin_root(groups, op->dst);
        if (!native_text_key_table_type(types[root]) && !native_text_item_table_type(types[root])) continue;
        unsigned mode = op->callee->typed_table_result;
        if (mode == TABLE_RESULT_STATIC_TEXT) key_modes[root] |= KEY_STATIC;
        else if (mode == TABLE_RESULT_OWNED_TEXT) key_modes[root] |= KEY_OWNED;
        else groups[root].blocked = true;
    }
    if (key_modes) for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op != TABLE_NEW && op->op != TABLE_PUT && op->op != TABLE_REPLACE) continue;
        int root = text_origin_root(groups, op->dst);
        Type type = types[root];
        bool item = native_text_item_table_type(type);
        if (!native_text_key_table_type(type) && !item) continue;
        int header = item ? table_item_operand(op) : table_key_operand(op);
        if (!header) continue;
        if (static_keys.origins && text_origin_whole(static_keys.origins, header))
            key_modes[root] |= KEY_STATIC;
        else if (whole_keys && direct_whole_key_source(fn, keys, header,
                 text_width(item ? table_item(type) : table_key(type)), false, 0))
            key_modes[root] |= KEY_OWNED;
        else groups[root].blocked = true;
        if (key_modes[root] == (KEY_STATIC | KEY_OWNED)) groups[root].blocked = true;
    }
    if (key_modes) for (int j = 1; j < fn->slots; ++j)
        if (key_modes[j] == (KEY_STATIC | KEY_OWNED)) groups[j].blocked = true;
    if (key_modes) for (Instruction *op = fn->first; op; op = op->next) {
        if (!op->dst || !op->a || key_modes[text_origin_root(groups, op->a)] != KEY_OWNED) continue;
        Type type = types[text_origin_root(groups, op->a)];
        bool item = native_text_item_table_type(type);
        if (item ? !table_item_output(op) : (op->op != TABLE_READ || (uint32_t)op->imm)) continue;
        int origin = text_origin_root(static_keys.origins, op->dst);
        if (item && op->op == TABLE_REMOVE) static_keys.taken[origin] = true;
        else static_keys.borrowed[origin] = true;
        if (static_keys.read[origin] != op) static_keys.multiple_reads[origin] = true;
        static_keys.read[origin] = op;
    }
    size_t loan_pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++loan_pc;
        if (op->op >= KEEP_ALIVE || op->op == IF_TAG || op->op == IF_REASON) continue;
        bool dst = cell_group_range(groups, fn->slots, op->dst, instruction_output_slots(op));
        bool a = cell_group_range(groups, fn->slots, op->a, instruction_input_slots(op));
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        bool b = cell_group_range(groups, fn->slots, op->b, bn);
        bool c = cell_group_range(groups, fn->slots, op->c, cn);
        if (!dst && !a && !b && !c) continue;
        if (!op->inactive && !c && !path_indices(op)) {
            if (direct_argument_edge(op) && !b && (a || dst)) {
                int count = instruction_input_slots(op);
                if (count && (op->a <= 0 || op->a >= fn->slots ||
                    count > fn->slots - op->a)) goto block_table;
                bool read = !dst || (table_result_call(op) && op->dst > fn->arguments &&
                    !loans[op->dst] && !typed_table_argument(fn, text_origin_root(groups, op->dst) - 1) &&
                    types[text_origin_root(groups, op->dst)] == op->callee->result);
                for (int j = 0; j < count; ++j) {
                    int slot = op->a + j;
                    if (!text_origin_marked(groups, slot)) continue;
                    int root = text_origin_root(groups, slot);
                    if (!local_native_table_type(types[root]) || !native_table_read_call(op, slot) ||
                        packet_argument_type(op->callee, j) != types[root]) read = false;
                }
                if (read) continue;
            }
            int dr = op->dst ? text_origin_root(groups, op->dst) : 0;
            int ar = op->a ? text_origin_root(groups, op->a) : 0;
            int br = op->b ? text_origin_root(groups, op->b) : 0;
            if (fn->typed_table_result && op->op == FINISH && a && !dst && !b &&
                !op->split_result && op->a > fn->arguments && !loans[op->a] &&
                !typed_table_argument(fn, ar - 1) && types[ar] == fn->result &&
                (Type)op->imm == fn->result) continue;
            bool parameter = (dr && typed_table_argument(fn, dr - 1)) ||
                             (ar && typed_table_argument(fn, ar - 1)) ||
                             (br && typed_table_argument(fn, br - 1));
            if (parameter && op->op != COPY && op->op != DROP && op->op != LENGTH &&
                op->op != TABLE_GET && op->op != TABLE_STEP && op->op != TABLE_READ &&
                op->op != PRINT && op->op != TABLE_EQUAL && op->op != TABLE_COLLECT &&
                op->op != TABLE_COMBINE && op->op != TABLE_UPDATE && op->op != CLONE) goto block_table;
            if (dr && typed_table_argument(fn, dr - 1) && op->op != COPY && op->op != DROP) goto block_table;
            if (op->op == TABLE_COLLECT && dst && a && !b && local_native_table_type(types[ar]) &&
                (scalar_list_type(types[dr]) || (native_header_list_type(types[dr]) &&
                 ((native_text_key_table_type(types[ar]) && !(op->imm & TABLE_VALUES)) ||
                  (native_text_item_table_type(types[ar]) && (op->imm & TABLE_VALUES))))) &&
                element(types[dr]) == ((op->imm & TABLE_VALUES) ? table_item(types[ar]) : table_key(types[ar]))) {
                link_dependency(parents, dr, ar);
                if (key_modes && key_modes[ar] == KEY_OWNED &&
                    (native_text_item_table_type(types[ar]) ? (op->imm & TABLE_VALUES) : !(op->imm & TABLE_VALUES)))
                    groups[ar].blocked = true;
                continue;
            }
            if (op->op == TABLE_EQUAL && a && b && !dst && types[ar] && types[br] &&
                (types[ar] & ~FLAT_TABLE) == (types[br] & ~FLAT_TABLE)) {
                link_dependency(parents, ar, br);
                continue;
            }
            if (op->op == TABLE_UPDATE && dst && a && !b && types[dr] &&
                types[dr] == types[ar] && types[dr] == (Type)op->imm) {
                link_dependency(parents, dr, ar);
                if (key_modes && (key_modes[dr] == KEY_OWNED || key_modes[ar] == KEY_OWNED))
                    groups[dr].blocked = true;
                continue;
            }
            if (op->op == TABLE_COMBINE && dst && a && b && types[dr] &&
                types[dr] == types[ar] && types[dr] == types[br]) {
                link_dependency(parents, dr, ar);
                link_dependency(parents, dr, br);
                if (key_modes && (key_modes[dr] == KEY_OWNED || key_modes[ar] == KEY_OWNED ||
                                  key_modes[br] == KEY_OWNED)) groups[dr].blocked = true;
                continue;
            }
            if (packed_comparison(op) && a && b && !dst &&
                scalar_list_type(types[ar]) && types[ar] == types[br]) {
                link_dependency(parents, ar, br);
                continue;
            }
            if (!b) {
                if (packed_extension(op) && dst && a && scalar_list_type(types[dr]) &&
                    types[dr] == types[ar]) {
                    link_dependency(parents, dr, ar);
                    continue;
                }
                if (op->op == COPY && dst && a && types[dr] == types[ar] &&
                    (table_type((Type)op->imm) || scalar_list_type((Type)op->imm) || native_header_list_type((Type)op->imm))) {
                    if (op->dst <= fn->arguments) goto block_table;
                    if (loans[op->dst]) {
                        groups[op->dst].defined = true;
                        continue;
                    }
                    if (!loans[op->a] && packed_owner_transfer(op)) {
                        groups[op->dst].defined = true;
                        continue;
                    }
                    if (local_native_table_type(types[dr]) || native_header_list_type(types[dr])) {
                        if (native_owner_read_loan(fn, op, loans, anchors, ends, instructions, loan_pc, &loan_index, &budget, true)) {
                            groups[op->dst].defined = true;
                            continue;
                        }
                    } else if (!loans[op->a] && instructions <= budget) {
                        budget -= instructions;
                        if (native_collection_print_loan(fn, op, ends + op->dst)) {
                            groups[op->dst].defined = loans[op->dst] = true;
                            continue;
                        }
                        ends[op->dst] = (TableLoanEnd){0};
                    }
                }
                if (op->op == CLONE && dst && a && types[dr] && types[dr] == types[ar] &&
                    types[dr] == (Type)op->imm && !loans[op->dst]) {
                    // An explicit scalar-table copy is a fresh owner. Its
                    // representation depends on the input, but it is not
                    // part of the input's lifetime/alias group.
                    link_dependency(parents, dr, ar);
                    groups[op->dst].defined = true;
                    continue;
                }
                if (op->op == DROP && dst && !a) continue;
                if (dst && !a && scalar_list_type(types[dr]) && (op->op == APPEND || op->op == SET) &&
                    scalar_list_type(instruction_type(op->imm)) && !(op->imm & STREAM_STORE)) continue;
                int mutated = packed_mutation_list(op);
                if (mutated && scalar_list_type(types[text_origin_root(groups, mutated)]) &&
                    ((dst && !a && mutated == op->dst) || (a && !dst && mutated == op->a))) continue;
                if ((op->op == LENGTH || (op->op == PRINT &&
                    (!native_header_list_type(types[ar]) || !(op->imm & END_PRINT)))) && a && !dst) continue;
                if (a && !dst && native_header_list_type(types[ar]) && whole_keys && keys &&
                    header_list_join(keys, op)) continue;
                if (a && !dst && scalar_list_type(types[ar])) {
                    switch (op->op) {
                    case GET: case CHECK_INDEX: case PREFETCH:
                    case ITER_BEGIN: case ITER_END: case ITER_LOAD: case ITER_NEXT:
                        continue;
                    case REDUCE: if (packed_reduction(op)) continue; break;
                    default: break;
                    }
                }
                int home = native_table_slot(op);
                if (home && local_native_table_type(types[text_origin_root(groups, home)])) {
                    Type type = types[text_origin_root(groups, home)];
                    if (native_text_key_table_type(type)) {
                        int key = op->op == TABLE_NEW || op->op == TABLE_PUT ? op->a :
                                  op->op == TABLE_GET || op->op == TABLE_REMOVE ? op->b : 0;
                        bool owned = key_modes[text_origin_root(groups, home)] == KEY_OWNED;
                        bool static_header = key && static_keys.origins && text_origin_whole(static_keys.origins, key);
                        bool key_borrow = key && static_keys.origins &&
                            static_keys.borrowed[text_origin_root(static_keys.origins, key)];
                        bool direct_query = key && (op->op == TABLE_GET || op->op == TABLE_REMOVE || owned) &&
                            direct_table_query(fn, keys, key, type, whole_keys);
                        bool key_output = (op->op == TABLE_READ && !(uint32_t)op->imm) ||
                                          (op->op == TABLE_REMOVE && !table_item(type));
                        if ((key && !static_header && !direct_query) ||
                            (key_output && (!static_keys.origins || !text_origin_whole(static_keys.origins, op->dst))) ||
                            (key_borrow && (op->op == TABLE_NEW || op->op == TABLE_PUT)) ||
                            (owned && op->op == TABLE_REMOVE && !table_item(type) && keys[op->dst].uses)) {
                            groups[text_origin_root(groups, home)].blocked = true;
                            continue;
                        }
                    }
                    if (native_text_item_table_type(type)) {
                        int item = table_item_operand(op);
                        bool owned = key_modes[text_origin_root(groups, home)] == KEY_OWNED;
                        bool static_header = item && static_keys.origins && text_origin_whole(static_keys.origins, item);
                        bool dependent = item && static_keys.origins &&
                            (static_keys.borrowed[text_origin_root(static_keys.origins, item)] ||
                             static_keys.taken[text_origin_root(static_keys.origins, item)]);
                        bool direct = item && whole_keys && direct_whole_key_source(fn, keys, item, text_width(table_item(type)), false, 0);
                        if ((item && (dependent || (owned ? !direct : !static_header))) ||
                            (table_item_output(op) && (!static_keys.origins ||
                                !text_origin_whole(static_keys.origins, op->dst)))) {
                            groups[text_origin_root(groups, home)].blocked = true;
                            continue;
                        }
                    }
                    if (home == op->dst && dst && !a && (Type)op->imm == type &&
                        op->op != TABLE_UPDATE && op->op != TABLE_COMBINE && op->op != CLONE) continue;
                    if (home == op->a && a && !dst && op->op != TABLE_EQUAL && op->op != TABLE_COLLECT) continue;
                }
            }
        }
block_table:
        fixed_block_range(groups, fn->slots, op->dst, instruction_output_slots(op));
        fixed_block_range(groups, fn->slots, op->a, instruction_input_slots(op));
        fixed_block_range(groups, fn->slots, op->b, bn);
        fixed_block_range(groups, fn->slots, op->c, cn);
    }
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == COPY && op->dst && loans[op->dst] && loans[op->a] && op->a > fn->arguments &&
            (!anchors[op->dst] || anchors[op->dst] != anchors[op->a]))
            groups[text_origin_root(groups, op->dst)].blocked = true;
    if (key_modes) for (int j = 1; j < fn->slots; ++j) {
        if (!static_keys.borrowed[j] && !static_keys.taken[j]) continue;
        int root = text_origin_root(groups, static_keys.read[j]->a);
        bool taken = static_keys.taken[j];
        if (!text_origin_whole(static_keys.origins, j) ||
            (taken ? (static_keys.borrowed[j] || static_keys.literal[j] || static_keys.multiple_reads[j]) :
             !owning_column_loan(fn, static_keys, j, native_text_key_table_type(types[root]),
                                 loans, anchors, &column_ends[j], instructions, &budget)))
            groups[root].blocked = true;
    }
    if (key_modes) for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op != COPY || !string((Type)op->imm)) continue;
        int origin = text_origin_root(static_keys.origins, op->dst);
        if (static_keys.taken[origin] && !packed_owner_transfer(op))
            groups[text_origin_root(groups, static_keys.read[origin]->a)].blocked = true;
    }
    text_origin_finish(groups, fn->slots);
    for (int j = 1; j <= fn->arguments; ++j)
        if (!typed_table_argument(fn, j - 1)) groups[text_origin_root(groups, j)].blocked = true;
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        if (!text_origin_whole(groups, j)) continue;
        if (fn->storage[j].list_home || fn->storage[j].text_home || fn->storage[j].view_list_home ||
            fn->storage[j].header_list_home) groups[text_origin_root(groups, j)].blocked = true;
    }
    for (int j = 1; j < fn->slots; ++j) {
        int root = text_origin_root(groups, j);
        if (groups[root].blocked) blocked[dependency_root(parents, root)] = true;
    }
    for (int j = 1; j < fn->slots; ++j) {
        if (j <= fn->arguments && !typed_table_argument(fn, j - 1)) continue;
        int root = text_origin_root(groups, j);
        if (!text_origin_whole(groups, j) || blocked[dependency_root(parents, root)]) continue;
        if (native_header_list_type(types[root])) {
            fn->storage[j] = (Storage){.header_list_home = true, .header_list_static = true,
                                       .header_list_alias = loans[j], .table_anchor = (uint32_t)anchors[j]};
            ranges[j].pinned = true;
            continue;
        }
        fn->storage[j] = (Storage){.list_home = true, .unique_owner = !loans[j], .packed = true,
                                  .borrowed_list = loans[j]};
        if (local_native_table_type(types[root])) {
            fn->storage[j].table_kind = types[root] |
                (key_modes && key_modes[root] == KEY_OWNED ? NATIVE_TABLE_OWNED_TEXT : 0);
            fn->storage[j].table_anchor = (uint32_t)anchors[j];
        }
        else fn->storage[j].slice_width = element_bytes(element(types[root]));
        ranges[j].pinned = ranges[j].length_mutated = true;
    }
    if (key_modes) for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        int key_root = text_origin_root(static_keys.origins, j);
        if (!static_keys.borrowed[key_root] && !static_keys.taken[key_root]) continue;
        int table_root = text_origin_root(groups, static_keys.read[key_root]->a);
        if (!blocked[dependency_root(parents, table_root)]) {
            fn->storage[j].text_home = static_keys.taken[key_root] ? TEXT_HOME_OWNED : TEXT_HOME_BORROWED_HEADER;
            if (static_keys.taken[key_root]) fn->storage[j].unique_owner = true;
        }
    }
    if (plan_only) return;
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == COPY && scalar_list_type((Type)op->imm) && loans[op->dst] &&
            fn->storage[op->dst].borrowed_list && !native_table_home(fn->storage[op->dst]))
            op->cell_read_alias = true;
    // Collect the latest endpoint for each exact deferred destruction,
    // rather than each binding: a local may own many successive tables.
    TableLoanEnd *deferred = allocate((size_t)fn->slots * sizeof(*deferred));
    size_t count = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op != DROP || !op->dst || !loans[op->dst] ||
            (!fn->storage[op->dst].borrowed_list && !static_header_list_alias(fn->storage[op->dst]))) continue;
        TableLoanEnd end = ends[op->dst];
        if (end.loan_drop != op || !end.source_drop) continue;
        size_t j = 0;
        while (j < count && deferred[j].source_drop != end.source_drop) ++j;
        if (j == count) ++count;
        deferred[j] = end;
    }
    if (column_ends) for (int j = 1; j < fn->slots; ++j) {
        TableLoanEnd end = column_ends[j];
        if (!end.source_drop || !end.loan_drop || !static_keys.borrowed[j]) continue;
        int root = text_origin_root(groups, static_keys.read[j]->a);
        if (blocked[dependency_root(parents, root)]) continue;
        size_t index = 0;
        while (index < count && deferred[index].source_drop != end.source_drop) ++index;
        if (index == count) deferred[count++] = end;
        else {
            // The same exact owner may anchor several headers and table
            // aliases. Defer through the greatest lexical use.
            for (Instruction *op = deferred[index].loan_drop; op; op = op->next)
                if (op == end.loan_drop) { deferred[index] = end; break; }
        }
    }
    for (size_t j = 0; j < count; ++j) {
        Instruction *drop = deferred[j].source_drop, *last = deferred[j].loan_drop;
        Instruction **link = &fn->first;
        while (*link && *link != drop) link = &(*link)->next;
        if (!*link) fatal("lost statically extended table owner");
        *link = drop->next;
        drop->next = last->next;
        last->next = drop;
        if (fn->last == last) fn->last = drop;
    }

}

/* Choose a dedicated one-pointer ABI only after flow analysis, when all
 * argument copies and failure-edge drops are known. Reuse the same native
 * table proof for both ends of every call. Pruning a callee may invalidate
 * a caller's forwarding loan, so close the set before committing layouts. */
static bool candidate_table_call_signature(Program *p, Instance *i, uint64_t *parameters, uint64_t *text, bool *result) {
    Function *f = i->function;
    if (i == p->main || !i->retained || i->compact_call ||
        i->typed_text_arguments || i->typed_list_arguments || i->typed_text_result || i->typed_list_result ||
        i->exported || i->external_variant || i->entry_dispatch || i->thread_entry ||
        i->profile || i->resources || i->needs_cleanup || i->directives || i->pointers ||
        i->recursive || i->tail_loop || i->tail_slots || i->receiver_result || f->receiver ||
        f->test || f->inlining == INLINE_CALL || i->arguments != f->count ||
        i->arguments > MAX_ARGS || i->arguments > 64 || typed_outcome_body(i) ||
        (i->result != VOID && i->result != NEVER && !abi_scalar(i->result) && !local_native_table_type(i->result))) return false;
    uint64_t mask = 0, whole = 0;
    for (int j = 0; j < f->count; ++j) {
        Type type = i->args[j];
        if (local_native_table_type(type)) mask |= UINT64_C(1) << j;
        else if (string(type) && !text_view_type(type)) whole |= UINT64_C(1) << j;
        else if (!abi_scalar(type)) return false;
    }
    if (whole && !mask) return false;
    *parameters = mask;
    *text = whole;
    *result = local_native_table_type(i->result);
    return mask || *result;
}

bool native_table_call_candidates(Program *p) {
    if (p->arch != ARCH_AMD64 || p->coverage || p->testing || p->library ||
        p->has_tasks || p->contexts || p->cpu_regions) return false;
    for (Instance *i = p->instances; i; i = i->next) {
        uint64_t parameters, text;
        bool result;
        if (candidate_table_call_signature(p, i, &parameters, &text, &result)) return true;
    }
    return false;
}

static bool native_table_signature(const Instance *i) {
    return i->typed_table_arguments || i->typed_table_result;
}

static bool native_table_call_edge(Instruction *op) {
    return direct_argument_edge(op) && !op->pins && !op->resource && !inline_call(op) &&
           native_table_signature(op->callee);
}

void select_native_table_calls(Program *p) {
    enum { CALL_SEEN = 1, CALL_BLOCKED = 2, PRIOR_TYPED = 4 };
    for (Instance *i = p->instances; i; i = i->next) {
        uint64_t parameters = 0, text = 0;
        bool result = false;
        if (candidate_table_call_signature(p, i, &parameters, &text, &result)) {
            i->compact_visit = i->typed_arguments ? PRIOR_TYPED : 0;
            i->typed_text_arguments = text;
            i->typed_table_arguments = parameters;
            i->typed_table_result = !result ? TABLE_RESULT_NONE :
                plain_scalar_table_type(i->result) ? TABLE_RESULT_SCALAR : TABLE_RESULT_PENDING;
            i->typed_arguments = true;
        }
    }
    // A text result must have one proven destruction mode along every
    // successful return. Infer the mode from native local owners, never
    // from borrowed parameters. Forwarding functions become eligible only
    // after the originating callee's exact result mode is known.
    for (unsigned pass = 0; pass < 8; ++pass) {
        bool changed = false;
        for (Instance *i = p->instances; i; i = i->next) {
            if (i->typed_table_result != TABLE_RESULT_PENDING) continue;
            Storage *old = i->storage;
            i->storage = allocate((size_t)i->slots * sizeof(*i->storage));
            Range *ranges = allocate((size_t)i->slots * sizeof(*ranges));
            unique_table_homes(i, ranges, p->proof_budget, true);
            unsigned mode = TABLE_RESULT_NONE;
            bool valid = true;
            for (Instruction *op = i->first; op; op = op->next) {
                if (op->op != FINISH || !op->a) continue;
                Storage source = i->storage[op->a];
                if (!source.unique_owner || source.borrowed_list || native_table_home(source) != i->result) {
                    valid = false;
                    break;
                }
                unsigned next = native_table_owns_text(source) ? TABLE_RESULT_OWNED_TEXT : TABLE_RESULT_STATIC_TEXT;
                mode = table_result_mode_join(mode, next);
                if (mode == TABLE_RESULT_PENDING) { valid = false; break; }
            }
            i->storage = old;
            if (valid && mode) {
                i->typed_table_result = (uint8_t)mode;
                changed = true;
            }
        }
        if (!changed) break;
    }
    // Start with every eligible signature. Removing candidates is
    // monotonic; use a bounded proof budget rather than retaining an
    // unchecked edge in a very large call graph.
    for (unsigned pass = 0; pass < 8; ++pass) {
        for (Instance *i = p->instances; i; i = i->next)
            if (native_table_signature(i)) i->compact_visit &= PRIOR_TYPED;
        for (Instance *i = p->instances; i; i = i->next) {
            bool inspect = native_table_signature(i);
            bool whole_headers = !i->tail_slots && !i->tail_loop && !i->resources;
            for (Resource *r = i->resources; r; r = r->next)
                if (r->cleanup && native_table_signature(r->cleanup)) r->cleanup->compact_visit |= CALL_BLOCKED;
            for (Instruction *op = i->first; op; op = op->next) {
                if (op->resource || op->tail || op->op == ENTER_SCOPE || op->op == EXIT_SCOPE ||
                    op->op == ACQUIRE || op->op == GROUP_ENTER || op->op == SCHED_OPEN || op->op == UNWIND_DUTIES)
                    whole_headers = false;
                if (native_table_call_edge(op)) inspect = true;
                else for (size_t j = 0; j < target_count(op); ++j) {
                    Instance *target = target_at(op, j);
                    if (native_table_signature(target)) target->compact_visit |= CALL_BLOCKED;
                }
            }
            if (!inspect) continue;
            Storage *old = i->storage;
            i->storage = allocate((size_t)i->slots * sizeof(*i->storage));
            Range *ranges = allocate((size_t)i->slots * sizeof(*ranges));
            unique_table_homes(i, ranges, p->proof_budget, true);
            if (native_table_signature(i) && i->typed_text_arguments &&
                (!whole_headers || !read_whole_layout(i, NULL, false, false, false, NULL, NULL, false))) i->compact_visit |= CALL_BLOCKED;
            HeaderUse *headers = NULL;
            for (int j = 1; j <= i->arguments; ++j)
                if (typed_table_argument(i, j - 1) && !native_table_home(i->storage[j]))
                    i->compact_visit |= CALL_BLOCKED;
            bool returned = false;
            for (Instruction *op = i->first; op; op = op->next) {
                if (i->typed_table_result && op->op == FINISH && op->a) {
                    returned = true;
                    Storage source = i->storage[op->a];
                    if (!table_result_matches(i, source)) i->compact_visit |= CALL_BLOCKED;
                }
                if (!native_table_call_edge(op)) continue;
                Instance *callee = op->callee;
                callee->compact_visit |= CALL_SEEN;
                if (callee->typed_table_result && op->dst) {
                    Storage dest = i->storage[op->dst];
                    if (!table_result_matches(callee, dest)) callee->compact_visit |= CALL_BLOCKED;
                }
                for (int j = 0; j < callee->arguments; ++j) {
                    int slot = op->a + j;
                    if (typed_table_argument(callee, j) &&
                        (slot <= 0 || slot >= i->slots ||
                         native_table_home(i->storage[slot]) != packet_argument_type(callee, j)))
                        callee->compact_visit |= CALL_BLOCKED;
                    if (typed_text_argument(callee, j)) {
                        if (!headers) headers = table_header_uses(i);
                        unsigned width = text_width(packet_argument_type(callee, j));
                        if (!whole_headers || (!borrowed_query_header(i, headers, slot, width, 0) &&
                            !direct_whole_key_source(i, headers, slot, width, false, 0)))
                            callee->compact_visit |= CALL_BLOCKED;
                    }
                }
            }
            if (i->typed_table_result && !returned) i->compact_visit |= CALL_BLOCKED;
            i->storage = old;
            reset_argument_storage(i);
        }
        bool changed = false;
        for (Instance *i = p->instances; i; i = i->next) {
            if (!native_table_signature(i) || (i->compact_visit & (CALL_SEEN | CALL_BLOCKED)) == CALL_SEEN) continue;
            i->typed_table_arguments = i->typed_text_arguments = 0;
            i->typed_table_result = TABLE_RESULT_NONE;
            i->typed_arguments = (i->compact_visit & PRIOR_TYPED) != 0;
            changed = true;
        }
        if (!changed) return;
    }
    for (Instance *i = p->instances; i; i = i->next)
        if (native_table_signature(i)) {
            i->typed_table_arguments = i->typed_text_arguments = 0;
            i->typed_table_result = TABLE_RESULT_NONE;
            i->typed_arguments = (i->compact_visit & PRIOR_TYPED) != 0;
        }
}

/* The whole-text result ABI already proves the header representation.
 * Independently close the ownership proof over the direct result edges:
 * one unsupported use rejects that result's unique-ownership ABI instead
 * of introducing a shared count or testing ownership at execution time. */
static bool unique_text_result_signature(const Instance *i) {
    return i->typed_arguments && i->typed_text_result == TEXT_HOME_OWNED &&
           !i->resources && !i->needs_cleanup && !i->pointers &&
           (!i->has_handlers || i->outcome_text_slots || i->native_reason_span_slots) &&
           !i->directives && !i->tail_slots && !i->tail_loop && !i->recursive &&
           !i->external_variant && !i->exported && !i->entry_dispatch &&
           !typed_outcome_return(i);
}

bool native_unique_text_result_candidates(Program *p) {
    if (p->arch != ARCH_AMD64 || p->library ||
        (!p->has_native_diagnostics && !p->has_native_managed_outcomes && (p->coverage || p->testing || p->has_tasks)))
        return false;
    for (Instance *i = p->instances; i; i = i->next)
        if (unique_text_result_signature(i)) return true;
    return false;
}

static bool unique_text_result_edge(Instruction *op) {
    return direct_argument_edge(op) && op->callee->typed_text_unique_result &&
           !op->pins && !op->resource && !inline_call(op);
}

struct WholeTextLoanPlan {
    int *anchors;
    TableLoanEnd *ends;
};

static TextOrigin *unique_text_result_origins(Instance *i, size_t budget) {
    bool native_frame_input = i->diagnostic_stride || i->diagnostic_scope_stride || sim_threads(i);
    if (i->pointers || ((i->needs_cleanup || i->resources) && !native_frame_input) ||
        (i->has_handlers && !i->outcome_text_slots && !i->native_reason_span_slots) || i->directives ||
        i->tail_slots || i->tail_loop) return NULL;
    bool incoming = false;
    size_t instructions = 0;
    TableLoanIndex index = {0};
    for (Instruction *op = i->first; op; op = op->next) {
        ++instructions;
        if (op->target && op->op != LABEL) ++index.branches;
        if (op->op == COPY && string((Type)op->imm)) ++index.copies;
        if (op->pins || op->tail || inline_call(op) || op->op == PIN || op->op == UNPIN ||
            ((!native_frame_input || i->typed_text_unique_result) && (op->resource || op->op == ACQUIRE ||
            op->op == ENTER_SCOPE || op->op == EXIT_SCOPE || op->op == SCHED_OPEN ||
            op->op == GROUP_ENTER || op->op == OPEN_NODES)) ||
            (op->op == LABEL && expand_loop(op->target))) return NULL;
        incoming |= text_result_call(op) || product_result_call(op);
    }
    unsigned char *kinds = allocate((size_t)i->slots);
    if (!read_whole_layout(i, NULL, incoming, true, false, kinds, NULL, false)) return NULL;
    bool *borrowed_views = prove_local_text_views(i, (int)instructions, kinds, NULL, NULL);
    TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
    for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (((op->op == COPY && string((Type)op->imm)) || repeat_last_use_shape(op) || validation_last_use_shape(op)) &&
            op->a && op->dst && kinds[op->a] == 2 && kinds[op->dst] == 2)
            text_origin_link(groups, op->a, op->dst);
    for (Instruction *op = i->first; op; op = op->next) {
        if (i->typed_text_unique_result && op->op == FINISH && op->a)
            text_origin_mark(groups, op->a);
        if (unique_text_result_edge(op) && op->dst) text_origin_mark(groups, op->dst);
        uint64_t bits = op->op == FINISH && op->a ? i->typed_product_owned :
                        product_result_call(op) ? op->callee->typed_product_owned : 0;
        int base = op->op == FINISH ? op->a : op->dst;
        for (; bits; bits &= bits - 1) text_origin_mark(groups, base + (int)__builtin_ctzll(bits));
    }
    bool *loans = allocate((size_t)i->slots * sizeof(*loans));
    int *anchors = allocate((size_t)i->slots * sizeof(*anchors));
    TableLoanEnd *ends = allocate((size_t)i->slots * sizeof(*ends));
    size_t pc = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        ++pc;
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        int output = instruction_output_slots(op), input = instruction_input_slots(op);
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        bool dst = text_argument_range(groups, i->slots, op->dst, output);
        bool a = text_argument_range(groups, i->slots, op->a, input);
        bool b = text_argument_range(groups, i->slots, op->b, bn);
        bool c = text_argument_range(groups, i->slots, op->c, cn);
        if (!dst && !a && !b && !c) continue;
        if (op->op == COPY && a && dst && !b && !c && string((Type)op->imm)) {
            groups[op->dst].defined = true;
            if (!loans[op->dst] && !packed_owner_transfer(op) &&
                !native_owner_read_loan(i, op, loans, anchors, ends, instructions, pc, &index, &budget, true))
                fixed_block_range(groups, i->slots, op->dst, output);
            continue;
        }
        if (a && dst && !b && !c && output == 1 && input == 1 && kinds[op->a] == 2 &&
            kinds[op->dst] == 2 && validation_last_use_shape(op)) {
            groups[op->dst].defined = true;
            continue;
        }
        if (op->op == FINISH && a && !dst && !b && !c && i->typed_product_owned) {
            for (int j = 0; j < input; ++j)
                if (text_argument_member(groups, op->a + j) && !(i->typed_product_owned & (UINT64_C(1) << j)))
                    fixed_block_range(groups, i->slots, op->a + j, 1);
            continue;
        }
        if (op->op == FINISH && a && !dst && !b && !c && i->typed_text_unique_result) continue;
        if (dst && output == 1 && kinds[op->dst] == 2 &&
            (unique_text_producer(i, op) || (a && kinds[op->a] == 2 && repeat_last_use_shape(op)))) {
            groups[op->dst].defined = true;
            continue;
        }
        if (whole_text_read(i, op) && !dst) continue;
        if (a && !dst && !b && !c && borrowed_views && text_view_shape(op) &&
            borrowed_views[op->dst]) continue;
        if (direct_argument_edge(op) && op->callee->typed_arguments) {
            if (product_result_call(op)) {
                for (int j = 0; j < output; ++j) {
                    if (op->callee->typed_product_owned & (UINT64_C(1) << j))
                        groups[op->dst + j].defined = true;
                    else fixed_block_range(groups, i->slots, op->dst + j, 1);
                }
            } else if (dst && output == 1 && unique_text_result_edge(op))
                groups[op->dst].defined = true;
            else fixed_block_range(groups, i->slots, op->dst, output);
            for (int j = 0; j < input; ++j)
                if (!typed_text_argument(op->callee, j)) fixed_block_range(groups, i->slots, op->a + j, 1);
            fixed_block_range(groups, i->slots, op->b, bn);
            fixed_block_range(groups, i->slots, op->c, cn);
            continue;
        }
        fixed_block_range(groups, i->slots, op->dst, output);
        fixed_block_range(groups, i->slots, op->a, input);
        fixed_block_range(groups, i->slots, op->b, bn);
        fixed_block_range(groups, i->slots, op->c, cn);
    }
    text_origin_finish(groups, i->slots);
    for (int j = 1; j < i->slots; ++j)
        if (j <= i->arguments || kinds[j] != 2) groups[text_origin_root(groups, j)].blocked = true;
    bool borrowed = false;
    for (int j = i->arguments + 1; j < i->slots; ++j) {
        if (!anchors[j] || !text_origin_whole(groups, j)) anchors[j] = 0;
        else borrowed = true;
    }
    if (borrowed) {
        struct WholeTextLoanPlan *plan = allocate(sizeof(*plan));
        *plan = (struct WholeTextLoanPlan){anchors, ends};
        i->whole_text_plan = plan;
    }
    return groups;
}

/* The same closed-region proof as table aliases permits a last-direct-use
 * destruction to move to the exact final alias endpoint. Commit these
 * moves only after the interprocedural ownership set has stabilized. */
static void commit_whole_text_loan_plan(Instance *i) {
    struct WholeTextLoanPlan *plan = i->whole_text_plan;
    if (!plan) return;
    if (!i->whole_text_borrows) i->whole_text_borrows = plan->anchors;
    else if (i->whole_text_borrows != plan->anchors)
        for (int j = 1; j < i->slots; ++j) if (plan->anchors[j]) {
            if (i->whole_text_borrows[j] && i->whole_text_borrows[j] != plan->anchors[j])
                fatal("conflicting static whole-text loan anchors");
            i->whole_text_borrows[j] = plan->anchors[j];
        }
    TableLoanEnd *deferred = allocate((size_t)i->slots * sizeof(*deferred));
    size_t count = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op != DROP || !op->dst || !plan->anchors[op->dst]) continue;
        TableLoanEnd end = plan->ends[op->dst];
        if (end.loan_drop != op || !end.source_drop) continue;
        size_t j = 0;
        while (j < count && deferred[j].source_drop != end.source_drop) ++j;
        if (j == count) ++count;
        deferred[j] = end;
    }
    for (size_t j = 0; j < count; ++j) {
        Instruction *drop = deferred[j].source_drop, *last = deferred[j].loan_drop;
        Instruction **link = &i->first;
        while (*link && *link != drop) link = &(*link)->next;
        if (!*link) fatal("lost statically extended text owner");
        *link = drop->next;
        drop->next = last->next;
        last->next = drop;
        if (i->last == last) i->last = drop;
    }
}

void select_native_unique_text_results(Program *p) {
    enum { RESULT_SEEN = 1, RESULT_BLOCKED = 2 };
    for (Instance *i = p->instances; i; i = i->next)
        i->typed_text_unique_result = unique_text_result_signature(i);
    for (unsigned pass = 0; pass < 8; ++pass) {
        for (Instance *i = p->instances; i; i = i->next) {
            i->whole_text_plan = NULL;
            i->native_unique_text_slots = NULL;
            if (i->typed_text_unique_result) i->compact_visit = 0;
        }
        for (Instance *i = p->instances; i; i = i->next) {
            bool inspect = i->typed_text_unique_result;
            for (Resource *r = i->resources; r; r = r->next)
                if (r->cleanup && r->cleanup->typed_text_unique_result) r->cleanup->compact_visit |= RESULT_BLOCKED;
            for (Instruction *op = i->first; op; op = op->next) {
                if (unique_text_result_edge(op)) inspect = true;
                else for (size_t j = 0; j < target_count(op); ++j) {
                    Instance *target = target_at(op, j);
                    if (target->typed_text_unique_result) target->compact_visit |= RESULT_BLOCKED;
                }
            }
            if (!inspect) continue;
            TextOrigin *origins = unique_text_result_origins(i, p->proof_budget);
            i->native_unique_text_slots = NULL;
            if (origins) {
                i->native_unique_text_slots = allocate((size_t)i->slots * sizeof(bool));
                for (int j = i->arguments + 1; j < i->slots; ++j)
                    i->native_unique_text_slots[j] = text_origin_whole(origins, j);
            }
            bool returned = false;
            for (Instruction *op = i->first; op; op = op->next) {
                if (i->typed_text_unique_result && op->op == FINISH && op->a) {
                    returned = true;
                    if (!origins || !text_origin_whole(origins, op->a)) i->compact_visit |= RESULT_BLOCKED;
                }
                if (!unique_text_result_edge(op)) continue;
                op->callee->compact_visit |= RESULT_SEEN;
                if (op->dst && (!origins || !text_origin_whole(origins, op->dst)))
                    op->callee->compact_visit |= RESULT_BLOCKED;
            }
            if (i->typed_text_unique_result && !returned) i->compact_visit |= RESULT_BLOCKED;
            reset_argument_storage(i);
        }
        bool changed = false;
        for (Instance *i = p->instances; i; i = i->next) {
            if (!i->typed_text_unique_result || i->compact_visit == RESULT_SEEN) continue;
            i->typed_text_unique_result = false;
            changed = true;
        }
        if (!changed) {
            for (Instance *i = p->instances; i; i = i->next) commit_whole_text_loan_plan(i);
            return;
        }
    }
    for (Instance *i = p->instances; i; i = i->next) {
        i->typed_text_unique_result = false;
        i->native_unique_text_slots = NULL;
        i->whole_text_plan = NULL;
    }
}

static bool owned_worker_candidate(Program *p, Instance *i, Instruction *op) {
    return (op->op == TASK_SPAWN || op->op == THREAD_START) && (!(p->testing || p->coverage) || sim_threads(i) || p->has_native_task_outcomes) &&
           !op->callee->task_word_packet && !op->callee->thread_word_packet &&
           whole_text_return(op->callee) && !worker_text_mask(op->callee);
}

bool native_owned_worker_candidates(Program *p) {
    if (p->arch != ARCH_AMD64 || p->library ||
        p->cpu_regions) return false;
    for (Instance *i = p->instances; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next)
            if (owned_worker_candidate(p, i, op)) return true;
    return false;
}

static bool owned_worker_result_edge(Instruction *op) {
    return ((op->op == TASK_AWAIT && op->callee->task_word_packet) ||
            (op->op == THREAD_JOIN && op->callee->thread_word_packet) ||
            (direct_argument_edge(op) && op->callee->worker_text_return)) && op->callee->typed_text_unique_result;
}

/* A worker's result temporary may remain scheduled for destruction at
 * a loop or match boundary, rather than immediately after binding it.
 * If the COPY is its only observation, every repetition transfers the
 * generation; later scheduled drops see the empty native owner. */
static bool worker_result_last_use(Instance *i, Instruction *copy, size_t *budget) {
    int slot = copy->a;
    if (slot <= i->arguments || copy->dst == slot || copy->native ||
        copy->target || copy->reasons || copy->pins || copy->resource || copy->inactive) return false;
    size_t instructions = 0, start = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        if (!*budget) return false;
        --*budget;
        ++instructions;
        if (op->op == LABEL) op->target->position = instructions;
        if (op == copy) start = instructions;
        if (op == copy || op->op == DROP || op->op == IF_TAG || op->op == IF_REASON ||
            op->op == LABEL || op->op == JUMP || op->op == PROPAGATE) continue;
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        if ((op->a && slot >= op->a && slot - op->a < instruction_input_slots(op)) ||
            (op->b && slot >= op->b && slot - op->b < bn) ||
            (op->c && slot >= op->c && slot - op->c < cn)) return false;
        if (op->dst && slot >= op->dst && slot - op->dst < instruction_output_slots(op) &&
            !((owned_worker_result_edge(op) && op->dst == slot) ||
              (op->op == COPY && op->dst == slot && string((Type)op->imm)))) return false;
    }
    if (!start || instructions > *budget / 6) return false;
    *budget -= 6 * instructions;
    Instruction **code = allocate((instructions + 1) * sizeof(*code));
    size_t pc = 0;
    for (Instruction *op = i->first; op; op = op->next) code[++pc] = op;
    // A sole syntactic read is not sufficient in a loop. Starting
    // after the move, prove no path returns to that read without first
    // ending or replacing the generation. Track whether the active
    // outcome is OK: a failed producer or argument computation cannot
    // subsequently enter the match's success arm without a new call
    // or an explicit catch. Unknown failure families remain a union.
    unsigned char *seen = allocate(instructions + 1);
    size_t *work = allocate(2 * (instructions + 1) * sizeof(*work));
    size_t pending = 0;
#define REACH(pc, failed) do { \
        size_t where = (pc); unsigned state = (failed); \
        if (!(seen[where] & (1u << state))) { \
            seen[where] |= (uint8_t)(1u << state); work[pending++] = 2 * where + state; \
        } \
    } while (0)
    if (start < instructions) { REACH(start + 1, 0); REACH(start + 1, 1); }
    while (pending) {
        size_t point = work[--pending];
        pc = point / 2;
        bool failed = (point & 1) != 0;
        if (pc == start) return false;
        Instruction *op = code[pc];
        // A nonfallible scheduled destruction ends this generation.
        if (op->op == DROP && op->dst == slot && !op->inactive &&
            !op->target && !op->reasons) continue;
        bool redefined = op->dst == slot && !op->inactive;
        bool jump = op->target && op->op != LABEL && op->direction != ONLY_NEXT;
        bool next = pc < instructions && !op->tail && op->op != JUMP &&
                    op->op != FAIL && op->op != FINISH && op->op != PROPAGATE &&
                    op->direction != ONLY_JUMP && !redefined;
        bool failure_edge = op->op != JUMP && op->op != IF_TRUE && op->op != IF_FALSE &&
                            op->op != IF_COMPARE && op->op != IF_TAG && op->op != IF_REASON &&
                            op->op != IF_CPU && op->op != PROPAGATE;
        if (op->op == IF_TAG) {
            if (op->a == OK) { if (failed) jump = false; else next = false; }
            else if (!failed) jump = false;
        }
        if (jump) {
            size_t target = op->target->position;
            if (!target || target > instructions || code[target]->op != LABEL ||
                code[target]->target != op->target) return false;
            REACH(target, failed || failure_edge);
        }
        if (op->tail == TAIL_LOOP) REACH(1, 0);
        if (next) {
            if (op->op == CATCH) REACH(pc + 1, 0);
            else {
                REACH(pc + 1, failed);
                // A successful potentially fallible operation in an
                // existing failure context may clear its active status.
                if (failed && (op->reasons || op->op == INVOKE)) REACH(pc + 1, 0);
            }
        }
    }
#undef REACH
    return true;
}

static bool owned_worker_result_homes(Instance *i) {
    bool any = false;
    for (Instruction *op = i->first; op; op = op->next)
        any |= op->dst && owned_worker_result_edge(op);
    if (!any) return true;
    // Native expansion remaps each worker result slot; scalar pins
    // cannot alias a whole-header home, and the complete use graph
    // below proves that no managed result escapes through a pin.
    if (i->pointers) return false;
    bool *loans = NULL;
    int *anchors = NULL;
    TableLoanEnd *ends = NULL;
    TableLoanIndex index = {0};
    size_t instructions = 0, pc = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        ++instructions;
        if (op->target && op->op != LABEL) ++index.branches;
        if (op->op == COPY && string((Type)op->imm)) ++index.copies;
    }
    TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
    for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (op->op == COPY && string((Type)op->imm) && !op->b && !op->c)
            text_origin_link(groups, op->a, op->dst);
    for (Instruction *op = i->first; op; op = op->next)
        if (op->dst && owned_worker_result_edge(op)) text_origin_mark(groups, op->dst);
    // Formatting a worker's unique result produces another unique
    // string, independent of the observed input. Close that ownership
    // graph across local moves and native text-format definitions.
    bool changed;
    size_t budget = 50000000;
    do {
        changed = false;
        for (Instruction *op = i->first; op; op = op->next) {
            if (!budget--) error(op->token, "native worker text layout proof limit reached");
            if (!op->dst || !native_format_words(op) || (op->imm >> 16) ||
                text_origin_marked(groups, op->dst)) continue;
            bool input = false;
            for (unsigned j = 0; j < (op->imm & TEXT_PARTS); ++j)
                input |= byte_string((unsigned char)op->text[j]) &&
                         text_origin_marked(groups, op->a + (int)j);
            if (input) {
                text_origin_mark(groups, op->dst);
                changed = true;
            }
        }
    } while (changed);
    bool returned = false, closed_return = true;
    for (Instruction *op = i->first; op; op = op->next)
        if (op->op == FINISH && op->a) {
            returned |= text_origin_marked(groups, op->a);
            closed_return &= text_origin_marked(groups, op->a);
        }
    if (returned) {
        bool scalar = !i->pointers && !i->receiver_result && !i->recursive && !i->tail_slots && !i->tail_loop &&
            !i->exported && !i->external_variant && !i->entry_dispatch && !i->thread_entry &&
            !i->function->receiver &&
            i->results == 1 && string(i->result) && !text_view_type(i->result) &&
            !i->outcome_register && i->arguments == i->function->count &&
            !i->typed_text_arguments && !i->typed_list_arguments && !i->task_word_packet && !i->thread_word_packet;
        for (int j = 0; scalar && j < i->arguments; ++j) scalar &= abi_scalar(i->args[j]);
        if (!scalar || !closed_return || (i->typed_text_result && !i->worker_text_return)) return false;
        if (!i->worker_text_return) {
            i->worker_return_prior_arguments = i->typed_arguments;
            i->worker_text_return = true;
            i->typed_arguments = i->typed_text_unique_result = true;
            i->typed_text_result = TEXT_HOME_OWNED;
        }
    }
    for (Instruction *op = i->first; op; op = op->next) {
        ++pc;
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        int output = instruction_output_slots(op), input = instruction_input_slots(op);
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        bool dst = text_argument_range(groups, i->slots, op->dst, output);
        bool a = text_argument_range(groups, i->slots, op->a, input);
        bool b = text_argument_range(groups, i->slots, op->b, bn);
        bool c = text_argument_range(groups, i->slots, op->c, cn);
        if (!dst && !a && !b && !c) continue;
        if (dst && !a && !b && !c && owned_worker_result_edge(op)) {
            groups[op->dst].defined = true;
            continue;
        }
        if (op->op == COPY && dst && a && !b && !c && string((Type)op->imm)) {
            bool valid = loans && loans[op->dst];
            if (!valid && (!loans || !loans[op->a]))
                valid = packed_owner_transfer(op) || op->native_text_last_use ||
                        (op->native_text_last_use = worker_result_last_use(i, op, &budget));
            if (!valid) {
                if (!loans) {
                    loans = allocate((size_t)i->slots * sizeof(*loans));
                    anchors = allocate((size_t)i->slots * sizeof(*anchors));
                    ends = allocate((size_t)i->slots * sizeof(*ends));
                }
                // Only a closed read loan whose original owner already
                // survives every observed alias is allowed here. No
                // destructor movement is required across expansion.
                valid = native_owner_read_loan(i, op, loans, anchors, ends, instructions, pc, &index, &budget, false);
            }
            if (valid) {
                groups[op->dst].defined = true;
                continue;
            }
        }
        if (dst && a && !b && !c && native_format_words(op) && !(op->imm >> 16)) {
            bool valid = true;
            for (unsigned j = 0; j < (op->imm & TEXT_PARTS); ++j)
                if (text_argument_member(groups, op->a + (int)j) &&
                    !byte_string((unsigned char)op->text[j])) valid = false;
            if (valid) { groups[op->dst].defined = true; continue; }
        }
        if (!dst && a && !b && !c && (op->op == LENGTH || native_trial_text_read(op) ||
            (op->op == FINISH && i->worker_text_return) || (op->op == PRINT && string((Type)op->imm)))) continue;


        fixed_block_range(groups, i->slots, op->dst, output);
        fixed_block_range(groups, i->slots, op->a, input);
        fixed_block_range(groups, i->slots, op->b, bn);
        fixed_block_range(groups, i->slots, op->c, cn);
    }
    text_origin_finish(groups, i->slots);
    bool *plan = allocate((size_t)i->slots * sizeof(*plan));
    for (int j = 1; j < i->slots; ++j) {
        if (!text_origin_marked(groups, j)) continue;
        if (j <= i->arguments || !text_origin_whole(groups, j)) return false;
        plan[j] = true;
    }
    i->worker_owned_text_slots = plan;
    i->worker_borrowed_text_slots = loans;
    return true;
}

void select_native_owned_worker_packets(Program *p) {
    if (!native_owned_worker_candidates(p)) return;
    for (Instance *i = p->instances; i; i = i->next) {
        i->compact_visit = 0;
        for (Instruction *op = i->first; op; op = op->next) op->native_text_last_use = false;
    }
    enum { OWNED_TASK = 1, OWNED_THREAD = 2, OWNED_WORKER = 3, REJECTED_WORKER = 4 };
    for (Instance *i = p->instances; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next) {
            if (!owned_worker_candidate(p, i, op)) continue;
            Instance *worker = op->callee;
            if ((op->pins && !p->has_native_task_outcomes) || op->resource || op->dispatch) {

                worker->compact_visit = REJECTED_WORKER;
                continue;
            }
            if (!worker->compact_visit && (worker->typed_arguments || worker->typed_text_result ||
                worker->typed_text_unique_result || !scalar_task_worker(worker, p->testing || p->coverage, true, true)))
                worker->compact_visit = REJECTED_WORKER;

            if (worker->compact_visit != REJECTED_WORKER)
                worker->compact_visit |= op->op == TASK_SPAWN ? OWNED_TASK : OWNED_THREAD;
        }
    for (Instance *i = p->instances; i; i = i->next) {
        for (Resource *r = i->resources; r; r = r->next)
            if (r->cleanup && (r->cleanup->compact_visit & OWNED_WORKER)) r->cleanup->compact_visit = REJECTED_WORKER;
        for (Instruction *op = i->first; op; op = op->next)
            for (size_t j = 0; j < target_count(op); ++j) {
                Instance *target = target_at(op, j);
                if (!(target->compact_visit & OWNED_WORKER)) continue;
                if (op->op != SCHED_CLOSE && op->op != GROUP_EXIT &&
                    ((op->pins && !p->has_native_task_outcomes) || op->resource || op->dispatch ||
                     (op->op != TASK_SPAWN && op->op != TASK_AWAIT && op->op != THREAD_START &&
                      op->op != THREAD_JOIN) || ((p->testing || p->coverage) && !sim_threads(i) && !p->has_native_task_outcomes)))
                    target->compact_visit = REJECTED_WORKER;
            }
    }
    bool any = false;
    for (Instance *i = p->instances; i; i = i->next) {
        if (i->compact_visit == REJECTED_WORKER) i->compact_visit = 0;
        any |= (i->compact_visit & OWNED_WORKER) != 0;
    }
    if (!any) return;
    bool valid = true;
    if (valid) {
        for (Instance *i = p->instances; i; i = i->next)
            if (i->compact_visit) {
                i->task_word_packet = (i->compact_visit & OWNED_TASK) != 0;
                i->thread_word_packet = (i->compact_visit & OWNED_THREAD) != 0;
                i->typed_arguments = i->typed_text_unique_result = true;
                i->typed_text_result = TEXT_HOME_OWNED;
            }
        for (Instance *i = p->instances; i && valid; i = i->next) {
            if (i->compact_visit) {
                TextOrigin *origins = unique_text_result_origins(i, p->proof_budget);
                bool returned = false;
                for (Instruction *op = i->first; op && origins; op = op->next)
                    if (op->op == FINISH && op->a) {
                        returned = true;
                        if (!text_origin_whole(origins, op->a)) origins = NULL;
                    }
                valid = origins && returned;

            }
        }
        unsigned rounds = 0, chosen = 0;
        do {
            unsigned previous = chosen;
            chosen = 0;
            for (Instance *i = p->instances; i && valid; i = i->next) {
                valid = owned_worker_result_homes(i);
                chosen += i->worker_text_return;
            }
            if (!valid || chosen == previous) break;
            if (++rounds > (unsigned)p->instance_count) fatal("native worker-result graph did not stabilize");
        } while (true);
        // A derived direct result uses the same fixed ABI at every
        // entry. An unverified dynamic/foreign/resource invocation
        // cannot coexist with it.
        for (Instance *i = p->instances; i && valid; i = i->next) {
            for (Resource *r = i->resources; r; r = r->next)
                if (r->cleanup && r->cleanup->worker_text_return) valid = false;
            for (Instruction *op = i->first; op && valid; op = op->next)
                for (size_t j = 0; j < target_count(op); ++j)
                    if (target_at(op, j)->worker_text_return &&
                        (!direct_argument_edge(op) || (op->pins && !inline_call(op)) || op->resource ||
                         (inline_call(op) != (target_at(op, j)->function->inlining == INLINE_CALL)))) valid = false;
        }
    }
    if (!valid) {
        for (Instance *i = p->instances; i; i = i->next) {
            if (i->compact_visit && (i->task_word_packet || i->thread_word_packet) && i->typed_text_unique_result) {
                i->task_word_packet = i->thread_word_packet = i->typed_arguments = i->typed_text_unique_result = false;
                i->typed_text_result = TEXT_HOME_VALUE;
                i->whole_text_plan = NULL;
            }
            if (i->worker_text_return) {
                i->typed_arguments = i->worker_return_prior_arguments;
                i->typed_text_result = TEXT_HOME_VALUE;
                i->typed_text_unique_result = i->worker_text_return = false;
            }
            i->worker_owned_text_slots = i->worker_borrowed_text_slots = NULL;
            for (Instruction *op = i->first; op; op = op->next) op->native_text_last_use = false;
            i->compact_visit = 0;
        }
        return;
    }
    bool owned_tasks = false;
    for (Instance *i = p->instances; i; i = i->next) {
        owned_tasks |= (i->compact_visit & OWNED_TASK) != 0;
        if (i->compact_visit) commit_whole_text_loan_plan(i);
        if (i->compact_visit || i->worker_owned_text_slots) reset_argument_storage(i);
        for (Instruction *op = i->first; op; op = op->next)
            if (((op->op == TASK_SPAWN || op->op == TASK_AWAIT) && op->callee->task_word_packet) ||
                ((op->op == THREAD_START || op->op == THREAD_JOIN) && op->callee->thread_word_packet))
                reset_argument_storage(i);
        i->compact_visit = 0;
    }
    if (!owned_tasks) return;
    for (Instance *i = p->instances; i; i = i->next)
        if (i->task_word_packet) {
            TaskReasonStorage storage = task_custom_reasons(i, 0);
            i->task_reason_values = storage != TASK_REASON_NONE;
            i->task_reason_owned = storage == TASK_REASON_OWNED;
        }
    for (Instance *i = p->instances; i; i = i->next) i->compact_visit = 0;
    bool pure = true, words = true, real_owned = false;
    for (Instance *i = p->instances; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next)
            if (op->op == TASK_SPAWN && !sim_threads(i)) {
                words &= op->callee->task_word_packet;
                bool owned = op->callee->task_word_packet && op->callee->typed_text_unique_result;
                pure &= owned;
                real_owned |= owned;
            }
    if (real_owned) p->task_word_packets = pure ? TASK_RUNTIME_OWNED_TEXT :
                                         words ? TASK_RUNTIME_WORD_TYPED_DROPS : TASK_RUNTIME_TYPED_DROPS;
}

/* Keep the existing two-word typed list ABI, but choose its destruction
 * semantics once for the closed set of direct call edges. Use the same
 * local packed layout and ownership analysis before and after selection,
 * rather than introducing a runtime ownership flag on either word. */
static bool unique_list_result_signature(const Instance *i) {
    return i->typed_arguments && i->typed_list_result && !i->resources && !i->needs_cleanup &&
           !i->pointers && !i->has_handlers && !i->directives && !i->tail_slots && !i->tail_loop &&
           !i->recursive && !i->external_variant && !i->exported && !i->entry_dispatch &&
           !i->thread_entry && !typed_outcome_body(i);
}

bool native_unique_list_result_candidates(Program *p) {
    if (p->arch != ARCH_AMD64 || p->coverage || p->testing || p->library || p->has_tasks ||
        p->contexts || p->cpu_regions) return false;
    for (Instance *i = p->instances; i; i = i->next)
        if (unique_list_result_signature(i)) return true;
    return false;
}

/* A counted scalar loop may duplicate reads of a list whose unique
 * owner is defined and destroyed outside the expansion. None of the
 * remapped lane-local slots may denote a managed value; in particular
 * the generated cursor arithmetic must never duplicate a move or drop.
 * Other directive forms still require an expanded-body layout proof. */
static bool scalar_reader_expansion(Instance *i) {
    // The original instruction labels are authoritative here: usage()
    // has not necessarily populated the function's directives flag.
    bool any=false;
    for (Instruction *op=i->first;op;op=op->next)
        if (op->op==LABEL && expand_loop(op->target)) { any=true; break; }
    if (!any) return !i->directives;
    int *managed=managed_slots(i);
    Label *loop=NULL;
    for (Instruction *op=i->first;op;op=op->next) {
        if (op->op==LABEL && expand_loop(op->target)) {
            Label *start=op->target;
            if (loop || !start->counted || start->interleave || start->switch_slot ||
                start->past_slot>i->slots || start->first_slot>start->past_slot) return false;
            if (managed) for (int j=start->first_slot;j<start->past_slot;++j)
                if (managed[j]) return false;
            loop=start;
            continue;
        }
        if (!loop) continue;
        if (op->target==loop && op->op!=LABEL) {
            if (op->op!=IF_COMPARE && op->op!=JUMP) return false;
            loop=NULL;
        }
        switch (op->op) {
        case CONSTANT: case CONVERT: case MATH: case COMPARE: case COPY:
        case ITER_LOAD: case ITER_NEXT: case LENGTH: case GET: case CHECK_INDEX:
        case LABEL: case IF_COMPARE: case IF_TRUE: case IF_FALSE: case JUMP:
            break;
        default: return false;
        }
        if (op->dst && managed) {
            int count=instruction_output_slots(op);
            if (count<0 || count>i->slots-op->dst) return false;
            for (int j=0;j<count;++j) if (managed[op->dst+j]) return false;
        }
    }
    return !loop;
}

static Storage *native_list_result_layout(Instance *i, Program *fixed_program) {
    if (i->resources || i->needs_cleanup || i->pointers || i->has_handlers ||
        i->tail_slots || i->tail_loop || typed_outcome_body(i) || !scalar_reader_expansion(i)) return NULL;
    for (Instruction *op = i->first; op; op = op->next)
        if (op->pins || op->resource || op->tail || inline_call(op) || op->op == PIN ||
            op->op == UNPIN || op->op == ACQUIRE || op->op == ENTER_SCOPE || op->op == EXIT_SCOPE ||
            op->op == SCHED_OPEN || op->op == GROUP_ENTER || op->op == OPEN_NODES) return NULL;
    Storage *old = i->storage;
    Storage *layout = allocate((size_t)i->slots * sizeof(*layout));
    Range *ranges = allocate((size_t)i->slots * sizeof(*ranges));
    i->storage = layout;
    for (int j = 1; j <= i->arguments; ++j)
        if (typed_list_argument(i, j - 1)) typed_list_parameter_layout(i, &layout[j], j - 1);
    // usage() computes this identical instruction property before planning
    // packed homes. It is a function of the instruction, not frame storage.
    for (Instruction *op = i->first; op; op = op->next) op->native = direct(op);
    project_borrowed_packets(i, ranges, true, false);
    packed_list_homes(i, ranges);
    for (int j = i->arguments + 1; j < i->slots; ++j)
        if (layout[j].list_home) layout[j].packed = true;
    if (fixed_program) {
        size_t pc = 0;
        for (Instruction *op = i->first; op; op = op->next) {
            ++pc;
            if (op->op == LABEL) op->target->position = pc;
        }
        select_fixed_arrays(i, ranges, fixed_program, true);
    }
    unique_scalar_list_homes(i, ranges, true);
    i->storage = old;
    return layout;
}

typedef struct ParallelLazyArray {
    struct ParallelLazyArray *next;
    Instance *caller;
    Instruction *origin;
} ParallelLazyArray;

static void propose_parallel_lazy_arrays(Instance *i, ParallelLazyArray **plans) {
    if (!i->arrays) return;
    TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
    for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (cell_source_copy(op)) text_origin_link(groups, op->a, op->dst);
    for (Instruction *op = i->first; op; op = op->next)
        if (parallel_output_edge(op) && (parallel_flags(op->imm) & PAR_FIRST_TOUCH))
            text_origin_mark(groups, op->dst);
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op != ARRAY_STORAGE || op->native_lazy_fixed || !(op->imm & PACK_LAZY) ||
            (op->imm & PACK_OWNED) || op->contract || array_mode(op->imm) != ARRAY_ZERO ||
            !scalar_list_type(instruction_type(op->imm)) || !text_origin_marked(groups, op->dst)) continue;
        ParallelLazyArray *plan = allocate(sizeof(*plan));
        *plan = (ParallelLazyArray){*plans, i, op};
        *plans = plan;
        op->native_lazy_fixed = true;
    }
}

typedef struct ParallelOutputView {
    struct ParallelOutputView *next;
    Instance *caller;
    Instruction *view;
    bool stack_source;
    unsigned mode;
} ParallelOutputView;

/* Prove the derived range is formed once per use interval and is
 * consumed only as a read-only local snapshot. A mutable or escaping
 * range is not converted by this late parallel source proof. */
static bool parallel_local_snapshot_reads(Instance *fn, TextOrigin *groups, Instruction *view,
                                          bool *parallel_conflict) {
    int root = text_origin_root(groups, view->dst);
    for (int j = 1; j <= fn->arguments; ++j)
        if (text_origin_root(groups, j) == root) return false;
    size_t formation = 0, last = 0, pc = 0;
    bool read = false;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op == LABEL) op->target->position = pc;
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        bool dst = snapshot_group_access(groups, fn->slots, op->dst, instruction_output_slots(op), root);
        bool a = snapshot_group_access(groups, fn->slots, op->a, instruction_input_slots(op), root);
        bool b = snapshot_group_access(groups, fn->slots, op->b, op->op == VIEW ? 2 :
                                      op->b && vector_op(op) ? vector_slots(op, 2) : 1, root);
        bool c = snapshot_group_access(groups, fn->slots, op->c, path_indices(op) ? (int)path_indices(op) :
                                      op->c && vector_op(op) ? vector_slots(op, 3) : 1, root);
        if (!dst && !a && !b && !c) continue;
        if (b || c || op->pins || op->resource || op->tail || op->inactive) return false;
        if (op == view) {
            if (!dst || a || formation) return false;
            formation = last = pc;
        } else if (!formation) return false;
        else if (dst && a && cell_source_copy(op) && !op->target && !op->reasons && op->dst > fn->arguments)
            last = pc;
        else if (!dst && a && list_read_operation(op, op->a)) {
            read = true;
            last = pc;
        } else if (!dst && a && (parallel_output_owner(op) || parallel_read_argument_edge(op)) &&
                   op->callee->typed_arguments && op->callee->typed_list_arguments) {
            int inputs = call_inputs(op), owner = parallel_output_owner(op);
            if (op->a <= 0 || op->a >= fn->slots || inputs > fn->slots - op->a ||
                (owner && text_origin_root(groups, owner) == root)) return false;
            for (int j = 0; j < inputs; ++j)
                if (text_origin_root(groups, op->a + j) == root &&
                    (!typed_list_argument(op->callee, j) || typed_list_take_argument(op->callee, j) ||
                     (owner && j == op->callee->arguments - 1))) return false;
            if (parallel_conflict && owner &&
                text_origin_root(groups, owner) == text_origin_root(groups, view->a))
                *parallel_conflict = true;
            read = true;
            last = pc;
        } else if (!dst && a && direct_argument_edge(op) && op->callee->typed_arguments &&
                   !op->callee->parallel_output_packet && !op->callee->typed_list_borrowed_result &&
                   !op->callee->typed_list_take_arguments &&
                   (abi_scalar(op->callee->result) || op->callee->result == VOID ||
                    op->callee->result == NEVER || op->callee->typed_list_unique_result)) {
            int inputs = call_inputs(op);
            if (op->a <= 0 || op->a >= fn->slots || inputs > fn->slots - op->a) return false;
            for (int j = 0; j < inputs; ++j)
                if (text_origin_root(groups, op->a + j) == root &&
                    (!typed_list_argument(op->callee, j) || typed_list_take_argument(op->callee, j))) return false;
            read = true;
            last = pc;
        } else return false;
    }
    if (!formation || !read) return false;
    pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->target && op->op != LABEL && !rest_result_edge_safe(formation, last, pc, op->target->position))
            return false;
    }
    return true;
}

static void propose_parallel_output_views(Instance *i, Program *p, ParallelOutputView **plans) {
    if (!i->has_scalar_slices || i->pointers || i->resources || i->directives || i->pin_slots ||
        i->tail_slots || i->tail_loop || i->needs_cleanup) return;
    TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
    for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (cell_source_copy(op)) text_origin_link(groups, op->a, op->dst);
    for (Instruction *op = i->first; op; op = op->next)
        if (parallel_output_owner(op)) text_origin_mark(groups, parallel_output_owner(op));
    size_t budget = (size_t)p->proof_budget * 16;
    for (Instruction *view = i->first; view; view = view->next) {
        if (view->op != VIEW || view->slice_plan || view->contract || view->native_slice_result ||
            view->native_slice_argument_copy || (view->reasons & (1u << E_MEMORY)) ||
            !scalar_list_type(instruction_type(view->imm)) || view->a <= i->arguments ||
            view->dst <= i->arguments) continue;
        int source = text_origin_root(groups, view->a), destination = text_origin_root(groups, view->dst);
        if (source == destination) continue;
        if (text_origin_marked(groups, view->dst)) {
            // This slice itself is a writable parallel owner. Its
            // independent list snapshot must be formed before any
            // parallel store, not by a runtime uniqueness check.
            ParallelOutputView *plan = allocate(sizeof(*plan));
            *plan = (ParallelOutputView){*plans, i, view, false, SLICE_COPY};
            *plans = plan;
            view->slice_plan = SLICE_COPY;
            continue;
        }
        bool parallel_conflict = false;
        if (!text_origin_marked(groups, view->a) ||
            !parallel_local_snapshot_reads(i, groups, view, &parallel_conflict)) continue;
        bool stack_source = false;
        if (snapshot_cfg_copy(i, groups, destination, source, view, NULL, &budget)) {
            // A proven read of the snapshot in the very parallel call
            // that writes its source requires independence at formation.
            // Unlike a conservative CFG failure, this is an actual
            // conflicting read/write, not a speculative allocation.
            if (parallel_conflict) {
                ParallelOutputView *plan = allocate(sizeof(*plan));
                *plan = (ParallelOutputView){*plans, i, view, false, SLICE_COPY};
                *plans = plan;
                view->slice_plan = SLICE_COPY;
                continue;
            }
            // A unique inline scalar array's binding may end before
            // the read. Its physical payload still lives in the frame.
            // Ignore only the one exact logical drop, never a write or
            // a later formation, and require that actual fixed home.
            Instruction *origin = NULL, *drop = NULL, *previous = NULL;
            bool ambiguous = false;
            for (Instruction *op = i->first; op; previous = op, op = op->next) {
                if (!op->dst || text_origin_root(groups, op->dst) != source) continue;
                if (op->op == ARRAY_STORAGE && !op->contract && !(op->imm & PACK_OWNED) &&
                    (!(op->imm & PACK_LAZY) || op->native_lazy_fixed) && scalar_list_type(instruction_type(op->imm)) &&
                    (array_mode(op->imm) == ARRAY_ZERO || array_mode(op->imm) == ARRAY_VALUES)) {
                    if (origin) ambiguous = true;
                    origin = op;
                } else if (op->op == DROP && !op->reasons && !op->target && !op->resource && !op->pins &&
                           !(previous && cell_source_copy(previous) && previous->a == op->dst && packed_owner_transfer(previous))) {
                    if (drop) ambiguous = true;
                    drop = op;
                }
            }
            if (ambiguous || !origin || !drop ||
                snapshot_cfg_copy(i, groups, destination, source, view, drop, &budget)) continue;
            stack_source = true;
        }
        ParallelOutputView *plan = allocate(sizeof(*plan));
        *plan = (ParallelOutputView){*plans, i, view, stack_source, SLICE_BORROW};
        *plans = plan;
        view->slice_plan = SLICE_BORROW;
    }
}

static uint64_t parallel_output_signature(Instance *i) {
    Function *f = i->function;
    if (!f->parallel || !f->parallel->output || (f->parallel->flags & PAR_REDUCE) || i->typed_arguments || i->arguments != f->count || i->arguments < 3 ||
        i->arguments > MAX_ARGS || i->results != 1 || i->result != VOID ||
        i->resources || i->needs_cleanup || i->pointers || i->directives || i->pin_slots ||
        i->arrays || i->has_handlers || i->recursive || i->compact_call || i->tail_slots ||
        i->tail_loop || i->profile || i->exported || i->external_variant || i->entry_dispatch ||
        i->thread_entry || typed_outcome_body(i) || !scalar_list_type(i->args[i->arguments - 1]) ||
        parameter_shape(i, i->arguments - 1)) return 0;
    uint64_t lists = UINT64_C(1) << (i->arguments - 1);
    for (int j = 0; j + 1 < i->arguments; ++j) {
        if (abi_scalar(i->args[j])) continue;
        if (!scalar_list_type(i->args[j]) || parameter_shape(i, j) || f->params[j].copy || f->params[j].reference)
            return 0;
        lists |= UINT64_C(1) << j;
    }
    return lists;
}

bool native_parallel_output_candidates(Program *p) {
    if (p->arch != ARCH_AMD64 || p->testing || p->coverage || p->library ||
        p->contexts || p->cpu_regions || p->has_tasks) return false;
    for (Instance *i = p->instances; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next)
            if (((op->op == PAR_FOR && (op->imm & LIST)) || direct_argument_edge(op)) && parallel_output_signature(op->callee)) return true;
    return false;
}

/* A second read-only list capture must not denote the mutable output.
 * Close aliases (including any not-yet-materialized slice) by origin,
 * and reject unknown returned owners rather than assuming disjointness.
 * Explicit native copies create a separate origin. */
static bool parallel_output_captures(Instance *i, Instruction *op, const Storage *layout) {
    uint64_t captures = op->callee->typed_list_arguments & ~(UINT64_C(1) << (op->callee->arguments - 1));
    if (!captures) return true;
    TextOrigin *origins = packed_argument_origins(i);
    if (!origins || !layout) return false;
    int output = text_origin_root(origins, parallel_output_owner(op));
    for (; captures; captures &= captures - 1) {
        int slot = op->a + (int)__builtin_ctzll(captures);
        if (slot <= 0 || slot >= i->slots || !text_origin_whole(origins, slot)) return false;
        int root = text_origin_root(origins, slot);
        if (root == output || origins[root].result ||
            (!layout[slot].fixed_array &&
             !(layout[slot].packed && (layout[slot].list_home || layout[slot].slice_home)))) return false;
    }
    return true;
}

typedef struct ParallelCallerBorrow {
    struct ParallelCallerBorrow *next;
    Instance *caller;
    uint64_t old_lists;
    bool old_arguments, old_result, old_unique;
} ParallelCallerBorrow;

static uint64_t parallel_caller_signature(Instance *i) {
    Function *f = i->function;
    if (i->typed_arguments || f->parallel || i->arguments != f->count || i->arguments > MAX_ARGS ||
        i->results != 1 || i->resources || i->needs_cleanup || i->pointers || i->has_handlers ||
        i->directives || i->pin_slots || i->tail_slots || i->tail_loop || i->recursive ||
        i->compact_call || i->scalar_locals || i->exported || i->external_variant || i->entry_dispatch ||
        i->thread_entry || i->receiver_result || i->profile || f->receiver || f->captures || f->test ||
        f->inlining == INLINE_CALL || typed_outcome_body(i) ||
        !(abi_scalar(i->result) || i->result == VOID || i->result == NEVER || scalar_list_type(i->result))) return 0;
    uint64_t lists = 0;
    for (int j = 0; j < f->count; ++j) {
        if (abi_scalar(i->args[j])) continue;
        if (f->params[j].copy || f->params[j].reference || f->params[j].rest || parameter_shape(i, j) ||
            !scalar_list_type(i->args[j])) return 0;
        lists |= UINT64_C(1) << j;
    }
    return lists;
}

static void propose_parallel_caller_views(Instance *from, Program *p, Instance *body,
                                         TextOrigin *origins, ParallelOutputView **plans) {
    if (!origins || !from->has_scalar_slices || from->pointers || from->resources || from->needs_cleanup ||
        from->directives || from->pin_slots || from->tail_slots || from->tail_loop) return;
    TextOrigin *groups = allocate((size_t)from->slots * sizeof(*groups));
    for (int j = 0; j < from->slots; ++j) groups[j].parent = j;
    for (Instruction *op = from->first; op; op = op->next)
        if (cell_source_copy(op)) text_origin_link(groups, op->a, op->dst);
    bool *needed = allocate((size_t)from->slots);
    for (Instruction *op = from->first; op; op = op->next) {
        if (!direct_argument_edge(op) || op->callee != body) continue;
        for (uint64_t bits = body->typed_list_arguments; bits; bits &= bits - 1) {
            int slot = op->a + (int)__builtin_ctzll(bits);
            if (slot > 0 && slot < from->slots) needed[text_origin_root(origins, slot)] = true;
        }
    }
    size_t budget = (size_t)p->proof_budget * 16;
    for (Instruction *view = from->first; view; view = view->next) {
        if (view->op != VIEW || view->slice_plan || view->contract || view->native_slice_result ||
            view->native_slice_argument_copy || (view->reasons & (1u << E_MEMORY)) ||
            !scalar_list_type(instruction_type(view->imm)) || view->a <= from->arguments ||
            view->dst <= from->arguments || !needed[text_origin_root(origins, view->a)]) continue;
        int source = text_origin_root(groups, view->a), destination = text_origin_root(groups, view->dst);
        if (source == destination || !parallel_local_snapshot_reads(from, groups, view, NULL) ||
            snapshot_cfg_copy(from, groups, destination, source, view, NULL, &budget)) continue;
        ParallelOutputView *plan = allocate(sizeof(*plan));
        *plan = (ParallelOutputView){*plans, from, view, false, SLICE_BORROW};
        *plans = plan;
        view->slice_plan = SLICE_BORROW;
    }
}

static bool parallel_caller_edges(Program *p, Instance *body, ParallelOutputView **views) {
    bool seen = false;
    for (Instance *from = p->instances; from; from = from->next) {
        Storage *layout = NULL;
        TextOrigin *origins = NULL;
        bool inspected = false, valid = true;
        for (Instruction *op = from->first; op && valid; op = op->next) {
            for (size_t n = 0; n < target_count(op); ++n) {
                if (target_at(op, n) != body) continue;
                if (!direct_argument_edge(op) || op->pins || op->resource || inline_call(op)) {
                    valid = false; break;
                }
                if (!inspected) {
                    origins = packed_argument_origins(from);
                    propose_parallel_caller_views(from, p, body, origins, views);
                    layout = native_list_result_layout(from, p);
                    inspected = true;
                }
                if (!origins || !layout) { valid = false; break; }
                for (uint64_t bits = body->typed_list_arguments; bits; bits &= bits - 1) {
                    int slot = op->a + (int)__builtin_ctzll(bits);
                    if (slot <= 0 || slot >= from->slots || !text_origin_whole(origins, slot) ||
                        !(layout[slot].fixed_array ||
                          (layout[slot].packed && (layout[slot].list_home || layout[slot].slice_home)))) {
                        valid = false; break;
                    }
                }
                if (body->typed_list_unique_result && op->dst &&
                    !unique_list_result_home(layout, op->dst)) valid = false;
                seen = true;
            }
        }
        if (inspected) {
            for (ParallelOutputView *plan = *views; plan; plan = plan->next) {
                if (plan->caller != from || plan->mode != SLICE_BORROW) continue;
                Instruction *view = plan->view;
                if (!layout || !layout[view->dst].packed || !layout[view->dst].borrowed_list ||
                    layout[view->dst].slice_home || !(layout[view->a].fixed_array ||
                    unique_list_result_home(layout, view->a) ||
                    (layout[view->a].packed && layout[view->a].borrowed_list))) valid = false;
            }
            reset_argument_storage(from);
        }
        if (!valid) return false;
    }
    return seen;
}

typedef struct ParallelSingleOutput {
    struct ParallelSingleOutput *next;
    Instance *caller;
    Instruction *call, *preflight;
    Instruction original;
} ParallelSingleOutput;

static Instruction *parallel_single_preflight(Instance *fn, Instruction *call) {
    if (!direct_argument_edge(call) || call->pins || call->resource || inline_call(call) ||
        !call->callee->function->parallel || call->callee->arguments < 3) return NULL;
    int slot = call->a + call->callee->arguments - 1;
    if (slot <= fn->arguments || slot >= fn->slots) return NULL;
    Instruction *stage = NULL, *preflight = NULL;
    for (Instruction *op = fn->first; op && op != call; op = op->next) {
        if (op->op == PAR_UNIQUE) {
            preflight = op;
            stage = NULL;
        } else if (op->op == COPY && op->dst == slot && preflight && op->a == preflight->dst &&
                   scalar_list_type((Type)op->imm) && !op->target && !op->reasons && !op->pins && !op->resource) {
            if (stage) return NULL;
            stage = op;
        } else if (preflight && op->op != DROP && op->op < KEEP_ALIVE) {
            preflight = stage = NULL;
        }
    }
    if (!stage || !preflight || preflight->dst <= fn->arguments || preflight->dst >= fn->slots ||
        preflight->resource || preflight->pins || !scalar_list_type(instruction_type(preflight->imm)) ||
        instruction_type(preflight->imm) != instruction_type(stage->imm)) return NULL;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op == stage || op == call || op->op == DROP || op->op >= KEEP_ALIVE) continue;
        if (packet_writes_slot(op->dst, instruction_output_slots(op), slot) ||
            packet_writes_slot(op->a, instruction_input_slots(op), slot) || op->b == slot || op->c == slot)
            return NULL;
    }
    return preflight;
}

void select_native_parallel_outputs(Program *p) {
    if (!native_parallel_output_candidates(p)) return;
    enum { OUTPUT_SEEN = 1, OUTPUT_BLOCKED = 2 };
    ParallelSingleOutput *singles = NULL;
    for (Instance *from = p->instances; from; from = from->next)
        for (Instruction *op = from->first; op; op = op->next) {
            Instruction *preflight = op->op == INVOKE ? parallel_single_preflight(from, op) : NULL;
            if (!preflight && (op->op != PAR_FOR || !(op->imm & LIST))) continue;
            Instance *i = op->callee;
            if (!i->parallel_output_packet) {
                uint64_t output = parallel_output_signature(i);
                if (!output) continue;
                i->typed_arguments = i->parallel_word_packet = i->parallel_output_packet = true;
                i->typed_list_arguments = output;
                if (!read_packed_arguments(i, NULL)) {
                    i->typed_arguments = i->parallel_word_packet = i->parallel_output_packet = false;
                    i->typed_list_arguments = 0;
                    continue;
                }
            }
            if (preflight) {
                ParallelSingleOutput *plan = allocate(sizeof(*plan));
                *plan = (ParallelSingleOutput){singles, from, op, preflight, *preflight};
                singles = plan;
                op->parallel_owner_slot = (uint16_t)preflight->dst;
                preflight->op = KEEP_ALIVE;
                preflight->parallel_owner_slot = op->parallel_owner_slot;
                preflight->a = preflight->dst;
                preflight->dst = 0;
                preflight->target = NULL;
                preflight->reasons = 0;
            }
        }
    for (unsigned pass = 0; pass < 8; ++pass) {
        ParallelOutputView *views = NULL;
        ParallelLazyArray *lazy = NULL;
        ParallelCallerBorrow *borrows = NULL;
        for (Instance *i = p->instances; i; i = i->next)
            if (i->parallel_output_packet)
                i->compact_visit = 0;
        for (Instance *i = p->instances; i; i = i->next) {
            Storage *layout = NULL;
            bool inspected = false;
            for (Instruction *op = i->first; op; op = op->next) {
                for (size_t j = 0; j < target_count(op); ++j) {
                    Instance *target = target_at(op, j);
                    if (!target->parallel_output_packet) continue;
                    int owner = parallel_output_owner(op);
                    if (!owner || op->pins || op->dispatch || op->resource ||
                        owner <= i->arguments || owner >= i->slots) {
                        target->compact_visit |= OUTPUT_BLOCKED;
                        continue;
                    }
                    if (!inspected) {
                        uint64_t lists = parallel_caller_signature(i);
                        if (lists) {
                            ParallelCallerBorrow *borrow = allocate(sizeof(*borrow));
                            *borrow = (ParallelCallerBorrow){borrows, i, i->typed_list_arguments, i->typed_arguments,
                                                             i->typed_list_result, i->typed_list_unique_result};
                            borrows = borrow;
                            i->typed_arguments = true;
                            i->typed_list_arguments = lists;
                            i->typed_list_result = i->typed_list_unique_result = scalar_list_type(i->result);
                            bool valid = read_packed_arguments(i, NULL) && read_packed_results(i, NULL, false);
                            if (!valid) {
                                for (Instruction *edge = i->first; edge; edge = edge->next)
                                    if (parallel_output_owner(edge)) edge->callee->compact_visit |= OUTPUT_BLOCKED;
                            }
                        }
                        propose_parallel_lazy_arrays(i, &lazy);
                        propose_parallel_output_views(i, p, &views);
                        layout = native_list_result_layout(i, p);
                        inspected = true;
                    }
                    target->compact_visit |= OUTPUT_SEEN;
                    bool valid = layout && (layout[owner].fixed_array || unique_list_result_home(layout, owner)) &&
                                 parallel_output_captures(i, op, layout);
                    if (valid && op->op == INVOKE) {
                        int stage = op->a + target->arguments - 1;
                        valid = layout[stage].packed && layout[stage].borrowed_list && !layout[stage].slice_home;
                    }
                    if (!valid) target->compact_visit |= OUTPUT_BLOCKED;
                }
            }
            if (inspected) {
                for (ParallelLazyArray *plan = lazy; plan; plan = plan->next)
                    if (plan->caller == i && (!layout || !layout[plan->origin->dst].fixed_array))
                        for (Instruction *edge = i->first; edge; edge = edge->next)
                            if (parallel_output_owner(edge)) edge->callee->compact_visit |= OUTPUT_BLOCKED;
                if (i->typed_list_unique_result) {
                    bool returned = false, valid = true;
                    for (Instruction *ret = i->first; ret; ret = ret->next)
                        if (ret->op == FINISH && ret->a) {
                            returned = true;
                            if (!unique_list_result_home(layout, ret->a)) valid = false;
                        }
                    if (!valid || !returned)
                        for (Instruction *edge = i->first; edge; edge = edge->next)
                            if (parallel_output_owner(edge)) edge->callee->compact_visit |= OUTPUT_BLOCKED;
                }
                for (ParallelOutputView *plan = views; plan; plan = plan->next) {
                    if (plan->caller != i) continue;
                    Instruction *view = plan->view;
                    bool valid = layout && (plan->mode == SLICE_COPY ? unique_list_result_home(layout, view->dst) :
                            (layout[view->dst].packed && layout[view->dst].borrowed_list && !layout[view->dst].slice_home));
                    if (valid && (layout[view->a].fixed_array || (!plan->stack_source &&
                        (unique_list_result_home(layout, view->a) ||
                         (layout[view->a].packed && layout[view->a].borrowed_list))))) continue;
                    for (Instruction *op = i->first; op; op = op->next)
                        if (parallel_output_owner(op)) op->callee->compact_visit |= OUTPUT_BLOCKED;
                }
                reset_argument_storage(i);
            }
        }
        for (ParallelCallerBorrow *plan = borrows; plan; plan = plan->next)
            if (!parallel_caller_edges(p, plan->caller, &views))
                for (Instruction *edge = plan->caller->first; edge; edge = edge->next)
                    if (parallel_output_owner(edge)) edge->callee->compact_visit |= OUTPUT_BLOCKED;
        bool changed = false;
        for (Instance *i = p->instances; i; i = i->next) {
            if (!i->parallel_output_packet) continue;
            if (i->compact_visit == OUTPUT_SEEN && pass < 7) continue;
            i->typed_arguments = i->parallel_word_packet = i->parallel_output_packet = false;
            i->typed_list_arguments = 0;
            changed = true;
        }
        if (changed)
            for (ParallelCallerBorrow *plan = borrows; plan; plan = plan->next) {
                plan->caller->typed_arguments = plan->old_arguments;
                plan->caller->typed_list_arguments = plan->old_lists;
                plan->caller->typed_list_result = plan->old_result;
                plan->caller->typed_list_unique_result = plan->old_unique;
            }
        for (ParallelSingleOutput *plan = singles; plan; plan = plan->next)
            if (plan->call->parallel_owner_slot && !plan->call->callee->parallel_output_packet) {
                plan->call->parallel_owner_slot = 0;
                *plan->preflight = plan->original;
            }
        if (changed)
            for (ParallelLazyArray *plan = lazy; plan; plan = plan->next)
                plan->origin->native_lazy_fixed = false;
        for (ParallelOutputView *plan = views; plan; plan = plan->next) {
            if (changed) plan->view->slice_plan = SLICE_LEGACY;
            else if (plan->mode == SLICE_COPY) {
                plan->view->reasons |= 1u << E_MEMORY;
                plan->caller->reason_mask |= plan->view->reasons & ~plan->view->handled;
            }
        }
        if (!changed) {
            // The preflight was only a temporary proof marker during
            // storage planning. The unique native owner needs no
            // executable uniqueness operation, nor a marker after flow.
            for (ParallelSingleOutput *plan = singles; plan; plan = plan->next) {
                if (!plan->call->parallel_owner_slot) continue;
                Instruction **link = &plan->caller->first;
                while (*link && *link != plan->preflight) link = &(*link)->next;
                if (!*link) fatal("lost native single-chunk preflight");
                *link = plan->preflight->next;
            }
            return;
        }
    }
}

static Storage *unique_list_result_layout(Instance *i) {
    return native_list_result_layout(i, NULL);
}

static bool unique_list_result_home(const Storage *layout, int slot) {
    return layout && local_packed_owner(layout[slot]) && layout[slot].unique_owner;
}

/* A consumed parameter owns an independent caller-created value, either
 * an explicit copy or a proven dead local owner. Send its native two-word
 * home by address and take the contents only after successful frame entry.
 * A failed frame entry leaves the caller responsible for destruction. */
static uint64_t candidate_list_take_signature(Program *p, Instance *i) {
    Function *f = i->function;
    if (i == p->main || i->typed_arguments || i->typed_list_result || typed_product_result_mask(i) ||
        i->arguments != f->count || i->arguments > MAX_ARGS || i->resources || i->needs_cleanup ||
        i->pointers || i->has_handlers || i->directives || i->pin_slots || i->recursive ||
        i->compact_call || i->scalar_locals || i->tail_slots || i->tail_loop || i->exported ||
        i->external_variant || i->entry_dispatch || i->thread_entry || i->receiver_result ||
        i->profile || f->receiver || f->captures || f->test || f->inlining == INLINE_CALL ||
        typed_outcome_body(i)) return 0;
    uint64_t take = 0;
    Type item = UNKNOWN;
    for (int j = 0; j < f->count; ++j) {
        if (abi_scalar(i->args[j])) continue;
        if (f->params[j].rest || parameter_shape(i, j) ||
            !scalar_list_type(i->args[j]) || take) return 0;
        take = UINT64_C(1) << j;
        item = i->args[j];
    }
    if (!take || (i->result != VOID && !abi_scalar(i->result) && i->result != item)) return 0;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op == INVOKE || op->op == THREAD_START || op->op == TASK_SPAWN ||
            op->pins || op->resource || inline_call(op) || op->tail) return 0;
        if (op->op == FINISH && op->split_result) return 0;
    }
    return take;
}

static bool list_take_edge(Instruction *op) {
    return direct_argument_edge(op) && !op->pins && !op->resource &&
           !inline_call(op) && op->callee->typed_list_take_arguments;
}

static bool take_group_range(TextOrigin *groups, int slots, int root, int first, int count) {
    if (!first || !count) return false;
    if (first < 0 || first >= slots || count < 0 || count > slots - first) return true;
    for (int j = 0; j < count; ++j)
        if (text_origin_root(groups, first + j) == root) return true;
    return false;
}

/* Each selected packet has one fresh producer and a chain of sole
 * transfers, never a shared or borrowed alias. Scalar reads and edits
 * may build that local value before the call, but every later use of
 * the moved generation must be its scheduled empty destruction.
 * No edge from outside the producer/call interval may jump past fresh
 * initialization, including re-entry after a successful move. */
static Instruction *private_owner_packet(Instance *i, Instruction *call, int slot) {
    if (slot <= i->arguments || slot >= i->slots) return NULL;
    TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
    for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (cell_source_copy(op)) text_origin_link(groups, op->a, op->dst);
    int root = text_origin_root(groups, slot);
    size_t producer = 0, call_at = 0, pc = 0;
    Instruction *origin = NULL;
    for (Instruction *op = i->first; op; op = op->next) {
        ++pc;
        if (op->op == LABEL) op->target->position = pc;
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        bool dst = take_group_range(groups, i->slots, root, op->dst, instruction_output_slots(op));
        bool a = take_group_range(groups, i->slots, root, op->a, instruction_input_slots(op));
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        bool b = take_group_range(groups, i->slots, root, op->b, bn);
        bool c = take_group_range(groups, i->slots, root, op->c, cn);
        if (!dst && !a && !b && !c) continue;
        if (b || c || op->pins || op->resource) return NULL;
        if (op == call) {
            if (dst || !a || !producer || call_at) return NULL;
            for (int j = 0; j < instruction_input_slots(op); ++j)
                if (op->a + j != slot && text_origin_root(groups, op->a + j) == root) return NULL;
            call_at = pc;
            continue;
        }
        if (call_at) return NULL;
        bool fresh = unique_list_result_edge(op) ||
                     ((op->op == CLONE || op->op == NEW_LIST || op->native_fixed_owner ||
                       (op->op == VIEW && !op->contract &&
                        (op->slice_plan == SLICE_COPY ||
                         (op->slice_plan == SLICE_LEGACY && !op->scratch &&
                          !op->native_slice_result && !op->native_slice_argument_copy)))) &&
                      scalar_list_type(instruction_type(op->imm)));
        if (fresh && dst && !a) {
            if (producer) return NULL;
            producer = pc;
            origin = op;
            continue;
        }
        if (!producer) return NULL;
        if (cell_source_copy(op) && dst && a && packed_owner_transfer(op)) continue;
        if (list_preserving_mutation(op) && dst && !a) continue;
        if ((op->op == POP || op->op == REMOVE) && a && !dst &&
            scalar_list_type(instruction_type(op->imm))) continue;
        if (a && !dst && list_read_operation(op, op->a)) continue;
        return NULL;
    }
    if (!producer || !call_at) return NULL;
    pc = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        ++pc;
        if (op->target && op->op != LABEL &&
            op->target->position > producer && op->target->position <= call_at &&
            (pc <= producer || pc >= call_at)) return NULL;
    }
    return origin;
}

void select_native_list_take_calls(Program *p) {
    if (p->arch != ARCH_AMD64 || p->coverage || p->testing || p->library ||
        p->has_tasks || p->threaded || p->contexts || p->cpu_regions) return;
    enum { TAKE_SEEN = 1, TAKE_BLOCKED = 2 };
    typedef struct TakeSlice {
        struct TakeSlice *next;
        Instruction *view;
        Instance *caller, *callee;
    } TakeSlice;
    typedef struct TakeSaved {
        struct TakeSaved *next;
        Instruction *op, before;
    } TakeSaved;
    typedef struct TakeReproof {
        struct TakeReproof *next;
        Instance *caller;
        TakeSaved *saved;
    } TakeReproof;
    bool any = false;
    for (Instance *i = p->instances; i; i = i->next) {
        uint64_t take = candidate_list_take_signature(p, i);
        if (!take) continue;
        i->typed_arguments = true;
        i->typed_list_arguments = i->typed_list_take_arguments = take;
        i->typed_list_result = i->typed_list_unique_result = scalar_list_type(i->result);
        any = true;
    }
    if (!any) return;
    for (unsigned pass = 0; pass < 8; ++pass) {
        TakeSlice *tentative = NULL;
        TakeReproof *reproved = NULL;
        for (Instance *i = p->instances; i; i = i->next)
            if (i->typed_list_take_arguments) i->compact_visit = 0;
        for (Instance *i = p->instances; i; i = i->next) {
            bool inspect = i->typed_list_take_arguments != 0;
            for (Instruction *op = i->first; op; op = op->next) {
                if (list_take_edge(op)) inspect = true;
                else for (size_t j = 0; j < target_count(op); ++j) {
                    Instance *target = target_at(op, j);
                    if (target->typed_list_take_arguments) target->compact_visit |= TAKE_BLOCKED;
                }
            }
            for (Resource *r = i->resources; r; r = r->next)
                if (r->cleanup && r->cleanup->typed_list_take_arguments)
                    r->cleanup->compact_visit |= TAKE_BLOCKED;
            if (!inspect) continue;
            // A range passed to a mutating parameter is an independent
            // list under the slice rules. Choose its native snapshot
            // at formation, but only provisionally: no plan survives
            // rejection of any call edge of the taking instance.
            TakeSlice *earlier = tentative;
            for (Instruction *op = i->has_scalar_slices ? i->first : NULL; op; op = op->next) {
                if (!list_take_edge(op)) continue;
                Instance *callee = op->callee;
                bool writes = false;
                for (int j = 0; j < callee->function->count; ++j)
                    if (typed_list_take_argument(callee, j))
                        for (Instruction *body = callee->first; body; body = body->next)
                            if ((body->dst == j + 1 || body->a == j + 1) &&
                                (list_preserving_mutation(body) || body->op == POP || body->op == REMOVE))
                                writes = true;
                if (!writes) continue;
                for (uint64_t bits = callee->typed_list_take_arguments; bits; bits &= bits - 1) {
                    int slot = op->a + (int)__builtin_ctzll(bits);
                    Instruction *view = private_owner_packet(i, op, slot);
                    if (!view || view->op != VIEW || view->slice_plan != SLICE_LEGACY) continue;
                    TakeSlice *plan = allocate(sizeof(*plan));
                    *plan = (TakeSlice){.next = tentative, .view = view, .caller = i, .callee = callee};
                    tentative = plan;
                    view->slice_plan = SLICE_COPY;
                }
            }
            // A caller may have lost its otherwise-native slice plan
            // solely because a copied local owner was passed through a
            // previously generic call. Once every taking edge has an
            // independent producer, re-run the same closed slice proof
            // with the provisional native argument ABI. This is a
            // transaction: if any taking signature is later rejected,
            // restore every instruction before trying the remaining set.
            bool reprove = tentative == earlier && i->has_scalar_slices && !i->pointers &&
                           !i->resources && !i->needs_cleanup && !i->has_handlers &&
                           !i->external_imports && !i->external_variant && !i->exported &&
                           !i->directives && !i->pin_slots && !i->typed_list_arguments &&
                           !i->typed_table_arguments && !i->typed_text_arguments &&
                           !typed_product_result_mask(i) && !i->typed_text_result && !i->typed_list_result;
            bool legacy = false, taking = false, reproved_this = false;
            for (Instruction *op = i->first; reprove && op; op = op->next) {
                if (op->op == VIEW && !op->contract && scalar_list_type(instruction_type(op->imm)) &&
                    op->slice_plan == SLICE_LEGACY) legacy = true;
                if (!list_take_edge(op)) continue;
                taking = true;
                for (uint64_t bits = op->callee->typed_list_take_arguments; bits; bits &= bits - 1) {
                    Instruction *origin = private_owner_packet(i, op, op->a + (int)__builtin_ctzll(bits));
                    if (!origin || origin->op == VIEW) reprove = false;
                }
            }
            if (reprove && taking && legacy) {
                TakeReproof *plan = allocate(sizeof(*plan));
                plan->caller = i;
                for (Instruction *op = i->first; op; op = op->next) {
                    TakeSaved *saved = allocate(sizeof(*saved));
                    *saved = (TakeSaved){.next = plan->saved, .op = op, .before = *op};
                    plan->saved = saved;
                }
                if (cell_sources_stable(i, true, p->proof_budget, false, false, false)) {
                    plan->next = reproved;
                    reproved = plan;
                    reproved_this = true;
                } else for (TakeSaved *saved = plan->saved; saved; saved = saved->next)
                    *saved->op = saved->before;
            }
            Storage *layout = unique_list_result_layout(i);
            if (tentative != earlier || reproved_this) {
                bool valid = layout != NULL;
                // Check all selected ranges, including earlier plans,
                // so a speculative copy cannot strand another span.
                for (Instruction *op = i->first; op && valid; op = op->next) {
                    if (op->op != VIEW || !op->slice_plan) continue;
                    Storage source = layout[op->a], destination = layout[op->dst];
                    valid = source.list_home && source.packed && !source.slice_home &&
                            (source.unique_owner || source.borrowed_list) &&
                            (op->slice_plan == SLICE_COPY ? unique_list_result_home(layout, op->dst) :
                             destination.list_home && destination.borrowed_list);
                }
                if (!valid) {
                    for (TakeSlice *plan = tentative; plan != earlier; plan = plan->next)
                        plan->callee->compact_visit |= TAKE_BLOCKED;
                    if (reproved_this)
                        for (Instruction *op = i->first; op; op = op->next)
                            if (list_take_edge(op)) op->callee->compact_visit |= TAKE_BLOCKED;
                }
            }
            if (i->typed_list_take_arguments) {
                for (uint64_t bits = i->typed_list_take_arguments; bits; bits &= bits - 1)
                    if (!unique_list_result_home(layout, (int)__builtin_ctzll(bits) + 1))
                        i->compact_visit |= TAKE_BLOCKED;
                if (i->typed_list_result)
                    for (Instruction *op = i->first; op; op = op->next)
                        if (op->op == FINISH && op->a && !unique_list_result_home(layout, op->a))
                            i->compact_visit |= TAKE_BLOCKED;
            }
            for (Instruction *op = i->first; op; op = op->next) {
                if (!list_take_edge(op)) continue;
                Instance *callee = op->callee;
                callee->compact_visit |= TAKE_SEEN;
                // Keep other pre-existing managed-argument ABI components
                // out of this first closed ownership mode.
                if (i->typed_list_arguments || i->typed_table_arguments || i->typed_text_arguments ||
                    typed_product_result_mask(i) || i->typed_text_result || i->typed_list_result)
                    callee->compact_visit |= TAKE_BLOCKED;
                for (uint64_t bits = callee->typed_list_take_arguments; bits; bits &= bits - 1) {
                    int slot = op->a + (int)__builtin_ctzll(bits);
                    Instruction *origin = private_owner_packet(i, op, slot);
                    if (!unique_list_result_home(layout, slot) || !origin ||
                        (origin->op == VIEW && origin->slice_plan != SLICE_COPY))
                        callee->compact_visit |= TAKE_BLOCKED;
                }
                if (callee->typed_list_result && op->dst && !unique_list_result_home(layout, op->dst))
                    callee->compact_visit |= TAKE_BLOCKED;
            }
            reset_argument_storage(i);
        }
        bool changed = false;
        for (Instance *i = p->instances; i; i = i->next) {
            if (!i->typed_list_take_arguments || (i->compact_visit == TAKE_SEEN && pass < 7)) continue;
            i->typed_arguments = i->typed_list_result = i->typed_list_unique_result = false;
            i->typed_list_arguments = i->typed_list_take_arguments = 0;
            changed = true;
        }
        for (TakeReproof *plan = reproved; plan; plan = plan->next) {
            if (changed) {
                for (TakeSaved *saved = plan->saved; saved; saved = saved->next) *saved->op = saved->before;
            } else {
                for (Instruction *op = plan->caller->first; op; op = op->next)
                    if (op->slice_plan == SLICE_COPY) {
                        op->reasons |= 1u << E_MEMORY;
                        plan->caller->reason_mask |= op->reasons & ~op->handled;
                    }
            }
        }
        for (TakeSlice *plan = tentative; plan; plan = plan->next) {
            if (changed) plan->view->slice_plan = SLICE_LEGACY;
            else {
                plan->view->reasons |= 1u << E_MEMORY;
                plan->caller->reason_mask |= plan->view->reasons & ~plan->view->handled;
            }
        }
        if (!changed) return;
    }
}

/* A scalar rest packet lives in the caller's accounted frame, at a
 * separate offset for each STACK_ARGS instruction. Return a span of
 * that packet only when its complete use graph is local and read-only.
 * No heap ownership crosses the call; no runtime owner tag is needed. */
static uint64_t rest_borrow_result_signature(Program *p, Instance *i) {
    Function *f = i->function;
    if (i == p->main || i->typed_arguments || i->typed_list_result || typed_product_result_mask(i) ||
        i->arguments != f->count || !f->rest || f->count > MAX_ARGS || f->rest > f->count ||
        f->params[f->rest - 1].rest != TYPED_REST || f->params[f->rest - 1].copy ||
        !scalar_list_type(i->args[f->rest - 1]) || i->result != i->args[f->rest - 1] ||
        i->resources || i->needs_cleanup ||
        i->pointers || i->has_handlers || i->directives || i->pin_slots || i->recursive ||
        i->compact_call || i->scalar_locals || i->tail_slots || i->tail_loop || i->exported ||
        i->external_variant || i->entry_dispatch || i->thread_entry || i->receiver_result ||
        i->profile || f->receiver || f->captures || f->test || f->inlining == INLINE_CALL ||
        typed_outcome_body(i)) return false;
    for (int j = 0; j < f->count; ++j)
        if (j != f->rest - 1 && !abi_scalar(i->args[j])) return 0;
    bool returned = false;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op == INVOKE || op->op == THREAD_START || op->op == TASK_SPAWN ||
            op->pins || op->resource || inline_call(op) || op->tail ||
            (op->op == VIEW && op->slice_plan)) return false;
        if (op->op == FINISH && op->a) returned = true;
    }
    return returned ? UINT64_C(1) << (f->rest - 1) : 0;
}

static bool rest_borrow_edge(Instruction *op) {
    return direct_argument_edge(op) && !op->pins && !op->resource &&
           !inline_call(op) && op->callee->typed_list_borrowed_result;
}

static bool rest_borrow_home(const Storage *layout, int slot) {
    return layout && layout[slot].list_home && layout[slot].borrowed_list &&
           layout[slot].packed && !layout[slot].slice_home;
}

static Instruction *generated_rest_clone(Instance *i, Instruction *pack, Instruction *call) {
    Instruction *clone = pack->next;
    while (clone && clone->op == DROP && clone->dst != pack->dst &&
           !clone->target && !clone->reasons && !clone->pins && !clone->resource)
        clone = clone->next;
    if (!(pack->imm & PACK_OWNED) || !clone || clone->op != CLONE ||
        clone->a != pack->dst || clone->dst != pack->dst || clone->imm != stack_type(pack) ||
        clone->b || clone->c || clone->pins || clone->resource || clone->inactive ||
        clone->reasons != (1u << E_MEMORY) || clone->token != pack->token) return NULL;
    for (StackUse *use = i->stack_args; use; use = use->next)
        if (use->pack == pack && use->call == call && clone->target == use->target &&
            clone->handled == use->handled) return clone;
    return NULL;
}

static int rest_borrow_argument(Instruction *call) {
    return call->a + (int)__builtin_ctzll(call->callee->typed_list_arguments);
}

static bool native_empty_rest(Instruction *op) {
    return op->op == NEW_LIST && !op->a && !op->b && !op->c && !op->contract &&
           !op->reasons && !op->target && !list_reserve((unsigned)op->imm) &&
           scalar_list_type(instruction_type(op->imm));
}

static Instruction *local_rest_packet(Instance *i, Instruction *call, bool borrowed_result) {
    int argument = rest_borrow_argument(call);
    if (argument <= i->arguments || argument >= i->slots ||
        (call->dst && (call->dst <= i->arguments || call->dst >= i->slots))) return NULL;
    TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
    for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (cell_source_copy(op)) text_origin_link(groups, op->a, op->dst);
    int source = text_origin_root(groups, argument);
    int result = borrowed_result && call->dst ? text_origin_root(groups, call->dst) : 0;
    if (!source || source == result) return NULL;
    for (int j = 1; j <= i->arguments; ++j)
        if (text_origin_root(groups, j) == source || text_origin_root(groups, j) == result) return NULL;
    size_t producer = 0, call_at = 0, last = 0, pc = 0;
    Instruction *pack = NULL;
    for (Instruction *op = i->first; op; op = op->next) {
        ++pc;
        if (op->op == LABEL) op->target->position = pc;
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        int sizes[] = {instruction_output_slots(op), instruction_input_slots(op),
            op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
            op->b && vector_op(op) ? vector_slots(op, 2) : 1,
            path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1};
        int starts[] = {op->dst, op->a, op->b, op->c};
        unsigned input = 0, output = 0;
        for (unsigned k = 0; k < 4; ++k) {
            if (take_group_range(groups, i->slots, source, starts[k], sizes[k])) input |= 1u << k;
            if (result && take_group_range(groups, i->slots, result, starts[k], sizes[k])) output |= 1u << k;
        }
        if (!input && !output) continue;
        if (op->pins || op->resource || op->inactive) return NULL;
        if (op == call) {
            if (input != 2 || output != (result ? 1u : 0u) || !producer || call_at) return NULL;
            for (int j = 0; j < instruction_input_slots(call); ++j)
                if (call->a + j != argument && text_origin_root(groups, call->a + j) == source) return NULL;
            call_at = last = pc;
            continue;
        }
        if (input) {
            if (call_at || output) return NULL;
            if (input == 1 && !producer && (native_empty_rest(op) ||
                (op->op == STACK_ARGS && !op->contract && scalar_list_type(instruction_type(op->imm))))) {
                if ((op->imm & PACK_OWNED) && !generated_rest_clone(i, op, call)) return NULL;
                producer = pc;
                pack = op;
            } else if (producer && input == 3 && op == generated_rest_clone(i, pack, call)) {
                // The escape pass promoted this exact temporary before
                // the interprocedural result lifetime was available.
                continue;
            } else if (!producer || input != 3 || !cell_source_copy(op)) return NULL;
        } else {
            if (!call_at) return NULL;
            if (output != 3 || !cell_source_copy(op)) {
                if (output != 2 || !list_read_operation(op, op->a)) return NULL;
            }
            last = pc;
        }
    }
    if (!producer || !call_at) return NULL;
    // The packet may be built repeatedly, but every edge entering the
    // use interval must start before its fresh formation. In particular
    // a loop cannot overwrite the stack packet while a previously
    // returned result can still be read.
    pc = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        ++pc;
        if (!op->target || op->op == LABEL) continue;
        if (!rest_result_edge_safe(producer, last, pc, op->target->position)) return NULL;
    }
    return pack;
}

static Instruction *local_rest_borrow(Instance *i, Instruction *call) {
    return local_rest_packet(i, call, true);
}

/* A scalar span needed only to assemble a mixed rest packet or cross a
 * native thread-launch boundary may borrow a local owner until that copy. Prove exactly one range formation,
 * its alias chain, and no consuming or escaping use of that range.
 * The ordinary snapshot CFG proof supplies the source lifetime check. */
static Instruction *local_span_consumer_view(Instance *i, Instruction *pack, int slot, size_t *budget, unsigned *mode,
                                             bool *inline_source) {
    if (slot <= i->arguments || slot >= i->slots) return NULL;
    TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
    for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (cell_source_copy(op)) text_origin_link(groups, op->a, op->dst);
    int root = text_origin_root(groups, slot);
    for (int j = 1; j <= i->arguments; ++j)
        if (text_origin_root(groups, j) == root) return NULL;
    Instruction *view = NULL;
    size_t formation = 0, copied = 0, pc = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        ++pc;
        if (op->op == LABEL) op->target->position = pc;
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        bool dst = take_group_range(groups, i->slots, root, op->dst, instruction_output_slots(op));
        bool a = take_group_range(groups, i->slots, root, op->a, instruction_input_slots(op));
        bool b = take_group_range(groups, i->slots, root, op->b, op->op == VIEW ? 2 :
                                  op->b && vector_op(op) ? vector_slots(op, 2) : 1);
        bool c = take_group_range(groups, i->slots, root, op->c, path_indices(op) ? (int)path_indices(op) :
                                  op->c && vector_op(op) ? vector_slots(op, 3) : 1);
        if (!dst && !a && !b && !c) continue;
        if (b || c || op->pins || op->resource || op->inactive || copied) return NULL;
        if (op == pack) {
            if (dst || !a || !view) return NULL;
            if (op->op == THREAD_START) {
                for (int j = 0; j < instruction_input_slots(op); ++j)
                    if (text_origin_root(groups, op->a + j) == root && op->a + j != slot) return NULL;
            } else {
                for (unsigned j = 0; j < stack_count(op->imm); ++j)
                    if (text_origin_root(groups, op->a + (int)j) == root &&
                        (j >= 64 || !(op->spreads & (UINT64_C(1) << j)))) return NULL;
            }
            copied = pc;
        } else if (op->op == VIEW && dst && !a && !view && !op->slice_plan &&
                   !op->contract && !op->native_slice_result && !op->native_slice_argument_copy &&
                   !(op->reasons & (1u << E_MEMORY)) && scalar_list_type(instruction_type(op->imm)) && op->a > i->arguments) {
            view = op;
            formation = pc;
        } else if (!view || !a || !dst || !cell_source_copy(op) || op->target || op->reasons) return NULL;
    }
    if (!view || !copied) return NULL;
    int source = text_origin_root(groups, view->a);
    bool conflict = false, writes = false, ambiguous_drop = false;
    Instruction *source_drop = NULL;
    pc = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        ++pc;
        if (op->target && op->op != LABEL && !rest_result_edge_safe(formation, copied, pc, op->target->position))
            return NULL;
        if (pc > formation && pc < copied) {
            if (op->op == INVOKE || op->op == POINTER_SET || op->op == TASK_SPAWN || op->op == THREAD_START)
                return NULL;
            int mutated = packed_mutation_list(op);
            if (op->op == APPEND || op->op == SET || op->op == EXTEND) mutated = op->dst;
            bool write = mutated && take_group_range(groups, i->slots, source, mutated, 1);
            bool drop = op->op == DROP && take_group_range(groups, i->slots, source, op->dst, 1);
            bool dst = take_group_range(groups, i->slots, source, op->dst, instruction_output_slots(op));
            bool a = take_group_range(groups, i->slots, source, op->a, instruction_input_slots(op));
            bool b = take_group_range(groups, i->slots, source, op->b, op->op == VIEW ? 2 :
                                      op->op == DB_WRITE ? (int)op->imm :
                                      op->b && vector_op(op) ? vector_slots(op, 2) : 1);
            bool c = take_group_range(groups, i->slots, source, op->c, path_indices(op) ? (int)path_indices(op) :
                                      op->c && vector_op(op) ? vector_slots(op, 3) : 1);
            // An actual write or destruction requires the independent
            // list snapshot. A read does not. Unknown rebinding or
            // indirect source uses remain outside this late proof.
            if (write || drop) {
                conflict = true;
                writes |= write;
                if (drop) {
                    if (source_drop || op->target || op->reasons || op->pins || op->resource || op->inactive)
                        ambiguous_drop = true;
                    source_drop = op;
                }
            } else if (dst || b || c || (a && !list_read_operation(op, op->a))) return NULL;
        }
    }
    bool copy = snapshot_cfg_copy(i, groups, root, source, view, NULL, budget);
    // An inline fixed array's logical drop does not release its frame
    // payload. Ignore only this one exact drop in the CFG proof, and
    // require the actual inline source home in the closed launch plan.
    // A heap owner or an intervening mutation must never use this route.
    if (inline_source && source_drop && !writes && !ambiguous_drop &&
        !snapshot_cfg_copy(i, groups, root, source, view, source_drop, budget)) {
        *inline_source = true;
        *mode = SLICE_BORROW;
        return view;
    }
    // Do not allocate merely because a bounded analysis ran out of
    // proof budget: require the observed source lifetime conflict.
    if (copy != conflict) return NULL;
    *mode = copy ? SLICE_COPY : SLICE_BORROW;
    return view;
}

static uint64_t thread_span_signature(Instance *i) {
    Function *f = i->function;
    bool list_result = scalar_list_type(i->result);
    if ((f->rest && (f->rest > f->count || f->params[f->rest - 1].rest != TYPED_REST)) ||
        i->arguments != f->count || i->arguments > MAX_ARGS || i->results != 1 ||
        !(abi_scalar(i->result) || i->result == VOID || i->result == NEVER || list_result) ||
        i->typed_arguments || i->resources || i->needs_cleanup || i->pointers || i->arrays ||
        i->has_handlers || i->directives || i->pin_slots || i->recursive || i->tail_slots || i->tail_loop ||
        i->compact_call || i->scalar_locals || i->exported || i->external_variant || i->entry_dispatch ||
        i->thread_entry || i->receiver_result || i->profile || f->receiver || f->captures || f->test ||
        f->inlining == INLINE_CALL || typed_outcome_body(i)) return 0;
    uint64_t list = 0;
    for (int j = 0; j < f->count; ++j) {
        if (abi_scalar(i->args[j])) continue;
        if (list || (f->rest && j != f->rest - 1) || f->params[j].copy ||
            parameter_shape(i, j) || !scalar_list_type(i->args[j])) return 0;
        list = UINT64_C(1) << j;
    }
    if (!list || (f->rest && list != (UINT64_C(1) << (f->rest - 1)))) return 0;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op == INVOKE || op->op == THREAD_START || op->op == TASK_SPAWN ||
            op->pins || op->resource || op->tail || inline_call(op) || op->op == PIN || op->op == UNPIN)
            return 0;
        if (op->op == FINISH && op->a &&
            (op->split_result || (list_result ? !scalar_list_type((Type)op->imm) : !direct(op)))) return 0;
    }
    return list;
}

bool native_thread_span_candidates(Program *p) {
    if (p->arch != ARCH_AMD64 || p->coverage || p->testing || p->library ||
        p->has_tasks || p->contexts || p->has_context || p->cpu_regions) return false;
    for (Instance *i = p->instances; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next)
            if (op->op == THREAD_START && thread_span_signature(op->callee)) return true;
    return false;
}

static Storage *thread_span_caller_layout(Instance *i, Program *p) {
    if (i->pointers || i->directives || i->pin_slots || i->tail_slots || i->tail_loop ||
        i->typed_list_take_arguments) return NULL;
    Storage *old = i->storage;
    Storage *layout = allocate((size_t)i->slots * sizeof(*layout));
    Range *ranges = allocate((size_t)i->slots * sizeof(*ranges));
    i->storage = layout;
    for (int j = 1; j <= i->arguments; ++j)
        if (typed_list_argument(i, j - 1)) typed_list_parameter_layout(i, &layout[j], j - 1);
    for (Instruction *op = i->first; op; op = op->next) op->native = direct(op);
    project_borrowed_packets(i, ranges, true, false);
    packed_list_homes(i, ranges);
    for (int j = i->arguments + 1; j < i->slots; ++j)
        if (layout[j].list_home) layout[j].packed = true;
    if ((!i->resources && !i->needs_cleanup) || thread_span_source_frame(i)) {
        select_fixed_arrays(i, ranges, p, true);
        unique_scalar_list_homes(i, ranges, true);
    }
    select_raw_thread_handles(i, ranges);
    i->storage = old;
    return layout;
}

/* A fresh scalar list returned by an OS worker has a unique owner
 * in the same two-word ABI used for ordinary native list returns.
 * The worker result mapping holds the owner only until collection.
 * Prove every incoming entry and every saved join home before selection. */
static bool thread_list_result_signature(Instance *i) {
    Function *f = i->function;
    if (i->typed_arguments || !i->retained || !list_result_signature(i) ||
        i->arguments != f->count || i->arguments > MAX_ARGS || i->exported ||
        i->external_variant || i->entry_dispatch || i->thread_entry || i->profile ||
        i->scalar_locals || i->directives || i->pin_slots || i->compact_call || i->has_handlers ||
        f->receiver || f->captures || f->test || f->rest || f->inlining == INLINE_CALL ||
        typed_outcome_body(i)) return false;
    for (int j = 0; j < i->arguments; ++j)
        if (!abi_scalar(i->args[j]) || parameter_shape(i, j) || f->params[j].reference) return false;
    return true;
}

bool native_thread_list_result_candidates(Program *p) {
    if (p->arch != ARCH_AMD64 || p->coverage || p->testing || p->library ||
        p->contexts || p->has_context || p->cpu_regions || p->has_tasks) return false;
    for (Instance *i = p->instances; i; i = i->next)
        for (Instruction *op = i->first; op; op = op->next)
            if (op->op == THREAD_START && thread_list_result_signature(op->callee)) return true;
    return false;
}

void select_native_thread_list_results(Program *p) {
    if (!native_thread_list_result_candidates(p)) return;
    enum { THREAD_LIST_SEEN = 1, THREAD_LIST_BLOCKED = 2 };
    for (Instance *from = p->instances; from; from = from->next)
        for (Instruction *op = from->first; op; op = op->next) {
            if (op->op != THREAD_START || op->pins || op->resource || op->dispatch || sim_threads(from)) continue;
            Instance *i = op->callee;
            if (!thread_list_result_signature(i)) continue;
            i->thread_word_packet = i->typed_arguments = i->typed_list_result = i->typed_list_unique_result = true;
        }
    for (unsigned pass = 0; pass < 8; ++pass) {
        for (Instance *i = p->instances; i; i = i->next)
            if (native_thread_list_result(i)) i->compact_visit = 0;
        for (Instance *i = p->instances; i; i = i->next) {
            if (native_thread_list_result(i)) {
                Storage *layout = native_list_result_layout(i, p);
                bool returned = false, valid = layout != NULL;
                for (Instruction *op = i->first; op; op = op->next)
                    if (op->op == FINISH && op->a) {
                        returned = true;
                        valid &= unique_list_result_home(layout, op->a);
                    }
                if (!returned || !valid) i->compact_visit |= THREAD_LIST_BLOCKED;
                reset_argument_storage(i);
            }
            Storage *layout = NULL;
            bool inspected = false;
            for (Resource *r = i->resources; r; r = r->next)
                if (r->cleanup && native_thread_list_result(r->cleanup)) r->cleanup->compact_visit |= THREAD_LIST_BLOCKED;
            for (Instruction *op = i->first; op; op = op->next)
                for (size_t j = 0; j < target_count(op); ++j) {
                    Instance *target = target_at(op, j);
                    if (!native_thread_list_result(target)) continue;
                    if (op->op == GROUP_EXIT) continue;
                    if ((op->op != THREAD_START && op->op != THREAD_JOIN) ||
                        op->pins || op->resource || op->dispatch || sim_threads(i)) {
                        target->compact_visit |= THREAD_LIST_BLOCKED;
                        continue;
                    }
                    if (op->op == THREAD_START) {
                        target->compact_visit |= THREAD_LIST_SEEN;
                    } else if (op->dst) {
                        if (!inspected) {
                            layout = thread_span_caller_layout(i, p);
                            inspected = true;
                        }
                        if (!unique_list_result_home(layout, op->dst))
                            target->compact_visit |= THREAD_LIST_BLOCKED;
                    }
                }
            if (inspected) reset_argument_storage(i);
        }
        bool changed = false;
        for (Instance *i = p->instances; i; i = i->next) {
            if (!native_thread_list_result(i) || (i->compact_visit == THREAD_LIST_SEEN && pass < 7)) continue;
            i->thread_word_packet = i->typed_arguments = i->typed_list_result = i->typed_list_unique_result = false;
            changed = true;
        }
        if (!changed) return;
    }
}

/* A function that only reads one caller-owned scalar list may retain
 * the ordinary native borrowed argument ABI even while it holds linear
 * thread handles. Rest input copies go to the worker workspace; the
 * incoming span itself never leaves this call. */
static uint64_t thread_caller_borrow_signature(Instance *i) {
    Function *f = i->function;
    if (i->typed_arguments || !thread_only_resource_frame(i) || i->arguments != f->count ||
        i->arguments > MAX_ARGS || i->results != 1 ||
        !(abi_scalar(i->result) || i->result == VOID || i->result == NEVER) ||
        i->recursive || i->compact_call || i->scalar_locals || i->exported || i->external_variant ||
        i->entry_dispatch || i->thread_entry || i->receiver_result || i->profile || f->receiver ||
        f->captures || f->test || f->inlining == INLINE_CALL || typed_outcome_body(i)) return 0;
    uint64_t lists = 0;
    for (int j = 0; j < f->count; ++j) {
        if (abi_scalar(i->args[j])) continue;
        if (lists || f->params[j].copy || f->params[j].rest || parameter_shape(i, j) ||
            !scalar_list_type(i->args[j])) return 0;
        lists = UINT64_C(1) << j;
    }
    return lists;
}

static bool thread_caller_borrow_edges(Program *p, Instance *body) {
    bool seen = false;
    for (Instance *from = p->instances; from; from = from->next) {
        Storage *layout = NULL;
        TextOrigin *origins = NULL;
        bool inspected = false;
        for (Instruction *op = from->first; op; op = op->next) {
            for (size_t n = 0; n < target_count(op); ++n) {
                if (target_at(op, n) != body) continue;
                if (!direct_argument_edge(op) || op->pins || op->resource || inline_call(op)) {
                    if (inspected) reset_argument_storage(from);
                    return false;
                }
                if (!inspected) {
                    origins = packed_argument_origins(from);
                    layout = thread_span_caller_layout(from, p);
                    inspected = true;
                }
                for (uint64_t bits = body->typed_list_arguments; bits; bits &= bits - 1) {
                    int slot = op->a + (int)__builtin_ctzll(bits);
                    if (!origins || !layout || slot <= 0 || slot >= from->slots ||
                        !text_origin_whole(origins, slot) ||
                        !(layout[slot].fixed_array ||
                          (layout[slot].packed && (layout[slot].list_home || layout[slot].slice_home)))) {
                        reset_argument_storage(from);
                        return false;
                    }
                }
                seen = true;
            }
        }
        if (inspected) reset_argument_storage(from);
    }
    return seen;
}

static Instruction *thread_whole_source(Instance *i, Instruction *launch) {
    int slot = rest_borrow_argument(launch);
    if (slot <= i->arguments || slot >= i->slots) return NULL;
    TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
    for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (cell_source_copy(op)) text_origin_link(groups, op->a, op->dst);
    int root = text_origin_root(groups, slot);
    for (int j = 1; j <= i->arguments; ++j)
        if (text_origin_root(groups, j) == root) return NULL;
    Instruction *origin = NULL;
    for (Instruction *op = i->first; op; op = op->next) {
        if (!op->dst || text_origin_root(groups, op->dst) != root || op->op >= KEEP_ALIVE ||
            op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || cell_source_copy(op) ||
            list_preserving_mutation(op)) continue;
        if (origin || op->contract || op->pins || op->resource || op->inactive ||
            !scalar_list_type(instruction_type(op->imm)) ||
            !(op->op == NEW_LIST || op->op == CLONE || op->op == ARRAY_STORAGE)) return NULL;
        origin = op;
    }
    return origin;
}

static bool thread_inline_origin(Instance *i, Instruction *origin) {
    if (!heap_fixed_scalar(origin)) return false;
    bool candidate = false;
    for (StackUse *use = i->stack_args; use; use = use->next)
        if (use->pack == origin) candidate = true;
    if (!candidate) return false;
    // Return only a former stack candidate to its original layout.
    // Account conservatively for the rest of the frame before changing
    // the early escape decision, so large explicit heap arrays stay so.
    size_t limit = i->function->stack && i->function->stack_limit < MAX_STACK ?
                   i->function->stack_limit : MAX_STACK;
    size_t used = FRAME_RESERVE + whole_slot_offset((size_t)i->slots, 0) + 4u * MAX_ARGS * WHOLE_SLOT_SIZE;
    if (used > limit) return false;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op != origin && ((op->op != ARRAY_STORAGE && op->op != STACK_ARGS) || (op->imm & PACK_OWNED))) continue;
        uint64_t count = op->imm >> 32;
        if (count > MAX_LENGTH) return false;
        const RowLayout *layout = (const RowLayout *)op->pack_layout;
        size_t bytes = op->op == ARRAY_STORAGE ? array_payload(layout, stack_type(op), (size_t)count) :
                       layout ? row_payload(layout, (size_t)count) : (size_t)count * element_bytes(element(stack_type(op)));
        if (bytes > limit - used || ALLOCATION_ALIGNMENT + 32u > limit - used - bytes) return false;
        used += bytes + ALLOCATION_ALIGNMENT + 32u;
    }
    return true;
}

/* A relay may return a linear thread handle but not the input list.
 * Its list parameter is borrowed only until the eventual synchronous
 * launch copy. The direct caller component is closed below, before any
 * of these provisional native argument or result ABIs is committed. */
static uint64_t thread_relay_signature(Instance *i) {
    Function *f = i->function;
    if (i->typed_arguments || !thread_word_type(i->result) || i->results != 1 ||
        i->arguments != f->count || i->arguments > MAX_ARGS || i->pointers || i->has_handlers ||
        i->directives || i->pin_slots || i->tail_slots || i->tail_loop || i->recursive ||
        i->compact_call || i->scalar_locals || i->exported || i->external_variant || i->entry_dispatch ||
        i->thread_entry || i->receiver_result || i->profile || f->receiver || f->captures || f->test ||
        f->inlining == INLINE_CALL || typed_outcome_body(i)) return 0;
    if ((i->resources || i->needs_cleanup) && !thread_only_resource_frame(i)) return 0;
    bool launches = false;
    for (Instruction *op = i->first; op; op = op->next) {
        if ((op->op == THREAD_START && native_thread_span_packet(op->callee)) ||
            thread_borrow_relay_edge(op)) launches = true;
        if (op->pins || op->tail || inline_call(op) || op->op == PIN || op->op == UNPIN) return 0;
    }
    if (!launches) return 0;
    uint64_t list = 0;
    for (int j = 0; j < i->arguments; ++j) {
        if (abi_scalar(i->args[j])) continue;
        if (list || !scalar_list_type(i->args[j]) || f->params[j].copy ||
            f->params[j].reference || parameter_shape(i, j) ||
            (f->rest && (j != f->rest - 1 || f->params[j].rest != TYPED_REST))) return 0;
        list = UINT64_C(1) << j;
    }
    return list;
}

static void clear_thread_relay(Instance *i) {
    i->thread_borrow_relay = i->typed_arguments = i->native_frame_register_result = i->typed_register_result = false;
    i->typed_list_arguments = 0;
    reset_argument_storage(i);
}

static void select_thread_relays(Program *p) {
    for (unsigned pass = 0; pass < MAX_DEPTH; ++pass) {
        bool changed = false;
        for (Instance *i = p->instances; i; i = i->next) {
            uint64_t list = thread_relay_signature(i);
            if (!list) continue;
            i->thread_borrow_relay = i->typed_arguments = i->native_frame_register_result = i->typed_register_result = true;
            i->typed_list_arguments = list;
            bool valid = read_packed_arguments(i, NULL);
            Storage *layout = valid ? thread_span_caller_layout(i, p) : NULL;
            bool returned = false;
            for (Instruction *op = i->first; op; op = op->next) {
                if (op->op != FINISH) continue;
                returned = true;
                if (!op->a || op->split_result || !layout || !layout[op->a].raw_handle) valid = false;
            }
            reset_argument_storage(i);
            if (!valid || !returned) clear_thread_relay(i);
            else changed = true;
        }
        if (!changed) return;
    }
}

static bool relay_argument_origin(Instance *i, int slot) {
    if (!i->thread_borrow_relay || slot <= 0 || slot >= i->slots) return false;
    TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
    for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (borrowed_list_copy(i, op) || borrowed_list_view(i, op))
            text_origin_link(groups, op->a, op->dst);
    int root = text_origin_root(groups, slot);
    for (uint64_t bits = i->typed_list_arguments; bits; bits &= bits - 1)
        if (text_origin_root(groups, (int)__builtin_ctzll(bits) + 1) == root) return true;
    return false;
}

typedef struct ThreadReturnView {
    struct ThreadReturnView *next;
    Instance *worker;
    Instruction *view;
    unsigned old_plan;
    bool old_result;
} ThreadReturnView;

/* Re-propose returned scalar ranges on actual thread entries. The
 * ordinary call graph correctly withheld these plans before the
 * worker's native result ABI was known. Only ranges sourced from its
 * selected list parameter and directly feeding a return are candidates. */
static void propose_thread_return_views(Instance *i, uint64_t span, ThreadReturnView **plans) {
    if (!i->has_scalar_slices) return;
    TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
    for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (cell_source_copy(op)) text_origin_link(groups, op->a, op->dst);
    int source = text_origin_root(groups, (int)__builtin_ctzll(span) + 1);
    for (Instruction *op = i->first; op; op = op->next)
        if (op->op == FINISH && op->a > i->arguments && scalar_list_type((Type)op->imm))
            text_origin_mark(groups, op->a);
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->op != VIEW || op->contract || op->pins || op->resource || op->inactive ||
            !scalar_list_type(instruction_type(op->imm)) ||
            text_origin_root(groups, op->a) != source ||
            text_origin_root(groups, op->dst) == source || !text_origin_marked(groups, op->dst)) continue;
        ThreadReturnView *plan = allocate(sizeof(*plan));
        *plan = (ThreadReturnView){*plans, i, op, op->slice_plan, op->native_slice_result};
        *plans = plan;
        op->native_slice_result = true;
        op->slice_plan = SLICE_COPY;
    }
}

static void restore_thread_return_view(ThreadReturnView *plan) {
    plan->view->slice_plan = plan->old_plan;
    plan->view->native_slice_result = plan->old_result;
}

/* A real thread's scalar input packet has its own lifetime inside the
 * worker workspace or child allocator. The launcher only lends a valid
 * local span until start_worker has copied it before starting the thread. */
void select_native_thread_spans(Program *p) {
    if (!native_thread_span_candidates(p)) return;
    enum { THREAD_REST_SEEN = 1, THREAD_REST_BLOCKED = 2, THREAD_RELAY_SEEN = 4 };
    typedef struct ThreadRestPlan {
        struct ThreadRestPlan *next;
        Instruction *pack, *clone, original_pack, original_clone;
        Instance *caller;
        bool inline_fixed;
    } ThreadRestPlan;
    typedef struct ThreadSpanView {
        struct ThreadSpanView *next;
        Instruction *view;
        Instance *caller, *worker;
        Instruction *direct_launch;
        bool inline_source;
    } ThreadSpanView;
    typedef struct ThreadCallerBorrow {
        struct ThreadCallerBorrow *next;
        Instance *caller;
    } ThreadCallerBorrow;
    ThreadReturnView *returned_views = NULL;
    typedef struct ThreadWholeSource {
        struct ThreadWholeSource *next;
        Instance *caller, *worker;
        Instruction *launch, *origin;
        bool inline_origin;
    } ThreadWholeSource;
    typedef struct ThreadRelayCall {
        struct ThreadRelayCall *next;
        Instance *caller;
        Instruction *call;
    } ThreadRelayCall;
    // Only actual launch targets can acquire this private worker ABI.
    // Merely having a read-only list signature does not make an
    // ordinary function a worker or invalidate its existing call graph.
    for (Instance *from = p->instances; from; from = from->next)
        for (Instruction *op = from->first; op; op = op->next) {
            if (op->op != THREAD_START) continue;
            Instance *i = op->callee;
            uint64_t span = thread_span_signature(i);
            if (!span) continue;
            i->typed_arguments = i->thread_word_packet = true;
            i->typed_list_arguments = span;
            bool valid = false;
            if (scalar_list_type(i->result)) {
                i->typed_list_result = i->typed_list_unique_result = true;
                ThreadReturnView *earlier = returned_views;
                propose_thread_return_views(i, span, &returned_views);
                bool ranges = returned_views != earlier;
                // Prefer a taken input for a last-use returned range:
                // it reuses the child's single allocated owner rather
                // than constructing a second result. For fresh results
                // prefer the existing read-only workspace span.
                bool borrowed = read_packed_arguments(i, NULL);
                for (unsigned attempt = 0; attempt < 2 && !valid; ++attempt) {
                    bool take = ranges ? !attempt : attempt != 0;
                    if (!take && !borrowed) continue;
                    i->typed_list_take_arguments = take ? span : 0;
                    Storage *layout = native_list_result_layout(i, p);
                    valid = layout && (!take || unique_list_result_home(layout, (int)__builtin_ctzll(span) + 1));
                    bool returned = false;
                    for (Instruction *ret = i->first; ret; ret = ret->next)
                        if (ret->op == FINISH && ret->a) {
                            returned = true;
                            valid &= unique_list_result_home(layout, ret->a);
                        }
                    valid &= returned;
                    if (valid && take && ranges) {
                        Storage *old = i->storage;
                        i->storage = layout;
                        size_t budget = (size_t)p->proof_budget * 16;
                        for (ThreadReturnView *plan = returned_views; plan != earlier; plan = plan->next)
                            if (!native_snapshot_move_available(i, plan->view, &budget)) valid = false;
                        i->storage = old;
                    }
                    reset_argument_storage(i);
                }
                if (!valid) {
                    for (ThreadReturnView *plan = returned_views; plan != earlier; plan = plan->next)
                        restore_thread_return_view(plan);
                    returned_views = earlier;
                }
            } else valid = read_packed_arguments(i, NULL);
            if (!valid) {
                i->typed_arguments = i->thread_word_packet = false;
                i->typed_list_arguments = i->typed_list_take_arguments = 0;
                i->typed_list_result = i->typed_list_unique_result = false;
            }
        }
    for (unsigned pass = 0; pass < 8; ++pass) {
        ThreadRestPlan *plans = NULL;
        ThreadSpanView *views = NULL;
        ThreadCallerBorrow *borrows = NULL;
        ThreadWholeSource *whole = NULL;
        ThreadRelayCall *relay_calls = NULL;
        bool relay_bad = false;
        for (Instance *i = p->instances; i; i = i->next)
            if (native_thread_span_packet(i)) i->compact_visit = 0;
        select_thread_relays(p);
        for (Instance *i = p->instances; i; i = i->next)
            if (i->thread_borrow_relay) i->compact_visit = 0;
        for (Instance *i = p->instances; i; i = i->next) {
            bool inspect = false, caller_borrow = false;
            for (Resource *r = i->resources; r; r = r->next)
                if (r->cleanup) {
                    if (native_thread_span_packet(r->cleanup)) r->cleanup->compact_visit |= THREAD_REST_BLOCKED;
                    if (r->cleanup->thread_borrow_relay) relay_bad = true;
                }
            for (Instruction *op = i->first; op; op = op->next) {
                // A group exit awaits its already-started workers;
                // it is not another entry into their argument ABI.
                if (op->op == THREAD_JOIN) {
                    if (native_thread_span_packet(op->callee) && native_thread_list_result(op->callee)) {
                        if (op->pins || op->resource || op->dispatch || sim_threads(i))
                            op->callee->compact_visit |= THREAD_REST_BLOCKED;
                        else if (op->dst) inspect = true;
                    }
                    continue;
                }
                if (op->op == GROUP_EXIT) continue;
                if (op->op == THREAD_START && native_thread_span_packet(op->callee)) {
                    Instance *worker = op->callee;
                    worker->compact_visit |= THREAD_REST_SEEN;
                    if (!worker->function->rest) {
                        size_t budget = (size_t)p->proof_budget * 16;
                        unsigned mode = SLICE_LEGACY;
                        bool inline_source = false;
                        Instruction *view = !op->pins && !op->dispatch && !sim_threads(i) &&
                            !i->pointers && !i->directives && !i->pin_slots &&
                            ((!i->resources && !i->needs_cleanup) || thread_only_resource_frame(i)) ?
                            local_span_consumer_view(i, op, rest_borrow_argument(op), &budget, &mode, &inline_source) : NULL;
                        // The slice is read only until the synchronous workspace
                        // copy. An intervening source change needs a separate
                        // owner and is not part of this borrowed launch proof.
                        if (!view || mode != SLICE_BORROW) {
                            if (relay_argument_origin(i, rest_borrow_argument(op))) {
                                inspect = true;
                                continue;
                            }
                            Instruction *origin = !op->pins && !op->dispatch && !sim_threads(i) &&
                                !i->pointers && !i->directives && !i->pin_slots ?
                                thread_whole_source(i, op) : NULL;
                            if (!origin) {
                                worker->compact_visit |= THREAD_REST_BLOCKED;
                                continue;
                            }
                            ThreadWholeSource *plan = allocate(sizeof(*plan));
                            *plan = (ThreadWholeSource){whole, i, worker, op, origin, false};
                            whole = plan;
                            if (heap_fixed_scalar(origin) && !origin->native_fixed_owner) {
                                ThreadRestPlan *change = allocate(sizeof(*change));
                                *change = (ThreadRestPlan){.next = plans, .pack = origin, .original_pack = *origin, .caller = i};
                                plans = change;
                                if (thread_inline_origin(i, origin)) {
                                    plan->inline_origin = change->inline_fixed = true;
                                    origin->imm &= ~((uint64_t)PACK_OWNED);
                                    origin->reasons &= ~(1u << E_MEMORY);
                                    if (!origin->reasons) origin->target = NULL;
                                } else origin->native_fixed_owner = true;
                            }
                            inspect = true;
                            continue;
                        }
                        ThreadSpanView *plan = allocate(sizeof(*plan));
                        *plan = (ThreadSpanView){.next = views, .view = view, .caller = i, .worker = worker, .direct_launch = op, .inline_source = inline_source};
                        views = plan;
                        view->slice_plan = mode;
                        inspect = true;
                        continue;
                    }
                    Instruction *pack = !op->pins && !op->dispatch && !sim_threads(i) ?
                                        local_rest_packet(i, op, false) : NULL;
                    if (!pack || i->pointers || i->directives || i->pin_slots) {
                        worker->compact_visit |= THREAD_REST_BLOCKED;
                        continue;
                    }
                    inspect = true;
                    if (pack->spreads) {
                        if (!i->typed_arguments) {
                            uint64_t lists = thread_caller_borrow_signature(i);
                            if (lists) {
                                ThreadCallerBorrow *plan = allocate(sizeof(*plan));
                                *plan = (ThreadCallerBorrow){borrows, i};
                                borrows = plan;
                                i->typed_arguments = true;
                                i->typed_list_arguments = lists;
                                caller_borrow = true;
                            }
                        }
                        size_t budget = (size_t)p->proof_budget * 16;
                        for (unsigned j = 0; j < stack_count(pack->imm) && j < 64; ++j) {
                            if (!(pack->spreads & (UINT64_C(1) << j))) continue;
                            unsigned mode = SLICE_LEGACY;
                            Instruction *view = local_span_consumer_view(i, pack, pack->a + (int)j, &budget, &mode, NULL);
                            if (!view) continue;
                            ThreadSpanView *plan = allocate(sizeof(*plan));
                            *plan = (ThreadSpanView){.next = views, .view = view, .caller = i, .worker = worker};
                            views = plan;
                            view->slice_plan = mode;
                        }
                    }
                    if (!(pack->imm & PACK_OWNED) && !native_empty_rest(pack)) continue;
                    ThreadRestPlan *plan = allocate(sizeof(*plan));
                    *plan = (ThreadRestPlan){.next = plans, .pack = pack, .original_pack = *pack, .caller = i};
                    plans = plan;
                    if (native_empty_rest(pack)) {
                        pack->op = STACK_ARGS;
                        pack->imm = instruction_type(pack->imm);
                        pack->scratch = 0;
                    } else {
                        plan->clone = generated_rest_clone(i, pack, op);
                        if (!plan->clone) fatal("unproved thread rest escape promotion");
                        plan->original_clone = *plan->clone;
                        pack->imm &= ~((uint64_t)PACK_OWNED);
                        plan->clone->op = COPY;
                        plan->clone->native = false;
                        plan->clone->reasons = 0;
                        plan->clone->target = NULL;
                    }
                } else if (thread_borrow_relay_edge(op)) {
                    Instance *relay = op->callee;
                    relay->compact_visit |= THREAD_RELAY_SEEN;
                    if (op->pins || op->resource || inline_call(op) || sim_threads(i) || i->pointers ||
                        i->directives || i->pin_slots) {
                        relay_bad = true;
                        continue;
                    }
                    ThreadRelayCall *edge = allocate(sizeof(*edge));
                    *edge = (ThreadRelayCall){relay_calls, i, op};
                    relay_calls = edge;
                    inspect = true;
                    if (relay->function->rest) {
                        Instruction *pack = local_rest_packet(i, op, false);
                        if (!pack) { relay_bad = true; continue; }
                        if ((pack->imm & PACK_OWNED) || native_empty_rest(pack)) {
                            ThreadRestPlan *plan = allocate(sizeof(*plan));
                            *plan = (ThreadRestPlan){.next = plans, .pack = pack, .original_pack = *pack, .caller = i};
                            plans = plan;
                            if (native_empty_rest(pack)) {
                                pack->op = STACK_ARGS;
                                pack->imm = instruction_type(pack->imm);
                                pack->scratch = 0;
                            } else {
                                plan->clone = generated_rest_clone(i, pack, op);
                                if (!plan->clone) { relay_bad = true; continue; }
                                plan->original_clone = *plan->clone;
                                pack->imm &= ~((uint64_t)PACK_OWNED);
                                plan->clone->op = COPY;
                                plan->clone->native = false;
                                plan->clone->reasons = 0;
                                plan->clone->target = NULL;
                            }
                        }
                    }
                } else for (size_t j = 0; j < target_count(op); ++j) {
                    Instance *target = target_at(op, j);
                    if (native_thread_span_packet(target)) target->compact_visit |= THREAD_REST_BLOCKED;
                    if (target->thread_borrow_relay) relay_bad = true;
                }
            }
            if (!inspect) continue;
            // The earlier escape pass conservatively promoted an array
            // whose slice crosses a thread boundary. A synchronous
            // launch copy does not itself make that source escape.
            // Prefer its actual inline home, or retain a native unique
            // allocation when an independent escape prevents demotion.
            // Both choices are rolled back with the worker ABI.
            TextOrigin *array_groups = NULL;
            for (ThreadSpanView *view = views; view; view = view->next) {
                if (view->caller != i || !i->arrays) continue;
                if (!array_groups) {
                    array_groups = allocate((size_t)i->slots * sizeof(*array_groups));
                    for (int j = 0; j < i->slots; ++j) array_groups[j].parent = j;
                    for (Instruction *op = i->first; op; op = op->next)
                        if (cell_source_copy(op)) text_origin_link(array_groups, op->a, op->dst);
                }
                int root = text_origin_root(array_groups, view->view->a);
                for (Instruction *op = i->first; op; op = op->next) {
                    if (!heap_fixed_scalar(op) || op->native_fixed_owner ||
                        text_origin_root(array_groups, op->dst) != root) continue;
                    ThreadRestPlan *plan = allocate(sizeof(*plan));
                    *plan = (ThreadRestPlan){.next = plans, .pack = op, .original_pack = *op, .caller = i};
                    plans = plan;
                    if (thread_inline_origin(i, op)) {
                        plan->inline_fixed = true;
                        op->imm &= ~((uint64_t)PACK_OWNED);
                        op->reasons &= ~(1u << E_MEMORY);
                        if (!op->reasons) op->target = NULL;
                    } else op->native_fixed_owner = true;
                }
            }
            if (caller_borrow && !read_packed_arguments(i, NULL))
                for (Instruction *op = i->first; op; op = op->next)
                    if (op->op == THREAD_START && native_thread_span_packet(op->callee))
                        op->callee->compact_visit |= THREAD_REST_BLOCKED;
            Storage *layout = thread_span_caller_layout(i, p);
            // A physical stack home can fail for another use of the
            // source. Keep a native heap owner in that case rather than
            // losing an otherwise valid synchronous span argument.
            bool retry = false;
            for (ThreadRestPlan *plan = plans; plan; plan = plan->next) {
                if (plan->caller != i || !plan->inline_fixed ||
                    (layout && layout[plan->pack->dst].fixed_array)) continue;
                *plan->pack = plan->original_pack;
                plan->pack->native_fixed_owner = true;
                plan->inline_fixed = false;
                for (ThreadWholeSource *source = whole; source; source = source->next)
                    if (source->caller == i && source->origin == plan->pack) source->inline_origin = false;
                retry = true;
            }
            if (retry) {
                reset_argument_storage(i);
                layout = thread_span_caller_layout(i, p);
            }
            for (ThreadRestPlan *plan = plans; plan; plan = plan->next)
                if (plan->caller == i &&
                    ((plan->inline_fixed && (!layout || !layout[plan->pack->dst].fixed_array)) ||
                     (plan->pack->native_fixed_owner && !unique_list_result_home(layout, plan->pack->dst))))
                    for (Instruction *op = i->first; op; op = op->next)
                        if (op->op == THREAD_START && native_thread_span_packet(op->callee))
                            op->callee->compact_visit |= THREAD_REST_BLOCKED;
            for (ThreadSpanView *plan = views; plan; plan = plan->next)
                if (plan->caller == i &&
                    ((plan->inline_source && (!layout || !layout[plan->view->a].fixed_array)) ||
                     !(plan->view->slice_plan == SLICE_COPY ? unique_list_result_home(layout, plan->view->dst) :
                       rest_borrow_home(layout, plan->view->dst)) ||
                     !(unique_list_result_home(layout, plan->view->a) ||
                       (layout && (layout[plan->view->a].fixed_array ||
                        (plan->view->slice_plan == SLICE_BORROW && rest_borrow_home(layout, plan->view->a)))))))
                    plan->worker->compact_visit |= THREAD_REST_BLOCKED;
            for (ThreadRelayCall *edge = relay_calls; edge; edge = edge->next) {
                if (edge->caller != i) continue;
                Instruction *call = edge->call;
                int slot = rest_borrow_argument(call);
                if (!layout || !(rest_borrow_home(layout, slot) || unique_list_result_home(layout, slot) ||
                    layout[slot].fixed_array) || (call->dst && !layout[call->dst].raw_handle))
                    relay_bad = true;
                if (call->callee->function->rest && !rest_borrow_home(layout, slot)) relay_bad = true;
            }
            for (Instruction *op = i->first; op; op = op->next) {
                if (op->op == THREAD_JOIN && native_thread_span_packet(op->callee) &&
                    native_thread_list_result(op->callee) && op->dst &&
                    !unique_list_result_home(layout, op->dst))
                    op->callee->compact_visit |= THREAD_REST_BLOCKED;
                if (op->op != THREAD_START || !native_thread_span_packet(op->callee)) continue;
                if (!op->callee->function->rest) {
                    int slot = rest_borrow_argument(op);
                    bool valid = relay_argument_origin(i, slot) && rest_borrow_home(layout, slot);
                    for (ThreadSpanView *plan = views; plan; plan = plan->next)
                        if (plan->direct_launch == op && rest_borrow_home(layout, slot)) valid = true;
                    for (ThreadWholeSource *plan = whole; plan; plan = plan->next)
                        if (plan->launch == op && layout &&
                            (layout[slot].fixed_array || (!plan->inline_origin &&
                             (rest_borrow_home(layout, slot) || unique_list_result_home(layout, slot))))) valid = true;
                    if (!valid) op->callee->compact_visit |= THREAD_REST_BLOCKED;
                    continue;
                }
                Instruction *pack = local_rest_packet(i, op, false);
                bool valid = pack && rest_borrow_home(layout, rest_borrow_argument(op));
                if (valid && pack->spreads) {
                    valid = thread_span_source_frame(i);
                    for (unsigned j = 0; j < stack_count(pack->imm) && j < 64 && valid; ++j) {
                        if (!(pack->spreads & (UINT64_C(1) << j))) continue;
                        int slot = pack->a + (int)j;
                        valid = layout[slot].fixed_array || rest_borrow_home(layout, slot) ||
                                unique_list_result_home(layout, slot);
                    }
                }
                if (!valid) op->callee->compact_visit |= THREAD_REST_BLOCKED;
            }
            reset_argument_storage(i);
        }
        for (ThreadCallerBorrow *plan = borrows; plan; plan = plan->next)
            if (!thread_caller_borrow_edges(p, plan->caller))
                for (Instruction *op = plan->caller->first; op; op = op->next)
                    if (op->op == THREAD_START && native_thread_span_packet(op->callee))
                        op->callee->compact_visit |= THREAD_REST_BLOCKED;
        for (Instance *i = p->instances; i; i = i->next)
            if (i->thread_borrow_relay && i->compact_visit != THREAD_RELAY_SEEN) relay_bad = true;
        if (relay_bad)
            for (Instance *i = p->instances; i; i = i->next)
                if (i->thread_borrow_relay)
                    for (Instruction *op = i->first; op; op = op->next)
                        if (op->op == THREAD_START && native_thread_span_packet(op->callee))
                            op->callee->compact_visit |= THREAD_REST_BLOCKED;
        bool changed = false;
        for (Instance *i = p->instances; i; i = i->next) {
            if (!native_thread_span_packet(i) || (i->compact_visit == THREAD_REST_SEEN && pass < 7)) continue;
            i->typed_arguments = i->thread_word_packet = false;
            i->typed_list_arguments = i->typed_list_take_arguments = 0;
            i->typed_list_result = i->typed_list_unique_result = false;
            for (ThreadReturnView *plan = returned_views; plan; plan = plan->next)
                if (plan->worker == i) restore_thread_return_view(plan);
            changed = true;
        }
        if (changed)
            for (Instance *i = p->instances; i; i = i->next)
                if (i->thread_borrow_relay) clear_thread_relay(i);
        if (changed)
            for (ThreadCallerBorrow *plan = borrows; plan; plan = plan->next) {
                plan->caller->typed_arguments = false;
                plan->caller->typed_list_arguments = 0;
            }
        for (ThreadSpanView *plan = views; plan; plan = plan->next) {
            if (changed) plan->view->slice_plan = SLICE_LEGACY;
            else if (plan->view->slice_plan == SLICE_COPY) {
                plan->view->reasons |= 1u << E_MEMORY;
                plan->caller->reason_mask |= plan->view->reasons & ~plan->view->handled;
            }
        }
        for (ThreadRestPlan *plan = plans; plan; plan = plan->next) {
            if (changed) {
                *plan->pack = plan->original_pack;
                if (plan->clone) *plan->clone = plan->original_clone;
            } else if (plan->clone) {
                Instruction **link = &plan->pack->next;
                while (*link && *link != plan->clone) link = &(*link)->next;
                if (!*link) fatal("missing thread rest escape promotion");
                *link = plan->clone->next;
            }
        }
        if (!changed) {
            for (ThreadWholeSource *plan = whole; plan; plan = plan->next)
                plan->launch->native_thread_whole_span = true;
            for (ThreadRestPlan *plan = plans; plan; plan = plan->next)
                if (plan->inline_fixed) {
                    unsigned kept = 0;
                    for (Instruction *op = plan->caller->first; op; op = op->next)
                        kept |= op->reasons & ~op->handled;
                    if (!(kept & (1u << E_MEMORY)) && !plan->caller->resources && !plan->caller->needs_cleanup)
                        plan->caller->reason_mask &= ~(1u << E_MEMORY);
                }
            for (ThreadReturnView *plan = returned_views; plan; plan = plan->next)
                if (native_thread_list_result(plan->worker)) {
                    plan->view->reasons |= 1u << E_MEMORY;
                    plan->worker->reason_mask |= plan->view->reasons & ~plan->view->handled;
                }
            return;
        }
    }
}

void select_native_rest_borrow_results(Program *p) {
    if (p->arch != ARCH_AMD64 || p->coverage || p->testing || p->library ||
        p->has_tasks || p->threaded || p->contexts || p->cpu_regions) return;
    enum { REST_SEEN = 1, REST_BLOCKED = 2 };
    typedef struct RestPromotion {
        struct RestPromotion *next;
        Instruction *pack, *clone, original_pack, original_clone;
        Instance *caller;
    } RestPromotion;
    typedef struct RestSpreadView {
        struct RestSpreadView *next;
        Instruction *view;
        Instance *caller, *callee;
    } RestSpreadView;
    bool any = false;
    for (Instance *i = p->instances; i; i = i->next) {
        uint64_t rest = rest_borrow_result_signature(p, i);
        if (!rest) continue;
        i->typed_arguments = i->typed_list_result = i->typed_list_borrowed_result = true;
        i->typed_list_arguments = rest;
        if (!read_packed_arguments(i, NULL)) {
            i->typed_arguments = i->typed_list_result = i->typed_list_borrowed_result = false;
            i->typed_list_arguments = 0;
            continue;
        }
        any = true;
    }
    if (!any) return;
    for (unsigned pass = 0; pass < 8; ++pass) {
        RestPromotion *promotions = NULL;
        RestSpreadView *views = NULL;
        for (Instance *i = p->instances; i; i = i->next)
            if (i->typed_list_borrowed_result) i->compact_visit = 0;
        for (Instance *i = p->instances; i; i = i->next) {
            bool inspect = i->typed_list_borrowed_result;
            for (Resource *r = i->resources; r; r = r->next)
                if (r->cleanup && r->cleanup->typed_list_borrowed_result)
                    r->cleanup->compact_visit |= REST_BLOCKED;
            for (Instruction *op = i->first; op; op = op->next) {
                if (rest_borrow_edge(op)) inspect = true;
                else for (size_t k = 0; k < target_count(op); ++k) {
                    Instance *callee = target_at(op, k);
                    if (callee->typed_list_borrowed_result) callee->compact_visit |= REST_BLOCKED;
                }
            }
            if (!inspect) continue;
            // Reopen only the compiler-generated escape promotion
            // of an exactly identified stack packet. Preserve the
            // original instructions until every direct result edge is
            // proved. A rejected component restores them unchanged.
            RestSpreadView *earlier = views;
            size_t spread_budget = (size_t)p->proof_budget * 16;
            for (Instruction *op = i->first; op; op = op->next) {
                if (!rest_borrow_edge(op)) continue;
                Instruction *pack = local_rest_borrow(i, op);
                if (!pack) continue;
                for (unsigned j = 0; j < stack_count(pack->imm) && j < 64; ++j) {
                    if (!(pack->spreads & (UINT64_C(1) << j))) continue;
                    unsigned mode = SLICE_LEGACY;
                    Instruction *view = local_span_consumer_view(i, pack, pack->a + (int)j, &spread_budget, &mode, NULL);
                    if (!view) continue;
                    RestSpreadView *plan = allocate(sizeof(*plan));
                    *plan = (RestSpreadView){.next = views, .view = view, .caller = i, .callee = op->callee};
                    views = plan;
                    view->slice_plan = mode;
                }
                if (!(pack->imm & PACK_OWNED) && !native_empty_rest(pack)) continue;
                RestPromotion *plan = allocate(sizeof(*plan));
                *plan = (RestPromotion){.next = promotions, .pack = pack,
                                       .original_pack = *pack, .caller = i};
                promotions = plan;
                if (native_empty_rest(pack)) {
                    // Zero rest elements need no stack payload and no
                    // owner. Form exactly the same native empty span
                    // as a nonempty stack packet which has been sliced
                    // down to zero length.
                    pack->op = STACK_ARGS;
                    pack->imm = instruction_type(pack->imm);
                    pack->scratch = 0;
                } else {
                    plan->clone = generated_rest_clone(i, pack, op);
                    if (!plan->clone) fatal("unproved rest escape promotion");
                    plan->original_clone = *plan->clone;
                    pack->imm &= ~((uint64_t)PACK_OWNED);
                    plan->clone->op = COPY;
                    plan->clone->native = false;
                    plan->clone->reasons = 0;
                    plan->clone->target = NULL;
                }
            }
            Storage *layout = native_list_result_layout(i, p);
            for (RestSpreadView *plan = views; plan != earlier; plan = plan->next)
                if (!(plan->view->slice_plan == SLICE_COPY ? unique_list_result_home(layout, plan->view->dst) :
                      rest_borrow_home(layout, plan->view->dst)) || !(unique_list_result_home(layout, plan->view->a) ||
                      (layout && plan->view->slice_plan == SLICE_BORROW && layout[plan->view->a].fixed_array)))
                    plan->callee->compact_visit |= REST_BLOCKED;
            if (i->typed_list_borrowed_result) {
                if (!rest_borrow_home(layout, 1 + (int)__builtin_ctzll(i->typed_list_arguments))) i->compact_visit |= REST_BLOCKED;
                for (Instruction *op = i->first; op; op = op->next)
                    if (op->op == FINISH && op->a && !rest_borrow_home(layout, op->a))
                        i->compact_visit |= REST_BLOCKED;
            }
            for (Instruction *op = i->first; op; op = op->next) {
                if (!rest_borrow_edge(op)) continue;
                Instance *callee = op->callee;
                callee->compact_visit |= REST_SEEN;
                Instruction *pack = local_rest_borrow(i, op);
                if (pack && layout) for (unsigned j = 0; j < stack_count(pack->imm) && j < 64; ++j) {
                    if (!(pack->spreads & (UINT64_C(1) << j))) continue;
                    int slot = pack->a + (int)j;
                    if (!layout[slot].fixed_array && !rest_borrow_home(layout, slot) &&
                        !unique_list_result_home(layout, slot)) callee->compact_visit |= REST_BLOCKED;
                }
                if (i->typed_list_arguments || i->typed_table_arguments || i->typed_text_arguments ||
                    typed_product_result_mask(i) || i->typed_text_result || i->typed_list_result ||
                    !rest_borrow_home(layout, rest_borrow_argument(op)) || (op->dst && !rest_borrow_home(layout, op->dst)) ||
                    !pack) callee->compact_visit |= REST_BLOCKED;
            }
            reset_argument_storage(i);
        }
        bool changed = false;
        for (Instance *i = p->instances; i; i = i->next) {
            if (!i->typed_list_borrowed_result || (i->compact_visit == REST_SEEN && pass < 7)) continue;
            i->typed_arguments = i->typed_list_result = i->typed_list_borrowed_result = false;
            i->typed_list_arguments = 0;
            changed = true;
        }
        for (RestSpreadView *plan = views; plan; plan = plan->next) {
            if (changed) plan->view->slice_plan = SLICE_LEGACY;
            else if (plan->view->slice_plan == SLICE_COPY) {
                plan->view->reasons |= 1u << E_MEMORY;
                plan->caller->reason_mask |= plan->view->reasons & ~plan->view->handled;
            }
        }
        for (RestPromotion *plan = promotions; plan; plan = plan->next) {
            if (changed) {
                *plan->pack = plan->original_pack;
                if (plan->clone) *plan->clone = plan->original_clone;
            } else if (plan->clone) {
                // The self-copy was only a dry-layout stand-in. The
                // actual native packet has no promotion or destruction.
                Instruction **link = &plan->pack->next;
                while (*link && *link != plan->clone) link = &(*link)->next;
                if (!*link) fatal("missing rest escape promotion");
                *link = plan->clone->next;
                unsigned kept = 0;
                for (Instruction *op = plan->caller->first; op; op = op->next)
                    kept |= op->reasons & ~op->handled;
                if (!(kept & (1u << E_MEMORY)) && !plan->caller->resources && !plan->caller->needs_cleanup)
                    plan->caller->reason_mask &= ~(1u << E_MEMORY);
            }
        }
        if (!changed) return;
    }
}

void select_native_unique_list_results(Program *p) {
    enum { RESULT_SEEN = 1, RESULT_BLOCKED = 2 };
    for (Instance *i = p->instances; i; i = i->next)
        i->typed_list_unique_result = unique_list_result_signature(i);
    for (unsigned pass = 0; pass < 8; ++pass) {
        for (Instance *i = p->instances; i; i = i->next)
            if (i->typed_list_unique_result) i->compact_visit = 0;
        for (Instance *i = p->instances; i; i = i->next) {
            bool inspect = i->typed_list_unique_result;
            for (Resource *r = i->resources; r; r = r->next)
                if (r->cleanup && r->cleanup->typed_list_unique_result) r->cleanup->compact_visit |= RESULT_BLOCKED;
            for (Instruction *op = i->first; op; op = op->next) {
                if (unique_list_result_edge(op)) inspect = true;
                else for (size_t j = 0; j < target_count(op); ++j) {
                    Instance *target = target_at(op, j);
                    if (target->typed_list_unique_result) target->compact_visit |= RESULT_BLOCKED;
                }
            }
            if (!inspect) continue;
            Storage *layout = unique_list_result_layout(i);
            bool returned = false;
            for (Instruction *op = i->first; op; op = op->next) {
                if (i->typed_list_unique_result && op->op == FINISH && op->a) {
                    returned = true;
                    if (!unique_list_result_home(layout, op->a)) i->compact_visit |= RESULT_BLOCKED;
                }
                if (!unique_list_result_edge(op)) continue;
                op->callee->compact_visit |= RESULT_SEEN;
                if (op->dst && !unique_list_result_home(layout, op->dst))
                    op->callee->compact_visit |= RESULT_BLOCKED;
            }
            if (i->typed_list_unique_result && !returned) i->compact_visit |= RESULT_BLOCKED;
            reset_argument_storage(i);
        }
        bool changed = false;
        for (Instance *i = p->instances; i; i = i->next) {
            if (!i->typed_list_unique_result || i->compact_visit == RESULT_SEEN) continue;
            i->typed_list_unique_result = false;
            changed = true;
        }
        if (!changed) return;
    }
    for (Instance *i = p->instances; i; i = i->next) i->typed_list_unique_result = false;
}

/* A list of immutable text pieces may cross a direct result boundary
 * without a generic cell or an owner selector only when the actual
 * backing text is static and the array of spans has one owner. */
static bool piece_result_signature(Instance *i) {
    Function *f = i->function;
    uint64_t sources = text_piece_result_loan_arguments(i);
    return text_piece_result_type(i->result) && (!i->text_result_aliases || sources) &&
           i->results == 1 &&
           !i->receiver_result && !i->resources && !i->needs_cleanup && !i->pointers && !i->has_handlers &&
           !i->directives && !i->tail_slots && !i->tail_loop && !i->recursive && !i->external_variant &&
           !i->exported && !i->entry_dispatch && !i->thread_entry && !typed_outcome_body(i) &&
           !f->receiver && !f->captures && !f->test && f->inlining != INLINE_CALL;
}

bool native_piece_result_candidates(Program *p) {
    if (!snapshot_platform(p)) return false;
    for (Instance *i = p->instances; i; i = i->next)
        if (i != p->main && piece_result_signature(i)) return true;
    return false;
}

static Storage *piece_result_layout(Instance *i) {
    if (i->resources || i->needs_cleanup || i->pointers || i->has_handlers || i->directives ||
        i->tail_slots || i->tail_loop || typed_outcome_body(i)) return NULL;
    bool incoming = false;
    size_t position = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        ++position;
        if (op->op == LABEL) op->target->position = position;
        if (op->pins || op->resource || op->tail || inline_call(op) || op->op == PIN ||
            op->op == UNPIN || op->op == ACQUIRE || op->op == ENTER_SCOPE ||
            op->op == EXIT_SCOPE || op->op == SCHED_OPEN || op->op == GROUP_ENTER ||
            op->op == OPEN_NODES || (op->op == LABEL && expand_loop(op->target))) return NULL;
        op->native = direct(op);
        incoming |= text_result_call(op) || piece_result_call(op) || product_result_call(op);
    }
    size_t n = (size_t)i->slots;
    Storage *layout = allocate(n * sizeof(*layout)), *old = i->storage;
    Range *ranges = allocate(n * sizeof(*ranges));
    if (!view_list_homes(i, ranges, layout)) return NULL;
    TextOrigin *groups = allocate(n * sizeof(*groups));
    for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (view_list_copy(i, op)) text_origin_link(groups, op->a, op->dst);
    unsigned char *kinds = allocate(n);
    bool *literal = allocate(n * sizeof(*literal));
    bool *external = external_piece_sources(i, true, i->typed_text_arguments);
    bool *return_sources = external_piece_sources(i, true, text_piece_result_loan_arguments(i));
    bool *not_returnable = allocate(n * sizeof(*not_returnable));
    i->storage = layout;
    if (!read_whole_layout(i, NULL, incoming, true, true, kinds, literal, true)) {
        i->storage = old;
        return NULL;
    }
    int *pieces = NULL;
    if (!piece_span_plan(i, kinds, external, layout, &pieces)) {
        i->storage = old;
        return NULL;
    }
    remove_external_piece_intervals(i, pieces, kinds, external, ranges);
    if (pieces) {
        bool *borrowed = prove_local_text_views(i, (int)position, kinds, pieces, NULL);
        for (int j = 1; j < i->slots; ++j) {
            int source = pieces[j];
            if (!source) continue;
            if (!borrowed || !borrowed[source]) {
                i->storage = old;
                return NULL;
            }
            ranges[source].piece_span = true;
        }
        if (!piece_call_origin_homes(i, kinds, external, borrowed, ranges)) {
            i->storage = old;
            return NULL;
        }
    }
    for (Instruction *op = i->first; op; op = op->next) {
        bool producer = view_list_producer(i, op) && layout[op->dst].view_list_home;
        bool call = piece_result_call(op) && layout[op->dst].view_list_home;
        int source = producer ? op->a : 0;
        uint64_t bits = call ? piece_result_sources(op) : 0;
        while (source || bits) {
            if (!source) {
                source = op->a + (int)__builtin_ctzll(bits);
                bits &= bits - 1;
            }
            int root = text_origin_root(groups, op->dst);
            bool is_literal = literal[source];
            bool parameter = external && external[source];
            bool may_return = is_literal || (return_sources && return_sources[source]);
            if (!may_return) not_returnable[root] = true;
            if (kinds[source] == 1 && (is_literal || parameter)) {
                layout[source].text_home = TEXT_HOME_SPAN;
                ranges[source].literal_span = is_literal;
                ranges[source].piece_span |= parameter;
            } else if ((kinds[source] == 2 || kinds[source] == 3) && ranges[source].piece_span) {
                layout[source].text_home = kinds[source] == 2 ? TEXT_HOME_OWNED : TEXT_HOME_SPAN;
            } else {
                i->storage = old;
                return NULL;
            }
            source = 0;
        }
        if (local_piece_join(i, op, layout)) {
            if (kinds[op->dst] != 2 || !kinds[op->b]) {
                i->storage = old;
                return NULL;
            }
            layout[op->dst].text_home = TEXT_HOME_OWNED;
        }
    }
    i->storage = old;
    // A returned array can refer only to static data or an exact
    // frontend-proven caller parameter. A local owner may anchor a
    // locally consumed result, but cannot be smuggled through FINISH.
    if (i->typed_piece_result)
        for (Instruction *op = i->first; op; op = op->next)
            if (op->op == FINISH && op->a && not_returnable[text_origin_root(groups, op->a)])
                groups[text_origin_root(groups, op->a)].blocked = true;
    // A projected piece must remain a native span too. Reuse the same
    // closed element-use analysis that installs final frame homes. This
    // rejects a consumer that would send an element to an untyped call
    // or return it through an unrelated ABI.
    i->storage = layout;
    view_list_spans(i, ranges);
    i->storage = old;
    for (Instruction *op = i->first; op; op = op->next)
        if (op->op == GET && layout[op->a].view_list_home &&
            layout[op->dst].text_home != TEXT_HOME_SPAN)
            groups[text_origin_root(groups, op->a)].blocked = true;
    for (Instruction *op = i->first; op; op = op->next) {
        if (!(view_list_producer(i, op) || piece_result_call(op) || view_list_copy(i, op))) continue;
        int root = text_origin_root(groups, op->dst);
        if (!layout[op->dst].view_list_home) groups[root].blocked = true;
        else if (view_list_copy(i, op)) {
            if (!packed_owner_transfer(op)) groups[root].blocked = true;
        } else groups[root].defined = true;
    }
    for (int j = i->arguments + 1; j < i->slots; ++j) {
        int root = text_origin_root(groups, j);
        if (layout[j].view_list_home && layout[j].view_list_borrowed_source &&
            groups[root].defined && !groups[root].blocked)
            layout[j].view_list_unique = true;
    }
    return layout;
}

void prepare_native_piece_results(Program *p) {
    for (Instance *i = p->instances; i; i = i->next)
        i->typed_piece_result = i != p->main && piece_result_signature(i);
}

void select_native_piece_results(Program *p) {
    if (!native_piece_result_candidates(p)) return;
    enum { SEEN = 1, BLOCKED = 2 };
    // Remove an entire incompatible direct result layout, not just the
    // failing use. Reinspect dependents when a forwarded result is removed.
    // Exhausting the bounded passes disables every remaining candidate.
    for (unsigned pass = 0; pass < 8; ++pass) {
        for (Instance *i = p->instances; i; i = i->next)
            if (i->typed_piece_result) i->compact_visit = i->typed_arguments ? 0 : BLOCKED;
        for (Instance *i = p->instances; i; i = i->next) {
            bool inspect = i->typed_piece_result;
            for (Resource *r = i->resources; r; r = r->next)
                if (r->cleanup && r->cleanup->typed_piece_result) r->cleanup->compact_visit |= BLOCKED;
            for (Instruction *op = i->first; op; op = op->next) {
                if (piece_result_edge(op)) inspect = true;
                else for (size_t j = 0; j < target_count(op); ++j) {
                    Instance *target = target_at(op, j);
                    if (target->typed_piece_result) target->compact_visit |= BLOCKED;
                }
            }
            if (!inspect) continue;
            Storage *layout = piece_result_layout(i);
            bool returned = false;
            for (Instruction *op = i->first; op; op = op->next) {
                if (i->typed_piece_result && op->op == FINISH && op->a) {
                    returned = true;
                    if (!layout || !layout[op->a].view_list_unique) i->compact_visit |= BLOCKED;
                }
                if (!piece_result_edge(op)) continue;
                op->callee->compact_visit |= SEEN;
                if (op->dst && (!layout || !layout[op->dst].view_list_unique))
                    op->callee->compact_visit |= BLOCKED;
            }
            if (i->typed_piece_result && !returned) i->compact_visit |= BLOCKED;
            reset_argument_storage(i);
        }
        bool changed = false;
        for (Instance *i = p->instances; i; i = i->next) {
            if (!i->typed_piece_result || i->compact_visit == SEEN) continue;
            i->typed_piece_result = false;
            changed = true;
        }
        if (!changed) return;
        // The tentative result edge may have allowed a borrowed argument.
        // Saturate again without removed results; never reuse an argument
        // decision whose proof assumed a now-invalid result layout.
        select_typed_arguments(p);
    }
    for (Instance *i = p->instances; i; i = i->next) i->typed_piece_result = false;
    select_typed_arguments(p);
}

/* This exact edge has no local result payload at all. Establish it before
 * frame assignment, after the product graph's ownership proof, so neither
 * result scratch nor intermediate owning homes need be reserved. Restrict
 * to unrelocated code and proved nonowning drops; every other return keeps
 * its ordinary checked frame layout. */
/* Follow a single immutable COPY chain to a borrowed parameter or a
 * static literal. Such a call-packet alias has no destructor of its own.
 * Unknown/multiple definitions are conservatively retained. */
static bool forward_nonowner_drop(Instance *fn, int slot) {
    for (unsigned depth = 0; depth < MAX_DEPTH; ++depth) {
        if (slot <= 0 || slot >= fn->slots) return false;
        if (slot <= fn->arguments) return true;
        Instruction *writer = NULL;
        for (Instruction *op = fn->first; op; op = op->next) {
            if (!op->dst || op->op == DROP || op->op == IF_TAG || op->op == IF_REASON ||
                op->op >= KEEP_ALIVE || !packet_writes_slot(op->dst, instruction_output_slots(op), slot)) continue;
            if (writer || op->dst != slot || instruction_output_slots(op) != 1) return false;
            writer = op;
        }
        if (!writer || writer->target || writer->reasons || writer->pins || writer->resource || writer->inactive)
            return false;
        if (writer->op == TEXT || writer->op == TEXT16) return true;
        if (writer->op != COPY || !writer->a || writer->b || writer->c ||
            (!string((Type)writer->imm) && !scalar_list_type((Type)writer->imm))) return false;
        slot = writer->a;
    }
    return false;
}

static void mark_product_forwarding(Instance *fn) {
    if (!typed_product_result_mask(fn)) return;
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->profile || vector_op(op) || (op->op == LABEL && op->target->detached)) return;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (!product_result_call(op) || op->inactive || op->writes_receiver ||
            !op->callee->typed_arguments || fn->result != op->callee->result ||
            !same_product_packet(fn->typed_product_text, fn->typed_product_owned, fn->typed_product_lists, (unsigned)fn->results,
                                 op->callee->typed_product_text, op->callee->typed_product_owned, op->callee->typed_product_lists,
                                 (unsigned)op->callee->results)) continue;
        Instruction *next = op->next;
        while (next && next->op == DROP && !next->pins && !next->target && !next->resource &&
               !next->reasons && !next->inactive && forward_nonowner_drop(fn, next->dst))
            next = next->next;
        if (next && next->op == FINISH && next->a == op->dst && next->imm == fn->result &&
            !next->split_result && !next->inactive && !next->pins && !next->resource && !next->target &&
            !next->reasons && !next->b && !next->c)
            op->native_product_forward = next->native_product_forward = true;
    }
}

static uint64_t possible_outcome_text_arguments(Instance *i) {
    uint64_t mask = 0;
    for (int j = 0; j < i->arguments && j < 64; ++j) {
        Type type = packet_argument_type(i, j);
        if (string(type) && !text_view_type(type)) mask |= UINT64_C(1) << j;
    }
    return mask;
}

static bool outcome_text_producer(Instance *i, Instruction *op) {
    if (!op->dst || op->dst == op->a || op->dst == op->b || op->dst == op->c || op->pins || op->resource)
        return false;
    return typed_scalar_format(op) || (op->op == INPUT && !op->a && !op->b && !op->c) ||
           (native_format_words(op) && !(op->imm >> 16)) || native_text_transform(i, op) ||
           (op->op == CONCAT && whole_text_operation(i, op)) ||
           native_repeat(i, op) ||
           (whole_join_parts(i, op) && !(op->imm & GROW_TEXT));
}

static TextOrigin *outcome_text_groups(Instance *i) {
    bool any = false;
    for (Instruction *op = i->first; op && !any; op = op->next) {
        Type type = typed_outcome_payload(op);
        if ((op->op != FAIL && (op->op != CATCH || !op->dst)) || !type) continue;
        Record *r = record(type);
        for (int j = 0; j < value_slots(type); ++j) any |= string(r->flat[j]);
    }
    if (!any) return NULL;
    TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
    for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (op->op == COPY && string((Type)op->imm) && !op->b && !op->c)
            text_origin_link(groups, op->a, op->dst);
    for (Instruction *op = i->first; op; op = op->next) {
        Type type = typed_outcome_payload(op);
        if ((op->op != FAIL && op->op != CATCH) || !type) continue;
        int base = op->op == FAIL ? op->a : op->dst;
        if (!base) continue;
        Record *r = record(type);
        for (int j = 0; j < value_slots(type); ++j)
            if (string(r->flat[j])) text_origin_mark(groups, base + j);
    }
    // A native allocating text producer reads its inputs without
    // transferring their lifetime into the result. Select independent
    // native homes for whole-string inputs needed by this component,
    // including in resource and inline frames. The union remains only
    // the transparent-copy graph, never the producer/input lifetime.
    bool changed;
    size_t budget = 50000000;
    do {
        changed = false;
        for (Instruction *op = i->first; op; op = op->next) {
            if (!budget--) error(op->token, "typed outcome input layout analysis limit reached");
            if (!op->dst || !text_origin_marked(groups, op->dst)) continue;
            unsigned parts = 0;
            int inputs[2] = {0};
            if (op->op == CONCAT && whole_text_operation(i, op)) {
                inputs[0] = op->a;
                inputs[1] = op->b;
            } else if (native_repeat(i, op) && op->dst != op->a) {
                inputs[0] = op->a;
            } else if (native_format_shape_words(op) && !(op->imm >> 16)) {
                for (unsigned j = 0; j < (op->imm & TEXT_PARTS); ++j)
                    if (byte_string((unsigned char)op->text[j]) && !text_origin_marked(groups, op->a + (int)j)) {
                        text_origin_mark(groups, op->a + (int)j);
                        changed = true;
                    }
            } else parts = whole_join_parts(i, op);
            for (unsigned j = 0; j < parts; ++j)
                if (!text_origin_marked(groups, op->a + (int)j)) {
                    text_origin_mark(groups, op->a + (int)j);
                    changed = true;
                }
            for (unsigned j = 0; j < 2; ++j)
                if (inputs[j] && !text_origin_marked(groups, inputs[j])) {
                    text_origin_mark(groups, inputs[j]);
                    changed = true;
                }
        }
    } while (changed);
    return groups;
}

/* Static physical alternatives refine the nominal outcome identity. They
 * describe complete destruction layouts, not per-instance ownership bits.
 * A constructor's local origins establish its alternative; a handler that
 * can receive more than one such layout is lowered once per alternative. */
struct OutcomePhysicalLayout {
    Record *owner;
    unsigned count, capacity;
    uint8_t *modes;
};

unsigned native_outcome_variants(Type nominal) {
    Record *r = record(nominal);
    return r && r->outcome_physical && r->outcome_physical->owner == r &&
           r->outcome_physical->count > 1 ? r->outcome_physical->count : 0;
}

const uint8_t *native_outcome_variant_modes(Type nominal, unsigned variant) {
    Record *r = record(nominal);
    struct OutcomePhysicalLayout *layout = r ? r->outcome_physical : NULL;
    if (!layout || layout->owner != r || !variant || variant > layout->count) return NULL;
    return layout->modes + (size_t)(variant - 1) * r->slots;
}

static unsigned outcome_variant_index(Record *r, const uint8_t *modes) {
    struct OutcomePhysicalLayout *layout = r->outcome_physical;
    if (!layout || layout->owner != r) return 0;
    for (unsigned j = 0; j < layout->count; ++j)
        if (!memcmp(layout->modes + (size_t)j * r->slots, modes, (size_t)r->slots)) return j + 1;
    return 0;
}

static bool append_outcome_variant(Record *r, const uint8_t *modes, Token *site) {
    if (outcome_variant_index(r, modes)) return false;
    struct OutcomePhysicalLayout *layout = r->outcome_physical;
    if (!layout || layout->owner != r) {
        layout = allocate(sizeof(*layout));
        layout->owner = r;
        r->outcome_physical = layout;
    }
    if (layout->count == 64) error(site, "more than 64 physical layouts for a nominal outcome; simplify its fields");
    if (layout->count == layout->capacity) {
        unsigned capacity = layout->capacity ? 2 * layout->capacity : 2;
        size_t bytes = (size_t)layout->count * r->slots;
        layout->modes = resize_array(layout->modes, bytes, (size_t)layout->capacity * r->slots,
                                     (size_t)capacity * r->slots);
        layout->capacity = capacity;
    }
    memcpy(layout->modes + (size_t)layout->count++ * r->slots, modes, (size_t)r->slots);
    return true;
}

static const uint8_t *catch_variant_modes(Instruction *op) {
    Type type = typed_outcome_payload(op);
    if (!type) return NULL;
    Record *r = record(type);
    if (!r || !r->outcome_physical || r->outcome_physical->owner != r) return NULL;
    if (op->outcome_variant) return native_outcome_variant_modes(type, op->outcome_variant);
    return r->outcome_physical->count == 1 ? r->outcome_physical->modes : NULL;
}

static bool outcome_payload_origin(Instance *i, TextOrigin *groups, int slot);

bool discover_native_outcome_variants(Program *program) {
    if (program->arch != ARCH_AMD64 || !program->has_typed_failures) return false;
    prove_immortal_text_arguments(program);
    bool grew = false;
    size_t budget = 50000000;
    for (Instance *i = program->instances; i; i = i->next) {
        uint64_t previous = i->typed_text_arguments;
        i->typed_text_arguments |= possible_outcome_text_arguments(i);
        TextOrigin *groups = outcome_text_groups(i);
        if (!groups) { i->typed_text_arguments = previous; continue; }
        if ((size_t)i->slots > budget) error(i->function->name, "physical outcome layout analysis limit reached");
        budget -= (size_t)i->slots;
        uint8_t *kinds = allocate((size_t)i->slots);
        for (int j = 1; j <= i->arguments; ++j)
            if (text_origin_marked(groups, j)) kinds[text_origin_root(groups, j)] |=
                immortal_text_argument(i, j) ? OUTCOME_TEXT_STATIC :
                outcome_payload_origin(i, groups, j) ? OUTCOME_TEXT_OWNED : OUTCOME_TEXT_UNKNOWN;
        for (Instruction *op = i->first; op; op = op->next) {
            if (!budget--) error(i->function->name, "physical outcome layout analysis limit reached");
            Type type = typed_outcome_payload(op);
            if (op->op == CATCH && type && op->dst) {
                Record *r = record(type);
                const uint8_t *modes = catch_variant_modes(op);
                for (int j = 0; j < r->slots; ++j)
                    if (string(r->flat[j]))
                        kinds[text_origin_root(groups, op->dst + j)] |= modes ? modes[j] : OUTCOME_TEXT_UNKNOWN;
                continue;
            }
            if (op->op == FAIL || !op->dst || op->op == DROP || op->op >= KEEP_ALIVE || op->op == COPY) continue;
            int output = instruction_output_slots(op);
            for (int j = 0; j < output && op->dst+j < i->slots; ++j) {
                int slot = op->dst+j;
                if (!text_origin_marked(groups, slot)) continue;
                unsigned mode = OUTCOME_TEXT_UNKNOWN;
                if (output == 1 && (op->op == TEXT || op->op == TEXT16) && !op->target && !op->reasons)
                    mode = OUTCOME_TEXT_STATIC;
                else if (output == 1 && (outcome_text_producer(i, op) ||
                         (native_format_shape_words(op) && !(op->imm >> 16)))) mode = OUTCOME_TEXT_OWNED;
                kinds[text_origin_root(groups, slot)] |= mode;
            }
        }
        for (Instruction *op = i->first; op; op = op->next) {
            Type type = typed_outcome_payload(op);
            if (op->op != FAIL || !type || !op->a) continue;
            Record *r = record(type);
            bool any = false, known = true;
            uint8_t *modes = allocate((size_t)r->slots);
            for (int j = 0; j < r->slots; ++j) {
                if (!string(r->flat[j])) continue;
                any = true;
                unsigned kind = kinds[text_origin_root(groups, op->a + j)];
                if (kind != OUTCOME_TEXT_STATIC && kind != OUTCOME_TEXT_OWNED) { known = false; break; }
                modes[j] = (uint8_t)kind;
            }
            if (any && known) grew |= append_outcome_variant(r, modes, op->token);
        }
        i->typed_text_arguments = previous;
    }
    return grew;
}

static bool outcome_payload_origin(Instance *i, TextOrigin *groups, int slot) {
    int root = text_origin_root(groups, slot);
    for (Instruction *op = i->first; op; op = op->next) {
        Type type = typed_outcome_payload(op);
        if (op->op != FAIL || !type || !op->a) continue;
        Record *r = record(type);
        for (int j = 0; j < r->slots; ++j)
            if (string(r->flat[j]) && text_origin_root(groups, op->a + j) == root) return true;
    }
    return false;
}

/* A whole-string argument transferred into a failure must have a
 * unique caller generation. A literal-backed argument is handled by
 * the immutable proof instead; a shared dynamic owner is not copied. */
static bool private_outcome_text_packet(Instance *i, Instruction *call, int slot, bool *mark) {
    if (slot <= i->arguments || slot >= i->slots) return false;
    TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
    for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (op->op == COPY && string((Type)op->imm) && !op->b && !op->c)
            text_origin_link(groups, op->a, op->dst);
    int root = text_origin_root(groups, slot);
    size_t producer = 0, call_at = 0, pc = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        ++pc;
        if (op->op == LABEL) op->target->position = pc;
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        bool dst = take_group_range(groups, i->slots, root, op->dst, instruction_output_slots(op));
        bool a = take_group_range(groups, i->slots, root, op->a, instruction_input_slots(op));
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        bool b = take_group_range(groups, i->slots, root, op->b, bn);
        bool c = take_group_range(groups, i->slots, root, op->c, cn);
        if (!dst && !a && !b && !c) continue;

        if (b || c || op->pins || op->resource) return false;
        if (op == call) {
            if (dst || !a || !producer || call_at) return false;
            for (int j = 0; j < instruction_input_slots(op); ++j)
                if (op->a + j != slot && text_origin_root(groups, op->a + j) == root) return false;
            call_at = pc;
            continue;
        }
        if (call_at) return false;
        if (dst && !a && intrinsically_owned_text(op)) {
            if (producer || instruction_output_slots(op) != 1) return false;
            producer = pc;
            continue;
        }
        if (!producer) return false;
        if (op->op == COPY && string((Type)op->imm) && dst && a && packed_owner_transfer(op)) continue;
        if (a && !dst && whole_text_read(i, op)) continue;
        return false;
    }
    if (!producer || !call_at) return false;
    pc = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        ++pc;
        if (op->target && op->op != LABEL &&
            op->target->position > producer && op->target->position <= call_at &&
            (pc <= producer || pc >= call_at)) return false;
    }
    if (mark) for (int j = i->arguments + 1; j < i->slots; ++j)
        if (text_origin_root(groups, j) == root) mark[j] = true;
    return true;
}

static bool outcome_text_argument_edge(Instruction *op) {
    return direct_argument_edge(op) || (op->op == INVOKE && op->tail == TAIL_CALL &&
        !op->dispatch && !op->writes_receiver && op->callee->tail_text_cells);
}

static void select_outcome_text_takes(Program *p) {
    if (p->arch != ARCH_AMD64 || p->library || p->cpu_regions) return;
    enum { TAKE_SEEN = 1, TAKE_BLOCKED = 2 };
    bool any = false;
    for (Instance *i = p->instances; i; i = i->next) {
        i->typed_text_take_arguments = 0;
        i->outcome_call_owned_text_slots = NULL;
        i->compact_visit = 0;
        if (!i->retained || i->arguments > 64 || i->pointers || i->resources || i->needs_cleanup ||
            i->directives || i->pin_slots || i->recursive || i->receiver_result ||
            i->external_variant || i->external_imports || i->entry_dispatch || i->exported ||
            i->function->inlining == INLINE_CALL || i->function->receiver) continue;
        uint64_t previous = i->typed_text_arguments;
        i->typed_text_arguments |= possible_outcome_text_arguments(i);
        TextOrigin *groups = outcome_text_groups(i);
        i->typed_text_arguments = previous;
        if (!groups) continue;
        for (int j = 1; j <= i->arguments; ++j)
            if (text_origin_marked(groups, j) && !immortal_text_argument(i, j) &&
                string(packet_argument_type(i, j-1)) && !text_view_type(packet_argument_type(i, j-1)) &&
                outcome_payload_origin(i, groups, j))
                i->typed_text_take_arguments |= UINT64_C(1) << (j-1);
        // Taking a field changes the packet ABI. Do not override the
        // ordinary argument graph for another, unproved managed field.
        for (int j = 0; j < i->arguments; ++j)
            if (!(i->typed_text_take_arguments & (UINT64_C(1) << j)) &&
                !abi_scalar(packet_argument_type(i, j))) {
                i->typed_text_take_arguments = 0;
                break;
            }

        any |= i->typed_text_take_arguments != 0;
    }
    if (!any) return;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->retained) continue;
        for (Resource *r = i->resources; r; r = r->next)
            if (r->cleanup && r->cleanup->typed_text_take_arguments) r->cleanup->compact_visit |= TAKE_BLOCKED;
        for (Instruction *op = i->first; op; op = op->next) {
            for (size_t j = 0; j < target_count(op); ++j) {
                Instance *callee = target_at(op, j);
                if (!callee->typed_text_take_arguments) continue;
                if (!outcome_text_argument_edge(op) || op->pins || op->resource || inline_call(op)) {
                    callee->compact_visit |= TAKE_BLOCKED;
                    continue;
                }
                callee->compact_visit |= TAKE_SEEN;
                for (uint64_t bits = callee->typed_text_take_arguments; bits; bits &= bits-1)
                    if (!private_outcome_text_packet(i, op, op->a + (int)__builtin_ctzll(bits), NULL))
                        callee->compact_visit |= TAKE_BLOCKED;
            }
        }
    }
    for (Instance *i = p->instances; i; i = i->next)
        if (i->compact_visit != TAKE_SEEN) i->typed_text_take_arguments = 0;
    for (Instance *i = p->instances; i; i = i->next) {
        i->compact_visit = 0;
        if (!i->retained) continue;
        for (Instruction *op = i->first; op; op = op->next) {
            if (!outcome_text_argument_edge(op) || !op->callee->typed_text_take_arguments) continue;
            if (!i->outcome_call_owned_text_slots)
                i->outcome_call_owned_text_slots = allocate((size_t)i->slots * sizeof(bool));
            for (uint64_t bits = op->callee->typed_text_take_arguments; bits; bits &= bits-1)
                if (!private_outcome_text_packet(i, op, op->a + (int)__builtin_ctzll(bits), i->outcome_call_owned_text_slots))
                    fatal("native text argument ownership proof changed");
        }
    }
}

/* Moving a failure field consumes its original owner. In a local
 * handler a later read can still be reachable even when the constructor
 * itself has no lexical successor. Do not silently empty that source.
 * The exact original discriminant is tracked until a catch or another
 * fallible operation; unknown outcomes retain both possible edges. */
static bool local_outcome_source_dead(Instance *i, Instruction *failure, int source, size_t *budget) {
    if (!failure->target) return true;
    size_t count = 0;
    for (Instruction *op = i->first; op; op = op->next) ++count;
    if (!count || count > *budget / 8) return false;
    *budget -= 8 * count;
    Instruction **ops = allocate((count + 1) * sizeof(*ops));
    size_t pc = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        ops[++pc] = op;
        if (op->op == LABEL) op->target->position = pc;
    }
    enum { ORIGINAL, SUCCESS, UNKNOWN_STATUS, STATES };
    size_t bound = STATES * (count + 1), head = 0, tail = 0;
    bool *seen = allocate(bound);
    size_t *queue = allocate(bound * sizeof(*queue));
    size_t entry = STATES * failure->target->position + ORIGINAL;
    if (entry >= bound || entry < STATES) return false;
    queue[tail++] = entry;
    seen[entry] = true;
    while (head < tail) {
        size_t state = queue[head++];
        pc = state / STATES;
        unsigned status = (unsigned)(state % STATES);
        Instruction *op = ops[pc];
        if (!op) return false;
        bool define = false;
        if (op->op != IF_TAG && op->op != IF_REASON && op->op != COV_MATCH && op->op < KEEP_ALIVE) {
            int in = instruction_input_slots(op);
            int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                     op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
            int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
            if ((op->a && source >= op->a && source - op->a < in) ||
                (op->b && source >= op->b && source - op->b < bn) ||
                (op->c && source >= op->c && source - op->c < cn)) return false;
            if (op->dst && source >= op->dst && source - op->dst < instruction_output_slots(op)) {
                if (op->op == DROP && !op->target && !op->reasons) continue;
                define = op->op == COPY || op->op == TEXT || op->op == TEXT16 || op->op == CATCH ||
                         op->op == CONSTANT || op->op == INVOKE || intrinsically_owned_text(op);
                if (!define) return false;
            }
        }
        if (op->op == FINISH) continue;
        bool next = op->op != JUMP && op->op != PROPAGATE && op->op != FAIL &&
                    !(op->op == INVOKE && op->imm == NEVER);
        bool jump = op->op != LABEL && op->target;
        if (op->op == IF_TAG && status != UNKNOWN_STATUS) {
            unsigned family = status == SUCCESS ? OK : typed_outcome_family(failure);
            next = (unsigned)op->a != family;
            jump = !next;
        } else if (op->op == IF_REASON && status == ORIGINAL && typed_outcome_payload(op)) {
            jump = typed_outcome_payload(op) == typed_outcome_payload(failure) &&
                   typed_outcome_family(op) == typed_outcome_family(failure) &&
                   (!op->outcome_variant || op->outcome_variant == failure->outcome_variant);
            next = !jump;
        }
        // A successful fresh definition ends this old generation only
        // on its success edge. A failure may leave the old slot empty.
        if (define) next = false;
        unsigned next_status = op->op == CATCH ? SUCCESS : status;
        unsigned jump_status = op->op == FAIL || (op->reasons && op->op != IF_TAG && op->op != IF_REASON) ? UNKNOWN_STATUS : status;
        if (next && pc < count) {
            size_t at = STATES * (pc + 1) + next_status;
            if (!seen[at]) { seen[at] = true; queue[tail++] = at; }
        }
        if (jump) {
            if (!op->target) return false;
            size_t at = STATES * op->target->position + jump_status;
            if (at < STATES || at >= bound) return false;
            if (!seen[at]) { seen[at] = true; queue[tail++] = at; }
        }
    }
    return true;
}

static void verify_outcome_text_groups(Instance *i, TextOrigin *groups) {
    bool *loans = NULL;
    int *anchors = NULL;
    TableLoanEnd *ends = NULL;
    TableLoanIndex index = {0};
    size_t instructions = 0, budget = 5000000, pc = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        ++instructions;
        if (op->target && op->op != LABEL) ++index.branches;
        if (op->op == COPY && string((Type)op->imm)) ++index.copies;
    }
    // Expanded bodies require a remapped loan anchor; do not infer one
    // here until the expansion can carry that proof along.
    bool can_loan = !i->directives && i->function->inlining != INLINE_CALL;
    for (int j = 1; j <= i->arguments; ++j)
        if (text_origin_marked(groups, j) && (i->outcome_text_slots[j] == OUTCOME_TEXT_STATIC ||
            (j <= 64 && (i->typed_text_take_arguments & (UINT64_C(1) << (j-1))))))
            groups[j].defined = true;
    for (Instruction *op = i->first; op; op = op->next) {
        ++pc;
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        int output = instruction_output_slots(op), input = instruction_input_slots(op);
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        bool dst = text_argument_range(groups, i->slots, op->dst, output);
        bool a = text_argument_range(groups, i->slots, op->a, input);
        bool b = text_argument_range(groups, i->slots, op->b, bn);
        bool c = text_argument_range(groups, i->slots, op->c, cn);
        if (!dst && !a && !b && !c) continue;
        Type type = typed_outcome_payload(op);
        if (!b && !c && ((op->op == CATCH && dst && !a) || (op->op == FAIL && a && !dst)) && type) {
            Record *r = record(type);
            int base = op->op == FAIL ? op->a : op->dst;
            for (int j = 0; j < value_slots(type); ++j)
                if (string(r->flat[j])) {
                    if (op->op == CATCH) groups[base + j].defined = true;
                    else if (op->target && i->outcome_text_slots[base+j] == OUTCOME_TEXT_OWNED &&
                        !(j < 64 && (op->outcome_local_text_loans & (UINT64_C(1) << j))) &&
                        !local_outcome_source_dead(i, op, base+j, &budget))
                        unsupported(op->token, "typed local outcome would move a still-live string owner");
                } else if (text_origin_marked(groups, base + j)) groups[base + j].blocked = true;
            continue;
        }
        if (op->op == COPY && dst && a && !b && !c && string((Type)op->imm)) {
            bool valid = i->outcome_text_slots[op->dst] == OUTCOME_TEXT_STATIC;
            if (!valid && loans && loans[op->dst]) valid = true;
            if (!valid && (!loans || !loans[op->a]) && packed_owner_transfer(op)) valid = true;
            if (!valid && can_loan && i->outcome_text_slots[op->dst] == OUTCOME_TEXT_OWNED) {
                if (!loans) {
                    loans = allocate((size_t)i->slots * sizeof(*loans));
                    anchors = allocate((size_t)i->slots * sizeof(*anchors));
                    ends = allocate((size_t)i->slots * sizeof(*ends));
                }
                valid = native_owner_read_loan(i, op, loans, anchors, ends, instructions, pc, &index, &budget, true);
            }
            if (valid) { groups[op->dst].defined = true; continue; }
        }
        if (dst && output == 1 && (outcome_text_producer(i, op) ||
            (i->outcome_text_slots[op->dst] == OUTCOME_TEXT_STATIC &&
             (op->op == TEXT || op->op == TEXT16) && !op->target && !op->reasons))) {
            groups[op->dst].defined = true;
            continue;
        }
        if (!dst && a && !b && !c && native_format_shape_words(op)) {
            bool valid = true;
            for (unsigned j = 0; j < (op->imm & TEXT_PARTS); ++j)
                if (text_argument_member(groups, op->a + (int)j) &&
                    !byte_string((unsigned char)op->text[j])) valid = false;
            if (valid) continue;
        }
        if (!dst && a && !b && !c && whole_join_parts(i, op) && !(op->imm & GROW_TEXT)) continue;
        // An explicit independent clone reads the caught owner but
        // neither aliases it nor transfers its lifetime to the new value.
        if (!dst && a && !b && !c && text_clone_shape(op)) continue;
        if (!dst && !c && input == 1) {
            if ((a || b) && text_predicate_shape(i, op)) continue;
            if (a && !b && (op->op == LENGTH || text_read_shape(op) || native_trial_text_read(op) ||
                            (op->op == PRINT && string((Type)op->imm)))) continue;
        }
        fixed_block_range(groups, i->slots, op->dst, output);
        fixed_block_range(groups, i->slots, op->a, input);
        fixed_block_range(groups, i->slots, op->b, bn);
        fixed_block_range(groups, i->slots, op->c, cn);
    }
    text_origin_finish(groups, i->slots);
    for (int j = 1; j < i->slots; ++j) {
        if (!text_origin_marked(groups, j)) continue;
        if ((j <= i->arguments && i->outcome_text_slots[j] != OUTCOME_TEXT_STATIC &&
             !(j <= 64 && (i->typed_text_take_arguments & (UINT64_C(1) << (j-1))))) ||
            !text_origin_whole(groups, j))
            unsupported(i->function->name, "typed outcome string field lacks a statically proven lifetime");
    }
    if (anchors) {
        bool any = false;
        for (int j = i->arguments + 1; j < i->slots; ++j) any |= anchors[j] != 0;
        if (any) {
            struct WholeTextLoanPlan *plan = allocate(sizeof(*plan));
            *plan = (struct WholeTextLoanPlan){anchors, ends};
            i->whole_text_plan = plan;
            commit_whole_text_loan_plan(i);
            i->whole_text_plan = NULL;
        }
    }
}

struct OutcomeTextLayout {
    struct OutcomeTextLayout *next;
    Record *record;
    uint8_t *modes;
    OutcomeTextSite sites[];
};

typedef struct OutcomeTextProof {
    struct OutcomeTextProof *next;
    Instance *instance;
    TextOrigin *groups;
    OutcomeTextSite sites[];
} OutcomeTextProof;

static struct OutcomeTextLayout *outcome_text_layout(Type nominal, struct OutcomeTextLayout **layouts) {
    Record *r = record(nominal);
    if (!r) fatal("invalid nominal outcome text layout");
    if (!r->outcome_text) {
        size_t slots = (size_t)value_slots(nominal);
        struct OutcomeTextLayout *layout = allocate(sizeof(*layout) + slots * sizeof(*layout->sites));
        layout->record = r;
        layout->modes = allocate(slots * sizeof(*layout->modes));
        for (unsigned variant = 1; variant <= native_outcome_variants(nominal); ++variant) {
            const uint8_t *modes = native_outcome_variant_modes(nominal, variant);
            for (size_t j = 0; j < slots; ++j)
                layout->sites[j].kinds |= modes[j];
        }
        layout->next = *layouts;
        *layouts = r->outcome_text = layout;
    }
    return r->outcome_text;
}

unsigned native_outcome_text_mode(Type nominal, int slot) {
    Record *r = record(nominal);
    if (!r || !r->outcome_text || slot < 0 || slot >= r->slots)
        fatal("missing nominal outcome string lifetime");
    return r->outcome_text->modes[slot];
}

bool native_outcome_has_owned_fields(Type nominal) {
    if (!managed_outcome_payload(nominal)) return false;
    Record *r = record(nominal);
    if (!r || !r->outcome_text) fatal("missing native outcome lifetime layout");
    for (int j = 0; j < r->slots; ++j)
        if (native_outcome_list_payload(r->flat[j]) || (r->outcome_text->modes[j] & OUTCOME_TEXT_OWNED))
            return true;
    return false;
}

static OutcomeTextProof *outcome_header_proof(Instance *i, struct OutcomeTextLayout **layouts) {
    bool any = false;
    for (Instruction *op = i->first; op && !any; op = op->next) {
        Type type = typed_outcome_payload(op);
        if (!type || (op->op != FAIL && (op->op != CATCH || !op->dst))) continue;
        Record *r = record(type);
        for (int j = 0; j < value_slots(type); ++j) any |= native_header_list_type(r->flat[j]);
    }
    if (!any) return NULL;
    size_t n = (size_t)i->slots;
    TextOrigin *groups = allocate(n * sizeof(*groups));
    HeaderUse *uses = allocate(n * sizeof(*uses));
    OutcomeTextProof *proof = allocate(sizeof(*proof) + n * sizeof(*proof->sites));
    proof->instance = i;
    proof->groups = groups;
    for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
    int pc = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        ++pc;
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        if (header_list_copy(i, op) || header_list_clone(i, op))
            text_origin_link(groups, op->dst, op->a);
        int output = instruction_output_slots(op);
        for (int j = op->dst; j && j < i->slots && j - op->dst < output; ++j) {
            ++uses[j].definitions;
            uses[j].definition = op;
            uses[j].position = pc;
        }
        int second = op->op == DB_WRITE ? (int)op->imm : op->op == VIEW ? 2 :
                     op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int third = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        header_use_range(uses, i->slots, op->a, instruction_input_slots(op), false, pc);
        header_use_range(uses, i->slots, op->b, second, false, pc);
        header_use_range(uses, i->slots, op->c, third, false, pc);
    }
    for (Instruction *op = i->first; op; op = op->next) {
        Type type = typed_outcome_payload(op);
        if (!type || (op->op != FAIL && (op->op != CATCH || !op->dst))) continue;
        int base = op->op == FAIL ? op->a : op->dst;
        if (!base) continue;
        struct OutcomeTextLayout *layout = outcome_text_layout(type, layouts);
        for (int j = 0; j < layout->record->slots; ++j) {
            if (!native_header_list_type(layout->record->flat[j])) continue;
            text_origin_mark(groups, base + j);
            link_outcome_text(&proof->sites[text_origin_root(groups, base+j)], &layout->sites[j]);
        }
    }
    for (int j = 1; j <= i->arguments; ++j)
        if (text_origin_marked(groups, j))
            outcome_text_root(&proof->sites[text_origin_root(groups, j)])->kinds |= OUTCOME_TEXT_UNKNOWN;
    for (Instruction *op = i->first; op; op = op->next) {
        if (!op->dst || !text_origin_marked(groups, op->dst) || !native_header_list_type(instruction_type(op->imm))) continue;
        if (op->op != APPEND && op->op != SET && op->op != INSERT) continue;
        unsigned kind = header_store_source(i, uses, op);
        unsigned mode = kind == HEADER_STATIC ? OUTCOME_TEXT_STATIC :
                        kind == HEADER_DYNAMIC ? OUTCOME_TEXT_OWNED : OUTCOME_TEXT_UNKNOWN;
        outcome_text_root(&proof->sites[text_origin_root(groups, op->dst)])->kinds |= mode;
    }
    return proof;
}

/* Follow the concrete nominal failure through the local match dispatch.
 * Only discriminant branches may intervene; executing cleanup, invoking
 * another operation, or leaving this frame cannot carry a borrowed field. */
static Instruction *local_outcome_catch(Instruction *failure, Instruction **ops, size_t count) {
    Type type = typed_outcome_payload(failure);
    unsigned family = typed_outcome_family(failure);
    if (!failure->target || failure->outcome_variant) return NULL;
    size_t pos = failure->target->position;
    for (size_t steps = 0; pos && pos <= count && steps < count; ++steps) {
        Instruction *op = ops[pos];
        if (op->op == CATCH) return op->dst && !op->outcome_variant &&
            typed_outcome_payload(op) == type && typed_outcome_family(op) == family ? op : NULL;
        if (op->op == LABEL || (op->op == COV_MATCH && !op->a && !op->b && !op->c &&
                               !op->dst && !op->target && !op->reasons)) { ++pos; continue; }
        if (!op->target || op->pins || op->resource || op->reasons) return NULL;
        bool jump;
        if (op->op == JUMP) jump = true;
        else if (op->op == IF_TAG) jump = (unsigned)op->a == family;
        else if (op->op == IF_REASON && typed_outcome_payload(op) && !op->outcome_variant)
            jump = typed_outcome_payload(op) == type && typed_outcome_family(op) == family;
        else return NULL;
        pos = jump ? op->target->position : pos + 1;
    }
    return NULL;
}

static bool local_outcome_text_read(Instance *i, Instruction *op, int slot) {
    if (op->a == slot && instruction_input_slots(op) == 1 &&
        (whole_text_read(i, op) || text_clone_shape(op) || native_text_transform(i, op) ||
         native_repeat(i, op) || whole_binary_text(i, op))) return true;
    if (op->b == slot && (whole_binary_text(i, op) || text_predicate_shape(i, op))) return true;
    unsigned parts = whole_join_parts(i, op);
    if (parts && slot >= op->a && (unsigned)(slot - op->a) < parts) return true;
    if (native_format_shape_words(op) && slot >= op->a &&
        (unsigned)(slot - op->a) < (op->imm & TEXT_PARTS))
        return byte_string((unsigned char)op->text[slot - op->a]);
    return false;
}

/* A local, closed typed catch may read a header still owned by the
 * raising frame. Prove a separate catch binding graph with no escape or
 * mutation, and keep the actual source live through every possible read.
 * This is a compiler decision: no ownership check or retain is emitted. */
static bool local_outcome_text_field(Instance *i, Instruction *failure, Instruction *caught,
                                     int field, Instruction **ops, size_t count, TextOrigin *groups) {
    int source = failure->a + field, alias = caught->dst + field;
    if (source <= i->arguments || alias <= i->arguments || source >= i->slots || alias >= i->slots ||
        text_origin_root(groups, source) == text_origin_root(groups, alias)) return false;
    Record *row = record(typed_outcome_payload(failure));
    if (!row || (source >= caught->dst && source - caught->dst < row->slots)) return false;
    for (int j = 0; j < row->slots; ++j)
        if (j != field && string(row->flat[j]) &&
            text_origin_root(groups, failure->a+j) == text_origin_root(groups, source)) return false;
    int alias_root = text_origin_root(groups, alias);
    size_t first = 0, last = 0, fail_at = 0;
    bool read = false, source_read = false;
    bool *defined = allocate((size_t)i->slots), *ended = allocate((size_t)i->slots);
    for (size_t pc = 1; pc <= count; ++pc) {
        Instruction *op = ops[pc];
        if (op == failure) fail_at = pc;
        if (op == caught) first = pc;
        if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        int output = instruction_output_slots(op), input = instruction_input_slots(op);
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        bool d = take_group_range(groups, i->slots, alias_root, op->dst, output);
        bool a = take_group_range(groups, i->slots, alias_root, op->a, input);
        bool b = take_group_range(groups, i->slots, alias_root, op->b, bn);
        bool c = take_group_range(groups, i->slots, alias_root, op->c, cn);
        if (!d && !a && !b && !c) continue;
        if (!first || op->pins || op->resource || op->tail || c) return false;
        last = pc;
        if (op == caught) { defined[alias] = true; continue; }
        if (op->op == COPY && d && a && !b && string((Type)op->imm) &&
            output == 1 && input == 1 && op->dst != op->a && defined[op->a] && !defined[op->dst] &&
            !op->target && !op->reasons) { defined[op->dst] = true; continue; }
        if (op->op == DROP && d && !a && !b && defined[op->dst]) { ended[op->dst] = true; continue; }
        if (d) return false;
        for (int j = 0; j < input && op->a + j < i->slots; ++j)
            if (op->a && text_origin_root(groups, op->a + j) == alias_root) {
                if (!defined[op->a + j] || !local_outcome_text_read(i, op, op->a + j)) return false;
                read = true;
            }
        for (int j = 0; j < bn && op->b + j < i->slots; ++j)
            if (op->b && text_origin_root(groups, op->b + j) == alias_root) {
                if (!defined[op->b + j] || !local_outcome_text_read(i, op, op->b + j)) return false;
                read = true;
            }
    }
    if (!fail_at || !first || first <= fail_at || last <= first || !read || ops[last]->op != DROP) return false;
    for (int j = 1; j < i->slots; ++j) if (defined[j] && !ended[j]) return false;
    // The only way into the actual catch binding is the matching
    // nominal dispatch edge. It cannot be re-entered after the source
    // is released by an unrelated control path.
    size_t entry_pc = first - 1;
    while (entry_pc && ops[entry_pc]->op == COV_MATCH && !ops[entry_pc]->target &&
           !ops[entry_pc]->reasons && !ops[entry_pc]->a && !ops[entry_pc]->b && !ops[entry_pc]->c && !ops[entry_pc]->dst) --entry_pc;
    if (entry_pc < 2 || ops[entry_pc]->op != LABEL) return false;
    Label *entry = ops[entry_pc]->target;
    Opcode previous = ops[entry_pc-1]->op;
    if (previous != JUMP && previous != PROPAGATE && previous != FINISH && previous != FAIL) return false;
    unsigned arrivals = 0;
    for (size_t pc = 1; pc <= count; ++pc) if (ops[pc]->op != LABEL && ops[pc]->target == entry) {
        Instruction *branch = ops[pc];
        if (branch->op != IF_REASON || typed_outcome_payload(branch) != row->type ||
            typed_outcome_family(branch) != typed_outcome_family(failure) || branch->outcome_variant) return false;
        ++arrivals;
    }
    if (arrivals != 1) return false;
    for (size_t pc = 1; pc <= count; ++pc) {
        Instruction *op = ops[pc];
        if (op->op != LABEL && op->target && loan_region_external_entry(first, last, pc, op->target->position)) return false;
        if (pc < first || pc > last || op == caught || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        if (op->resource || op->pins || op->tail || op->op == POINTER_SET || op->op == PIN || op->op == UNPIN ||
            inline_call(op) || (op->op == LABEL && loop_directive(op->target))) return false;
        if (op->dst && source >= op->dst && source - op->dst < instruction_output_slots(op)) return false;
        if (op->a && source >= op->a && source - op->a < instruction_input_slots(op)) {
            if ((repeat_last_use_shape(op) || validation_last_use_shape(op)) && op->a == source) return false;
            if (!(op->op == COPY && op->a == source && string((Type)op->imm) && !packed_owner_transfer(op)) &&
                !local_outcome_text_read(i, op, source)) return false;
            source_read = true;
        }
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        if (op->b && source >= op->b && source - op->b < bn &&
            (source != op->b || bn != 1 || !local_outcome_text_read(i, op, source))) return false;
        if (op->c && source >= op->c && source - op->c < cn) return false;
    }
    // Do not change destruction for a source with no independent read.
    // Its ordinary native move is both simpler and already valid.
    if (!source_read)
        for (size_t pc = last + 1; pc <= count; ++pc) {
            Instruction *op = ops[pc];
            if (op->dst == source) break;
            if (op->a == source && op->op != IF_TAG && op->op != IF_REASON) { source_read = true; break; }
        }
    return source_read;
}

static void select_local_outcome_text_loans(Program *p) {
    if (p->arch != ARCH_AMD64 || p->library || p->cpu_regions) return;
    size_t budget = 5000000;
    for (Instance *i = p->instances; i; i = i->next) {
        if (i->resources || i->needs_cleanup || i->pointers || i->directives || i->pin_slots || i->recursive ||
            i->has_handlers || i->function->inlining == INLINE_CALL || i->external_imports || i->external_variant) continue;
        size_t count = 0;
        bool any = false;
        for (Instruction *op = i->first; op; op = op->next) {
            ++count;
            any |= op->op == FAIL && op->target && managed_outcome_payload(typed_outcome_payload(op));
        }
        if (!any || count > budget) continue;
        budget -= count;
        Instruction **ops = allocate((count + 1) * sizeof(*ops));
        TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
        for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
        size_t pc = 0;
        for (Instruction *op = i->first; op; op = op->next) {
            ops[++pc] = op;
            if (op->op == LABEL) op->target->position = pc;
            if (op->op == COPY && string((Type)op->imm) && !op->b && !op->c) text_origin_link(groups, op->a, op->dst);
        }
        for (Instruction *op = i->first; op; op = op->next) {
            Type type = typed_outcome_payload(op);
            if (op->op != FAIL || !op->target || !managed_outcome_payload(type) || native_outcome_variants(type)) continue;
            Record *r = record(type);
            if (!r || r->slots > 64 || !op->a) continue;
            Instruction *caught = local_outcome_catch(op, ops, count);
            if (!caught) continue;
            // A single construction/catch pair has a uniform diagnostic
            // layout. Mixed sites need separate physical alternatives,
            // discovered before lowering their shared catch continuations.
            bool closed = true;
            for (Instance *other = p->instances; other && closed; other = other->next)
                for (Instruction *use = other->first; use; use = use->next) {
                    if (!budget--) return;
                    if (typed_outcome_payload(use) == type &&
                        ((use->op == FAIL && use != op) || (use->op == CATCH && use != caught))) { closed = false; break; }
                }
            if (!closed) continue;
            for (int j = 0; j < r->slots; ++j) {
                if (!string(r->flat[j]) || text_view_type(r->flat[j])) continue;
                if (count > budget / 4) return;
                budget -= count * 4;
                if (local_outcome_text_field(i, op, caught, j, ops, count, groups))
                    op->outcome_local_text_loans |= UINT64_C(1) << j;

            }
        }
    }
}

void select_native_outcome_text_modes(Program *program) {
    if (!program->has_native_managed_outcomes) return;
    prove_immortal_text_arguments(program);
    select_outcome_text_takes(program);
    select_local_outcome_text_loans(program);
    struct OutcomeTextLayout *layouts = NULL;
    OutcomeTextProof *proofs = NULL, *headers = NULL;
    for (Instance *i = program->instances; i; i = i->next) {
        OutcomeRow rows[] = {i->outcome_active, i->outcome_result, i->function->outcome_row};
        for (unsigned k = 0; k < sizeof(rows) / sizeof(*rows); ++k)
            for (size_t j = 0; j < rows[k].count; ++j) {
                Type type = rows[k].items[j].payload;
                if (managed_outcome_payload(type)) outcome_text_layout(type, &layouts);
            }
        OutcomeTextProof *header = outcome_header_proof(i, &layouts);
        if (header) {
            header->next = headers;
            headers = header;
        }
        uint64_t previous = i->typed_text_arguments;
        i->typed_text_arguments |= possible_outcome_text_arguments(i);
        TextOrigin *groups = outcome_text_groups(i);
        if (!groups) { i->typed_text_arguments = previous; continue; }
        OutcomeTextProof *proof = allocate(sizeof(*proof) + (size_t)i->slots * sizeof(*proof->sites));
        proof->instance = i;
        proof->groups = groups;
        proof->next = proofs;
        proofs = proof;
        for (int j = 1; j <= i->arguments; ++j)
            if (text_origin_marked(groups, j)) {
                // Only a proven immortal argument may leave this
                // frame directly without moving an independent owner.
                // A producer input can instead borrow during the call.
                bool immortal = immortal_text_argument(i, j);
                bool read_only = !outcome_payload_origin(i, groups, j) &&
                                 string(packet_argument_type(i, j - 1));
                outcome_text_root(&proof->sites[text_origin_root(groups, j)])->kinds |=
                    (j <= 64 && (i->typed_text_take_arguments & (UINT64_C(1) << (j-1)))) ? OUTCOME_TEXT_OWNED :
                    immortal || read_only ? OUTCOME_TEXT_STATIC : OUTCOME_TEXT_UNKNOWN;
            }
        for (Instruction *op = i->first; op; op = op->next) {
            Type type = typed_outcome_payload(op);
            if ((op->op == FAIL || op->op == CATCH) && managed_outcome_payload(type)) {
                int base = op->op == FAIL ? op->a : op->dst;
                if (!base) continue;
                struct OutcomeTextLayout *layout = outcome_text_layout(type, &layouts);
                const uint8_t *variant = native_outcome_variant_modes(type, op->outcome_variant);
                bool mixed = native_outcome_variants(type) != 0;
                for (int j = 0; j < layout->record->slots; ++j) {
                    if (!string(layout->record->flat[j])) continue;
                    OutcomeTextSite *site = &proof->sites[text_origin_root(groups, base+j)];
                    if (op->op == FAIL && j < 64 && (op->outcome_local_text_loans & (UINT64_C(1) << j))) {
                        outcome_text_root(&layout->sites[j])->kinds |= OUTCOME_TEXT_STATIC;
                    } else if (mixed) {
                        if (op->op == CATCH) {
                            if (!variant) unsupported(op->token, "typed catch lacks a closed physical alternative");
                            outcome_text_root(site)->kinds |= variant[j];
                        }
                    } else link_outcome_text(site, &layout->sites[j]);
                }
                continue;
            }
            if (!op->dst || op->op == DROP || op->op >= KEEP_ALIVE || op->op == COPY) continue;
            int output = instruction_output_slots(op);
            for (int j = 0; j < output && op->dst + j < i->slots; ++j) {
                int slot = op->dst + j;
                if (!text_origin_marked(groups, slot)) continue;
                unsigned kind = OUTCOME_TEXT_UNKNOWN;
                if (output == 1 && (op->op == TEXT || op->op == TEXT16) && !op->target && !op->reasons)
                    kind = OUTCOME_TEXT_STATIC;
                else if (output == 1 && outcome_text_producer(i, op)) kind = OUTCOME_TEXT_OWNED;
                outcome_text_root(&proof->sites[text_origin_root(groups, slot)])->kinds |= kind;
            }
        }
        uint64_t marked = 0;
        for (int j = 1; j <= i->arguments && j <= 64; ++j)
            if (text_origin_marked(groups, j)) marked |= UINT64_C(1) << (j - 1);
        i->typed_text_arguments = previous | (marked & possible_outcome_text_arguments(i));
    }
    for (struct OutcomeTextLayout *layout = layouts; layout; layout = layout->next)
        for (int j = 0; j < layout->record->slots; ++j) {
            Type leaf = layout->record->flat[j];
            if (!string(leaf) && !native_header_list_type(leaf)) continue;
            unsigned mode = outcome_text_root(&layout->sites[j])->kinds;
            if (!mode) mode = OUTCOME_TEXT_STATIC;
            if (mode != OUTCOME_TEXT_STATIC && mode != OUTCOME_TEXT_OWNED &&
                !(string(leaf) && native_outcome_variants(layout->record->type) &&
                  mode == (OUTCOME_TEXT_STATIC | OUTCOME_TEXT_OWNED)))
                unsupported(layout->record->name, "typed outcome field has incompatible or unproven string lifetimes");
            layout->modes[j] = (uint8_t)mode;
            program->has_owned_native_outcomes |= (mode & OUTCOME_TEXT_OWNED) != 0;
            if (native_header_list_type(leaf)) {
                program->has_native_header_outcomes = true;
                program->has_native_owned_header_outcomes |= mode == OUTCOME_TEXT_OWNED;
            }
        }
    for (struct OutcomeTextLayout *layout = layouts; layout; layout = layout->next)
        for (int j = 0; j < layout->record->slots; ++j)
            if (native_outcome_list_payload(layout->record->flat[j])) {
                program->has_owned_native_outcomes = program->has_native_list_outcomes = true;
                program->has_native_nested_outcomes |= nested_scalar_list_type(layout->record->flat[j]);
            }
    for (OutcomeTextProof *proof = headers; proof; proof = proof->next) {
        Instance *i = proof->instance;
        i->outcome_header_slots = allocate((size_t)i->slots);
        for (int j = 1; j < i->slots; ++j) {
            if (!text_origin_marked(proof->groups, j)) continue;
            unsigned mode = outcome_text_root(&proof->sites[text_origin_root(proof->groups, j)])->kinds;
            i->outcome_header_slots[j] = (uint8_t)(mode ? mode : OUTCOME_TEXT_STATIC);
        }
    }
    for (OutcomeTextProof *proof = proofs; proof; proof = proof->next) {
        Instance *i = proof->instance;
        TextOrigin *groups = proof->groups;
        i->outcome_text_slots = allocate((size_t)i->slots);
        for (int j = 1; j < i->slots; ++j) {
            if (!text_origin_marked(groups, j)) continue;
            unsigned mode = outcome_text_root(&proof->sites[text_origin_root(groups, j)])->kinds;
            if (mode && mode != OUTCOME_TEXT_STATIC && mode != OUTCOME_TEXT_OWNED)
                unsupported(i->function->name, "typed outcome native input has unproven string lifetime");
            i->outcome_text_slots[j] = (uint8_t)(mode ? mode : OUTCOME_TEXT_STATIC);
        }
        for (Instruction *op = i->first; op; op = op->next) {
            Type type = typed_outcome_payload(op);
            if (op->op != FAIL || !type || !native_outcome_variants(type)) continue;
            Record *r = record(type);
            uint8_t *modes = allocate((size_t)r->slots);
            for (int j = 0; j < r->slots; ++j) {
                if (!string(r->flat[j])) continue;
                unsigned mode = i->outcome_text_slots[op->a+j];
                if (mode != OUTCOME_TEXT_STATIC && mode != OUTCOME_TEXT_OWNED)
                    unsupported(op->token, "mixed local string origins before typed outcome construction");
                modes[j] = (uint8_t)mode;
            }
            unsigned variant = outcome_variant_index(r, modes);
            if (!variant) unsupported(op->token, "physical outcome layout changed after ownership analysis");
            op->outcome_variant = (uint16_t)variant;
        }
        verify_outcome_text_groups(i, groups);
    }
    for (Instance *i = program->instances; i; i = i->next) {
        if (!i->outcome_call_owned_text_slots) continue;
        if (!i->outcome_text_slots) i->outcome_text_slots = allocate((size_t)i->slots);
        for (int j = i->arguments + 1; j < i->slots; ++j)
            if (i->outcome_call_owned_text_slots[j]) {
                if (i->outcome_text_slots[j] && i->outcome_text_slots[j] != OUTCOME_TEXT_OWNED)
                    fatal("native text argument conflicts with outcome ownership");
                i->outcome_text_slots[j] = OUTCOME_TEXT_OWNED;
            }
    }
}

static bool mark_outcome_list_groups(Instance *i, TextOrigin *groups, uint8_t *widths) {
    bool any = false;
    for (Instruction *op = i->first; op; op = op->next) {
        Type type = typed_outcome_payload(op);
        if ((op->op != FAIL && op->op != CATCH) || !type) continue;
        int base = op->op == FAIL ? op->a : op->dst;
        if (!base) continue;
        Record *r = record(type);
        for (int j = 0; j < value_slots(type); ++j) {
            Type leaf = r->flat[j];
            if (!native_outcome_scalar_list(leaf)) continue;
            int root = text_origin_root(groups, base + j);
            unsigned width = element_bytes(element(leaf));
            if (widths[root] && widths[root] != width) groups[root].blocked = true;
            widths[root] = (uint8_t)width;
            text_origin_mark(groups, base + j);
            any = true;
        }
    }
    return any;
}

/* A formatted scalar list can use the existing native one-part
 * interpolation packet. Prove the text result is an independent owner
 * observed only by native text reads (including simulation output). */
static bool outcome_list_format(Instance *i, Instruction *format) {
    if (format->op != FORMAT || !format_scalar_list((Type)format->imm) ||
        format->dst <= i->arguments || format->dst >= i->slots ||
        format->b || format->c || format->pins || format->resource || format->dst == format->a)
        return false;
    int slot = format->dst;
    bool observed = false;
    size_t budget = 500000;
    for (Instruction *op = i->first; op; op = op->next) {
        if (!budget--) return false;
        if (op == format || op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE)
            continue;
        int output = instruction_output_slots(op), input = instruction_input_slots(op);
        bool dst = op->dst && slot >= op->dst && slot - op->dst < output;
        bool a = op->a && slot >= op->a && slot - op->a < input;
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        bool b = op->b && slot >= op->b && slot - op->b < bn;
        bool c = op->c && slot >= op->c && slot - op->c < cn;
        if (!dst && !a && !b && !c) continue;
        if (dst || b || c || op->a != slot || input != 1 || !whole_text_read(i, op)) return false;
        observed = true;
    }
    if (!observed) return false;
    if (!i->outcome_text_slots) i->outcome_text_slots = allocate((size_t)i->slots);
    if (i->outcome_text_slots[slot] && i->outcome_text_slots[slot] != OUTCOME_TEXT_OWNED) return false;
    i->outcome_text_slots[slot] = OUTCOME_TEXT_OWNED;
    format->text = allocate(1);
    format->text[0] = (char)unqualified((Type)format->imm);
    format->op = TEXT_FORMAT;
    format->imm = 1;
    return true;
}

/* Select closed direct edges whose failure field is a scalar-list
 * parameter. The caller contributes an independent fresh generation,
 * the callee takes its two native words only after frame entry. */
static void select_outcome_list_takes(Program *p) {
    if (p->arch != ARCH_AMD64 || p->library || p->cpu_regions) return;
    enum { TAKE_SEEN = 1, TAKE_BLOCKED = 2 };
    bool any = false;
    for (Instance *i = p->instances; i; i = i->next) {
        i->outcome_list_take_arguments = 0;
        i->outcome_call_owned_list_slots = NULL;
        i->compact_visit = 0;
        if (!i->retained || i->arguments > 64 || i->pointers || i->resources || i->needs_cleanup ||
            i->directives || i->pin_slots || i->recursive || i->receiver_result ||
            i->external_variant || i->external_imports || i->entry_dispatch || i->exported ||
            i->function->inlining == INLINE_CALL || i->function->receiver || i->thread_entry ||
            i->tail_outcomes || i->dispatch_outcomes || i->cpu_outcome_packet ||
            !typed_outcome_body(i)) continue;
        uint64_t possible = 0;
        for (int j = 0; j < i->arguments; ++j) {
            Type type = packet_argument_type(i, j);
            if (scalar_list_type(type)) possible |= UINT64_C(1) << j;
            else if (!abi_scalar(type)) { possible = 0; break; }
        }
        if (!possible) continue;
        TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
        uint8_t *widths = allocate((size_t)i->slots);
        for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
        for (Instruction *op = i->first; op; op = op->next)
            if (cell_source_copy(op)) text_origin_link(groups, op->a, op->dst);
        if (!mark_outcome_list_groups(i, groups, widths)) continue;
        uint64_t selected = 0;
        for (int j = 1; j <= i->arguments; ++j)
            if (text_origin_marked(groups, j) && (possible & (UINT64_C(1) << (j-1))))
                selected |= UINT64_C(1) << (j-1);
        if (selected != possible) continue;
        bool returns = i->result == VOID || i->result == NEVER || abi_scalar(i->result);
        if (!returns) continue;

        i->outcome_list_take_arguments = selected;
        any = true;
    }
    if (!any) return;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->retained) continue;
        for (Resource *r = i->resources; r; r = r->next)
            if (r->cleanup && r->cleanup->outcome_list_take_arguments) r->cleanup->compact_visit |= TAKE_BLOCKED;
        for (Instruction *op = i->first; op; op = op->next) {
            for (size_t j = 0; j < target_count(op); ++j) {
                Instance *callee = target_at(op, j);
                if (!callee->outcome_list_take_arguments) continue;
                if (!direct_argument_edge(op) || op->pins || op->resource || inline_call(op) || op->tail) {
                    callee->compact_visit |= TAKE_BLOCKED;
                    continue;
                }
                callee->compact_visit |= TAKE_SEEN;
                for (uint64_t bits = callee->outcome_list_take_arguments; bits; bits &= bits - 1) {
                    Instruction *origin = private_owner_packet(i, op, op->a + (int)__builtin_ctzll(bits));

                    if (!origin || (origin->op != CLONE && origin->op != NEW_LIST))
                        callee->compact_visit |= TAKE_BLOCKED;
                }
            }
        }
    }
    for (Instance *i = p->instances; i; i = i->next)
        if (i->compact_visit != TAKE_SEEN) i->outcome_list_take_arguments = 0;
    for (Instance *i = p->instances; i; i = i->next) {
        i->compact_visit = 0;
        if (!i->retained) continue;
        for (Instruction *op = i->first; op; op = op->next) {
            if (!direct_argument_edge(op) || !op->callee->outcome_list_take_arguments) continue;
            if (!i->outcome_call_owned_list_slots) i->outcome_call_owned_list_slots = allocate((size_t)i->slots);
            for (uint64_t bits = op->callee->outcome_list_take_arguments; bits; bits &= bits-1) {
                unsigned j = (unsigned)__builtin_ctzll(bits);
                unsigned width = typed_list_width(op->callee, (int)j);
                i->outcome_call_owned_list_slots[op->a + j] = (uint8_t)width;
            }
        }
    }
}

static void outcome_list_homes(Instance *i) {
    bool any = i->outcome_call_owned_list_slots != NULL;
    for (Instruction *op = i->first; op && !any; op = op->next) {
        Type type = typed_outcome_payload(op);
        if ((op->op != FAIL && (op->op != CATCH || !op->dst)) || !type) continue;
        Record *r = record(type);
        for (int j = 0; j < value_slots(type); ++j) any |= native_outcome_scalar_list(r->flat[j]);
    }
    if (!any) return;
    bool *loans = NULL;
    int *anchors = NULL;
    TableLoanEnd *ends = NULL;
    TableLoanIndex index = {0};
    size_t instructions = 0, pc = 0, budget = 5000000;
    for (Instruction *op = i->first; op; op = op->next) {
        ++instructions;
        if (op->target && op->op != LABEL) ++index.branches;
        if (cell_source_copy(op)) ++index.copies;
    }
    TextOrigin *groups = allocate((size_t)i->slots * sizeof(*groups));
    uint8_t *widths = allocate((size_t)i->slots);
    for (int j = 0; j < i->slots; ++j) groups[j].parent = j;
    for (Instruction *op = i->first; op; op = op->next)
        if (op->op == COPY && native_outcome_scalar_list((Type)op->imm) && !op->b && !op->c)
            text_origin_link(groups, op->a, op->dst);
    bool marked = mark_outcome_list_groups(i, groups, widths);
    if (i->outcome_call_owned_list_slots)
        for (int j = i->arguments + 1; j < i->slots; ++j) {
            unsigned width = i->outcome_call_owned_list_slots[j];
            if (!width) continue;
            int root = text_origin_root(groups, j);
            if (widths[root] && widths[root] != width) groups[root].blocked = true;
            widths[root] = (uint8_t)width;
            text_origin_mark(groups, j);
            marked = true;
        }
    if (!marked) return;
    for (int j = 1; j <= i->arguments; ++j)
        if (j <= 64 && (i->outcome_list_take_arguments & (UINT64_C(1) << (j-1))))
            groups[j].defined = true;

    // A clone from a read-only caller parameter or its contiguous
    // subview produces a new owner, not a second owner of that span.
    // The later native argument graph independently checks the borrow.
    TextOrigin *borrowed = NULL;
    for (int j = 1; j <= i->arguments; ++j) {
        if (!native_outcome_scalar_list(packet_argument_type(i, j-1)) ||
            (j <= 64 && (i->outcome_list_take_arguments & (UINT64_C(1) << (j-1))))) continue;
        if (!borrowed) {
            borrowed = allocate((size_t)i->slots * sizeof(*borrowed));
            for (int k = 0; k < i->slots; ++k) borrowed[k].parent = k;
            for (Instruction *op = i->first; op; op = op->next)
                if ((op->op == COPY && native_outcome_scalar_list((Type)op->imm) && !op->b && !op->c) ||
                    (op->op == VIEW && native_outcome_scalar_list(instruction_type(op->imm)) &&
                     !op->contract && !op->c && op->slice_plan != SLICE_COPY))
                    text_origin_link(borrowed, op->a, op->dst);
        }
        text_origin_mark(borrowed, j);
    }
    TextOrigin *dependencies = NULL;
    for (Instruction *op = i->first; op; op = op->next)
        if (op->op == CLONE && native_outcome_scalar_list((Type)op->imm) && !op->b && !op->c &&
            !(borrowed && text_origin_marked(borrowed, op->a))) {
            if (!dependencies) {
                dependencies = allocate((size_t)i->slots * sizeof(*dependencies));
                for (int j = 0; j < i->slots; ++j) dependencies[j].parent = j;
                for (int j = 1; j < i->slots; ++j)
                    text_origin_link(dependencies, j, text_origin_root(groups, j));
            }
            text_origin_link(dependencies, op->a, op->dst);
        }
    if (dependencies) {
        uint8_t *component_width = allocate((size_t)i->slots);
        for (int j = 1; j < i->slots; ++j)
            if (text_origin_marked(groups, j)) {
                int root = text_origin_root(dependencies, j);
                unsigned width = widths[text_origin_root(groups, j)];
                if (component_width[root] && component_width[root] != width) dependencies[root].blocked = true;
                component_width[root] = (uint8_t)width;
                text_origin_mark(dependencies, j);
            }
        for (int j = 1; j < i->slots; ++j)
            if (text_origin_marked(dependencies, j)) {
                int root = text_origin_root(groups, j), component = text_origin_root(dependencies, j);
                text_origin_mark(groups, j);
                groups[root].blocked |= dependencies[component].blocked ||
                    (widths[root] && widths[root] != component_width[component]);
                widths[root] = component_width[component];
            }
    }
    for (Instruction *op = i->first; op; op = op->next) {
        ++pc;
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) continue;
        int output = instruction_output_slots(op), input = instruction_input_slots(op);
        int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
                 op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
        int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
        bool dst = text_argument_range(groups, i->slots, op->dst, output);
        bool a = text_argument_range(groups, i->slots, op->a, input);
        bool b = text_argument_range(groups, i->slots, op->b, bn);
        bool c = text_argument_range(groups, i->slots, op->c, cn);
        if (!dst && !a && !b && !c) continue;
        Type type = typed_outcome_payload(op);
        if (!b && !c && ((op->op == CATCH && dst && !a) || (op->op == FAIL && a && !dst)) && type) {
            Record *r = record(type);
            int base = op->op == FAIL ? op->a : op->dst;
            for (int j = 0; j < value_slots(type); ++j)
                if (native_outcome_scalar_list(r->flat[j])) {
                    if (op->op == CATCH) groups[base + j].defined = true;
                } else if (text_origin_marked(groups, base + j)) groups[base + j].blocked = true;
            continue;
        }
        if (direct_argument_edge(op) && op->callee->outcome_list_take_arguments &&
            !dst && a && !b && !c) {
            bool valid = true;
            for (int j = 0; j < input; ++j)
                if (text_origin_marked(groups, op->a + j) &&
                    (j >= 64 || !(op->callee->outcome_list_take_arguments & (UINT64_C(1) << j))))
                    valid = false;
            if (valid) continue;
        }
        Type collection = instruction_type(op->imm);
        unsigned width = native_outcome_scalar_list(collection) ? element_bytes(element(collection)) : 0;
        bool dst_width = dst && width && widths[text_origin_root(groups, op->dst)] == width;
        bool source_width = a && width && widths[text_origin_root(groups, op->a)] == width;
        if (op->op == CLONE && dst_width && !a && !b && !c && borrowed &&
            text_origin_marked(borrowed, op->a)) {
            groups[op->dst].defined = true;
            continue;
        }
        if ((op->op == COPY || op->op == CLONE) && dst_width && source_width && !b && !c) {
            bool valid = op->op == CLONE || (loans && loans[op->dst]) ||
                         ((!loans || !loans[op->a]) && packed_owner_transfer(op));
            if (!valid && op->op == COPY && !i->directives && i->function->inlining != INLINE_CALL) {
                if (!loans) {
                    loans = allocate((size_t)i->slots * sizeof(*loans));
                    anchors = allocate((size_t)i->slots * sizeof(*anchors));
                    ends = allocate((size_t)i->slots * sizeof(*ends));
                }
                valid = native_owner_read_loan(i, op, loans, anchors, ends, instructions, pc, &index, &budget, false);
            }
            if (valid) { groups[op->dst].defined = true; continue; }
        }
        if (op->op == NEW_LIST && dst_width && !a && !b && !c && !op->c) {
            groups[op->dst].defined = true;
            continue;
        }
        if (dst_width && !a && !b && !c &&
            (op->op == APPEND || op->op == SET) && direct(op) && !op->contract && !path_indices(op)) continue;
        int mutation = packed_mutation_list(op);
        if (mutation && text_origin_marked(groups, mutation) && width &&
            widths[text_origin_root(groups, mutation)] == width && !b && !c &&
            (mutation == op->dst ? dst && !a : a && !dst)) continue;
        if (!dst && a && !b && !c && input == 1 && source_width && outcome_list_format(i, op))
            continue;
        if (!dst && a && !b && !c && input == 1 &&
            (op->op == LENGTH || (op->op == ITER_BEGIN && widths[text_origin_root(groups, op->a)]) ||
             (source_width &&
             (op->op == CHECK_INDEX || op->op == GET || op->op == PRINT ||
              op->op == ITER_END || op->op == ITER_LOAD || op->op == ITER_NEXT ||
              packed_reduction(op) || packed_search_list(op))))) continue;

        fixed_block_range(groups, i->slots, op->dst, output);
        fixed_block_range(groups, i->slots, op->a, input);
        fixed_block_range(groups, i->slots, op->b, bn);
        fixed_block_range(groups, i->slots, op->c, cn);
    }
    text_origin_finish(groups, i->slots);
    uint8_t *plan = allocate((size_t)i->slots);
    for (int j = 1; j < i->slots; ++j) {
        if (!text_origin_marked(groups, j)) continue;
        int root = text_origin_root(groups, j);
        if ((j <= i->arguments && !(j <= 64 &&
             (i->outcome_list_take_arguments & (UINT64_C(1) << (j-1))))) ||
            !text_origin_whole(groups, j) || !widths[root])
            unsupported(i->function->name, "typed outcome list field lacks a proven unique owner");
        plan[j] = widths[root];
    }
    i->outcome_list_slots = plan;
    i->outcome_list_borrow_slots = loans;
}

void select_native_outcome_list_homes(Program *program) {
    if (!program->has_native_managed_outcomes) return;
    select_outcome_list_takes(program);
    for (Instance *i = program->instances; i; i = i->next) outcome_list_homes(i);
}

void select_native_outcome_list_entries(Program *p) {
    for (Instance *i = p->instances; i; i = i->next)
        if (i->outcome_list_take_arguments) {
            i->typed_arguments = true;
            i->typed_list_arguments = i->typed_list_take_arguments = i->outcome_list_take_arguments;
            i->typed_fixed_arguments = i->typed_text_arguments = i->typed_text_spans = 0;
            i->typed_register_arguments = 0;
            reset_argument_storage(i);
        }
}

void assign_storage(Instance *fn, Program *program) {
    mark_product_forwarding(fn);
    fn->typed_text_borrowed = false;
    fn->outcome_leaf = typed_outcome_leaf(fn, program);
    size_t size = (size_t)fn->slots;
    Range local[16], *ranges;
    if (size <= sizeof(local) / sizeof(*local)) {
        ranges = local;
        memset(ranges, 0, size * sizeof(*ranges));
    } else ranges = allocate(size * sizeof(*ranges));
    fn->storage = allocate(size * sizeof(Storage));
    if (fn->outcome_list_slots)
        for (int j = 1; j < fn->slots; ++j) {
            unsigned width = fn->outcome_list_slots[j];
            if (!width) continue;
            Storage *slot = &fn->storage[j];
            if (fn->outcome_list_borrow_slots && fn->outcome_list_borrow_slots[j])
                borrowed_list_layout(slot, width);
            else {
                slot->list_home = true; slot->packed = true; slot->unique_owner = true;
                slot->slice_width = width;
            }
            ranges[j].pinned = ranges[j].length_mutated = true;
        }
    for (int j = 1; j <= fn->arguments; ++j) {
        if (typed_text_argument(fn, j - 1)) {
            fn->storage[j].text_home = typed_text_take_argument(fn, j-1) ? TEXT_HOME_OWNED : TEXT_HOME_STATIC;
            fn->storage[j].unique_owner = typed_text_take_argument(fn, j-1);
        }
        if (typed_list_argument(fn, j - 1))
            typed_list_parameter_layout(fn, &fn->storage[j], j - 1);
    }
    fn->no_calls = !fn->resources && !program->has_tasks;
    bool view_lists = program->arch == ARCH_AMD64 && !program->coverage && !program->testing &&
                      view_list_homes(fn, ranges, fn->storage);
    bool header_lists = program->arch == ARCH_AMD64 && ((!program->coverage && !program->testing) || fn->outcome_header_slots) &&
                        header_list_homes(fn, ranges);
    if (program->arch == ARCH_AMD64 && ((!program->coverage && !program->testing) || typed_nested_payloads(fn)))
        nested_list_homes(fn, ranges, program->proof_budget);
    if (fn->row_plan) {
        for (int j = fn->arguments + 1; j < fn->slots; ++j)
            if (fn->row_plan[j].list_home) {
                fn->storage[j] = fn->row_plan[j];
                ranges[j].pinned = ranges[j].length_mutated = true;
            }
    } else if (program->arch == ARCH_AMD64 && !program->coverage && !program->testing)
        unique_row_homes(fn, ranges, program->proof_budget, false);
    if (program->arch == ARCH_AMD64 && !program->coverage && !program->testing) {
        unique_table_homes(fn, ranges, program->proof_budget, false);
        if (!header_lists) for (int j = fn->arguments + 1; j < fn->slots; ++j)
            header_lists |= fn->storage[j].header_list_home;
    }
    bool sim_text = false;
    if (program->arch == ARCH_AMD64 && sim_threads(fn)) {
        sim_text = fn->typed_text_arguments || fn->typed_text_result || fn->worker_owned_text_slots || fn->outcome_text_slots || fn->outcome_header_slots;
        for (Instruction *op = fn->first; op && !sim_text; op = op->next)
            if (text_result_call(op)) sim_text = true;
            else if (worker_packet_edge(op) || op->op == TASK_AWAIT || op->op == THREAD_JOIN)
                sim_text = (op->callee->task_word_packet || op->callee->thread_word_packet) &&
                           (op->callee->typed_text_arguments || op->callee->typed_text_result);
    }
    bool managed_text = false;
    if (program->arch == ARCH_AMD64 && (program->coverage || program->testing) && program->has_native_managed_outcomes) {
        managed_text = fn->typed_text_arguments || fn->typed_text_result;
        for (Instruction *op = fn->first; op && !managed_text; op = op->next)
            managed_text = text_result_call(op);
    }
    LoopWindow *loops;
    bool leaf = true, drops = false;
    bool vectors = usage(fn, ranges, &loops, &leaf, &drops, program->arch == ARCH_AMD64 && (!program->coverage || sim_text || managed_text || fn->outcome_text_slots || fn->outcome_header_slots),
                         program->arch == ARCH_AMD64 && !program->coverage);
    select_static_reason_spans(fn,ranges,program);
    select_fixed_arrays(fn, ranges, program, false);
    select_raw_task_handles(fn, ranges, program);
    if (program->arch == ARCH_AMD64) select_raw_thread_handles(fn, ranges);
    if (program->arch == ARCH_AMD64 && !program->coverage && !program->testing) {
        unique_scalar_list_homes(fn, ranges, false);
        unsigned kept = 0;
        bool removed = false;
        for (Instruction *op = fn->first; op; op = op->next) {
            if (op->op == SET && op->native && !op->contract && !path_indices(op) &&
                scalar_list_type(instruction_type(op->imm))) {
                Storage home = fn->storage[op->dst];
                if (home.fixed_array || (home.list_home && home.unique_owner && !home.borrowed_list && !home.slice_home)) {
                    remember_layout_discharge(fn, op, program);
                    removed |= (op->reasons & (1u << E_MEMORY)) != 0;
                    op->discharged |= op->reasons & (1u << E_MEMORY);
                    op->reasons &= ~(1u << E_MEMORY);
                    if (!op->reasons) op->target = NULL;
                }
            }
            kept |= op->reasons & ~op->handled;
        }
        if (removed && !(kept & (1u << E_MEMORY)) && !fn->resources && !fn->needs_cleanup)
            fn->reason_mask &= ~(1u << E_MEMORY);
    }
    if (view_lists) {
        for (int j = fn->arguments + 1; j < fn->slots; ++j)
            if (fn->storage[j].view_list_home && (ranges[j].scalar || ranges[j].group || ranges[j].compact_word ||
                fn->storage[j].text_home || compact_list_storage(&fn->storage[j]) || fn->storage[j].fixed_array))
                fatal("mixed typed text view list layout");
        view_list_spans(fn, ranges);
        for (Instruction *op = fn->first; op; op = op->next)
            if (view_list_producer(fn, op) && fn->storage[op->dst].view_list_home &&
                fn->storage[op->a].text_home == TEXT_HOME_SPAN && !ranges[op->a].literal_span && !ranges[op->a].piece_span)
                fatal("view list span lacks a proven source lifetime");
        unique_view_list_homes(fn);
    }
    if (program->arch == ARCH_AMD64 && ((!program->coverage && !program->testing) ||
        (sim_text && (fn->typed_text_unique_result || fn->worker_owned_text_slots)) ||
        (fn->outcome_text_slots && fn->whole_text_borrows) || fn->worker_borrowed_text_slots ||
        (managed_text && fn->native_unique_text_slots))) {
        whole_text_borrow_homes(fn);
        unique_whole_text_homes(fn, program->proof_budget);
        unsigned kept = 0;
        bool removed = false;
        for (Instruction *op = fn->first; op; op = op->next) {
            if (native_text_edit(fn, op) && fn->storage[op->dst].text_home == TEXT_HOME_OWNED &&
                fn->storage[op->dst].unique_owner) {
                remember_layout_discharge(fn, op, program);
                removed |= (op->reasons & (1u << E_MEMORY)) != 0;
                op->discharged |= op->reasons & (1u << E_MEMORY);
                op->reasons &= ~(1u << E_MEMORY);
                if (!op->reasons) op->target = NULL;
            }
            kept |= op->reasons & ~op->handled;
        }
        if (removed && !(kept & (1u << E_MEMORY)) && !fn->resources && !fn->needs_cleanup)
            fn->reason_mask &= ~(1u << E_MEMORY);
    }
    if (program->has_native_diagnostics && fn->native_unique_text_slots)
        for (int j = fn->arguments + 1; j < fn->slots; ++j)
            if (fn->native_unique_text_slots[j] && fn->storage[j].text_home == TEXT_HOME_OWNED)
                fn->storage[j].unique_owner = true;
    if (fn->worker_owned_text_slots)
        for (int j = fn->arguments + 1; j < fn->slots; ++j)
            if (fn->worker_owned_text_slots[j]) {
                bool borrowed = fn->worker_borrowed_text_slots && fn->worker_borrowed_text_slots[j];
                if (fn->storage[j].text_home != (borrowed ? TEXT_HOME_BORROWED_HEADER : TEXT_HOME_OWNED))
                    fatal("unique task result escaped its statically selected home");
                fn->storage[j].unique_owner = !borrowed;
            }
    if (fn->outcome_list_slots)
        for (int j = fn->arguments + 1; j < fn->slots; ++j)
            if (fn->outcome_list_slots[j]) {
                if (fn->outcome_list_borrow_slots && fn->outcome_list_borrow_slots[j]) {
                    if (!fn->storage[j].borrowed_list || fn->storage[j].unique_owner)
                        fatal("typed outcome list loan escaped its native span");
                } else if (!local_packed_owner(fn->storage[j]) || !fn->storage[j].unique_owner || fn->storage[j].fixed_array)
                    fatal("typed outcome list escaped its statically unique packed home");
            }
    if (fn->outcome_text_slots)
        for (int j = 1; j <= fn->arguments; ++j)
            if (fn->outcome_text_slots[j] &&
                (!typed_text_argument(fn, j - 1) || fn->storage[j].text_home !=
                 (typed_text_take_argument(fn,j-1) ? TEXT_HOME_OWNED : TEXT_HOME_STATIC)))
                unsupported(fn->function->name, "typed outcome argument lacks native header borrowing proof");
    if (fn->outcome_text_slots)
        for (int j = fn->arguments + 1; j < fn->slots; ++j)
            if (fn->outcome_text_slots[j]) {
                bool owned = fn->outcome_text_slots[j] == OUTCOME_TEXT_OWNED;
                unsigned home = fn->storage[j].text_home;
                if (owned && fn->whole_text_borrows && fn->whole_text_borrows[j]) {
                    if (home != TEXT_HOME_BORROWED_HEADER)
                        fatal("typed outcome local loan escaped its native header");
                    fn->storage[j].unique_owner = false;
                    continue;
                }
                if (owned ? home != TEXT_HOME_OWNED : home != TEXT_HOME_LITERAL && home != TEXT_HOME_STATIC)
                    unsupported(fn->function->name, "typed outcome string field without native header storage");
                if (owned) fn->storage[j].unique_owner = true;
            }
    for (Instruction *op = fn->first; op; op = op->next) {
        int source = nested_list_store_operand(op);
        if (op->op == CLONE && fn->outcome_list_slots && fn->outcome_list_slots[op->dst] &&
            native_outcome_scalar_list((Type)op->imm)) {
            Storage span = fn->storage[op->a];
            if (!span.packed || !span.list_home || span.slice_home ||
                !(span.unique_owner || span.borrowed_list || span.fixed_array))
                unsupported(op->token, "typed outcome copy lacks a native scalar source span");
        }
        if (op->native_stream_owner) {
            Storage home = fn->storage[op->dst];
            if (!home.fixed_array && (!home.list_home || !home.packed || !home.unique_owner ||
                home.borrowed_list || home.slice_home))
                fatal("statically unique streaming store escaped its native scalar home");
        }
        if (source && native_nested_list_home(fn->storage[op->dst])) {
            Storage child = fn->storage[source];
            if (!child.list_home || !child.unique_owner || child.borrowed_list || child.slice_home)
                fatal("native nested list source lost its unique owner");
        }
        if ((op->op == GET || op->op == POP || op->op == REMOVE) && native_nested_list_home(fn->storage[op->a]) &&
            (!fn->storage[op->dst].list_home ||
             (!fn->storage[op->dst].borrowed_list && !fn->storage[op->dst].unique_owner)))
            fatal("native nested list read lost its statically selected layout");
    }
    if (header_lists) for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == GET && fn->storage[op->a].header_list_home &&
            fn->storage[op->dst].text_home != TEXT_HOME_BORROWED_HEADER)
            fatal("native header list read escaped its borrowed header");
        if ((op->op == POP || op->op == REMOVE) && fn->storage[op->a].header_list_home) {
            Storage destination = fn->storage[op->dst];
            if (fn->storage[op->a].header_list_static ? destination.text_home != TEXT_HOME_STATIC :
                destination.text_home != TEXT_HOME_OWNED || !destination.unique_owner)
                fatal("native header list removal escaped its result owner");
        }
        if ((op->op == APPEND || op->op == SET || op->op == INSERT) && fn->storage[op->dst].header_list_home) {
            Storage source = fn->storage[op->op == INSERT ? op->b : op->a];
            if (fn->storage[op->dst].header_list_static ?
                source.text_home != TEXT_HOME_LITERAL && source.text_home != TEXT_HOME_STATIC :
                source.text_home != TEXT_HOME_OWNED || !source.unique_owner)
                fatal("native header list element escaped its planned storage");
        }
        if (op->op == STRING_OP && (op->imm & 255) == JOIN && fn->storage[op->a].header_list_home &&
            (fn->storage[op->dst].text_home != TEXT_HOME_OWNED || !fn->storage[op->b].text_home))
            fatal("native owning list join escaped typed storage");
    }
    for (int j = 1; j <= fn->arguments; ++j)
        if (typed_fixed_argument(fn, j - 1)) fn->storage[j].fixed_count = fixed_parameter_count(fn, j - 1);
    for (int j = 1; j <= fn->arguments; ++j)
        if (typed_text_argument(fn, j - 1) &&
            fn->storage[j].text_home != (typed_text_take_argument(fn,j-1) ? TEXT_HOME_OWNED :
                typed_text_span_argument(fn, j - 1) ? TEXT_HOME_SPAN : TEXT_HOME_STATIC))
            fatal("whole text argument escaped its typed home");
    for (int j = 1; j <= fn->arguments; ++j)
        if (typed_list_argument(fn, j - 1) &&
            (!fn->storage[j].list_home || fn->storage[j].slice_home ||
             fn->storage[j].slice_width != typed_list_width(fn, j - 1) ||
             (typed_list_take_argument(fn, j - 1) ?
               (!fn->storage[j].unique_owner || fn->storage[j].borrowed_list) :
               !fn->storage[j].borrowed_list)))
            fatal("packed list argument escaped its selected owner or borrowed layout");
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->native_product_forward) continue;
        uint64_t product = op->op == FINISH && op->a ? fn->typed_product_text :
                           product_result_call(op) ? op->callee->typed_product_text : 0;
        uint64_t owned = op->op == FINISH ? fn->typed_product_owned :
                         product_result_call(op) ? op->callee->typed_product_owned : 0;
        uint64_t lists = op->op == FINISH && op->a ? fn->typed_product_lists :
                         product_result_call(op) ? op->callee->typed_product_lists : 0;
        int base = op->op == FINISH ? op->a : op->dst;
        for (; lists; lists &= lists - 1)
            if (!unique_list_result_home(fn->storage, base + (int)__builtin_ctzll(lists)))
                fatal("flat result escaped unique scalar list home");
        for (; product; product &= product - 1) {
            unsigned index = (unsigned)__builtin_ctzll(product);
            Storage home = fn->storage[base + (int)index];
            if (owned & (UINT64_C(1) << index)) {
                if (home.text_home != TEXT_HOME_OWNED || !home.unique_owner)
                    fatal("flat result escaped unique text home");
            } else if (home.text_home != TEXT_HOME_STATIC && home.text_home != TEXT_HOME_LITERAL)
                fatal("flat result escaped static text home");
        }
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        bool returning = fn->typed_text_result && op->op == FINISH;
        int slot = returning ? op->a : text_result_call(op) ? op->dst : 0;
        if (!slot) continue;
        unsigned kind = returning ? fn->typed_text_result : op->callee->typed_text_result;
        unsigned home = fn->storage[slot].text_home;
        bool header_span = returning && kind == TEXT_HOME_SPAN && (home == TEXT_HOME_STATIC || home == TEXT_HOME_LITERAL);
        if (home != kind && !header_span && !(returning && kind == TEXT_HOME_STATIC && home == TEXT_HOME_LITERAL))
            fatal("whole text result escaped its typed home");
        if ((returning ? fn->typed_text_unique_result : op->callee->typed_text_unique_result) &&
            !fn->storage[slot].unique_owner) fatal("whole text result escaped its proven unique owner");
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        bool list_return = fn->typed_list_result && op->op == FINISH;
        int slot = list_return ? op->a : list_result_call(op) ? op->dst : 0;
        bool borrowed_result = slot && (list_return ? fn : op->callee)->typed_list_borrowed_result;
        if (slot && (!fn->storage[slot].list_home || fn->storage[slot].borrowed_list != borrowed_result || fn->storage[slot].slice_home))
            fatal("packed list result escaped its statically selected layout");
        if (slot && (fn->typed_list_result && op->op == FINISH ? fn->typed_list_unique_result :
                     op->callee->typed_list_unique_result) && !fn->storage[slot].unique_owner)
            fatal("packed list result escaped its statically unique owner");
        bool returning = fn->typed_table_result && op->op == FINISH;
        slot = returning ? op->a : table_result_call(op) ? op->dst : 0;
        if (slot && !table_result_matches(returning ? fn : op->callee, fn->storage[slot]))
            fatal("native table result escaped its owned layout");
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        bool returned = fn->typed_piece_result && op->op == FINISH;
        int slot = returned ? op->a : piece_result_call(op) ? op->dst : 0;
        if (slot && (!fn->storage[slot].view_list_home || !fn->storage[slot].view_list_borrowed_source ||
                     !fn->storage[slot].view_list_unique || fn->storage[slot].view_list_alias))
            fatal("text piece result escaped its unique native layout");
    }
    if (leaf && drops) leaf = !program->testing && !program->coverage && native_frame(fn) != FULL_FRAME;
    if (vectors) vector_registers(fn, ranges, leaf && !drops, program->cpu);
    unsigned blocked = fixed_registers(fn, ranges);
    if (fn->outcome_leaf) blocked |= 1u << DI; // retain incoming State solely for failure location
    local_registers(fn, ranges, blocked);
    persistent_registers(fn, ranges, loops, leaf, blocked);
    coalesce_copies(fn, ranges);
    coalesce_tail(fn, ranges);
    place_argument_packets(fn, ranges);
    bool compact = (!leaf || typed_text_leaf(fn) || fn->outcome_leaf ||
                    (fn->native_cell_pointers && fn->typed_arguments)) && program->arch == ARCH_AMD64 && !program->coverage &&
                   !program->testing && descriptor_free_frame(fn, ranges);
    for (int j = compact ? 1 : 0; j < fn->slots; ++j) {
        if (!j || (j <= fn->arguments && !fn->typed_arguments) ||
            (ranges[j].pinned && !ranges[j].compact_word && !fn->storage[j].fixed_array && fn->storage[j].text_home != TEXT_HOME_SPAN &&
            !compact_list_storage(&fn->storage[j]) && !fn->storage[j].view_list_home && !fn->storage[j].header_list_home))
            fn->storage[j].offset = fn->full_slots++ * SLOT_SIZE;
        if (fn->storage[j].reg && fn->storage[j].reg != IMMEDIATE)
            fn->storage[j].narrow = ranges[j].narrow;
    }
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        if (fn->storage[j].text_home != TEXT_HOME_OWNED || fn->storage[j].unique_owner) continue;
        fn->storage[j].offset = (unsigned)whole_slot_offset(fn->full_slots, fn->whole_slots++);
        fn->storage[j].zero_offset = !fn->storage[j].offset;
    }
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        if (!compact_list_storage(&fn->storage[j]) || fn->storage[j].borrowed_list || fn->storage[j].unique_owner) continue;
        fn->storage[j].offset = (unsigned)packed_slot_offset(fn->full_slots, fn->whole_slots, fn->packed_slots++);
        fn->storage[j].zero_offset = !fn->storage[j].offset;
    }
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        if (!fn->storage[j].view_list_home || !fn->storage[j].view_list_borrowed_source || fn->storage[j].view_list_unique || fn->storage[j].view_list_alias) continue;
        fn->storage[j].offset = (unsigned)packed_slot_offset(fn->full_slots, fn->whole_slots, fn->packed_slots++);
        fn->storage[j].zero_offset = !fn->storage[j].offset;
    }
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        if (!fn->storage[j].view_list_home || fn->storage[j].view_list_borrowed_source) continue;
        fn->storage[j].offset = (unsigned)packed_slot_offset(fn->full_slots, fn->whole_slots,
                                                           fn->packed_slots + fn->view_list_slots++);
        fn->storage[j].zero_offset = !fn->storage[j].offset;
    }
    for (int j = fn->typed_list_take_arguments ? 1 : fn->arguments + 1; j < fn->slots; ++j) {
        if (native_table_owns_text(fn->storage[j]) || native_nested_list_home(fn->storage[j])) continue;
        if (!(fn->storage[j].list_home && fn->storage[j].unique_owner) &&
            (!fn->storage[j].view_list_home || !fn->storage[j].view_list_unique) &&
            (!fn->storage[j].header_list_home || !fn->storage[j].header_list_static || fn->storage[j].header_list_alias)) continue;
        fn->storage[j].offset = (unsigned)packed_slot_offset(fn->full_slots, fn->whole_slots,
                                                           fn->packed_slots + fn->view_list_slots + fn->unique_packed_slots++);
        fn->storage[j].zero_offset = !fn->storage[j].offset;
    }
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        if (!fn->storage[j].header_list_home || fn->storage[j].header_list_static || fn->storage[j].header_list_alias) continue;
        fn->storage[j].offset = (unsigned)packed_slot_offset(fn->full_slots, fn->whole_slots,
            fn->packed_slots + fn->view_list_slots + fn->unique_packed_slots + fn->header_list_slots++);
        fn->storage[j].zero_offset = !fn->storage[j].offset;
    }
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        if (!native_nested_list_home(fn->storage[j]) || fn->storage[j].borrowed_list) continue;
        fn->storage[j].offset = (unsigned)packed_slot_offset(fn->full_slots, fn->whole_slots,
            fn->packed_slots + fn->view_list_slots + fn->unique_packed_slots + fn->header_list_slots + fn->nested_list_slots++);
        fn->storage[j].zero_offset = !fn->storage[j].offset;
    }
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        if (!native_table_owns_text(fn->storage[j]) || fn->storage[j].borrowed_list) continue;
        fn->storage[j].offset = (unsigned)packed_slot_offset(fn->full_slots, fn->whole_slots,
            fn->packed_slots + fn->view_list_slots + fn->unique_packed_slots + fn->header_list_slots + fn->nested_list_slots + fn->owned_text_table_slots++);
        fn->storage[j].zero_offset = !fn->storage[j].offset;
    }
    unsigned typed_words = fn->whole_slots + 2 * (fn->packed_slots + fn->view_list_slots + fn->unique_packed_slots +
                                                fn->header_list_slots + fn->nested_list_slots + fn->owned_text_table_slots);
    for (int j = fn->typed_text_take_arguments ? 1 : fn->arguments + 1; j < fn->slots; ++j) {
        if (fn->storage[j].text_home != TEXT_HOME_OWNED || !fn->storage[j].unique_owner) continue;
        fn->storage[j].offset = (unsigned)whole_slot_offset(fn->full_slots, typed_words + fn->unique_whole_slots++);
        fn->storage[j].zero_offset = !fn->storage[j].offset;
    }
    typed_words += fn->unique_whole_slots;
    fn->typed_text_borrowed = !program->coverage && typed_text_leaf(fn);
    for (int j = fn->typed_arguments ? 1 : fn->arguments + 1; j < fn->slots; ++j) {
        if ((fn->storage[j].text_home != TEXT_HOME_STATIC && fn->storage[j].text_home != TEXT_HOME_BORROWED_HEADER) ||
            ranges[j].packet_home ||
            (fn->typed_text_borrowed && j <= fn->arguments && typed_text_argument(fn, j - 1))) continue;
        fn->storage[j].offset = (unsigned)whole_slot_offset(fn->full_slots, typed_words + fn->static_text_slots++);
        fn->storage[j].zero_offset = !fn->storage[j].offset;
    }
    unsigned size_bytes = (unsigned)whole_slot_offset(fn->full_slots, typed_words + fn->static_text_slots);
    for (int j = 1; j < fn->slots; ++j) {
        bool header_alias = static_header_list_alias(fn->storage[j]);
        if (typed_table_argument(fn, j - 1) && j <= fn->arguments) {
            if (!native_table_home(fn->storage[j]) || !fn->storage[j].borrowed_list || fn->storage[j].table_anchor)
                fatal("table parameter escaped its proven native borrow");
            fn->storage[j].offset = size_bytes;
            fn->storage[j].zero_offset = !size_bytes;
            size_bytes += sizeof(uint64_t);
            ++fn->borrowed_span_words;
            continue;
        }
        if ((native_table_home(fn->storage[j]) && fn->storage[j].borrowed_list) || header_alias) {
            unsigned anchor = fn->storage[j].table_anchor;
            if (!anchor || anchor >= (unsigned)fn->slots) fatal("invalid static collection loan anchor");
            Storage owner = fn->storage[anchor];
            if (header_alias ? !owner.header_list_home || !owner.header_list_static || owner.header_list_alias :
                              !native_table_home(owner) ||
                              (!owner.unique_owner && !typed_table_argument(fn, (int)anchor - 1)))
                fatal("invalid static collection loan owner");
            fn->storage[j].offset = fn->storage[anchor].offset;
            fn->storage[j].zero_offset = fn->storage[anchor].zero_offset;
            continue;
        }
        if ((!fn->storage[j].borrowed_list && fn->storage[j].text_home != TEXT_HOME_SPAN &&
             !(fn->storage[j].view_list_home && fn->storage[j].view_list_alias) && !fn->storage[j].header_list_alias) || ranges[j].packet_home ||
            ((ranges[j].list_projection || ranges[j].text_projection) && ranges[j].span_target)) continue;
        fn->storage[j].offset = size_bytes;
        fn->storage[j].zero_offset = !size_bytes;
        unsigned words = borrowed_fixed_count(fn->storage[j]) ? 1 : 2;
        size_bytes += words * sizeof(uint64_t);
        fn->borrowed_span_words += words;
    }
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        if (!ranges[j].packet_home || !ranges[j].available) continue;
        int count = ranges[j].available;
        for (int k = 0; k < count; ++k) {
            Storage *slot = fn->storage + j + k;
            slot->offset = size_bytes;
            slot->zero_offset = !size_bytes;
            size_bytes += ((slot->borrowed_list && !borrowed_fixed_count(*slot)) || slot->text_home == TEXT_HOME_SPAN ? 2 : 1) * sizeof(uint64_t);
        }
        j += count - 1;
    }
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        if ((!ranges[j].list_projection && !ranges[j].text_projection) || !ranges[j].span_target) continue;
        Storage *slot = &fn->storage[j], *target = &fn->storage[ranges[j].span_target];
        if (slot->length_reg || target->length_reg ||
            (ranges[j].text_projection ? slot->text_home != TEXT_HOME_SPAN || target->text_home != TEXT_HOME_SPAN :
                                        !slot->borrowed_list || !target->borrowed_list ||
                                        borrowed_fixed_count(*slot) != borrowed_fixed_count(*target)))
            fatal("invalid borrowed packet projection");
        slot->offset = target->offset;
        slot->zero_offset = target->zero_offset;
    }
    for (int j = fn->typed_arguments ? 1 : fn->arguments + 1; j < fn->slots; ++j) {
        if (ranges[j].packet_home || fn->storage[j].text_home || compact_list_storage(&fn->storage[j]) || fn->storage[j].view_list_home || fn->storage[j].header_list_home) continue;
        if (ranges[j].compact_word) {
            if (fn->storage[j].reg) fatal("register allocated for packed slice bounds");
            fn->storage[j].offset = size_bytes;
            fn->storage[j].zero_offset = !size_bytes;
            size_bytes += (ranges[j].native_words ? ranges[j].native_words : 1) * sizeof(uint64_t);
        } else if (fn->storage[j].vector && !fn->storage[j].vector_reg) {
            fn->storage[j].offset = size_bytes;
            fn->storage[j].zero_offset = !size_bytes;
            size_bytes += vector_bytes(ranges[j].vector);
        } else if (!ranges[j].pinned && !fn->storage[j].reg && !fn->storage[j].memory_operand &&
                   (ranges[j].group ? !fn->storage[ranges[j].group].vector : ranges[j].first != 0)) {
            fn->storage[j].offset = size_bytes;
            fn->storage[j].zero_offset = !size_bytes;
            size_bytes += 8;
        }
    }
    fn->frame_bytes = (size_bytes + 15) & ~15u;
    fn->outcome_tag_offset = fn->outcome_payload_offset = 0;
    if (typed_outcome_frame(fn)) {
        OutcomePayload failure = {0, 1};
        for (size_t j = 0; j < fn->outcome_active.count; ++j) {
            Type type = fn->outcome_active.items[j].payload;
            if (!type) continue;
            OutcomePayload payload = native_outcome_payload_layout(type);
            if (payload.bytes > MAX_STACK || payload.alignment > 16 ||
                !outcome_payload_union(&failure, payload))
                error(fn->function->name, "typed outcome payload exceeds the native frame limit");
        }
        OutcomeLayout layout;
        OutcomePayload success = fn->outcome_register ? native_outcome_payload_layout(fn->result) : (OutcomePayload){0, 1};
        if (!outcome_layout(success, failure, ERROR | PANIC, false, &layout) ||
            layout.bytes > MAX_STACK || fn->frame_bytes > MAX_STACK - layout.bytes)
            error(fn->function->name, "typed outcome payload exceeds the native frame limit");
        unsigned reserved;
        if (!outcome_register_scratch(layout, &reserved) || reserved > MAX_STACK - fn->frame_bytes)
            error(fn->function->name, "typed outcome scratch exceeds the native frame limit");
        fn->outcome_tag_offset = fn->frame_bytes;
        if (fn->diagnostic_stride && !program->has_owned_native_outcomes) fn->frame_bytes += 16;
        else {
            fn->outcome_payload_offset = fn->frame_bytes + layout.payload_offset;
            fn->frame_bytes += reserved;
        }
    }
    if (fn->diagnostic_stride) {
        unsigned raw = 0;
        for (size_t j = 0; j < fn->outcome_active.count; ++j) {
            if (!fn->outcome_active.items[j].payload) continue;
            unsigned bytes = native_outcome_payload_layout(fn->outcome_active.items[j].payload).bytes;
            if (bytes > raw) raw = bytes;
        }
        size_t stride = fn->diagnostic_stride;
        size_t offset = (fn->frame_bytes + 15u) & ~(size_t)15u;
        if (stride > MAX_STACK / 2 || offset > MAX_STACK - 2 * stride ||
            offset + 2 * stride > MAX_STACK - 4 * WHOLE_SLOT_SIZE)
            error(fn->function->name, "typed diagnostic exceeds the native frame limit");
        fn->diagnostic_raw_bytes = raw;
        fn->diagnostic_offset = (unsigned)offset;
        if (typed_outcome_frame(fn) && !program->has_owned_native_outcomes)
            fn->outcome_payload_offset = (unsigned)offset + sizeof(NativeDiagnosticPacket);
        fn->diagnostic_target_offset = (unsigned)(offset + 2 * stride);
        fn->frame_bytes = (unsigned)(offset + 2 * stride + 4 * WHOLE_SLOT_SIZE);
    }
    for (Resource *r = fn->resources; r; r = r->next) {
        unsigned stride = r->record->worker ? r->diagnostic_stride : r->cleanup ? r->cleanup->diagnostic_result_stride : 0;
        if (!stride) continue;
        unsigned end;
        if (!native_cleanup_frame_layout(fn->frame_bytes, stride, &r->diagnostic_offset, &end))
            error(r->name, "typed cleanup diagnostic exceeds the native frame limit");
        r->diagnostic_stride = stride;
        fn->frame_bytes = end;
    }
    if (program->has_native_task_outcomes)
        for (Instruction *op = fn->first; op; op = op->next) {
            if ((op->op != SCHED_OPEN && op->op != GROUP_ENTER) || !op->group->diagnostic_stride) continue;
            size_t bytes = 4 * (size_t)op->group->diagnostic_stride +
                           (op->op == GROUP_ENTER ? 3 * WHOLE_SLOT_SIZE : sim_threads(fn) ? 2 * WHOLE_SLOT_SIZE : 0);
            size_t offset = (fn->frame_bytes + 15u) & ~(size_t)15u;
            if (bytes > MAX_STACK || offset > MAX_STACK - bytes)
                error(op->token, "typed scheduler diagnostics exceed the native frame limit");
            op->group->diagnostic_offset = (unsigned)offset;
            fn->frame_bytes = (unsigned)(offset + bytes);
        }
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op != TEXT_FORMAT || !(op->imm >> 16)) continue;
        size_t n = (op->imm >> 16) * 16;
        if (n > MAX_STACK || fn->frame_bytes > MAX_STACK - n)
            error(op->token, "fixed interpolation exceeds the stack limit");
        op->scratch = fn->frame_bytes;
        fn->frame_bytes += (unsigned)n;
    }
    if (uses_pin(fn, PIN_STATE) || uses_pin(fn, PIN_RESULT)) {
        if (fn->frame_bytes > MAX_STACK - 16)
            error(fn->function->name, "register bindings exceed the stack limit");
        fn->frame_bytes += 16;
    }
    outgoing_frames(fn);
}
