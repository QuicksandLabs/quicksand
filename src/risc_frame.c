#include "risc_frame.h"
#include "direct_array_layout.h"
#include "product_packet.h"
#include "risc_packet.h"
#include "risc_outcome_layout.h"
#include "risc_copy_alias.h"
#include "text_loan.h"
#include "generic.h"
#include "risc_float.h"
#include "native_ops.h"
#include "instruction_slots.h"
#include "unit.h"

_Noreturn void r_unsupported(Risc *e, Token *site, const char *feature) {
    error(site, "%s is unavailable on %s", feature, arch_name(e->program->arch));
}

Label *r_failure(Risc *e, Token *site, Reason reason) {
    RFailure *last = e->failures;
    if (last && last->token == site && last->reason == reason && last->landing == e->landing)
        return &last->label;
    RFailure *failure = allocate(sizeof(*failure));
    *failure = (RFailure){.token = site, .reason = reason, .landing = e->landing, .next = last};
    e->failures = failure;
    return &failure->label;
}

static bool scalar_word(Type type) {
    return integer(type) || floating(type) || unqualified(type) == BOOL;
}

static bool plain_group(Type type) {
    if (scalar_word(type)) return true;
    Record *r = record(type);
    if (!r || r->borrows || r->links || !r->flat || vector_type(type)) return false;
    for (int j = 0; j < r->slots; ++j)
        if (!scalar_word(r->flat[j])) return false;
    return true;
}

Instance *r_view_target(Program *p, Record *receiver, Record *contract) {
    for (Dispatch *d = p->dispatches; d; d = d->next) {
        if (!d->base || !derives(contract, d->base)) continue;
        for (size_t j = 0; j < d->count; ++j)
            if (d->receivers[j] == receiver && d->targets[j]->retained) return d->targets[j];
    }
    return NULL;
}

unsigned r_receiver_tag(Program *p, Record *receiver) {
    unsigned tag = 0;
    for (Dispatch *d = p->dispatches; d; d = d->next)
        for (size_t j = 0; j < d->count; ++j) {
            Record *seen = d->receivers[j];
            if (seen == receiver) return tag + 1u;
            bool earlier = false;
            for (Dispatch *e = p->dispatches; e && !earlier; e = e->next)
                for (size_t k = 0; k < e->count && !(e == d && k == j); ++k)
                    if (e->receivers[k] == seen) { earlier = true; break; }
            if (!earlier) ++tag;
        }
    fatal("native function value has no receiver tag");
}

static Instance *r_invoke_target(Instruction *op) {
    if (!op->dispatch) return op->callee;
    for (size_t j = 0; j < op->dispatch->count; ++j)
        if (op->dispatch->targets[j]->retained) return op->dispatch->targets[j];
    return op->callee;
}

bool r_function_view(Type type) {
    type = unit_storage(type);
    return !(type & LIST) && callable_view_rule(type) != NULL;
}

bool r_pair_type(Type type) {
    return string(type) || r_function_view(type) || r_heap_list_type(unit_storage(type)) ||
           r_heap_row_words(unit_storage(type)) || r_table_bytes(unit_storage(type));
}

static bool plain_receivers(Dispatch *d) {
    for (size_t j = 0; j < d->count; ++j)
        if (d->receivers[j]->count) return false;
    return true;
}

static bool basic(Type type) {
    type = unit_storage(type);
    if (r_function_view(type)) return true;
    if (unqualified(type) == ATOMIC_REF) return true;
    if (record(type) && record(type)->callable) return !record(type)->count;
    if (pointer_type(type))
        return type & INDEX_POINTER ? scalar_word(pointee(type)) : plain_group(pointee(type));
    return scalar_word(type) || string(type);
}

static _Noreturn void indirect_call(Risc *e, Token *site, Type view) {
    r_unsupported(e, site, format("calling a %s value", callable_view_rule(view)->name->text));
}

static bool native_packet_leaf(Type type) {
    type = unit_storage(type);
    return scalar_word(type) || string(type) || r_function_view(type) || (pointer_type(type) && basic(type));
}

static Record *frame_packet_record(Type type) {
    Record *r = product_packet_record_mode(type, native_packet_leaf, true);
    if (r) return r;
    if (vector_type(type) || pointer_type(type)) return NULL;
    r = record(type);
    if (r && r->callable && r->count > 0 && r->flat && r->slots > 0 && r->slots <= MAX_ARGS && !r->view_of && !r->borrows &&
        !r->links && !r->destroyers) {
        for (int k = 0; k < r->slots; ++k)
            if (!native_packet_leaf(r->flat[k])) return NULL;
        return r;
    }
    if (!r || !r->flat || r->slots <= 0 || r->slots > MAX_ARGS ||
        r->base || r->has_subclass || r->dynamic || r->view_of || r->view || r->capability ||
        r->destroyers || r->worker || r->task || r->callable || r->inline_sizes || r->borrows ||
        r->links || r->pool || r->view_capture ||
        !((r->tuple && !r->count) || (r->tag_type && scalar_payloads(r))))
        return NULL;
    for (int k = 0; k < r->slots; ++k)
        if (!scalar_word(unit_storage(r->flat[k]))) return NULL;
    return r;
}

static void signature_leaf(Risc *e, RFunction *f, RiscPacket *p, unsigned index,
                           Type type, uint32_t count, bool array, size_t payload_words) {
    bool by_value = array && payload_words <= 2;
    bool pair = string(type) || r_function_view(type) || (by_value && payload_words == 2);
    // There is no external text entry into the RISC executable subset.
    // Each internal call and each string return below checks this fact.
    unsigned rows = array ? 0 : r_heap_row_words(type);
    bool table = !array && r_table_bytes(type);
    bool list = !array && (r_heap_list_type(type) || rows || table);
    pair |= list;
    f->slots[index + 1] = (RSlot){.written = true, .pair = pair, .static_text = string(type),
                                 .real = floating(type) ? unqualified(type) : 0,
                                 .list_type = list && !table ? type : 0, .heap_borrowed = list, .row_words = rows,
                                 .table_type = table ? type : 0,
                                 .wide = wide_string(type)};
    if (array) {
        RSlot *slot = f->slots + index + 1;
        slot->array_count = count;
        slot->array_type = type;
        slot->array_root = index + 1;
        slot->array_indirect = !by_value;
        slot->addressed = by_value;
    }
    if (floating(type)) f->uses_real = true;
    RiscArgumentLocation location = risc_argument_location(p, e->arm, floating(type), pair);
    f->args[index] = (RArgument){location.index, location.fp, unqualified(type) == F32};
}

static bool local_stack_limit(const Function *fn) {
    return fn->stack && fn->stack_limit < MAX_STACK;
}

static void signature(Risc *e, Instance *i) {
    Function *fn = i->function;
    if (fn->receiver && fn->receiver->callable && fn->count && callable_view_rule(i->args[0]) && fn->receiver->count)
        indirect_call(e, fn->name, i->args[0]);
    if (local_stack_limit(fn)) e->guard = true;
    Record *result = frame_packet_record(unit_storage(i->result));
    if (i->receiver_result ||
        (result ? i->results != value_slots(i->result) :
                  i->results != 1 || (!basic(i->result) && i->result != VOID && i->result != NEVER &&
                                      !(e->heap && (r_heap_list_type(unit_storage(i->result)) ||
                                                    r_heap_row_words(unit_storage(i->result)) ||
                                                    r_table_bytes(unit_storage(i->result)))))))
        r_unsupported(e, fn->name, "this function signature");
    if (i->pointers && i->pointers->links) r_unsupported(e, fn->name, "linked nodes");
    if (i->needs_cleanup || i->thread_entry || i->entry_dispatch)
        r_unsupported(e, fn->name, "this function context");
    RFunction *f = r_callee(e, i);
    f->instance = i;
    f->outcome_return_bytes = r_outcome_wide_bytes(i->outcome_result.count ? i->outcome_result : i->function->outcome_row);
    f->outcome_bytes = r_outcome_wide_bytes(native_body(i)->outcome_active);
    if (f->outcome_return_bytes > f->outcome_bytes) f->outcome_bytes = f->outcome_return_bytes;
    f->first = native_order(native_body(i));
    f->slots = allocate((size_t)native_body(i)->slots * sizeof(*f->slots));
    f->args = allocate((size_t)i->arguments * sizeof(*f->args));
    RiscPacket packet = {0};
    unsigned index = 0;
    f->result_words = 0;
    for (int k = 0; result && k < result->slots; ++k)
        f->result_words += 1 + r_pair_type(unit_storage(result->flat[k]));
    for (int j = 0; j < fn->count; ++j) {
        Type type = unit_storage(i->args[j]);
        uint32_t count = parameter_shape(i, j);
        size_t payload_words = 0;
        bool array = count && r_fixed_array_type(type) && !fn->params[j].copy &&
                     direct_array_words(count, element_bytes(element(type)), &payload_words);
        Record *r = frame_packet_record(type);
        unsigned width = r ? (unsigned)r->slots : 1;
        if (index > (unsigned)i->arguments || width > (unsigned)i->arguments - index)
            fatal("invalid native argument slot extent");
        if (r) {
            if (count || fn->params[j].reference)
                r_unsupported(e, fn->params[j].name, "this aggregate argument mode");
            for (unsigned k = 0; k < width; ++k)
                signature_leaf(e, f, &packet, index++, unit_storage(r->flat[k]), 0, false, 0);
        } else {
            if ((!basic(type) && !array && !(e->heap && (r_heap_list_type(type) || r_heap_row_words(type) || r_table_bytes(type)))) ||
                value_slots(i->args[j]) != 1)
                r_unsupported(e, fn->params[j].name, "this argument type");
            signature_leaf(e, f, &packet, index++, type, count, array, payload_words);
        }
    }
    if (index != (unsigned)i->arguments) fatal("invalid native argument slot count");
    f->incoming = packet.stack > f->result_words ? packet.stack : f->result_words;
}

static bool heap_slot(RSlot slot) {
    return slot.heap_owned || slot.heap_borrowed;
}

static void note(RFunction *f, int slot) {
    if (slot) ++f->slots[slot].uses;
}

static void array_home(Risc *e, RFunction *f, Instruction *op, Type type, uint32_t count, unsigned root) {
    size_t words;
    if (!r_fixed_array_type(type) || !direct_array_words(count, element_bytes(element(type)), &words))
        r_unsupported(e, op->token, "this fixed scalar array layout");
    RSlot *slot = f->slots + op->dst;
    if (slot->array_indirect || (slot->written && (!slot->array_count || slot->array_type != type ||
                          slot->array_count != count || slot->array_root != root)))
        r_unsupported(e, op->token, "changing the native fixed array layout");
    slot->array_count = count;
    slot->array_type = type;
    slot->array_root = root;
    slot->addressed = slot->written = true;
    slot->constant = false;
    ++slot->uses;
}

