#include "pipeline.h"
#include "native_outcome.h"
#include "native_pins.h"
#include "coverage.h"
#include "instruction_slots.h"

enum { MAX_EXPANSION = 131072, MAX_ENTRY_LANES = 16 };

typedef struct ExpandedSlots {
    const Instance *source;
    int first, count, offset;
    struct ExpandedSlots *next;
} ExpandedSlots;

typedef struct ExpandedResource {
    const Resource *source;
    Resource *copy;
    struct ExpandedResource *next;
} ExpandedResource;

typedef struct ExpandedGroup {
    const ThreadGroup *source;
    ThreadGroup *copy;
    int slot;
    struct ExpandedGroup *next;
} ExpandedGroup;

typedef struct {
    Lowering *output;
    CoverPlan *coverage;
    ExpandedSlots *slots;
    ExpandedResource *resources;
    ExpandedGroup *groups;
    unsigned work, depth;
    bool pins, owner_transfers;
    int checkpoints[MAX_DEPTH + 1];
} Expansion;

typedef struct Invocation {
    struct Invocation *parent;
    Expansion *expansion;
    Instance *source;
    Instruction **code;
    int *managed;
    int arguments, offset, destination, checkpoint, moved_result;
    Label *success, *failure, *resume, *repeat;
    bool inactive;
} Invocation;

typedef struct {
    int slot;
    unsigned stride;
} Cursor;

typedef struct Region {
    struct Region *parent;
    Label **labels;
    size_t first, past, skip;
    int first_slot, past_slot, offset;
    int condition;
    bool truth;
    int cursor, staged;
    unsigned displacement, step;
} Region;

static void charge(Expansion *e, Token *site, size_t cost) {
    if (cost > MAX_EXPANSION - e->work)
        error(site, "native expansion limit exceeded");
    e->work += (unsigned)cost;
}

static int reserve(Expansion *e, Token *site, int count) {
    Instance *body = &e->output->body;
    if (count > MAX_SLOTS - body->slots)
        error(site, "native expansion exceeds the frame slot limit");
    int first = body->slots;
    body->slots += count;
    return first;
}

static void remember_slot_modes(Expansion *e, const Instance *source, int first, int count, int offset) {
    if (!source->outcome_text_slots && !source->outcome_list_slots && !source->outcome_header_slots &&
        !source->header_argument_slots && !source->row_header_borrows &&
        !source->worker_owned_text_slots) return;
    if (first < 0 || count < 0 || first + count > source->slots || first + offset < 0 ||
        first + offset + count > e->output->body.slots) fatal("invalid expanded native slot modes");
    ExpandedSlots *map = allocate(sizeof(*map));
    *map = (ExpandedSlots){source, first, count, offset, e->slots};
    e->slots = map;
}

static void apply_slot_modes(Expansion *e) {
    Instance *body = &e->output->body;
    for (ExpandedSlots *map = e->slots; map; map = map->next) {
#define COPY_MODES(field, type) do { \
        if (map->source->field) { \
            if (!body->field) body->field = allocate((size_t)body->slots * sizeof(type)); \
            memcpy(body->field + map->first + map->offset, map->source->field + map->first, \
                   (size_t)map->count * sizeof(type)); \
        } \
    } while (0)
        COPY_MODES(outcome_text_slots, uint8_t);
        COPY_MODES(outcome_list_slots, uint8_t);
        COPY_MODES(outcome_header_slots, uint8_t);
        COPY_MODES(header_argument_slots, bool);
        COPY_MODES(row_header_borrows, bool);
        COPY_MODES(worker_owned_text_slots, bool);
        COPY_MODES(worker_borrowed_text_slots, bool);
#undef COPY_MODES
    }
}

static int remap_slot(Invocation *call, Region *region, int slot) {
    if (!slot) return 0;
    for (Region *r = region; r; r = r->parent)
        if (slot >= r->first_slot && slot < r->past_slot) return slot + r->offset;
    if (call->arguments && slot <= call->source->arguments) return call->arguments + slot - 1;
    return call->offset + slot;
}

static Resource *remap_resource(Invocation *call, Region *region, Resource *source) {
    if (!source || (!source->diagnostic_stride && (!source->cleanup || !source->cleanup->diagnostic_result_stride)))
        return source;
    Expansion *e = call->expansion;
    int slot = remap_slot(call, region, source->slot);
    for (ExpandedResource *r = e->resources; r; r = r->next)
        if (r->source == source && r->copy->slot == slot) return r->copy;
    Resource *copy = allocate(sizeof(*copy));
    *copy = *source;
    copy->slot = slot;
    copy->flag = remap_slot(call, region, source->flag);
    copy->diagnostic_offset = 0;
    copy->next = e->output->body.resources;
    e->output->body.resources = copy;
    ExpandedResource *map = allocate(sizeof(*map));
    *map = (ExpandedResource){source, copy, e->resources};
    e->resources = map;
    return copy;
}

static ThreadGroup *remap_group(Invocation *call, Instruction *op, const Instruction *copy) {
    ThreadGroup *source = op->group;
    if (!source || !source->diagnostic_stride) return source;
    int slot = op->op == UNWIND_DUTIES ? copy->a : copy->dst;
    Expansion *e = call->expansion;
    for (ExpandedGroup *g = e->groups; g; g = g->next)
        if (g->source == source && g->slot == slot) return g->copy;
    ThreadGroup *group = allocate(sizeof(*group));
    *group = *source;
    group->diagnostic_offset = 0;
    ExpandedGroup *map = allocate(sizeof(*map));
    *map = (ExpandedGroup){source, group, slot, e->groups};
    e->groups = map;
    return group;
}

