#include "arguments.h"

typedef struct Escapes {
    bool *returned;
    bool ready;
    bool captured[];
} Escapes;

typedef struct Origin {
    int source;
    struct Origin *next;
} Origin;

typedef struct {
    Origin **origins;
    bool *captured;
    int *work;
    int count, slots, edges, receiver;
    bool repeated;
} Capture;

static void escape(Capture *g, int slot, int width) {
    if (!slot || !width) return;
    if (slot < 1 || slot > g->slots - width) fatal("invalid capture range");
    for (int j = slot; j < slot + width; ++j) {
        if (g->captured[j]) continue;
        g->captured[j] = true;
        g->work[g->count++] = j;
    }
}

static bool alias(Capture *g, int dst, int src, int width) {
    if (dst < 1 || src < 1 || dst > g->slots - width || src > g->slots - width)
        fatal("invalid capture alias");
    if (width > MAX_TOKENS - g->edges) return false;
    g->edges += width;
    Origin *items = allocate((size_t)width * sizeof(*items));
    for (int j = 0; j < width; ++j) {
        Origin **head = g->origins + dst + j;
        items[j] = (Origin){src + j, *head};
        *head = items + j;
    }
    return true;
}

static void escape_cells(Capture *g, int slot, int width, const uint32_t *sizes) {
    if (!sizes) escape(g, slot, width);
    else for (int j = 0; j < width; ++j)
        if (!sizes[j]) escape(g, slot + j, 1);
}

static const bool *captured(Instance *fn, int depth);