static void scalar_span_home(Risc *e, RFunction *f, Instruction *op, Type type, unsigned root) {
    RSlot *slot = f->slots + op->dst;
    if (!root || !r_fixed_array_type(type) || slot->array_count ||
        (slot->written && (slot->span_type != type || slot->span_root != root)))
        r_unsupported(e, op->token, "changing the native scalar slice origin");
    slot->span_type = type;
    slot->span_root = root;
    slot->written = slot->pair = true;
    slot->constant = false;
    ++slot->uses;
}

static bool last_fixed_move(RFunction *f, Instruction *op) {
    Instruction *drop = op->next;
    return f->slots[op->a].definitions == 1 && f->slots[op->dst].definitions == 1 &&
           op->a != op->dst && drop && drop->op == DROP && drop->dst == op->a &&
           op->profile == drop->profile && !op->target && !drop->target &&
           !op->reasons && !drop->reasons && !op->pins && !drop->pins &&
           !op->inactive && !drop->inactive;
}

/* Only a direct argument packet can borrow its source for a call.
 * Between the packet copy and the invocation no operation may mutate or
 * rebind the source. A post-observation use count checks that the packet
 * has no other reader or writer (including a second invocation). */
static bool fixed_call_packet(Risc *e, RFunction *f, Instruction *op) {
    int packet = op->dst;
    if (packet <= f->instance->arguments || f->slots[packet].definitions != 1 ||
        f->slots[packet].packet_reads != 1 ||
        op->target || op->reasons || op->resource || op->pins || op->inactive) return false;
    RSlot source = f->slots[op->a];
    Instruction *call = op->next;
    unsigned budget = 3 * MAX_ARGS + 1;
    while (call && (call->op == COPY || call->op == CONSTANT || call->op == DROP) && budget--) {
        if (call->target || call->reasons || call->resource || call->pins || call->inactive ||
            (call->op != DROP && (call->dst == op->a || call->dst == (int)source.array_root)) ||
            call->dst == packet || (call->op == COPY && value_slots(call->imm) != 1)) return false;
        if (call->op == COPY && call->a == packet) {
            packet = call->dst;
            if (call->imm != source.array_type || packet <= f->instance->arguments ||
                f->slots[packet].definitions != 1 || f->slots[packet].packet_reads != 1) return false;
        }
        call = call->next;
    }
    if (!call || call->op != INVOKE || call->dispatch || call->resource || call->tail ||
        packet < call->a || packet >= call->a + call->callee->arguments) return false;
    RFunction *target = r_callee(e, call->callee);
    RSlot formal = target->slots[packet - call->a + 1];
    return formal.array_count && formal.array_type == source.array_type &&
           formal.array_count == source.array_count;
}

static void packet_read(RFunction *f, int slot) {
    if (slot > 0 && slot < native_body(f->instance)->slots && f->slots[slot].packet_reads < 2) ++f->slots[slot].packet_reads;
}

static void packet_reads(RFunction *f, Instruction *op) {
    if (op->op == DROP || op->op == LABEL || op->op == JUMP) return;
    int count = 1;
    if (op->op == INVOKE && op->callee) count = op->callee->arguments;
    else if (op->op == FAIL && typed_outcome_payload(op)) count = value_slots(typed_outcome_payload(op));
    else if (op->op == ARRAY_STORAGE && array_mode(op->imm) == ARRAY_VALUES)
        count = (int)(op->imm >> 32);
    else if (op->op == POINTER_ADDRESS || op->op == COPY) count = value_slots(op->imm);
    if (op->a > 0 && count >= 0 && count <= native_body(f->instance)->slots - op->a)
        for (int j = 0; j < count; ++j) packet_read(f, op->a + j);
    packet_read(f, op->b);
    packet_read(f, op->c);
    if (op->op == VIEW && op->b) packet_read(f, op->b + 1);
    if (op->op == SET || op->op == POINTER_SET || op->op == REVERSE) packet_read(f, op->dst);
}

static bool same_list(Type a, Type b) {
    return a == b || (r_text_list_type(a) && r_text_list_type(b));
}

static bool items_slot(RFunction *f, int slot) {
    return slot > 0 && slot < native_body(f->instance)->slots && r_text_list_type(f->slots[slot].list_type) && !f->slots[slot].row_words &&
           !f->slots[slot].table_type;
}

static bool item_text(RSlot item) {
    return item.pair && !item.wide && !item.array_count && !item.span_type && !item.list_type && !item.table_type &&
           (item.static_text || item.heap_owned || item.heap_borrowed);
}

static bool items_operation(Instruction *op) {
    switch (op->op) {
    case NEW_LIST: case APPEND: case GET: case CHECK_INDEX: case SET: case LENGTH: case PRINT: case COPY: case CLONE:
    case INVOKE: case FINISH: case VIEW: case INSERT: case REMOVE: case POP: case REVERSE: case EXTEND:
    case TABLE_COLLECT: case SORT:
        return true;
    case COUNT: case FIND: return op->b > 0;
    case COMPARE: case IF_COMPARE: {
        Operator kind = (Operator)((op->imm >> 8) & 255);
        return kind == CONTAINS || kind == EQ || kind == NE;
    }
    case STRING_OP: return (op->imm & 255) == JOIN || (op->imm & 255) == SPLIT;
    default: return false;
    }
}

static bool heap_budget(Risc *e, Function *fn);