static Label *remap_label(Region *region, Label *source) {
    size_t pc = source->position;
    for (Region *r = region; r; r = r->parent) {
        if (pc < r->first || pc >= r->past) continue;
        Label **entry = r->labels + (pc - r->first);
        if (!*entry) {
            *entry = allocate(sizeof(Label));
            (*entry)->alignment = source->alignment;
            (*entry)->detached = source->detached;
            (*entry)->resume = source->resume;
        }
        return *entry;
    }
    fatal("branch outside native lowering region");
}

static Label *failure(Invocation *call) {
    if (!call->parent || (!call->managed && !call->checkpoint)) return call->resume;
    if (!call->failure) call->failure = allocate(sizeof(Label));
    return call->failure;
}

static Instruction *append_op(Invocation *call, Instruction op) {
    Expansion *e = call->expansion;
    charge(e, op.token, 1);
    Instance *body = &e->output->body;
    Instruction *next = allocate(sizeof(Instruction));
    *next = op;
    next->next = NULL;
    next->inactive |= call->inactive;
    if (op.op == PIN) e->pins = true;
    if (op.op == ARRAY_STORAGE) body->arrays = true;
    if (body->last) body->last->next = next;
    else body->first = next;
    body->last = next;
    ++e->output->count;
    return next;
}

static Instruction *insert(Invocation *call, Instruction *site, Opcode code, Label *label) {
    return append_op(call, (Instruction){.op = code, .token = site->token, .profile = site->profile,
                                         .encoding = site->encoding, .inactive = site->inactive, .target = label});
}

static void transfer(Invocation *call, Instruction *site, Type type, int dst, int src) {
    Record *r = vector_type(type) ? NULL : record(type);
    int count = r ? value_slots(type) : 1;
    for (int j = 0; j < count; ++j) {
        Instruction *copy = insert(call, site, COPY, NULL);
        copy->dst = dst + j;
        copy->a = src + j;
        copy->imm = r ? r->flat[j] : type;
    }
}

static void release_slots(Invocation *call, Instruction *site, bool success) {
    if (!call->managed) return;
    for (int j = 1; j < call->source->slots; ++j)
        if (call->managed[j] && (!success || j!=call->moved_result))
            insert(call, site, DROP, NULL)->dst = remap_slot(call, NULL, j);
}

static void expand_region(Invocation *call, Region *region);

static void expand_body(Invocation *call, Instruction *site) {
    Expansion *e = call->expansion;
    Instance *source = call->source;
    size_t count = 0;
    for (Instruction *i = source->first; i; i = i->next) ++count;
    charge(e, site->token, count);
    call->code = allocate(sizeof(*call->code) * (count + 1));
    size_t pc = 0;
    for (Instruction *i = source->first; i; i = i->next) {
        if (call->parent && !call->checkpoint &&
            (i->op == ENTER_SCOPE || i->op == OPEN_NODES || i->op == ACQUIRE || i->op == SCHED_OPEN)) {
            int *slot = &e->checkpoints[e->depth];
            if (!*slot) *slot = reserve(e, site->token, 1);
            call->checkpoint = *slot;
            insert(call, site, SAVE_DUTIES, NULL)->dst = *slot;
        }
        call->code[++pc] = i;
    }
    Region all = {.first = 1, .past = count + 1, .labels = allocate(count * sizeof(Label *))};
    if (source->tail_loop) {
        call->repeat = allocate(sizeof(Label));
        insert(call, site, LABEL, call->repeat);
    }
    expand_region(call, &all);
}

/* Inline outcomes belong to the containing machine frame. Preserve
 * inner handled alternatives in that frame's private tag row, without
 * adding them to the function's public failure signature. */
static void inline_outcome_row(Instance *body, const Instance *source) {
    for (size_t j = 0; j < source->outcome_active.count; ++j) {
        OutcomeAlternative item = source->outcome_active.items[j];
        uint16_t tag;
        if (outcome_row_tag(body->outcome_active, item, &tag)) continue;
        if (outcome_row_family_count(body->outcome_active, item.family) >= OUTCOME_LIMIT)
            error(source->function->name, "too many native inline outcome alternatives");
        OutcomeRow *row = &body->outcome_active;
        OutcomeAlternative *items = allocate((row->count + 1) * sizeof(*items));
        if (row->count) memcpy(items, row->items, row->count * sizeof(*items));
        items[row->count] = item;
        *row = (OutcomeRow){items, row->count + 1};
    }
    if (source->diagnostic_stride > body->diagnostic_stride)
        body->diagnostic_stride = source->diagnostic_stride;
    if (body->diagnostic_stride) for (size_t j = 0; j < body->outcome_active.count; ++j) {
        if (!body->outcome_active.items[j].payload) continue;
        size_t n = native_diagnostic_bytes(native_outcome_payload_layout(body->outcome_active.items[j].payload).bytes);
        n = (n + 15) & ~(size_t)15;
        if (n > body->diagnostic_stride) body->diagnostic_stride = (unsigned)n;
    }
}