static bool observe(Capture *g, Instruction *op, int depth) {
    switch (op->op) {
    case COPY:
        if (!op->a && op->imm == UNION_SLOT) break;
        if (!sequence(op->imm) && !record(op->imm) && op->imm != UNION_SLOT) break;
        if (g->repeated && op->a > op->dst) escape(g, op->a, value_slots(op->imm));
        return alias(g, op->dst, op->a, value_slots(op->imm));
    case VIEW: case TEXT_REPEAT: return alias(g, op->dst, op->a, 1);
    case FAIL: {
        Type payload=typed_outcome_payload(op);
        escape(g, op->a, payload ? value_slots(payload) : 1);
        break;
    }
    case STRING_OP:
        switch (op->imm & 255) {
        case STRIP: case RSTRIP: case LSTRIP: case VALIDATE: return alias(g, op->dst, op->a, 1);
        case SPLIT: case LINES: escape(g, op->a, 1); break;
        case UPPER: case LOWER: case TEXT_REVERSED: case STARTS: case ENDS: case JOIN: case REPLACE: break;
        default: return false;
        }
        break;
    case ARRAY_STORAGE: case COV_MATCH: case COV_SAMPLE: case TRIAL: case TIME_SLOT: case UNIT_SCALE:
    case PAR_FOR: case PAR_STORE: case PAR_UNIQUE: break;
    case POINTER_ADDRESS: case POINTER_OFFSET: case POINTER_LOAD: case POINTER_STORE:
    case OPEN_NODES: case CLOSE_NODES: case NODE_NEW: case NODE_FREE:
    case POOL_NEW: case ARENA_RESET:
    case NODE_READ_VALUE:
    case NODE_LOAD: case NODE_STORE: case NODE_LINK:
    case POINTER_VIEW: case POINTER_GET: case POINTER_SET: case POINTER_EQUAL:
    case ATOMIC_ADDRESS: case ATOMIC_OP: case SCHED_OPEN: case SCHED_CLOSE: case TASK_AWAIT: break;
    case NODE_WRITE_VALUE: escape(g, op->b, 1); break;
    case TASK_SPAWN: case THREAD_START: escape(g, op->a, call_inputs(op)); break;
    case THREAD_AVAILABLE: case THREAD_JOIN: case GROUP_ENTER: case GROUP_ADD: case GROUP_EXIT:
    case SAVE_DUTIES: case UNWIND_DUTIES: break;
    case INVOKE: {
        const bool *inputs = op->dispatch || op->tail ? NULL : captured(op->callee, depth + 1);
        const bool *returned = inputs ? op->callee->escapes->returned : NULL;
        int first = 0;
        for (int j = 0; j < op->callee->arguments; ++j) {
            if (returned && returned[j + 1]) {
                if (!first) {
                    int width = value_slots(op->callee->args[0]);
                    first = op->dst + op->callee->results - width;
                    for (int k = 1; k < width; ++k)
                        if (!alias(g, first + k, first, 1)) return false;
                }
                if (!alias(g, first, op->a + j, 1)) return false;
            } else if (!inputs || inputs[j + 1]) escape(g, op->a + j, 1);
        }
        break;
    }
    case FINISH:
        if (op->a) escape(g, op->a, value_slots(op->imm) - g->receiver);
        break;
    case ACQUIRE: case BORROW_VIEW:
        if (op->a) escape(g, op->a, value_slots(op->imm));
        break;
    case APPEND: case SET: case INSERT: case TABLE_PUT: case TABLE_REPLACE:
        escape(g, op->a, 1);
        escape(g, op->b, 1);
        break;
    case ROW_APPEND: case ROW_SET: case ROW_INSERT:
        escape_cells(g, op->a, row_slots(op, 1), row_inline_sizes(op));
        break;
    case ROW_GET: {
        const uint32_t *sizes = row_inline_sizes(op);
        if (!sizes) break;
        int width = row_slots(op, 0);
        for (int j = 0; j < width; ++j)
            if (sizes[j] && !alias(g, op->dst + j, op->a, 1)) return false;
        break;
    }
    case DB_WRITE: escape(g, op->b, (int)op->imm); break;
    case STACK_ARGS: {
        int offset = op->a;
        for (unsigned j = 0; j < stack_count(op->imm); ++j) {
            int width = stack_width(op, j);
            if (!(op->spreads & (UINT64_C(1) << j)))
                escape_cells(g, offset, width, op->contract ? op->contract->inline_sizes : NULL);
            offset += width;
        }
        break;
    }
    case CONSTANT: case TEXT: case DROP: case CONVERT: case MATH: case COMPARE: case CONCAT: case FORMAT:
    case TEXT_EXTEND: case TEXT_JOIN: case TEXT_FORMAT: case TEXT16: case TRANSCODE:
    case PRINT: case DISPLAY: case NEW_LIST: case GET: case PREFETCH: case LENGTH: case REVERSE:
    case SORT: case POP: case IF_REASON: case FIND: case CLONE: case CATCH: case JUMP:
    case IF_FALSE: case IF_TRUE: case IF_TAG: case IF_COMPARE: case INTRINSIC: case POWER_MOD:
    case PROPAGATE: case LABEL: case COUNT: case EXTEND: case INPUT: case INPUT_INT: case REMOVE:
    case REDUCE: case SUBSTRING: case PARSE_INT: case RANDOM_VALUE: case ENTER_SCOPE: case EXIT_SCOPE:
    case CHARGE_WORK: case ITER_BEGIN: case ITER_END: case ITER_LOAD: case ITER_NEXT: case CHECK_SCOPE:
    case CPU_VALUE: case CPU_HERE: case IF_CPU: case VECTOR_BUILD: case VECTOR_SPLAT: case VECTOR_MATH:
    case VECTOR_COMPARE: case VECTOR_SELECT: case VECTOR_REDUCE: case VECTOR_SQRT: case VECTOR_FMA:
    case PIN: case UNPIN: case CHECK_INDEX: case TABLE_NEW: case TABLE_GET: case TABLE_REMOVE:
    case TABLE_CLEAR: case TABLE_STEP: case TABLE_READ: case TABLE_COLLECT: case TABLE_UPDATE:
    case TABLE_COMBINE: case TABLE_EQUAL: case OPEN_VIEW: case VIEW_LIST: case VIEW_AT: case ROW_NEW:
    case ROW_CLEAR: case ROW_CLONE: case ROW_ORDER: case ROW_EXTEND: case ROW_REMOVE:
    case ROW_REVERSE: case ROW_SORT: case CONSUME: case KEEP_ALIVE: case READ_BINDING: case WRITE_BINDING:
    case MUTATE_BINDING: case MOVE_BINDING: case END_BINDING: case PROOF_SITE: case PROOF_OLD:
        break;
    default: return false;
    }
    return true;
}

static void propagate(Capture *g) {
    while (g->count) {
        int slot = g->work[--g->count];
        for (Origin *edge = g->origins[slot]; edge; edge = edge->next) escape(g, edge->source, 1);
    }
}