static void observe(Risc *e, RFunction *f, Instruction *op) {
    if (omitted_check(op) || op->op == DROP) return;
    if ((items_slot(f, op->a) || items_slot(f, op->b) || (op->op != INVOKE && items_slot(f, op->dst))) &&
        !items_operation(op))
        r_unsupported(e, op->token, "this text list operation");
    if ((op->op == COMPARE || op->op == IF_COMPARE) && (items_slot(f, op->a) || items_slot(f, op->b))) {
        Operator kind = (Operator)((op->imm >> 8) & 255);
        bool member = kind == CONTAINS && items_slot(f, op->b) && item_text(f->slots[op->a]);
        bool equal = kind != CONTAINS && items_slot(f, op->a) && items_slot(f, op->b);
        if (!member && !equal) r_unsupported(e, op->token, "this text list comparison");
        e->items_orders = f->calls = true;
    }
    bool view_call = op->dispatch && op->op == INVOKE && op->dispatch->base && op->callee && op->callee->function->count &&
                     callable_view_rule(op->callee->args[0]);
    if (view_call && !plain_receivers(op->dispatch)) indirect_call(e, op->token, op->callee->args[0]);
    if (op->resource || (op->dispatch && !view_call)) r_unsupported(e, op->token, "this call or resource");
    if (op->handled) e->recover = f->calls = f->handlers = true;
    if (typed_outcome_payload(op)) { r_observe_outcome(e, f, op); return; }
    bool pair = false, static_text = false;
    switch (op->op) {
    case LABEL: case JUMP: return;
    case IF_REASON: case IF_TAG: case CATCH: case PROPAGATE:
        e->recover = f->calls = f->handlers = true;
        if (op->op != CATCH || !op->dst) return;
        pair = static_text = true; // builtin reasons or validated static custom spans
        break;
    case IF_COMPARE: case IF_TRUE: case IF_FALSE:
        note(f, op->a);
        note(f, op->b);
        return;
    case FAIL:
        if (!op->imm || op->imm >= R_COUNT || !!op->a != (op->imm == P_CUSTOM || op->imm == E_CUSTOM))
            r_unsupported(e, op->token, "this explicit failure");
        if (op->a && !f->slots[op->a].static_text)
            r_unsupported(e, op->token, "failure text without a static native origin");
        if (op->a || op->target) e->recover = true;
        if (op->dst) {
            RSlot *result = f->slots + op->dst;
            if (op->imm != R_ABSENT || result->addressed || result->bits) fatal("invalid absent result");
            result->written = result->constant = true;
        }
        note(f, op->a);
        return;
    case FINISH:
        if (op->a && string(f->instance->result) && !f->slots[op->a].static_text &&
            !f->slots[op->a].heap_owned && !f->slots[op->a].heap_borrowed)
            r_unsupported(e, op->token, "returning nonstatic text in this native subset");
        note(f, op->a);
        if (op->a && f->result_words) {
            Record *returned = record(unit_storage(f->instance->result));
            for (int k = 0; k < returned->slots; ++k) {
                RSlot field = f->slots[op->a + k];
                if (string(unit_storage(returned->flat[k])) && !field.static_text &&
                    !(e->heap && (field.heap_owned || field.heap_borrowed)))
                    r_unsupported(e, op->token, "returning nonstatic text in this native product");
                if (k) note(f, op->a + k);
            }
        }
        return;
    case TEXT: case TEXT16: pair = static_text = true; break;
    case FORMAT:
        if (!f->slots[op->dst].heap_owned || op->b || op->c ||
            (!integer(unqualified(op->imm)) && unqualified(op->imm) != BOOL && !floating(unqualified(op->imm))))
            r_unsupported(e, op->token, "formatting this value");
        if (floating(unqualified(op->imm))) e->formats_real = true;
        pair = true;
        break;
    case TEXT_FORMAT: {
        int count = (int)(op->imm & TEXT_PARTS), n = native_body(f->instance)->slots;
        if (op->c || op->b || !count || !op->text || op->a <= 0 || count > n - op->a ||
            (op->dst >= op->a && op->dst < op->a + count) || !f->slots[op->dst].heap_owned)
            r_unsupported(e, op->token, "this text format");
        for (int j = 0; j < count; ++j) {
            Type type = (unsigned char)op->text[j];
            RSlot part = f->slots[op->a + j];
            bool text = string(type) && !wide_string(type) && part.pair && !part.array_count && !part.span_type;
            if (!text && !integer(type) && unqualified(type) != BOOL && !floating(type))
                r_unsupported(e, op->token, "formatting this value");
            if (floating(type)) e->formats_real = true;
            if (j) note(f, op->a + j);
        }
        pair = true;
        break;
    }
    case TEXT_JOIN: {
        int count = (int)(op->imm & TEXT_PARTS), n = native_body(f->instance)->slots;
        bool grow = op->imm & GROW_TEXT, wide = (op->imm & WIDE_TEXT) != 0;
        if ((op->imm & ~(uint64_t)(TEXT_PARTS | GROW_TEXT | WIDE_TEXT)) || op->c || !count || op->a <= 0 || count > n - op->a ||
            (grow ? op->b != op->dst : op->b != 0) || (op->dst >= op->a && op->dst < op->a + count) ||
            !f->slots[op->dst].heap_owned)
            r_unsupported(e, op->token, "this text join");
        for (int j = 0; j < count; ++j) {
            RSlot part = f->slots[op->a + j];
            if (!part.pair || part.array_count || part.span_type || part.list_type ||
                ((part.heap_owned || part.heap_borrowed) && part.wide != wide))
                r_unsupported(e, op->token, "this text join");
            if (j) note(f, op->a + j);
        }
        pair = true;
        break;
    }
    case NEW_LIST:
        if (!f->slots[op->dst].list_type || op->a || op->b || op->c) r_unsupported(e, op->token, "this list");
        pair = true;
        break;
    case ROW_NEW:
        if (!f->slots[op->dst].row_words || op->a || op->b || op->c) r_unsupported(e, op->token, "this record list");
        pair = true;
        break;
    case INSERT: case SORT: case EXTEND: heap_change: {
        RSlot list = f->slots[op->dst];
        Type item = element(list.list_type);
        if (!list.list_type || list.row_words || !list.heap_owned || !same_list(list.list_type, instruction_type(op->imm)) ||
            op->c || op->target || (op->op != INSERT && op->b) ||
            (op->op == SORT && (floating(item) || op->a)) ||
            (op->op == INSERT && items_slot(f, op->dst) && !item_text(f->slots[op->b])) ||
            (op->op == REVERSE && op->a) ||
            (op->op == EXTEND && (!same_list(f->slots[op->a].list_type, list.list_type) || f->slots[op->a].row_words)))
            r_unsupported(e, op->token, "this list change");
        f->calls |= op->op != REVERSE;
        if (op->op == SORT && items_slot(f, op->dst)) e->items_orders = true;
        else if (op->op == SORT) r_heap_note_sort(e, list);
        pair = true;
        break;
    }
    case REMOVE: case POP: {
        RSlot list = f->slots[op->a];
        if (!list.list_type || list.row_words || !list.heap_owned || !same_list(list.list_type, instruction_type(op->imm)) ||
            op->c || op->target || (op->op == POP && op->b) ||
            (op->dst && f->slots[op->dst].pair && !items_slot(f, op->a)))
            r_unsupported(e, op->token, "this list change");
        f->slots[op->a].written = true;
        f->calls |= items_slot(f, op->a);
        pair = op->dst && items_slot(f, op->a);
        break;
    }
    case TEXT_REPEAT: {
        RSlot source = f->slots[op->a], count = f->slots[op->b];
        bool wide = (op->imm & WIDE_TEXT) != 0;
        if (!source.pair || source.array_count || source.span_type || source.list_type || source.table_type ||
            !(source.static_text || source.heap_owned || source.heap_borrowed) || !f->slots[op->dst].heap_owned ||
            ((source.heap_owned || source.heap_borrowed) && source.wide != wide) || count.pair || count.fp || op->c ||
            ((op->imm & GROW_TEXT) && op->dst != op->a) || !integer((Type)(op->imm & 255)))
            r_unsupported(e, op->token, "this text repetition");
        e->repeats = f->calls = true;
        note(f, op->b);
        pair = true;
        break;
    }
    case TRANSCODE: {
        RSlot source = f->slots[op->a];
        Type target = unqualified(op->imm & 255);
        bool widen = target == UTF16;
        if ((target != UTF16 && target != STR && target != UTF8) || op->imm > 255 || op->b || op->c || op->target ||
            !f->slots[op->dst].heap_owned || !source.pair || source.wide == widen || source.array_count ||
            source.span_type || source.list_type || !(source.static_text || source.heap_owned || source.heap_borrowed))
            r_unsupported(e, op->token, "this text conversion");
        if (widen) e->widens = true;
        else e->narrows = true;
        f->calls = true;
        pair = true;
        break;
    }
    case TABLE_CLEAR: case TABLE_NEW: case TABLE_PUT: {
        RSlot table = f->slots[op->dst];
        Type type = (Type)op->imm;
        if (!table.table_type || table.table_type != type || !table.heap_owned || op->c ||
            (op->op == TABLE_CLEAR && (op->a || op->b)) ||
            (op->op != TABLE_CLEAR && (op->a <= 0 || (table_item(type) == UNKNOWN ? op->b != 0 : op->b <= 0))))
            r_unsupported(e, op->token, "this table");
        if (op->target) e->recover = f->handlers = true;
        r_heap_note_table(e, type);
        f->calls = true;
        pair = true;
        break;
    }
    case TABLE_GET: case TABLE_REMOVE: case TABLE_STEP: case TABLE_READ: {
        RSlot table = f->slots[op->a];
        unsigned mode = (unsigned)(op->imm & 255);
        bool text = r_heap_table_text_result(f, op);
        if (!table.table_type || op->c || op->b <= 0 || (op->dst && f->slots[op->dst].pair && !text) ||
            (op->op == TABLE_GET && (mode > LOOKUP_ABSENT || (mode == LOOKUP_VALUE && table_item(table.table_type) == UNKNOWN))) ||
            (op->op == TABLE_REMOVE && (!table.heap_owned || mode > 1 ||
                                        (!mode && table_item(table.table_type) == UNKNOWN))) ||
            (op->op == TABLE_READ && ((op->imm & 1) && table_item(table.table_type) == UNKNOWN)) ||
            (op->op == TABLE_STEP && op->imm))
            r_unsupported(e, op->token, "this table operation");
        if (op->target) e->recover = f->handlers = true;
        r_heap_note_table(e, table.table_type);
        f->calls = true;
        if (op->op == TABLE_STEP) {
            RSlot *cursor = f->slots + op->b;
            if (cursor->pair || cursor->array_count || cursor->span_type || cursor->addressed)
                r_unsupported(e, op->token, "this table operation");
            cursor->written = true;
            cursor->constant = cursor->static_text = false;
            cursor->real = 0;
            ++cursor->uses;
        }
        if (op->op == TABLE_REMOVE) f->slots[op->a].written = true;
        pair = text;
        break;
    }
    case TABLE_EQUAL: {
        RSlot x = f->slots[op->a], y = f->slots[op->b];
        Type value = table_item(x.table_type);
        if (!x.table_type || x.table_type != y.table_type || op->imm || op->c ||
            (value != UNKNOWN && floating(unqualified(value & ~(Type)TAINT))))
            r_unsupported(e, op->token, "comparing these tables");
        r_heap_note_table(e, x.table_type);
        f->calls = true;
        break;
    }
    case ROW_CLONE:
        if (!f->slots[op->dst].row_words || !f->slots[op->dst].heap_owned || op->a != op->dst)
            r_unsupported(e, op->token, "this record list copy");
        note(f, op->dst);
        return;
    case ROW_APPEND: case ROW_SET: case ROW_GET: {
        int list = op->op == ROW_GET ? op->a : op->dst;
        RSlot home = f->slots[list];
        Record *row = op->contract;
        int column = (int)(op->imm / ROW_COLUMN) - 1;
        if (!home.row_words || !row || (Type)(row->type | LIST) != home.list_type || (op->imm & (ROW_COLUMN - 1)) ||
            (op->op == ROW_APPEND && column >= 0) || column >= row->count || op->c)
            r_unsupported(e, op->token, "this record list operation");
        int offset = column < 0 ? 0 : row->fields[column].offset;
        int count = column < 0 ? row->slots : value_slots(row->fields[column].type);
        int values = op->op == ROW_GET ? op->dst : op->a;
        if (offset < 0 || count <= 0 || offset + count > row->slots || values <= 0 ||
            count > native_body(f->instance)->slots - values)
            r_unsupported(e, op->token, "this record list operation");
        f->calls |= op->op == ROW_APPEND;
        if (op->op == ROW_GET) {
            note(f, op->a);
            note(f, op->b);
            for (int k = 0; k < count; ++k) {
                RSlot *slot = f->slots + op->dst + k;
                bool text = string(unit_storage(row->flat[offset + k]));
                if ((slot->pair && !text) || slot->array_count || slot->span_type || slot->addressed ||
                    (text && !slot->heap_borrowed && !slot->heap_owned))
                    r_unsupported(e, op->token, "this record list operation");
                slot->written = true;
                slot->pair |= text;
                slot->constant = slot->static_text = false;
                slot->real = 0;
                ++slot->uses;
            }
            for (int k = 0; k < count; ++k)
                if (string(unit_storage(row->flat[offset + k]))) f->calls = true;
            return;
        }
        for (int k = 0; k < count; ++k)
            if (string(unit_storage(row->flat[offset + k]))) {
                RSlot item = f->slots[op->a + k];
                if (!item.pair || item.array_count || item.span_type || item.list_type || item.table_type ||
                    !(item.static_text || item.heap_owned || item.heap_borrowed) ||
                    ((item.heap_owned || item.heap_borrowed) && item.wide != wide_string(unit_storage(row->flat[offset + k]))))
                    r_unsupported(e, op->token, "this record list operation");
                f->calls = true;
            }
        note(f, op->dst);
        note(f, op->b);
        for (int k = 0; k < count; ++k) note(f, op->a + k);
        return;
    }
    case APPEND:
        if (!f->slots[op->dst].list_type || !same_list(f->slots[op->dst].list_type, instruction_type(op->imm)) || op->b || op->c ||
            (items_slot(f, op->dst) && !item_text(f->slots[op->a])))
            r_unsupported(e, op->token, "this list append");
        if (items_slot(f, op->dst)) f->calls = true;
        if (op->target) e->recover = f->calls = f->handlers = true;
        pair = true;
        break;
    case CONCAT: case TEXT_EXTEND: {
        RSlot x = f->slots[op->a], y = f->slots[op->b];
        bool wide = (op->imm & WIDE_TEXT) != 0;
        if ((op->imm & ~(uint64_t)WIDE_TEXT) || (x.heap_owned || x.heap_borrowed ? x.wide != wide : false) ||
            (y.heap_owned || y.heap_borrowed ? y.wide != wide : false) || !x.pair || !y.pair || x.array_count || y.array_count ||
            x.span_type || y.span_type || !f->slots[op->dst].heap_owned)
            r_unsupported(e, op->token, "this text join");
        pair = true;
        break;
    }
    case VIEW: {
        Type type = instruction_type(op->imm);
        RSlot source = f->slots[op->a];
        if (r_fixed_array_type(type) && !op->contract &&
            (source.array_count || source.span_type)) {
            Type previous = source.array_count ? source.array_type : source.span_type;
            if (type != previous) r_unsupported(e, op->token, "this scalar slice element layout");
            scalar_span_home(e, f, op, type, source.array_count ? source.array_root : source.span_root);
            note(f, op->a);
            note(f, op->b);
            note(f, op->b + 1);
            if (op->target) e->recover = f->calls = f->handlers = true;
            return;
        }
        if (type == LIST && source.row_words && f->slots[op->dst].heap_borrowed) type = source.list_type;
        if ((r_heap_list_type(type) || r_heap_row_words(type)) && source.list_type == type &&
            f->slots[op->dst].heap_borrowed) {
            f->slots[op->dst].list_type = type;
            pair = true;
            note(f, op->b + 1);
            break;
        }
        if (!string(type)) r_unsupported(e, op->token, "this sequence view");
        if (!source.static_text && !source.heap_borrowed && !source.heap_owned)
            r_unsupported(e, op->token, "this nonstatic text view");
        if (!wide_string(type) && unqualified(type) != UTF8) f->views = true;
        pair = true;
        static_text = source.static_text;
        note(f, op->b + 1);
        break;
    }
    case POINTER_ADDRESS: {
        if (!plain_group(op->imm)) r_unsupported(e, op->token, "this pointer target");
        int count = value_slots(op->imm);
        if (op->a <= 0 || count > native_body(f->instance)->slots - op->a)
            fatal("invalid pointer target extent");
        for (int j = 0; j < count; ++j) {
            RSlot *slot = f->slots + op->a + j;
            slot->addressed = true;
            slot->constant = false;
            ++slot->uses;
        }
        break;
    }
    case POINTER_VIEW: {
        RSlot source = f->slots[op->a];
        if (!source.array_count || f->slots[source.array_root].array_indirect || op->contract || op->scratch ||
            source.array_type != (Type)(op->imm & ~UINT64_C(0x80000000)) ||
            op->cell_extent != element_bytes(element(source.array_type)))
            r_unsupported(e, op->token, "this indexed pointer origin");
        break;
    }
    case POINTER_GET: case POINTER_SET:
        if (!op->cell_type || !scalar_word(op->cell_type) || op->imm || op->scratch)
            r_unsupported(e, op->token, "this indexed pointer cell");
        if (op->op == POINTER_SET) {
            note(f, op->dst);
            note(f, op->a);
            // Direct scalar cell stores cannot allocate or fail.
            if (op->reasons & ~(1u << E_MEMORY))
                r_unsupported(e, op->token, "this indexed pointer store failure");
            return;
        }
        break;
    case POINTER_EQUAL: break;
    case POINTER_LOAD: case POINTER_OFFSET: case POINTER_STORE:
        if (op->imm > INT32_MAX / 8) fatal("invalid pointer field offset");
        break;
    case ARRAY_STORAGE: {
        Type type = instruction_type(op->imm);
        uint32_t count = (uint32_t)(op->imm >> 32);
        unsigned mode = array_mode(op->imm);
        if (op->contract || (op->imm & (PACK_OWNED | PACK_LAZY)) ||
            (mode != ARRAY_VALUES && mode != ARRAY_ZERO && mode != ARRAY_COPY))
            r_unsupported(e, op->token, "this fixed array storage");
        array_home(e, f, op, type, count, (unsigned)op->dst);
        if (mode == ARRAY_VALUES) {
            if (!op->a || count > MAX_ARGS) fatal("invalid fixed array initializer");
            for (unsigned j = 0; j < count; ++j) note(f, op->a + (int)j);
        } else if (mode == ARRAY_COPY) {
            RSlot source = f->slots[op->a];
            bool fixed=source.array_count==count && source.array_type==type;
            bool span=source.span_type==type && source.span_root &&
                      source.span_root!=f->slots[op->dst].array_root;
            if (!fixed && !span)
                r_unsupported(e, op->token, "copying into a fixed scalar array");
            note(f, op->a);
        }
        if (op->target) e->recover = f->calls = f->handlers = true;
        return;
    }
    case REVERSE:
        if (f->slots[op->dst].list_type && !f->slots[op->dst].array_count) goto heap_change;
        if (!f->slots[op->dst].array_count || f->slots[f->slots[op->dst].array_root].array_indirect ||
            op->a || op->b || op->c || op->contract || f->slots[op->dst].array_type!=instruction_type(op->imm) ||
            (op->reasons & ~(1u<<E_MEMORY)))
            r_unsupported(e,op->token,"this mutable fixed scalar reverse");
        note(f,op->dst);
        return;
    case SET:
        if (f->slots[op->dst].list_type && same_list(f->slots[op->dst].list_type, instruction_type(op->imm)) &&
            !path_indices(op)) {
            if (items_slot(f, op->dst)) {
                if (!item_text(f->slots[op->a]) || !f->slots[op->dst].heap_owned)
                    r_unsupported(e, op->token, "this text list change");
                f->calls = true;
            }
            note(f, op->dst);
            note(f, op->a);
            note(f, op->b);
            if (op->target) e->recover = f->calls = f->handlers = true;
            return;
        }
        if (!f->slots[op->dst].array_count || f->slots[f->slots[op->dst].array_root].array_indirect || path_indices(op) ||
            f->slots[op->dst].array_type != instruction_type(op->imm))
            r_unsupported(e, op->token, "this mutable collection storage");
        note(f, op->dst);
        note(f, op->a);
        note(f, op->b);
        if (op->target) e->recover = f->calls = f->handlers = true;
        return;
    case COPY:
        if (f->slots[op->a].span_type) {
            RSlot source = f->slots[op->a];
            if (source.span_type != (Type)op->imm)
                r_unsupported(e, op->token, "converting a scalar slice");
            if (op->a != op->dst) {
                scalar_span_home(e, f, op, source.span_type, source.span_root);
                note(f, op->a);
            }
            return;
        }
        if (f->slots[op->a].array_count) {
            RSlot source = f->slots[op->a];
            if (source.array_type != (Type)op->imm)
                r_unsupported(e, op->token, "converting a fixed scalar array");
            if (op->a == op->dst) return;
            bool packet = fixed_call_packet(e, f, op);
            unsigned root = packet || last_fixed_move(f, op) ? source.array_root : (unsigned)op->dst;
            array_home(e, f, op, source.array_type, source.array_count, root);
            f->slots[op->dst].array_packet = packet;
            note(f, op->a);
            return;
        }
        if (f->slots[op->dst].list_type && same_list(f->slots[op->a].list_type, f->slots[op->dst].list_type)) {
            pair = true;
            break;
        }
        if (f->slots[op->dst].table_type && f->slots[op->a].table_type == f->slots[op->dst].table_type) {
            r_heap_note_table(e, f->slots[op->dst].table_type);
            pair = true;
            break;
        }
        if (!basic(op->imm)) r_unsupported(e, op->token, "copying this value");
        if (r_function_view(op->imm)) {
            pair = true;
            break;
        }
        pair = string(op->imm);
        if (pair && !f->slots[op->a].static_text && !f->slots[op->dst].heap_owned && !f->slots[op->dst].heap_borrowed)
            r_unsupported(e, op->token, "copying nonstatic text in this native subset");
        static_text = pair && f->slots[op->a].static_text;
        break;
    case BORROW_VIEW:
        if (!op->receiver || op->receiver->count || !r_view_target(e->program, op->receiver, op->contract))
            r_unsupported(e, op->token, "a function value that captures variables");
        pair = true;
        break;
    case CLONE:
        // The supported RISC text operations cannot modify bytes or
        // observe their address. An explicit copy of a proven static
        // span therefore has an equivalent immutable representation.
        // Reject all nonstatic origins; a future mutable text path must
        // materialize independent storage before allowing modification.
        if (f->slots[op->dst].heap_owned && f->slots[op->dst].list_type &&
            same_list(f->slots[op->a].list_type, f->slots[op->dst].list_type)) {
            pair = true;
            break;
        }
        if (f->slots[op->dst].heap_owned && f->slots[op->dst].table_type &&
            f->slots[op->a].table_type == f->slots[op->dst].table_type) {
            r_heap_note_table(e, f->slots[op->dst].table_type);
            pair = true;
            break;
        }
        if (!string(op->imm) || text_view_type(op->imm) ||
            (!f->slots[op->a].static_text && !f->slots[op->dst].heap_owned))
            r_unsupported(e, op->token, "copying owned nonstatic storage");
        pair = true;
        static_text = f->slots[op->a].static_text;
        break;
    case COUNT: case FIND: case SUBSTRING: {
        Type type = instruction_type(op->imm);
        RSlot source = f->slots[op->a];
        Type fixed = r_sequence_type(source);
        if (op->op != SUBSTRING && op->b && items_slot(f, op->a)) {
            if (!item_text(f->slots[op->b])) r_unsupported(e, op->token, "this text list search");
            e->items_orders = f->calls = true;
            break;
        }
        if (op->op != SUBSTRING && fixed && op->b) {
            Type item = element(fixed);
            if (!integer(item) && unqualified(item) != BOOL) r_unsupported(e, op->token, "this sequence search");
            note(f, op->a);
            note(f, op->b);
            break;
        }
        if (op->op != SUBSTRING && !string(type)) r_unsupported(e, op->token, "this sequence search");
        if (op->op == COUNT && !op->b) break;
        bool wide = op->op == SUBSTRING ? (op->imm & WIDE_TEXT) != 0 : wide_string(type);
        f->calls = f->searches = e->searches[wide] = true;
        break;
    }
    case STRING_OP: {
        unsigned method = op->imm & 255;
        if (method == SPLIT && items_slot(f, op->dst)) {
            RSlot limit = op->c ? f->slots[op->c] : (RSlot){0};
            if (!item_text(f->slots[op->a]) || !item_text(f->slots[op->b]) || !f->slots[op->dst].heap_owned ||
                f->slots[op->a].wide || limit.pair || limit.fp)
                r_unsupported(e, op->token, "this text split");
            e->items = e->items_splits = f->calls = true;
            note(f, op->c);
            pair = true;
            break;
        }
        if (r_heap_owned_method(op)) {
            RSlot source = f->slots[op->a];
            if (!source.pair || source.array_count || source.span_type || source.list_type || source.table_type ||
                !(source.static_text || source.heap_owned || source.heap_borrowed) || !f->slots[op->dst].heap_owned ||
                ((source.heap_owned || source.heap_borrowed) && source.wide != wide_string((Type)(op->imm >> 8))))
                r_unsupported(e, op->token, "this text method");
            r_heap_note_text_method(e, op);
            f->calls = true;
            pair = true;
            break;
        }
        if (method == JOIN && items_slot(f, op->a)) {
            if (!item_text(f->slots[op->b]) || !f->slots[op->dst].heap_owned || op->c)
                r_unsupported(e, op->token, "this text join");
            e->items_joins = f->calls = true;
            pair = true;
            break;
        }
        if (!string(op->imm >> 8) || ((method < STRIP || method > ENDS) && method != VALIDATE))
            r_unsupported(e, op->token, "this string method");
        if (method >= STRIP && method <= RSTRIP && op->b) f->calls = true;
        pair = method != STARTS && method != ENDS;
        if (pair && !f->slots[op->a].static_text && !f->slots[op->a].heap_borrowed && !f->slots[op->a].heap_owned)
            r_unsupported(e, op->token, "this nonstatic text method");
        static_text = pair && f->slots[op->a].static_text;
        break;
    }
    case REDUCE: {
        RSlot source = f->slots[op->a];
        unsigned method = (unsigned)(op->imm >> 8) & 255;
        Type type = r_sequence_type(source);
        if (!type || !integer(element(type)) ||
            (op->imm >> 16) || (method != SUM && method != MINIMUM && method != MAXIMUM))
            r_unsupported(e, op->token, "this fixed array reduction");
        break;
    }
    case CHECK_INDEX:
        if (f->slots[op->a].row_words) {
            note(f, op->a);
            note(f, op->b);
            return;
        }
        break;
    case CONSTANT: case CONVERT: case MATH: case COMPARE: case INTRINSIC:
    case LENGTH: case ITER_BEGIN: case ITER_END:
    case ITER_LOAD: case ITER_NEXT: break;
    case GET:
        pair = items_slot(f, op->a);
        break;
    case TABLE_COLLECT: {
        Type list = instruction_type(op->imm);
        if (!f->slots[op->a].table_type || !f->slots[op->dst].heap_owned || f->slots[op->dst].list_type != list ||
            (op->imm & ~(uint64_t)(TABLE_VALUES | 255 | LIST_LEVELS)) || op->b || op->c)
            r_unsupported(e, op->token, "this table column");
        Type table = f->slots[op->a].table_type;
        Type column = op->imm & TABLE_VALUES ? table_item(table) : table_key(table);
        if (column == UNKNOWN || unqualified(column & ~(Type)TAINT) != unqualified(element(list) & ~(Type)TAINT))
            r_unsupported(e, op->token, "this table column");
        r_heap_note_collect(e, list);
        f->calls = true;
        pair = true;
        break;
    }
    case PARSE_INT: break;
    case POWER_MOD:
        f->calls = e->powers = true;
        break;
    case UNIT_SCALE:
        if (floating(op->imm & 255)) break;
        if (!integer(op->imm & 255)) r_unsupported(e, op->token, "this unit conversion");
        e->scales = f->calls = e->powers = true;
        break;
    case PRINT:
        if (f->slots[op->a].table_type && f->slots[op->a].table_type == (Type)op->imm) {
            Type value = table_item(f->slots[op->a].table_type);
            r_heap_note_table_print(e, f->slots[op->a].table_type);
            e->writes = f->calls = f->decimal = e->prints = true;
            if (value != UNKNOWN && floating(unqualified(value & ~(Type)TAINT))) e->prints_real = f->shows_real = true;
            break;
        }
        if (f->slots[op->a].list_type && !f->slots[op->a].row_words &&
            (f->slots[op->a].list_type == instruction_type(op->imm) ||
             (items_slot(f, op->a) && r_text_list_type(instruction_type(op->imm))))) {
            r_heap_note_list_print(e, f->slots[op->a]);
            e->writes = f->calls = f->decimal = true;
            break;
        }
        if (!basic(op->imm)) r_unsupported(e, op->token, "printing this value");
        e->writes = f->calls = true;
        if (integer(op->imm)) e->prints = f->decimal = true;
        if (floating(op->imm)) e->prints_real = f->shows_real = true;
        if (wide_string(op->imm)) e->prints_wide = f->shows_wide = true;
        break;
    case INVOKE: {
        RFunction *callee = r_callee(e, r_invoke_target(op));
        if (!op->tail && callee->incoming > f->outgoing) f->outgoing = callee->incoming;
        if (op->tail && (op->tail != TAIL_CALL || f->incoming < callee->incoming))
            fatal("unplanned native tail argument area");
        if (callee->outcome_return_bytes > f->outcome_bytes) f->outcome_bytes = callee->outcome_return_bytes;
        for (int j = 0; j < op->callee->arguments; ++j) {
            RSlot actual = f->slots[op->a + j], formal = callee->slots[j + 1];
            if (actual.span_type) r_unsupported(e, op->token, "this scalar slice call layout");
            if (op->tail && formal.array_count) r_unsupported(e, op->token, "a fixed array in a tail call");
            if (formal.static_text && !actual.static_text)
                r_unsupported(e, op->token, "this nonstatic text argument");
            if (formal.list_type && ((actual.list_type != formal.list_type &&
                                      !(r_text_list_type(actual.list_type) && r_text_list_type(formal.list_type))) ||
                                     !heap_slot(actual)))
                r_unsupported(e, op->token, "this list argument");
            if (formal.array_count && (actual.array_type != formal.array_type ||
                                         actual.array_count != formal.array_count))
                r_unsupported(e, op->token, "this fixed array call layout");
            if (j) note(f, op->a + j);
        }
        f->calls = true;
        static_text = string(op->callee->result) && !e->heap;
        pair = r_pair_type(op->callee->result);
        Record *returned = callee->result_words ? record(unit_storage(op->callee->result)) : NULL;
        for (int k = 1; op->dst && returned && k < returned->slots; ++k) {
            RSlot *part = f->slots + op->dst + k;
            bool text = string(unit_storage(returned->flat[k]));
            part->pair |= r_function_view(unit_storage(returned->flat[k]));
            part->static_text = part->written ? part->static_text && text && !e->heap : text && !e->heap;
            part->written = true;
            part->constant = false;
            part->pair |= string(unit_storage(returned->flat[k]));
            ++part->uses;
        }
        if (returned) {
            pair = string(unit_storage(returned->flat[0]));
            static_text = pair && !e->heap;
        }
        break;
    }
    case ATOMIC_ADDRESS:
        if (!op->cell) {
            RSlot *slot = f->slots + op->c;
            slot->addressed = true;
            slot->constant = false;
            ++slot->uses;
        }
        break;
    case ATOMIC_OP: {
        AtomicAction action = (op->imm >> 8) & 255;
        Type type = op->imm & 255;
        unsigned bytes = type == BOOL ? 1 : width(type) / 8;
        if (type != BOOL && !integer(type)) r_unsupported(e, op->token, "this atomic operation");
        if ((op->imm & ATOMIC_INDIRECT) && !e->arm && bytes < 4 && action != ATOM_LOAD && action != ATOM_STORE)
            r_unsupported(e, op->token, "a narrow atomic update through a pointer");
        if (op->imm & ATOMIC_INDIRECT) note(f, op->c);
        else if (!op->cell) {
            RSlot *slot = f->slots + op->c;
            slot->addressed = true;
            slot->constant = false;
            ++slot->uses;
        }
        break;
    }
    default: r_unsupported(e, op->token, "this operation");
    }
    if (op->target) e->recover = f->calls = f->handlers = true;
    note(f, op->a);
    note(f, op->b);
    note(f, op->c);
    if (op->dst) {
        RSlot *slot = f->slots + op->dst;
        if (slot->array_count || slot->span_type)
            r_unsupported(e, op->token, "overwriting a native scalar collection");
        if (!f->calls) {
            Type type = UNKNOWN;
            if (op->op == MATH || op->op == UNIT_SCALE) type = unqualified(op->imm & 255);
            if (op->op == INTRINSIC && (op->imm >> 8) != INTEGER_SQRT) type = unqualified(op->imm & 255);
            if (op->op == COPY) type = unqualified(unit_storage(op->imm));
            if (op->op == CONVERT) type = unqualified(op->imm >> 8);
            if (!slot->written) slot->real = floating(type) ? type : 0;
            else if (slot->real != type) slot->real = 0;
            if (slot->real) f->uses_real = true;
        }
        slot->text_literal = !slot->written && !slot->addressed && (op->op == TEXT || op->op == TEXT16);
        slot->constant = !slot->written && !slot->addressed && op->op == CONSTANT;
        if (slot->constant) slot->bits = op->imm;
        slot->pair |= pair;
        slot->static_text = !slot->heap_owned && (slot->written ? slot->static_text && static_text : static_text);
        slot->written = true;
        ++slot->uses;
    }
}