static bool inline_owned_packet_type(Type type) {
    Type item = element(type);
    return (string(type) && !text_view_type(type)) ||
           ((type & LIST) && list_depth(type) == 1 &&
            (integer(item) || floating(item) || unqualified(item) == BOOL));
}

static uint64_t inline_dead_argument(Instruction *call, Instruction *drop) {
    int index = drop->dst - call->a;
    if (index < 0 || index >= 64 || index >= call->callee->arguments ||
        drop->profile != call->profile || drop->target || drop->reasons ||
        drop->resource || drop->pins || drop->inactive ||
        (drop->dst >= call->dst && drop->dst - call->dst < instruction_output_slots(call)))
        return 0;
    return UINT64_C(1) << index;
}

static uint64_t expand_call(Invocation *outer, Instruction *op, uint64_t dead_arguments) {
    Expansion *e = outer->expansion;
    Instance *callee = op->callee;
    if (op->dispatch) error(op->token, "cannot inline a dynamically dispatched call");
    inline_outcome_row(&e->output->body, callee);
    for (Invocation *c = outer; c; c = c->parent)
        if (c->source == callee) error(op->token, "cannot inline a recursive call");
    if (++e->depth > MAX_DEPTH) error(op->token, "native expansion nesting limit exceeded");
    InlineUse *use = allocate(sizeof(InlineUse));
    use->callee = callee;
    use->next = e->output->calls;
    e->output->calls = use;
    Invocation call = {.expansion = e, .parent = outer, .source = callee, .destination = op->dst,
                       .inactive = outer->inactive || op->inactive, .resume = op->target};
    call.managed = managed_slots(callee);
    if (!call.managed || callee->receiver_result) call.arguments = op->a;
    int start = 1 + (call.arguments ? callee->arguments : 0);
    call.offset = reserve(e, op->token, callee->slots - start) - start;
    remember_slot_modes(e, callee, start, callee->slots - start, call.offset);
    uint64_t moved_arguments = 0;
    if (call.managed && !call.arguments) {
        int slot = 1;
        for (int j = 0; j < callee->function->count; ++j) {
            Type type = callee->args[j];
            transfer(&call, op, type, call.offset + slot, op->a + slot - 1);
            if (slot <= 64 && call.managed[slot] && inline_owned_packet_type(type) &&
                (dead_arguments & (UINT64_C(1) << (slot - 1)))) {
                insert(&call, op, DROP, NULL)->dst = op->a + slot - 1;
                moved_arguments |= UINT64_C(1) << (slot - 1);
            }
            slot += value_slots(type);
        }
    }
    expand_body(&call, op);
    if (call.failure) {
        insert(&call, op, LABEL, call.failure);
        if (call.checkpoint) insert(&call, op, UNWIND_DUTIES, NULL)->dst = call.checkpoint;
        release_slots(&call, op, false);
        insert(&call, op, PROPAGATE, call.resume);
    }
    if (call.success) insert(&call, op, LABEL, call.success);
    release_slots(&call, op, true);
    --e->depth;
    return moved_arguments;
}

static Instruction remap(Invocation *call, Region *region, Instruction *op) {
    Instruction copy = *op;
    if (op->target) copy.target = remap_label(region, op->target);
    else if (op->reasons || op->callee || op->op == FAIL || op->op == PROPAGATE)
        copy.target = failure(call);
    copy.dst = remap_slot(call, region, op->dst);
    if (op->op != IF_TAG && op->op != IF_REASON) copy.a = remap_slot(call, region, op->a);
    copy.b = remap_slot(call, region, op->b);
    copy.c = remap_slot(call, region, op->c);
    copy.resource = remap_resource(call, region, op->resource);
    switch (op->op) {
    case GROUP_ENTER: case GROUP_ADD: case GROUP_EXIT: case SCHED_OPEN: case SCHED_CLOSE: case UNWIND_DUTIES:
        copy.group = remap_group(call, op, &copy); break;
    default: break;
    }
    if (op->op == ITER_LOAD || op->op == ITER_NEXT) {
        for (Region *r = region; r; r = r->parent) {
            if (!r->cursor || r->cursor != op->b) continue;
            if (r->staged && op->op == ITER_LOAD) {
                copy.op = COPY;
                copy.imm = element(op->imm & 255);
                copy.a = r->staged;
                copy.b = 0;
                copy.cursor_bytes = 0;
                break;
            }
            copy.cursor_bytes = op->op == ITER_LOAD ? r->displacement : r->step;
            break;
        }
    }
    return copy;
}

static int temporary(Invocation *call, Instruction *site, Opcode code, int a, int b, uint64_t imm) {
    Instruction *op = insert(call, site, code, NULL);
    op->dst = reserve(call->expansion, site->token, 1);
    op->a = a;
    op->b = b;
    op->imm = imm;
    return op->dst;
}

static int lane_index(Invocation *call, Instruction *header, int position, int *divisor) {
    unsigned n = header->target->unroll;
    bool power = !(n & (n - 1));
    *divisor = temporary(call, header, CONSTANT, 0, 0, power ? n - 1 : n);
    return temporary(call, header, MATH, position, *divisor, U64 | WRAP | ((power ? BIT_AND : MOD) << 8));
}