static const bool *captured(Instance *fn, int depth) {
    if (!fn || (!fn->arguments && !fn->arrays) || depth > MAX_DEPTH) return NULL;
    if (fn->escapes) return fn->escapes->ready ? fn->escapes->captured : NULL;
    int count = fn->arrays ? fn->slots : fn->arguments + 1;
    size_t bytes = sizeof(*fn->escapes) + (size_t)count * sizeof(bool);
    Escapes *result = fn->escapes = allocate(bytes);
    Capture g = {.slots = fn->slots, .repeated = fn->repeated_arrays};
    if (fn->receiver_result && fn->receiver_result != NEVER) g.receiver = value_slots(fn->args[0]);
    g.origins = allocate((size_t)g.slots * sizeof(Origin *));
    g.captured = allocate((size_t)g.slots * sizeof(bool));
    g.work = allocate((size_t)g.slots * sizeof(int));
    for (Instruction *op = fn->first; op; op = op->next)
        if (!observe(&g, op, depth)) return NULL;
    propagate(&g);
    if (g.receiver) {
        int offset = fn->results - g.receiver;
        result->returned = allocate((size_t)(fn->arguments + 1) * sizeof(bool));
        for (int j = 1; j <= fn->arguments; ++j) result->returned[j] = !g.captured[j];
        for (Instruction *op = fn->first; op; op = op->next)
            if (op->op == FINISH) escape(&g, op->a + offset, g.receiver);
        propagate(&g);
        for (int j = 1; j <= fn->arguments; ++j) result->returned[j] &= g.captured[j];
    }
    for (int j = 1; j < count; ++j) result->captured[j] = g.captured[j];
    result->ready = true;
    return result->captured;
}

static bool needs_owner(Instruction *call) {
    if (!call || call->op != INVOKE || call->dispatch) return true;
    Instance *fn = call->callee;
    const bool *inputs = captured(fn, 0);
    if (!inputs || !fn->function->rest) return true;
    int start = 1;
    for (int j = 0; j < fn->function->rest - 1; ++j) start += value_slots(fn->args[j]);
    return inputs[start];
}

static Instruction *insert(Instruction *after, Opcode op, Type type) {
    Instruction *i = allocate(sizeof(*i));
    i->op = op;
    i->token = after->token;
    i->profile = after->profile;
    i->imm = type;
    i->next = after->next;
    after->next = i;
    return i;
}

static void mutable_parameters(Program *program, Instance *fn) {
    Function *f = fn->function;
    int first = 0;
    while (first < f->count && !f->params[first].shape) ++first;
    if (first == f->count) return;
    bool *writes = allocate((size_t)(fn->arguments + 1) * sizeof(*writes));
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == MUTATE_BINDING && op->dst <= fn->arguments) writes[op->dst] = true;
    size_t limit = f->stack && f->stack_limit < MAX_STACK ? f->stack_limit : MAX_STACK;
    size_t occupied = FRAME_RESERVE + (size_t)fn->slots * SLOT_SIZE;
    Instruction **head = &fn->first;
    int slot = 1;
    for (int j = 0; j < f->count; slot += value_slots(fn->args[j++])) {
        if (!f->params[j].shape || !writes[slot]) continue;
        const bool *escapes = captured(fn, 0);
        if (!escapes || escapes[slot]) continue;
        Type type = fn->args[j];
        uint32_t shape = parameter_shape(fn, j);
        Token *site = f->params[j].name;
        Record *row = row_record(type);
        Check context = {.program = program, .instance = fn, .profile = fn->profile};
        char *layout = row ? row_layout_data(&context, site, row, ROW_DEFAULT) : NULL;
        size_t bytes = array_payload((const RowLayout *)layout, type, shape);
        if (bytes > limit || occupied + ALLOCATION_ALIGNMENT + bytes > limit) continue;
        occupied += ALLOCATION_ALIGNMENT + ((bytes + 15) & ~(size_t)15);
        unsigned mode = string(type) ? ARRAY_TEXT : ARRAY_COPY;
        Instruction *copy = allocate(sizeof(*copy));
        *copy = (Instruction){.token = site, .op = ARRAY_STORAGE, .profile = fn->profile, .dst = slot, .a = slot,
                              .imm = array_info(type, shape, mode, row), .contract = row, .pack_layout = layout,
                              .next = *head};
        *head = copy;
        head = &copy->next;
        fn->arrays = true;
    }
}

/* A scalar or whole-header list range in a flat nominal failure must be independent
 * before it leaves the frame. Record allocation effects before flow and
 * the physical ABI are finalized; the later native owner proof checks
 * all definitions, callers and uses. */