typedef struct {
    int first, last, write, end;
    bool blocked;
} RSpanLoan;

static bool scalar_span_read(Opcode op) {
    switch (op) {
    case VIEW: case COPY: case LENGTH: case GET: case CHECK_INDEX:
    case ITER_BEGIN: case ITER_END: case ITER_LOAD: case ITER_NEXT: case REDUCE:
        return true;
    default: return false;
    }
}

static bool is_scalar_span(RFunction *f, int slot) {
    return slot > 0 && slot < native_body(f->instance)->slots && f->slots[slot].span_type;
}

static void span_use(RFunction *f, RSpanLoan *loans, int slot, int pc) {
    if (slot <= 0 || slot >= native_body(f->instance)->slots || !f->slots[slot].span_type) return;
    RSpanLoan *loan = loans + f->slots[slot].span_root;
    if (!loan->first) loan->first = pc;
    loan->last = pc;
}

/* Each scalar slice names one compiler-known array payload. Check its
 * lexical generation using the same bounded rewind/interval rule as
 * local native text loans. A DROP of an inline array has no runtime
 * action; actual writes to that payload, even through last-use aliases,
 * are the events that may invalidate the view. Reject unmodelled pointer
 * mutations or escaping slices rather than add a runtime owner. */
static void prove_scalar_spans(Risc *e, RFunction *f) {
    int n = native_body(f->instance)->slots;
    bool any = false;
    for (int j = 1; j < n; ++j) any |= f->slots[j].span_type != 0;
    if (!any) return;
    if (f->instance->pointers) r_unsupported(e, f->instance->function->name, "scalar slices with pointer aliases");
    RSpanLoan *loans = allocate((size_t)n * sizeof(*loans));
    int operations = 1;
    for (Instruction *op = f->first; op; op = op->next) {
        ++operations;
        if (op->op == LABEL) op->target->position = (size_t)operations;
        if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || omitted_check(op)) continue;
        bool fixed_copy=op->op==ARRAY_STORAGE && array_mode(op->imm)==ARRAY_COPY &&
                        f->slots[op->dst].array_count;
        if ((is_scalar_span(f, op->a) && !scalar_span_read(op->op) && !fixed_copy) ||
            is_scalar_span(f, op->b) || is_scalar_span(f, op->c) ||
            (is_scalar_span(f, op->dst) && op->op != VIEW && op->op != COPY))
            r_unsupported(e, op->token, "this scalar slice operation");
        span_use(f, loans, op->dst, operations);
        span_use(f, loans, op->a, operations);
        span_use(f, loans, op->b, operations);
        span_use(f, loans, op->c, operations);
    }
    int *rewind = allocate(((size_t)operations + 1) * sizeof(*rewind));
    for (int j = 1; j <= f->instance->arguments; ++j)
        if (f->slots[j].array_count && loans[j].first) loans[j].write = 1;
    int pc = 1;
    for (Instruction *op = f->first; op; op = op->next) {
        ++pc;
        if (op->target && op->op != LABEL) {
            if (!op->target->position || op->target->position > (size_t)operations)
                r_unsupported(e, op->token, "this scalar slice control-flow edge");
            if (op->target->position < (size_t)pc)
                rewind[op->target->position] = pc;
        }
        if (omitted_check(op) || op->op == DROP || op->op == IF_TAG ||
            op->op == IF_REASON || !op->dst) continue;
        RSlot target = f->slots[op->dst];
        if (!target.array_count) continue;
        RSpanLoan *loan = loans + target.array_root;
        if (!loan->first) continue;
        if (op->op == COPY && f->slots[op->a].array_root == target.array_root) continue;
        // Payload writes, including reversing an array, invalidate a
        // live borrowed range unless the interval proof says otherwise.
        if (op->op != COPY && op->op != SET && op->op != ARRAY_STORAGE && op->op != REVERSE)
            r_unsupported(e, op->token, "this scalar slice owner mutation");
        text_loan_owner_event(loan->first, loan->last, pc, false, &loan->write, &loan->end, &loan->blocked);
    }
    text_loan_rewinds(rewind, operations);
    for (int j = 1; j < n; ++j) {
        RSpanLoan loan = loans[j];
        if (loan.first && (loan.blocked ||
            !text_loan_interval(loan.first, loan.last, loan.write, loan.end,
                                rewind[loan.write], rewind[loan.last])))
            r_unsupported(e, f->instance->function->name, "a scalar slice requiring an independent snapshot");
    }
}