static bool counted_entries(Invocation *call, Region *parent, size_t pc, size_t latch,
                            Label **entries, size_t *skip, Cursor *cursor) {
    Instruction *header = call->code[pc];
    unsigned n = header->target->unroll;
    if (!header->target->counted || n > MAX_ENTRY_LANES) return false;
    Instruction *test = call->code[latch];
    if (test->op == JUMP) {
        if (latch <= pc + 3) return false;
        test = call->code[latch - 3];
        if (test->op != IF_COMPARE || ((test->imm >> 8) & 255) != EQ) return false;
        *skip = latch - 3;
    }
    unsigned relation = (test->imm >> 8) & 255;
    int last;
    if (relation == LT || relation == NE) {
        if (relation == NE) {
            Instruction *advance = call->code[latch - 1];
            if (advance->op != ITER_NEXT) return false;
            if (call->source->storage[advance->a].packed) {
                cursor->slot = advance->b;
                cursor->stride = element_bytes(element(advance->imm & 255));
                *skip = latch - 1;
            }
            int base = remap_slot(call, parent, advance->a);
            last = temporary(call, header, LENGTH, base, 0, 0);
        } else last = remap_slot(call, parent, test->b);
        int consumed = temporary(call, header, CONSTANT, 0, 0, header->target->peel + 1);
        last = temporary(call, header, MATH, last, consumed, U64 | WRAP | (SUB << 8));
    } else {
        int end = remap_slot(call, parent, test->b);
        int begin = remap_slot(call, parent, test->a);
        last = temporary(call, header, MATH, end, begin, U64 | WRAP | (SUB << 8));
    }
    int divisor;
    int residual = lane_index(call, header, last, &divisor);
    if (cursor->slot) {
        int index = remap_slot(call, parent, cursor->slot);
        int maximum_lane = n & (n - 1) ? temporary(call, header, CONSTANT, 0, 0, n - 1) : divisor;
        int skipped = temporary(call, header, MATH, maximum_lane, residual, U64 | WRAP | (SUB << 8));
        int stride = temporary(call, header, CONSTANT, 0, 0, cursor->stride);
        int bytes = temporary(call, header, MATH, skipped, stride, U64 | WRAP | (MUL << 8));
        Instruction *bias = insert(call, header, MATH, NULL);
        bias->dst = bias->a = index;
        bias->b = bytes;
        bias->imm = U64 | WRAP | (SUB << 8);
    }
    for (unsigned lane = 1; lane < n; ++lane) {
        int value = temporary(call, header, CONSTANT, 0, 0, n - 1 - lane);
        entries[lane] = allocate(sizeof(Label));
        Instruction *branch = insert(call, header, IF_COMPARE, entries[lane]);
        branch->a = residual;
        branch->b = value;
        branch->imm = U64 | (EQ << 8);
    }
    return true;
}

static Instruction *test_jump(Invocation *call, Instruction *site, int a, int b, Operator test, Label *target) {
    Instruction *branch = insert(call, site, IF_COMPARE, target);
    branch->a = a;
    branch->b = b;
    branch->imm = U64 | (test << 8);
    return branch;
}

static int interleave(Invocation *call, Region *parent, size_t pc, size_t latch,
                      Label **end, Cursor *cursor) {
    Instruction *header = call->code[pc], *branch = call->code[latch];
    Instruction *advance = call->code[latch - 1];
    Label *start = header->target;
    if (!start->counted || branch->op != IF_COMPARE || ((branch->imm >> 8) & 255) != NE ||
        advance->op != ITER_NEXT || branch->a != advance->b || advance->dst != advance->b)
        error(header->token, "interleave requires read-only iteration over a scalar list or string");
    bool loaded = false;
    for (size_t at = pc + 1; at + 1 < latch; ++at) {
        Instruction *op = call->code[at];
        if (op->op != ITER_LOAD || op->b != advance->b) continue;
        if (op->a != advance->a || op->imm != advance->imm || op->reasons)
            error(op->token, "interleave requires a proven in-bounds read from the iteration source");
        loaded = true;
    }
    if (!loaded) error(header->token, "interleave requires a load of the iteration element");
    int base = remap_slot(call, parent, advance->a);
    int index = remap_slot(call, parent, advance->b);
    unsigned n = start->unroll;
    if (n > 1) {
        int remaining = temporary(call, header, LENGTH, base, 0, 0);
        if (start->peel) {
            int consumed = temporary(call, header, CONSTANT, 0, 0, start->peel);
            remaining = temporary(call, header, MATH, remaining, consumed, U64 | WRAP | (SUB << 8));
        }
        int divisor;
        int residual = lane_index(call, header, remaining, &divisor);
        int zero = temporary(call, header, CONSTANT, 0, 0, 0);
        int one = temporary(call, header, CONSTANT, 0, 0, 1);
        test_jump(call, header, residual, zero, EQ, remap_label(parent, start));
        Label *tail = allocate(sizeof(Label));
        insert(call, header, LABEL, tail);
        Region single = {.parent = parent, .first = pc + 1, .past = latch,
                         .labels = allocate((latch - pc - 1) * sizeof(Label *))};
        expand_region(call, &single);
        Instruction *step = insert(call, header, MATH, NULL);
        step->dst = step->a = residual;
        step->b = one;
        step->imm = U64 | WRAP | (SUB << 8);
        Instruction *more = test_jump(call, header, residual, zero, NE, tail);
        if (!*end) *end = allocate(sizeof(Label));
        Instruction *done = test_jump(call, header, index, remap_slot(call, parent, branch->b), EQ, *end);
        CoverPlan *plan = call->expansion->coverage;
        if (plan) {
            cover_taken(plan, more, branch);
            cover_copy(plan, done, branch);
        }
    }
    append_op(call, remap(call, parent, header));
    cursor->slot = advance->b;
    if (call->source->storage[advance->a].packed)
        cursor->stride = element_bytes(element(advance->imm & 255));
    int staged = reserve(call->expansion, header->token, (int)n);
    for (unsigned j = 0; j < n; ++j) {
        Instruction *load = insert(call, header, ITER_LOAD, NULL);
        load->dst = staged + (int)j;
        load->a = base;
        load->b = index;
        load->imm = advance->imm;
        load->cursor_bytes = j * cursor->stride;
        if (!cursor->stride) append_op(call, remap(call, parent, advance));
    }
    return staged;
}