static void escaping_outcome_ranges(Instance *fn) {
    bool ranges=fn->has_scalar_slices || fn->has_row_slices;
    for (Instruction *op=fn->first;op && !ranges;op=op->next)
        ranges=op->op==VIEW && native_header_list_type(instruction_type(op->imm));
    if (!ranges) return;
    bool any=false;
    for (Instruction *op=fn->first;op && !any;op=op->next) {
        Type type=op->op==FAIL ? typed_outcome_payload(op) : UNKNOWN;
        if (!type) continue;
        Record *r=record(type);
        for (int j=0;j<r->slots;++j) any |= native_outcome_scalar_list(r->flat[j]) || native_header_list_type(r->flat[j]) || native_outcome_row_list(r->flat[j]);
    }
    if (!any) return;
    Capture g={.slots=fn->slots};
    g.origins=allocate((size_t)g.slots*sizeof(*g.origins));
    g.captured=allocate((size_t)g.slots*sizeof(*g.captured));
    g.work=allocate((size_t)g.slots*sizeof(*g.work));
    for (Instruction *op=fn->first;op;op=op->next) {
        if (op->op==COPY && (native_outcome_scalar_list((Type)op->imm) || native_header_list_type((Type)op->imm) ||
             native_outcome_row_list((Type)op->imm)) &&
            !op->b && !op->c) {
            if (!alias(&g,op->dst,op->a,1)) unsupported(op->token,"typed outcome slice origin graph exceeds proof budget");
        }
        Type type=op->op==FAIL ? typed_outcome_payload(op) : UNKNOWN;
        if (!type) continue;
        Record *r=record(type);
        for (int j=0;j<r->slots;++j)
            if (native_outcome_scalar_list(r->flat[j]) || native_header_list_type(r->flat[j]) ||
                native_outcome_row_list(r->flat[j])) escape(&g,op->a+j,1);
    }
    propagate(&g);
    for (Instruction *op=fn->first;op;op=op->next)
        if (op->op==VIEW && !op->contract && g.captured[op->dst] &&
            (native_outcome_scalar_list(instruction_type(op->imm)) || native_header_list_type(instruction_type(op->imm)) ||
             instruction_type(op->imm)==LIST)) {
            if (native_header_list_type(instruction_type(op->imm))) op->native_header_slice_result=UINT8_MAX;
            else if (instruction_type(op->imm)==LIST) op->native_outcome_row_slice=true;
            else op->native_outcome_list_owner=true;
            op->reasons |= 1u << E_MEMORY;
            fn->reason_mask |= op->reasons & ~op->handled;
        }
}

void resolve_stack_arguments(Program *program) {
    if (program->arch==ARCH_AMD64 && program->has_native_managed_outcomes)
        for (Instance *fn=program->instances;fn;fn=fn->next) escaping_outcome_ranges(fn);
    for (Instance *fn = program->instances; fn; fn = fn->next) {
        for (StackUse *use = fn->stack_args; use; use = use->next) {
            Instruction *pack = use->pack, *last = use->call;
            if (pack->op == ARRAY_STORAGE) {
                const bool *escapes = captured(fn, 0);
                if (escapes && !escapes[pack->dst]) continue;
                pack->imm |= PACK_OWNED;
                pack->handled = use->handled;
                pack->target = use->target;
                pack->reasons |= 1u << E_MEMORY;
                fn->reason_mask |= pack->reasons & ~pack->handled;
                continue;
            }
            Type type = stack_type(pack);
            if (needs_owner(last)) {
                pack->imm |= PACK_OWNED;
                last = pack->contract ? insert(pack, ROW_CLONE, 0) : insert(pack, CLONE, type);
                last->contract = pack->contract;
                last->dst = last->a = pack->dst;
                last->handled = use->handled;
                last->target = use->target;
                last->reasons = 1u << E_MEMORY;
                fn->reason_mask |= last->reasons & ~last->handled;
            }
            if (pack->contract ? !((RowLayout *)pack->pack_layout)->managed : !sequence(element(type))) continue;
            int offset = pack->a;
            for (unsigned j = 0; j < stack_count(pack->imm); ++j) {
                Type input = pack->spreads & (UINT64_C(1) << j) ? type : element(type);
                last = insert(last, KEEP_ALIVE, input);
                last->a = offset;
                offset += stack_width(pack, j);
            }
            if (!last->next) fn->last = last;
        }
        mutable_parameters(program, fn);
    }
}