/* Coalesce copies of an immutable native word/span with its original
 * home. A single textual definition is not enough inside a loop: the
 * root must be outside all back-edge intervals (or an unmodified formal).
 * Copies may themselves execute repeatedly, because their root cannot
 * change. Pointer-addressed frames use the ordinary independent homes. */
static void coalesce_immutable_words(RFunction *f) {
    Instance *body = native_body(f->instance);
    if (f->instance->pointers || f->instance->resources || body->pointers || body->resources) return;
    int operations = 0, n = body->slots;
    bool copies = false;
    for (Instruction *op = f->first; op; op = op->next) {
        ++operations;
        if (op->op == POINTER_ADDRESS || op->op == POINTER_VIEW || op->op == POINTER_STORE ||
            op->op == POINTER_SET) return;
        copies |= op->op == COPY && op->a && op->dst != op->a &&
                  (integer(op->imm) || unqualified(op->imm) == BOOL || string(op->imm));
    }
    if (!copies) return;
    Instruction **code = allocate(((size_t)operations + 1) * sizeof(*code));
    int *rewind = allocate(((size_t)operations + 1) * sizeof(*rewind));
    int *definitions = allocate((size_t)n * sizeof(*definitions));
    unsigned char *writes = allocate((size_t)n);
    for (int j = 1; j <= f->instance->arguments; ++j) writes[j] = 1;
    int pc = 0;
    for (Instruction *op = f->first; op; op = op->next) {
        code[++pc] = op;
        if (op->op == LABEL) op->target->position = (size_t)pc;
        if (!omitted_check(op) && op->op == TABLE_STEP && op->b > 0 && op->b < n) writes[op->b] = 2;
        if (omitted_check(op) || !op->dst || op->op == DROP || op->op == IF_TAG ||
            op->op == IF_REASON || (op->op == COPY && op->dst == op->a)) continue;
        int count = instruction_output_slots(op);
        if (op->dst <= 0 || op->dst >= n || count < 0 || count > n - op->dst)
            return;
        for (int j = 0; j < count; ++j) {
            int slot = op->dst + j;
            if (writes[slot] < 2) ++writes[slot];
            definitions[slot] = pc;
        }
    }
    for (pc = 1; pc <= operations; ++pc) {
        Instruction *op = code[pc];
        if (!op->target || op->op == LABEL || omitted_check(op)) continue;
        size_t target = op->target->position;
        if (!target || target > (size_t)operations || code[target]->op != LABEL || code[target]->target != op->target)
            return;
        if (target <= (size_t)pc) rewind[target] = pc;
    }
    text_loan_rewinds(rewind, operations);
    for (pc = 1; pc <= operations; ++pc) {
        Instruction *op = code[pc];
        if (omitted_check(op) || op->op != COPY || op->a <= 0 || op->dst <= 0 ||
            op->a == op->dst || op->dst <= f->instance->arguments ||
            op->a >= n || op->dst >= n || op->target || op->reasons || op->resource || op->pins ||
            !(integer(op->imm) || unqualified(op->imm) == BOOL || string(op->imm))) continue;
        RSlot *dst = f->slots + op->dst, *source = f->slots + op->a;
        unsigned root = source->word_alias ? source->word_alias : (unsigned)op->a;
        RSlot *owner = f->slots + root;
        int def = definitions[root];
        bool formal = root <= (unsigned)f->instance->arguments;
        if (writes[op->dst] != 1 || !risc_immutable_root(writes[root], formal, def, pc, rewind[def]) ||
            !owner->written || !dst->written || root == (unsigned)op->dst ||
            dst->addressed || owner->addressed || dst->array_count || owner->array_count ||
            dst->span_type || owner->span_type || dst->constant || dst->pair != owner->pair ||
            dst->heap_owned || owner->heap_owned || dst->heap_borrowed || owner->heap_borrowed ||
            dst->real || owner->real) continue;
        dst->word_alias = root;
        owner->uses += dst->uses;
    }
}