static size_t unroll(Invocation *call, Region *parent, size_t pc) {
    Expansion *e = call->expansion;
    Instruction *header = call->code[pc];
    Label *start = header->target;
    if (++e->depth > MAX_DEPTH) error(header->token, "native expansion nesting limit exceeded");
    size_t latch = pc + 1;
    while (latch < parent->past && call->code[latch]->target != start) ++latch;
    if (latch == parent->past) fatal("missing loop back edge");
    Instruction *branch = call->code[latch];
    if (branch->op != IF_COMPARE && branch->op != JUMP) fatal("invalid loop back edge");
    Label *entries[MAX_ENTRY_LANES];
    size_t skip = 0;
    Cursor cursor = {0};
    int staged = 0;
    bool counted = false;
    Label *end = NULL;
    bool private_slots = !call->source->resources && !start->hoist;
    if (call->managed) {
        for (int j = start->first_slot; j < start->past_slot; ++j)
            if (call->managed[j]) private_slots = false;
    }
    size_t count = latch - pc - 1;
    unsigned lanes = start->unroll ? start->unroll : 1;
    unsigned copies = start->peel + lanes;
    charge(e, header->token, (count + 1) * copies);
    for (unsigned copy = 0; copy < copies; ++copy) {
        if (copy == start->peel) {
            if (start->interleave) staged = interleave(call, parent, pc, latch, &end, &cursor);
            else {
                counted = lanes > 1 && counted_entries(call, parent, pc, latch, entries, &skip, &cursor);
                append_op(call, remap(call, parent, header));
            }
        }
        unsigned lane = copy > start->peel ? copy - start->peel : 0;
        Region r = {.parent = parent, .first = pc + 1, .past = latch,
                    .cursor = cursor.slot, .displacement = lane * cursor.stride,
                    .step = lanes * cursor.stride,
                    .labels = allocate(count * sizeof(Label *))};
        if (counted && lane) insert(call, header, LABEL, entries[lane]);
        if (counted && lane + 1 != lanes) r.skip = skip;
        if (staged) {
            r.staged = staged + (int)lane;
            if (!cursor.stride || lane + 1 != lanes) r.skip = latch - 1;
        }
        if ((copy || (staged && lanes > 1)) && private_slots) {
            r.first_slot = start->first_slot;
            r.past_slot = start->past_slot;
            r.offset = reserve(e, header->token, r.past_slot - r.first_slot) - r.first_slot;
            remember_slot_modes(e, call->source, r.first_slot, r.past_slot - r.first_slot, r.offset);
        }
        expand_region(call, &r);
        if (copy + 1 == copies) {
            Instruction *test = append_op(call, remap(call, &r, branch));
            if (e->coverage) cover_copy(e->coverage, test, branch);
        } else if (!counted && !staged && branch->op == IF_COMPARE) {
            if (!end) end = allocate(sizeof(Label));
            Instruction guard = remap(call, &r, branch);
            unsigned test = (guard.imm >> 8) & 255;
            static const unsigned inverse[] = {[EQ] = NE, [NE] = EQ, [LT] = GE, [LE] = GT, [GT] = LE, [GE] = LT};
            if (test >= sizeof(inverse) / sizeof(*inverse)) fatal("invalid loop comparison");
            guard.imm = (guard.imm & ~UINT64_C(0xff00)) | (inverse[test] << 8);
            guard.target = end;
            Instruction *test_op = append_op(call, guard);
            if (e->coverage) cover_copy(e->coverage, test_op, branch);
        } else if (e->coverage && branch->op == IF_COMPARE) {
            Instruction *site = insert(call, branch, LABEL, allocate(sizeof(Label)));
            cover_copy(e->coverage, site, branch);
        }
    }
    if (end) insert(call, header, LABEL, end);
    --e->depth;
    return latch;
}

static Instruction *tail(Invocation *call, Instruction op) {
    Instance *i = call->source;
    if (call->parent || op.target || op.dispatch) fatal("invalid tail call context");
    if (op.tail == TAIL_CALL) return append_op(call, op);
    if (op.tail != TAIL_LOOP || op.callee != i || !call->repeat) fatal("invalid tail loop");
    if (i->function->recursion) {
        unsigned mask = i->function->reason_mask & (1u << E_DEEP);
        insert(call, &op, TAIL_DEPTH, NULL)->reasons = mask ? mask : 1u << P_DEPTH;
    }
    int slot = 1;
    for (int j = 0; j < i->function->count; ++j) {
        Type type = i->args[j];
        transfer(call, &op, type, slot, op.a + slot - 1);
        slot += value_slots(type);
    }
    if (call->managed) {
        for (int j = i->arguments + 1; j < i->slots; ++j)
            if (call->managed[j]) insert(call, &op, DROP, NULL)->dst = j;
    }
    return insert(call, &op, JUMP, call->repeat);
}

static size_t unswitch(Invocation *call, Region *parent, size_t pc) {
    Expansion *e = call->expansion;
    Instruction *header = call->code[pc];
    Label *start = header->target;
    if (++e->depth > MAX_DEPTH) error(header->token, "native expansion nesting limit exceeded");
    size_t latch = pc + 1;
    while (latch < parent->past && call->code[latch]->target != start) ++latch;
    if (latch == parent->past) fatal("missing unswitch back edge");
    size_t count = latch - pc + 1;
    charge(e, header->token, count * 2);
    Label *other = allocate(sizeof(Label)), *done = allocate(sizeof(Label));
    Instruction *branch = insert(call, header, IF_FALSE, other);
    branch->a = remap_slot(call, parent, start->switch_slot);
    for (int side = 0; side < 2; ++side) {
        Region copy = {.parent = parent, .first = pc, .past = latch + 1,
                       .condition = start->switch_slot, .truth = !side,
                       .labels = allocate(count * sizeof(Label *))};
        expand_region(call, &copy);
        if (!side) {
            insert(call, header, JUMP, done);
            insert(call, header, LABEL, other);
        }
    }
    insert(call, header, LABEL, done);
    --e->depth;
    return latch;
}

static void expand_region(Invocation *call, Region *region) {
    for (size_t pc = region->first; pc < region->past; ++pc) {
        Instruction *original = call->code[pc];
        if (pc == region->skip) {
            if (call->expansion->coverage) {
                Instruction *site = insert(call, original, LABEL, allocate(sizeof(Label)));
                cover_copy(call->expansion->coverage, site, original);
            }
            continue;
        }
        if (original->op == LABEL && expand_loop(original->target)) {
            Label *start = original->target;
            if (start->switch_slot && !call->expansion->coverage && (!region->condition || pc != region->first)) {
                pc = unswitch(call, region, pc);
                continue;
            }
            if (start->unroll > 1 || start->peel || start->interleave) {
                pc = unroll(call, region, pc);
                continue;
            }
        }
        if (original->fixed_condition && !call->expansion->coverage) {
            Instruction *test = original->op == JUMP ? original->paired_branch : original;
            Region *at = region;
            while (at && at->condition != test->a) at = at->parent;
            if (!at || (test->op != IF_TRUE && test->op != IF_FALSE)) fatal("invalid unswitch branch");
            if (original->paired_branch) {
                if (original->op == JUMP || !at->truth) {
                    size_t destination = original->target->position;
                    if (destination <= pc || destination >= region->past) fatal("invalid unswitch destination");
                    pc = destination - 1;
                }
            } else if (at->truth == (original->op == IF_TRUE))
                insert(call, original, JUMP, remap_label(region, original->target));
            continue;
        }
        Instruction op = remap(call, region, original);
        CoverPlan *plan = call->expansion->coverage;
        if (plan && (inline_call(&op) || (op.op == FINISH && call->parent))) {
            Instruction *site = insert(call, &op, LABEL, allocate(sizeof(Label)));
            cover_copy(plan, site, original);
        }
        if (op.tail) {
            Instruction *transfer = tail(call, op);
            if (plan) cover_copy(plan, transfer, original);
            while (pc + 1 < region->past && call->code[pc + 1]->op == DROP) ++pc;
            if (op.imm != NEVER && (++pc == region->past || call->code[pc]->tail != TAIL_RESULT))
                fatal("missing tail result");
        } else if (inline_call(&op)) {
            uint64_t dead = 0;
            Instance *callee = op.callee;
            if (call->expansion->owner_transfers && inline_owned_packet_type(callee->result) &&
                !original->target && !original->reasons &&
                !original->pins && !original->resource && !original->inactive && !op.inactive && !call->inactive &&
                !callee->resources && !callee->needs_cleanup && !callee->pointers && !callee->receiver_result) {
                for (size_t at = pc + 1; at < region->past; ++at) {
                    Instruction *drop = call->code[at];
                    if (drop->op != DROP) break;
                    dead |= inline_dead_argument(original, drop);
                }
            }
            uint64_t moved = expand_call(call, &op, dead);
            if (moved) while (pc + 1 < region->past && call->code[pc + 1]->op == DROP) {
                Instruction *drop = call->code[++pc];
                uint64_t bit = inline_dead_argument(original, drop);
                if (moved & bit) moved &= ~bit;
                else append_op(call, remap(call, region, drop));
            }
        } else if (op.op == FINISH && call->parent) {
            if (op.a) transfer(call, &op, op.imm, call->destination, op.a);
            Type result=instruction_type(op.imm);
            Instance *source=call->source;
            bool move=call->expansion->owner_transfers && inline_owned_packet_type(result) &&
                call->destination && call->managed && original->a &&
                (original->a>source->arguments || !call->arguments) &&
                call->managed[original->a] && !source->resources && !source->needs_cleanup &&
                !source->pointers && !source->receiver_result && !call->checkpoint;
            // The closed worker-return graph proves the inline FINISH
            // transfers an independent native whole header. Even when
            // the inline frame has a scheduler checkpoint, this result
            // is moved before success cleanup and is no longer owned by
            // its local slot. Failure edges still destroy it if not moved.
            bool text_move = string(result) && call->destination && call->managed &&
                original->a > source->arguments && call->managed[original->a] &&
                source->typed_text_unique_result && source->worker_owned_text_slots &&
                source->worker_owned_text_slots[original->a];
            move |= text_move;
            if (move) insert(call,&op,DROP,NULL)->dst=op.a;
            if (!move || (call->moved_result && call->moved_result!=original->a))
                call->moved_result=-1;
            else call->moved_result=original->a;
            if (original->next || call->managed || call->checkpoint) {
                if (!call->success) call->success = allocate(sizeof(Label));
                insert(call, &op, JUMP, call->success)->imm = 1;
            }
        } else {
            Instruction *copy = append_op(call, op);
            if (plan) cover_copy(plan, copy, original);
        }
    }
}