static void assign(Risc *e, RFunction *f) {
    // A move may share one payload only when both slot definitions are
    // unique. A later reinitialization must not overwrite the moved value.
    for (Instruction *op = f->first; op; op = op->next) {
        if ((op->op == ARRAY_STORAGE || op->op == COPY) && op->dst &&
            f->slots[op->dst].definitions < 2) ++f->slots[op->dst].definitions;
        packet_reads(f, op);
    }
    r_heap_slots(e, f);
    for (Instruction *op = f->first; op; op = op->next) observe(e, f, op);
    prove_scalar_spans(e, f);
    coalesce_immutable_words(f);
    int n = native_body(f->instance)->slots;
    for (int j = 1; j < n; ++j)
        if (f->slots[j].array_packet && f->slots[j].uses != 2)
            r_unsupported(e, f->instance->function->name, "a shared fixed array call packet");
    unsigned next = 0, limit = f->calls ? 10 : 8;
    if (!f->calls) {
        for (int j = 0; j < f->instance->arguments; ++j) {
            if (f->args[j].fp || f->args[j].index >= 8) continue;
            RSlot *slot = f->slots + j + 1;
            next = f->args[j].index + 1 + slot->pair;
            if (next <= 8 && !slot->addressed) slot->reg = (uint8_t)(RR_A0 + f->args[j].index + 1);
        }
        if (f->uses_real) r_place_reals(e, f);
    }
    while (next < limit) {
        RSlot *best = NULL;
        for (int j = 1; j < n; ++j) {
            RSlot *slot = f->slots + j;
            if (!slot->uses || slot->reg || slot->fp || slot->constant || slot->addressed ||
                slot->word_alias || next + slot->pair >= limit) continue;
            if (!best || slot->uses > best->uses) best = slot;
        }
        if (!best) break;
        best->reg = (uint8_t)((f->calls ? RR_S0 : RR_A0) + next + 1);
        next += 1 + best->pair;
    }
    if (f->calls) f->saved = next;
    unsigned words = f->outgoing + f->saved + f->calls;
    for (int j = 1; j < n; ++j) {
        RSlot *slot = f->slots + j;
        if (slot->reg || slot->fp || slot->constant || slot->word_alias || (!slot->uses && !slot->written)) continue;
        if (slot->array_count && slot->array_root != (unsigned)j) continue;
        if (slot->array_count && !slot->array_indirect) {
            size_t payload_words;
            if (!direct_array_words(slot->array_count, element_bytes(element(slot->array_type)), &payload_words))
                fatal("invalid fixed array payload");
            if (words > (unsigned)(INT32_MAX / 8 - 2) || payload_words > (size_t)(INT32_MAX / 8 - 2) - words)
                r_unsupported(e, f->instance->function->name, "this fixed array frame size");
            slot->offset = words * 8;
            words += (unsigned)payload_words;
        } else {
            if (words > (unsigned)(INT32_MAX / 8 - 4))
                r_unsupported(e, f->instance->function->name, "this native frame size");
            slot->offset = words * 8;
            words += 1 + slot->pair;
        }
    }
    for (int j = 1; j < n; ++j) {
        RSlot *slot = f->slots + j;
        if (slot->array_count) slot->offset = f->slots[slot->array_root].offset;
        if (slot->word_alias) {
            RSlot owner = f->slots[slot->word_alias];
            if (owner.word_alias || owner.fp) fatal("invalid immutable native word home");
            slot->reg = owner.reg;
            slot->offset = owner.offset;
            slot->constant = owner.constant;
            slot->bits = owner.bits;
        }
    }
    Function *fn = f->instance->function;
    if (local_stack_limit(fn)) {
        if (words > (unsigned)(INT32_MAX / 8 - 4)) r_unsupported(e, fn->name, "this native frame size");
        f->limit_slot = 8 * words++;
    }
    if (heap_budget(e, fn)) {
        if (words > (unsigned)(INT32_MAX / 8 - 4)) r_unsupported(e, fn->name, "this native frame size");
        f->budget_slot = 8 * words;
        words += 2;
    }
    if (fn->recursion) {
        if (e->depth_at + 8 > e->depth_end) fatal("unplanned recursion limit");
        f->depth_at = (unsigned)e->depth_at;
        e->depth_at += 8;
    }
    f->outcome_forward = risc_outcome_forward(f->outcome_bytes, f->outcome_return_bytes, f->outcome_catches);
    if (f->outcome_bytes) {
        unsigned local = f->outcome_forward ? 0 : (f->outcome_bytes + 7) / 8;
        unsigned needed = local + (f->outcome_return_bytes != 0);
        if (words > (unsigned)(INT32_MAX / 8 - 4) - needed)
            r_unsupported(e, fn->name, "this native outcome frame size");
        f->outcome_at = words * 8;
        words += local;
        if (f->outcome_return_bytes) f->outcome_return_at = 8 * words++;
    }
    f->frame = (words * 8 + 15) & ~15u;
    e->program->risc[f->instance->ordinal].frame = f->frame;
}

typedef struct {
    unsigned *parents, *first, *next;
} RiscTailGroups;

static unsigned risc_tail_root(unsigned *parents, unsigned j) {
    while (parents[j] != j) {
        parents[j] = parents[parents[j]];
        j = parents[j];
    }
    return j;
}