typedef struct {
    Label *target;
    bool trivial;
} PropagationPath;

static bool mark_expanded_range(bool *used, int slots, int first, int count) {
    if (!first || !count) return true;
    if (first < 0 || first >= slots || count < 0 || count > slots - first) return false;
    for (int j = first; j < first + count; ++j) used[j] = true;
    return true;
}

/* Inlining and peeled/repeated regions can reserve a managed source
 * slot without ever materializing that generation in the final body.
 * An unconditional cleanup of such an untouched local is a dead drop,
 * not an ownership operation. Limit the proof to instructions with
 * explicit slot operands and no aliases through address-taking. */
static void prune_unreferenced_span_drops(Instance *body) {
    if (!body->typed_list_arguments || body->typed_list_result || typed_product_result_mask(body) ||
        body->pointers || body->resources || body->needs_cleanup || body->external_imports || body->pin_slots ||
        typed_outcome_body(body) || body->diagnostic_stride)
        return;
    bool *used = allocate((size_t)body->slots);
    for (int j = 1; j <= body->arguments; ++j) used[j] = true;
    for (Instruction *op = body->first; op; op = op->next) {
        if (op->op == DROP) continue;
        switch (op->op) {
        case CONSTANT: case TEXT: case TEXT16: case COPY: case CONVERT: case MATH: case COMPARE:
        case LENGTH: case CHECK_INDEX: case GET: case VIEW: case PREFETCH:
        case COUNT: case REDUCE: case ITER_BEGIN: case ITER_END: case ITER_LOAD: case ITER_NEXT:
        case LABEL: case JUMP: case IF_COMPARE: case IF_TRUE: case IF_FALSE:
        case CHECK_SCOPE: case PROPAGATE: case FINISH: case PRINT: case FAIL:
            break;
        default: return;
        }
        if (op->pins || op->resource || op->split_result || path_indices(op)) return;
        int inputs = instruction_input_slots(op);
        if (op->op == PRINT) inputs = value_slots((Type)op->imm);
        if (!mark_expanded_range(used, body->slots, op->dst, instruction_output_slots(op)) ||
            !mark_expanded_range(used, body->slots, op->a, inputs) ||
            !mark_expanded_range(used, body->slots, op->b, op->op == VIEW ? 2 : 1) ||
            !mark_expanded_range(used, body->slots, op->c, 1)) return;
    }
    Instruction **at = &body->first;
    body->last = NULL;
    while (*at) {
        Instruction *op = *at;
        if (op->op == DROP && op->dst > body->arguments && op->dst < body->slots && !used[op->dst] &&
            !op->target && !op->reasons && !op->pins && !op->resource) {
            *at = op->next;
            continue;
        }
        body->last = op;
        at = &op->next;
    }
}

static void simplify_empty_propagation(Instance *body, size_t count) {
    Instruction **code = allocate((count + 1) * sizeof(*code));
    PropagationPath *paths = allocate((count + 2) * sizeof(*paths));
    size_t pc = 0;
    for (Instruction *op = body->first; op; op = op->next) code[++pc] = op;
    if (pc != count) fatal("native expansion instruction count changed");
    while (pc) {
        Instruction *op = code[pc];
        if (op->op == PROPAGATE) paths[pc] = (PropagationPath){op->target, true};
        else if (op->op == LABEL || (op->op == DROP && !op->target && !op->reasons && !op->pins && !op->resource &&
                 (body->storage[op->dst].fixed_array || body->storage[op->dst].borrowed_list)))
            paths[pc] = paths[pc + 1];
        --pc;
    }
    for (Instruction *op = body->first; op; op = op->next) {
        if (op->op == LABEL || !op->target) continue;
        Label *target = op->target;
        size_t steps = 0;
        while (target && target->position && target->position <= count && paths[target->position].trivial) {
            target = paths[target->position].target;
            if (++steps > MAX_DEPTH) break;
        }
        if (steps <= MAX_DEPTH) op->target = target;
    }
}