static RiscTailGroups risc_tail_groups(Risc *e) {
    Program *p = e->program;
    unsigned count = p->instance_count;
    RiscTailGroups g = {.parents = allocate(count * sizeof(unsigned)),
                        .first = allocate(count * sizeof(unsigned)),
                        .next = allocate(count * sizeof(unsigned))};
    bool *seen = allocate(count * sizeof(bool));
    unsigned *order = allocate(count * sizeof(unsigned));
    typedef struct { Instance *from; unsigned edge; } Reverse;
    Reverse *walk = allocate(count * sizeof(Reverse));
    unsigned *work = allocate(count * sizeof(unsigned));
    for (unsigned j = 0; j < count; ++j) g.parents[j] = g.first[j] = g.next[j] = UINT_MAX;
    // First finish the reverse tail graph. The second, forward walk
    // groups its strongly connected components; one-way jumps need
    // no extra frame in the terminal function's independent callers.
    unsigned done = 0;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->retained || seen[i->ordinal]) continue;
        seen[i->ordinal] = true;
        unsigned depth = 1;
        walk[0] = (Reverse){i, 0};
        while (depth) {
            Reverse *step = &walk[depth - 1];
            if (step->edge == step->from->caller_count) {
                order[done++] = step->from->ordinal;
                --depth;
                continue;
            }
            Caller via = step->from->callers[step->edge++];
            if (!via.instance->retained || !via.op || via.op->tail != TAIL_CALL ||
                via.op->inactive || seen[via.instance->ordinal]) continue;
            seen[via.instance->ordinal] = true;
            walk[depth++] = (Reverse){via.instance, 0};
        }
    }
    while (done) {
        unsigned head = order[--done];
        if (g.parents[head] != UINT_MAX) continue;
        unsigned depth = 1;
        work[0] = head;
        g.parents[head] = head;
        while (depth) {
            unsigned j = work[--depth];
            RFunction *f = &e->functions[j];
            g.next[j] = g.first[head];
            g.first[head] = j;
            for (Instruction *op = f->first; op; op = op->next) {
                if (op->tail != TAIL_CALL || op->inactive) continue;
                unsigned child = op->callee->ordinal;
                if (g.parents[child] != UINT_MAX) continue;
                g.parents[child] = head;
                work[depth++] = child;
            }
        }
    }

    // A function needs only the incoming area required along its
    // own reachable tail edges. Propagate successor capacity before
    // assigning frames; ordinary calls reserve this exact area.
    bool changed;
    size_t budget = 50000000;
    do {
        changed = false;
        for (Instance *i = p->instances; i; i = i->next) {
            if (!i->retained) continue;
            RFunction *f = r_callee(e, i);
            for (Instruction *op = f->first; op; op = op->next) {
                if (!budget--) error(op->token, "native tail capacity proof limit reached");
                if (op->tail != TAIL_CALL || op->inactive) continue;
                RFunction *callee = r_callee(e, op->callee);
                if (f->incoming < callee->incoming) {
                    f->incoming = callee->incoming;
                    changed = true;
                }
                if (f->outcome_return_bytes < callee->outcome_return_bytes) {
                    f->outcome_return_bytes = callee->outcome_return_bytes;
                    changed = true;
                }
            }
            if (f->outcome_bytes < f->outcome_return_bytes) f->outcome_bytes = f->outcome_return_bytes;
        }
    } while (changed);
    return g;
}

typedef struct {
    unsigned head, member;
    Instruction *next;
    size_t child, peak;
} Walk;

static unsigned helper_stack(RFunction *f) {
    if (f->shows_real) return R_REAL_FRAME;
    if (f->shows_wide) return R_TEXT_FRAME;
    if (f->searches) return R_SEARCH_FRAME;
    return f->decimal ? 32 : 0;
}

static Walk risc_tail_walk(Risc *e, RiscTailGroups g, unsigned head) {
    unsigned member = g.first[head];
    RFunction *f = &e->functions[member];
    return (Walk){.head = head, .member = member, .next = f->first, .child = helper_stack(f)};
}

static void peaks(Risc *e, RiscTailGroups groups) {
    Program *p = e->program;
    Walk *stack = allocate((size_t)p->instance_count * sizeof(*stack));
    uint8_t *seen = allocate((size_t)p->instance_count);
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->retained) continue;
        unsigned head = risc_tail_root(groups.parents, i->ordinal);
        if (seen[head]) continue;
        stack[0] = risc_tail_walk(e, groups, head);
        seen[head] = 1;
        int depth = 1;
        while (depth) {
            Walk *step = stack + depth - 1;
            Instruction *op = step->next;
            if (!op) {
                RiscSize *size = p->risc + step->member;
                size_t cost = step->child > SIZE_MAX - size->frame ? SIZE_MAX : size->frame + step->child;
                if (step->peak < cost) step->peak = cost;
                step->member = groups.next[step->member];
                if (step->member != UINT_MAX) {
                    RFunction *f = &e->functions[step->member];
                    step->next = f->first;
                    step->child = helper_stack(f);
                    continue;
                }
                for (unsigned j = groups.first[step->head]; j != UINT_MAX; j = groups.next[j]) {
                    p->risc[j].peak = step->peak;
                    if (step->peak > 16384 && e->functions[j].instance->reachable) e->guard = true;
                }
                seen[step->head] = 2;
                --depth;
                continue;
            }
            if (op->op == INVOKE && !op->inactive) {
                bool tail = op->tail == TAIL_CALL;
                unsigned child_head = risc_tail_root(groups.parents, op->callee->ordinal);
                RiscSize *size = p->risc + step->member;
                if (tail && child_head == step->head) {
                    size->site = op->token;
                    size->child = op->callee;
                    size->tail = true;
                } else {
                    if (!seen[child_head]) {
                        stack[depth++] = risc_tail_walk(e, groups, child_head);
                        seen[child_head] = 1;
                        continue;
                    }
                    size_t cost = seen[child_head] == 1 ? SIZE_MAX : p->risc[groups.first[child_head]].peak;
                    if (tail) {
                        if (step->peak < cost) step->peak = cost;
                        size->site = op->token;
                        size->child = op->callee;
                        size->tail = true;
                    } else if (cost > step->child) {
                        step->child = cost;
                        if (!size->tail) {
                            size->site = op->token;
                            size->child = op->callee;
                        }
                    }
                }
            }
            step->next = op->next;
        }
    }
}

void r_prepare(Risc *e) {
    Program *p = e->program;
    e->functions = allocate((size_t)p->instance_count * sizeof(*e->functions));
    r_prepare_outcomes(e);
    p->risc = allocate((size_t)p->instance_count * sizeof(*p->risc));
    for (Instance *i = p->instances; i; i = i->next)
        if (i->retained) signature(e, i);
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->retained || !e->heap) continue;
        (void)0;
        r_heap_parameters(r_callee(e, i));
    }
    RiscTailGroups groups = risc_tail_groups(e);
    if (e->text_outcomes) r_prepare_outcome_headers(e);
    for (Instance *i = p->instances; i; i = i->next)
        if (i->retained) assign(e, r_callee(e, i));
    peaks(e, groups);
    if (p->main && (r_callee(e, p->main)->outcome_return_bytes ||
                    r_callee(e, p->main)->incoming)) e->guard = true;
    p->scalar_image = true;
}

RRegister r_read(Risc *e, RFunction *f, int slot, unsigned part, RRegister scratch) {
    if (!slot) fatal("missing native source");
    RSlot in = f->slots[slot];
    if (in.array_count) {
        if (part > 1 || !in.written) fatal("invalid fixed array source");
        if (part) {
            r_load(e, scratch, in.array_count);
            return scratch;
        }
        in = f->slots[in.array_root];
        if (!in.array_indirect) {
            r_step(e, scratch, RR_SP, (int)in.offset);
            return scratch;
        }
    }
    if (!in.written || part > in.pair) fatal("invalid native source");
    if (in.text_ready) {
        if (part) r_load(e, scratch, in.text_count);
        else r_address(e, scratch, in.text_at);
        return scratch;
    }
    if (in.reg) return r_reg(in, part);
    if (in.fp) r_from_float(e, scratch, in.fp - 1, in.real == F32);
    else if (in.constant) {
        if (!in.bits) return RR_ZERO;
        r_load(e, scratch, in.bits);
    } else r_memory(e, true, 8, scratch, RR_SP, in.offset + 8 * part);
    return scratch;
}

void r_write(Risc *e, RFunction *f, int slot, unsigned part, RRegister source) {
    if (!slot) fatal("missing native destination");
    RSlot out = f->slots[slot];
    if ((out.array_count && (!out.array_indirect || out.array_root != (unsigned)slot)) || out.constant || !out.written || part > out.pair) fatal("invalid native destination");
    if (out.fp) r_to_float(e, out.fp - 1, source, out.real == F32);
    else if (out.reg) r_move(e, r_reg(out, part), source);
    else r_memory(e, false, 8, source, RR_SP, out.offset + 8 * part);
}

static void preserve(Risc *e, RFunction *f, bool restore) {
    if (!f->calls) return;
    r_memory(e, restore, 8, RR_LR, RR_SP, 8 * f->outgoing);
    for (unsigned k = 0; k < f->saved; ++k)
        r_memory(e, restore, 8, (RRegister)(RR_S0 + k), RR_SP, 8 * (f->outgoing + k + 1));
}

static void limit_checks(Risc *e, RFunction *f) {
    Function *fn = f->instance->function;
    if (fn->recursion) {
        Reason reason = fn->reason_mask & (1u << E_DEEP) ? E_DEEP : P_DEPTH;
        r_global(e, RR_T1, f->depth_at);
        r_memory(e, true, 8, RR_T2, RR_T1, 0);
        r_load(e, RR_T0, fn->depth_limit);
        r_branch(e, RC_AT_LEAST, RR_T2, RR_T0, r_failure(e, fn->name, reason));
    }
    if (local_stack_limit(fn)) {
        Label *keep = r_label();
        r_step(e, RR_T1, RR_SP, -(int)fn->stack_limit);
        r_branch(e, RC_AT_LEAST, RR_T1, RR_LIMIT, keep);
        r_move(e, RR_T1, RR_LIMIT);
        r_bind(e, keep);
        r_step(e, RR_T0, RR_SP, -(int)f->frame);
        r_branch(e, RC_BELOW, RR_T0, RR_T1, r_failure(e, fn->name, P_STACK));
    }
}

static bool heap_budget(Risc *e, Function *fn) {
    return e->heap && fn->heap && !fn->heap_static;
}

static void enter_limits(Risc *e, RFunction *f) {
    Function *fn = f->instance->function;
    if (heap_budget(e, fn)) {
        Label *keep = r_label();
        r_global(e, RR_T0, e->heap_at);
        r_memory(e, true, 8, RR_T1, RR_T0, R_HEAP_ROOM);
        r_memory(e, false, 8, RR_T1, RR_SP, f->budget_slot);
        r_load(e, RR_T3, UINT64_MAX);
        r_binary(e, BIT_XOR, RR_T2, RR_T1, RR_T3);
        r_load(e, RR_T1, fn->heap_limit);
        r_branch(e, RC_BELOW, RR_T2, RR_T1, keep);
        r_move(e, RR_T2, RR_T1);
        r_bind(e, keep);
        r_binary(e, BIT_XOR, RR_T2, RR_T2, RR_T3);
        r_memory(e, false, 8, RR_T2, RR_T0, R_HEAP_ROOM);
        r_memory(e, false, 8, RR_T2, RR_SP, f->budget_slot + 8);
    }
    if (local_stack_limit(fn)) {
        Label *keep = r_label();
        r_memory(e, false, 8, RR_LIMIT, RR_SP, f->limit_slot);
        r_step(e, RR_T1, RR_SP, (int)f->frame - (int)fn->stack_limit);
        r_branch(e, RC_BELOW, RR_T1, RR_LIMIT, keep);
        r_move(e, RR_LIMIT, RR_T1);
        r_bind(e, keep);
    }
    if (fn->recursion) {
        r_global(e, RR_T1, f->depth_at);
        r_memory(e, true, 8, RR_T2, RR_T1, 0);
        r_step(e, RR_T2, RR_T2, 1);
        r_memory(e, false, 8, RR_T2, RR_T1, 0);
    }
}

static void leave_limits(Risc *e, RFunction *f) {
    Function *fn = f->instance->function;
    if (heap_budget(e, fn)) {
        r_global(e, RR_T0, e->heap_at);
        r_memory(e, true, 8, RR_T1, RR_T0, R_HEAP_ROOM);
        r_memory(e, true, 8, RR_T2, RR_SP, f->budget_slot);
        r_memory(e, true, 8, RR_T3, RR_SP, f->budget_slot + 8);
        r_binary(e, ADD, RR_T1, RR_T1, RR_T2);
        r_binary(e, SUB, RR_T1, RR_T1, RR_T3);
        r_memory(e, false, 8, RR_T1, RR_T0, R_HEAP_ROOM);
    }
    if (local_stack_limit(fn)) r_memory(e, true, 8, RR_LIMIT, RR_SP, f->limit_slot);
    if (fn->recursion) {
        r_global(e, RR_T1, f->depth_at);
        r_memory(e, true, 8, RR_T2, RR_T1, 0);
        r_step(e, RR_T2, RR_T2, -1);
        r_memory(e, false, 8, RR_T2, RR_T1, 0);
    }
}

void r_prologue(Risc *e, RFunction *f) {
    e->landing = NULL;
    limit_checks(e, f);
    if (f->frame > MAX_STACK) {
        r_jump(e, r_failure(e, f->instance->function->name, P_STACK));
    } else if (f->frame && e->guard) {
        r_step(e, RR_T0, RR_SP, -(int)f->frame);
        Label *failure = r_failure(e, f->instance->function->name, P_STACK);
        r_branch(e, RC_BELOW, RR_T0, RR_LIMIT, failure);
        r_move(e, RR_SP, RR_T0);
    } else if (f->frame) r_step(e, RR_SP, RR_SP, -(int)f->frame);
    preserve(e, f, false);
    if (f->outcome_return_bytes) r_memory(e, false, 8, RR_T5, RR_SP, f->outcome_return_at);
    enter_limits(e, f);
    for (int j = 0; j < f->instance->arguments; ++j) {
        bool single = f->args[j].single;
        if (f->args[j].fp) {
            if (f->slots[j + 1].fp) continue;
            r_from_float(e, RR_T0, r_argument_float(e, f->args[j].index), single);
            r_write(e, f, j + 1, 0, RR_T0);
            continue;
        }
        for (unsigned k = 0; k <= f->slots[j + 1].pair; ++k) {
            unsigned index = f->args[j].index + k;
            RRegister arg;
            if (index < 8) arg = (RRegister)(RR_A0 + index);
            else {
                arg = RR_T0;
                r_memory(e, true, 8, arg, RR_SP, f->frame + 8 * (index - 8));
            }
            RSlot home = f->slots[j + 1];
            if (home.array_count && !home.array_indirect) {
                // This frame owns its own by-value array. Word rounding is
                // part of the stack layout, so writing the last word is safe.
                r_memory(e, false, 8, arg, RR_SP, home.offset + 8 * k);
                continue;
            }
            if (single) {
                unsigned scratch = r_temporary_float(e, 0);
                r_float(e, RF_S_FROM_W, scratch, r_physical(e, arg), 0, 0);
                r_from_float(e, RR_T0, scratch, true);
                arg = RR_T0;
            }
            r_write(e, f, j + 1, k, arg);
        }
    }
    int slots = native_body(f->instance)->slots;
    for (int j = 1; j < slots; ++j)
        if (f->slots[j].heap_owned) r_write(e, f, j, 0, RR_ZERO);
    if (f->handlers) r_success(e);
}

void r_success(Risc *e) {
    r_move(e, RR_A7, RR_ZERO);
    r_move(e, RR_A6, RR_ZERO);
}

static void release_frame(Risc *e, RFunction *f) {
    preserve(e, f, true);
    if (f->frame) r_step(e, RR_SP, RR_SP, (int)f->frame);
}

void r_epilogue(Risc *e, RFunction *f) {
    r_bind(e, &f->success);
    if (e->recover) r_success(e);
    r_bind(e, &f->leave);
    r_return_outcome(e, f);
    leave_limits(e, f);
    release_frame(e, f);
    r_return(e);
}

/* Pack exactly the bytes of one by-value argument word. The last partial
 * word must not read padding or another slot, even when a stack word happens
 * to be available. Both native targets here are little-endian. */
static RRegister fixed_argument_word(Risc *e, RFunction *f, int slot, unsigned part) {
    RSlot actual = f->slots[slot];
    size_t bytes = (size_t)actual.array_count * element_bytes(element(actual.array_type));
    unsigned count = direct_array_argument_bytes(bytes, part);
    if (!count) fatal("invalid fixed array argument word");
    unsigned offset = 8 * part;
    RRegister base = r_read(e, f, slot, 0, RR_T0);
    if (direct_array_argument_piece(count) == count) {
        r_memory(e, true, count, RR_T1, base, offset);
        return RR_T1;
    }
    unsigned done = 0;
    while (done < count) {
        unsigned left = count - done;
        unsigned width = direct_array_argument_piece(left);
        RRegister chunk = done ? RR_T2 : RR_T1;
        r_memory(e, true, width, chunk, base, offset + done);
        if (done) {
            r_shift(e, LEFT, RR_T2, RR_T2, 8 * done);
            r_binary(e, BIT_OR, RR_T1, RR_T1, RR_T2);
        }
        done += width;
    }
    return RR_T1;
}

void r_invoke(Risc *e, RFunction *f, Instruction *op) {
    RFunction *callee = r_callee(e, r_invoke_target(op));
    unsigned area = op->tail ? f->frame : 0;
    for (int j = 0; j < op->callee->arguments; ++j) {
        bool single = callee->args[j].single;
        if (callee->args[j].fp) {
            unsigned reg = r_argument_float(e, callee->args[j].index);
            r_to_float(e, reg, r_read(e, f, op->a + j, 0, RR_T0), single);
            continue;
        }
        for (unsigned k = 0; k <= callee->slots[j + 1].pair; ++k) {
            unsigned index = callee->args[j].index + k;
            RSlot formal = callee->slots[j + 1];
            RRegister arg = formal.array_count && !formal.array_indirect ?
                            fixed_argument_word(e, f, op->a + j, k) :
                            r_read(e, f, op->a + j, k, RR_T0);
            if (single) {
                unsigned scratch = r_temporary_float(e, 0);
                r_to_float(e, scratch, arg, true);
                r_float(e, RF_W_FROM_S, r_physical(e, RR_T0), scratch, 0, 0);
                arg = RR_T0;
            }
            if (index < 8) r_move(e, (RRegister)(RR_A0 + index), arg);
            else r_memory(e, false, 8, arg, RR_SP, area + 8 * (index - 8));
        }
    }
    if (op->tail) {
        if (op->dispatch) fatal("native tail through a function value");
        if (callee->outcome_return_bytes) {
            if (f->outcome_return_bytes < callee->outcome_return_bytes) fatal("native tail lacks original wide outcome buffer");
            r_memory(e, true, 8, RR_T5, RR_SP, f->outcome_return_at);
        }
        leave_limits(e, f);
        release_frame(e, f);
        r_jump(e, &callee->entry);
        return;
    }
    if (callee->outcome_return_bytes) r_outcome_address(e, f, RR_T5);
    if (op->dispatch) {
        RRegister tag = r_read(e, f, op->a, 1, RR_T4);
        Label *called = r_label();
        size_t last = op->dispatch->count;
        for (size_t j = 0; j < op->dispatch->count; ++j)
            if (op->dispatch->targets[j]->retained) last = j;
        if (last == op->dispatch->count) fatal("native function value has no target");
        for (size_t j = 0; j < last; ++j) {
            Instance *target = op->dispatch->targets[j];
            if (!target->retained) continue;
            Label *other = r_label();
            r_load(e, RR_T3, r_receiver_tag(e->program, op->dispatch->receivers[j]));
            r_branch(e, RC_NE, tag, RR_T3, other);
            r_call(e, &r_callee(e, target)->entry);
            r_jump(e, called);
            r_bind(e, other);
        }
        r_call(e, &r_callee(e, op->dispatch->targets[last])->entry);
        r_bind(e, called);
    } else r_call(e, &callee->entry);
    if (e->recover) r_branch(e, RC_NE, RR_A7, RR_ZERO, e->landing);
    if (!op->dst || op->discarded || op->callee->result == VOID) return;
    if (callee->result_words) {
        Record *r = record(unit_storage(op->callee->result));
        unsigned word = 0;
        for (int k = 0; k < r->slots; ++k) {
            if (f->slots[op->dst + k].heap_owned) {
                r_memory(e, true, 8, RR_A3, RR_SP, 8 * word);
                r_memory(e, true, 8, RR_A1, RR_SP, 8 * word + 8);
                r_heap_store(e, f, op->dst + k);
                word += 2;
                continue;
            }
            for (unsigned part = 0; part <= (unsigned)r_pair_type(unit_storage(r->flat[k])); ++part, ++word) {
                r_memory(e, true, 8, RR_T0, RR_SP, 8 * word);
                r_write(e, f, op->dst + k, part, RR_T0);
            }
        }
        return;
    }
    Type result = unqualified(unit_storage(op->callee->result));
    if (floating(result)) {
        r_from_float(e, RR_T0, r_argument_float(e, 0), result == F32);
        r_write(e, f, op->dst, 0, RR_T0);
    } else if (f->slots[op->dst].heap_owned) {
        r_move(e, RR_A3, RR_A0);
        r_heap_store(e, f, op->dst);
        return;
    } else r_write(e, f, op->dst, 0, RR_A0);
    if (r_pair_type(op->callee->result)) r_write(e, f, op->dst, 1, RR_A1);
}

void r_result(Risc *e, RFunction *f, Instruction *op) {
    if (op->a && f->result_words) {
        Record *r = record(unit_storage(f->instance->result));
        unsigned word = 0;
        for (int k = 0; k < r->slots; ++k) {
            if (f->slots[op->a + k].heap_borrowed && string(unit_storage(r->flat[k]))) {
                r_move(e, RR_A0, r_read(e, f, op->a + k, 0, RR_A0));
                r_move(e, RR_A1, r_read(e, f, op->a + k, 1, RR_A1));
                r_heap_duplicate(e, f, op, op->a + k);
                r_memory(e, false, 8, RR_A0, RR_SP, f->frame + 8 * word);
                r_memory(e, false, 8, RR_A1, RR_SP, f->frame + 8 * word + 8);
                word += 2;
                continue;
            }
            for (unsigned part = 0; part <= (unsigned)r_pair_type(unit_storage(r->flat[k])); ++part, ++word)
                r_memory(e, false, 8, r_read(e, f, op->a + k, part, RR_T0), RR_SP, f->frame + 8 * word);
        }
    } else if (op->a) {
        Type type = unqualified(unit_storage(f->instance->result));
        if (floating(type)) r_copy_real(e, f, op->a, r_argument_float(e, 0), type == F32);
        else r_move(e, RR_A0, r_read(e, f, op->a, 0, RR_T0));
        if (r_pair_type(op->imm)) r_move(e, RR_A1, r_read(e, f, op->a, 1, RR_T1));
        if (f->slots[op->a].heap_borrowed) {
            r_heap_duplicate(e, f, op, op->a);
        }
    }
    if (op->next) r_jump(e, &f->success);
}