static void expand_instance(Program *program, Instance *instance) {
    if (!instance->directives) return;
    uint64_t started = program->timings ? nanos() : 0;
    Lowering *output = allocate(sizeof(Lowering));
    Instance *body = &output->body;
    body->function = instance->function;
    body->context = instance->context;
    body->args = instance->args;
    body->result = instance->result;
    body->receiver_result = instance->receiver_result;
    body->slots = instance->slots;
    body->arguments = instance->arguments;
    body->results = instance->results;
    body->tail_loop = instance->tail_loop;
    body->tail_slots = instance->tail_slots;
    body->tail_text_cells = instance->tail_text_cells;
    body->tail_list_cells = instance->tail_list_cells;
    body->tail_collection_packet = instance->tail_collection_packet;
    body->tail_borrow_text_arguments = instance->tail_borrow_text_arguments;
    body->tail_take_list_arguments = instance->tail_take_list_arguments;
    body->typed_arguments = instance->typed_arguments;
    body->typed_plain_packet = instance->typed_plain_packet;
    body->typed_register_result = instance->typed_register_result;
    body->typed_register_span_result = instance->typed_register_span_result;
    body->native_frame_register_result = instance->native_frame_register_result;
    body->typed_text_result = instance->typed_text_result;
    body->typed_text_unique_result = instance->typed_text_unique_result;
    body->typed_text_arguments = instance->typed_text_arguments;
    body->typed_text_spans = instance->typed_text_spans;
    body->typed_list_arguments = instance->typed_list_arguments;
    body->typed_list_take_arguments = instance->typed_list_take_arguments;
    body->typed_text_take_arguments = instance->typed_text_take_arguments;
    body->typed_fixed_arguments = instance->typed_fixed_arguments;
    body->typed_table_arguments = instance->typed_table_arguments;
    body->typed_header_arguments = instance->typed_header_arguments;
    body->typed_row_arguments = instance->typed_row_arguments;
    body->outcome_header_result = instance->outcome_header_result;
    body->sizes = instance->sizes;
    body->typed_list_result = instance->typed_list_result;
    body->typed_piece_result = instance->typed_piece_result;
    body->typed_list_unique_result = instance->typed_list_unique_result;
    body->typed_list_borrowed_result = instance->typed_list_borrowed_result;
    body->typed_table_result = instance->typed_table_result;
    body->profile = instance->profile;
    body->outcome_active = instance->outcome_active;
    body->outcome_result = instance->outcome_result;
    body->tail_outcomes = instance->tail_outcomes;
    body->dispatch_outcomes = instance->dispatch_outcomes;
    body->cpu_outcome_packet = instance->cpu_outcome_packet;
    body->outcome_register = instance->outcome_register;
    body->outcome_leaf = instance->outcome_leaf;
    body->typed_return_mask = instance->typed_return_mask;
    body->legacy_custom_mask = instance->legacy_custom_mask;
    body->diagnostic_stride = instance->diagnostic_stride;
    body->diagnostic_result_stride = instance->diagnostic_result_stride;
    body->diagnostic_scope_stride = instance->diagnostic_scope_stride;
    body->native_cleanup_entry = instance->native_cleanup_entry;
    body->native_thread_group = instance->native_thread_group;
    body->thread_word_packet = instance->thread_word_packet;
    body->task_word_packet = instance->task_word_packet;
    body->tasks = instance->tasks;
    body->task_reason_values = instance->task_reason_values;
    body->task_reason_owned = instance->task_reason_owned;
    if (typed_outcome_body(instance)) {
        body->has_handlers = instance->has_handlers;
        body->needs_cleanup = instance->needs_cleanup;
        body->reason_mask = instance->reason_mask;
    }
    Expansion e = {.output = output,
        .owner_transfers = program->arch==ARCH_AMD64 && !program->coverage && !program->testing};
    if (program->coverage) e.coverage = cover_plan(program->coverage, instance);
    remember_slot_modes(&e, instance, 0, instance->slots, 0);
    Invocation call = {.source = instance, .expansion = &e, .managed = managed_slots(instance)};
    expand_body(&call, instance->first);
    if (e.pins) output->count = lower_pins(body);
    apply_slot_modes(&e);
    if (select_expanded_scalar_slices(program,body)) {
        for (Instruction *op=body->first;op;op=op->next)
            if (op->slice_plan==SLICE_COPY) {
                instance->reason_mask|=op->reasons & ~op->handled;
                if (!instance->allocation) instance->allocation=op->token;
            }
        body->ordinal=instance->ordinal;
        body->allocation=instance->allocation;
    }
    if (program->arch == ARCH_AMD64 && !program->coverage && !program->testing)
        prune_unreferenced_span_drops(body);
    output->count=0;
    for (Instruction *op=body->first;op;op=op->next) ++output->count;
    assign_storage(body, program);
    if (program->arch == ARCH_AMD64 && !program->coverage && !program->testing &&
        (body->arrays || body->typed_list_arguments))
        simplify_empty_propagation(body, output->count);
    argument_storage(body);
    inherit_layout(body);
    instance->reads_cpu |= body->reads_cpu;
    instance->lowered = output;
    if (started) instance->checking_ns += nanos() - started;
}

void expand_directives(Program *program) {
    for (Instance *i = program->instances; i; i = i->next) {
        if (!i->directives) continue;
        parallel(program, expand_instance);
        return;
    }
}
