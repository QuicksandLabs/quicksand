#include "risc_frame.h"
#include "direct_array_layout.h"
#include "text_loan.h"
#include "generic.h"
#include "risc_float.h"
#include "native_ops.h"
#include "unit.h"

_Noreturn void r_unsupported(Risc *e, Token *site, const char *feature) {
    error(site, "%s is unavailable on %s", feature, arch_name(e->program->arch));
}

static Label *failure_exit(Risc *e, RFailure exit) {
    RFailure *last = e->failures;
    if (last && last->token == exit.token && last->reason == exit.reason && last->tag == exit.tag &&
        last->landing == e->landing) return &last->label;
    RFailure *failure = allocate(sizeof(*failure));
    exit.landing = e->landing;
    exit.next = last;
    *failure = exit;
    e->failures = failure;
    return &failure->label;
}

Label *r_failure(Risc *e, Token *site, Reason reason) {
    return failure_exit(e, (RFailure){.token = site, .reason = reason});
}

Label *r_typed_failure(Risc *e, Token *site, uint16_t tag) {
    return failure_exit(e, (RFailure){.token = site, .tag = tag});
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

static bool basic(Type type) {
    type = unit_storage(type);
    if (unqualified(type) == ATOMIC_REF) return true;
    if (record(type) && record(type)->callable) return !record(type)->count;
    if (pointer_type(type))
        return type & INDEX_POINTER ? scalar_word(pointee(type)) : plain_group(pointee(type));
    return scalar_word(type) || string(type);
}

static _Noreturn void indirect_call(Risc *e, Token *site, Type view) {
    r_unsupported(e, site, format("calling a %s value", callable_view_rule(view)->name->text));
}

static Record *flat_record(Type type) {
    type = unit_storage(type);
    Record *r = pointer_type(type) ? NULL : record(type);
    if (!r || r->callable || r->view_of || r->capability || r->links || !r->flat || vector_type(type) ||
        value_slots(type) < 1)
        return NULL;
    for (int k = 0; k < r->slots; ++k) {
        Type part = unit_storage(r->flat[k]);
        if (part == UNION_SLOT || (!scalar_word(part) && !string(part) && !(pointer_type(part) && basic(part)))) return NULL;
    }
    return r;
}

static void place_argument(Risc *e, RFunction *f, int j, Type type, bool pair, unsigned *gp, unsigned *fp,
                           unsigned *stack) {
    f->arg_types[j] = type;
    if (floating(type)) f->uses_real = true;
    if (floating(type) && *fp < 8) f->args[j] = (RArgument){(*fp)++, true};
    else if (floating(type) && e->arm) f->args[j].index = 8 + (*stack)++;
    else {
        if (e->arm && *gp == 7 && pair) ++*gp;
        if (*gp < 8) {
            f->args[j].index = *gp;
            *gp += 1 + pair;
            if (*gp > 8) ++*stack;
        } else {
            f->args[j].index = 8 + *stack;
            *stack += 1 + pair;
        }
    }
}

static void signature(Risc *e, Instance *i) {
    Function *fn = i->function;
    if (fn->receiver && fn->receiver->callable && fn->count && callable_view_rule(i->args[0]))
        indirect_call(e, fn->name, i->args[0]);
    if (fn->stack) e->guard = true;
    Record *result = flat_record(i->result);
    if (i->receiver_result ||
        (result ? i->results != value_slots(i->result) :
                  i->results != 1 || (!basic(i->result) && i->result != VOID && i->result != NEVER)))
        r_unsupported(e, fn->name, "this function signature");
    if (i->pointers && i->pointers->links) r_unsupported(e, fn->name, "linked nodes");
    if (i->needs_cleanup || i->thread_entry || i->entry_dispatch)
        r_unsupported(e, fn->name, "this function context");
    RFunction *f = r_callee(e, i);
    f->instance = i;
    f->first = native_order(native_body(i));
    f->slots = allocate((size_t)native_body(i)->slots * sizeof(*f->slots));
    f->args = allocate((size_t)(i->arguments + 1) * sizeof(*f->args));
    f->arg_types = allocate((size_t)(i->arguments + 1) * sizeof(Type));
    f->result_words = 0;
    for (int k = 0; result && k < result->slots; ++k) f->result_words += 1 + string(unit_storage(result->flat[k]));
    unsigned gp = 0, fp = 0, stack = 0;
    int at = 0;
    for (int j = 0; j < fn->count; ++j) {
        Type type = unit_storage(i->args[j]);
        Record *flat = basic(type) ? NULL : flat_record(type);
        if (flat) {
            if (at + flat->slots > i->arguments) r_unsupported(e, fn->params[j].name, "this argument type");
            for (int k = 0; k < flat->slots; ++k, ++at) {
                Type part = unit_storage(flat->flat[k]);
                bool pair = string(part);
                if (!pair) part = unqualified(part);
                f->slots[at + 1] = (RSlot){.written = true, .pair = pair, .real = floating(part) ? part : 0};
                place_argument(e, f, at, part, pair, &gp, &fp, &stack);
            }
            continue;
        }
        uint32_t count = parameter_shape(i, j);
        size_t payload_words = 0;
        bool array = count && r_fixed_array_type(type) && !fn->params[j].copy &&
                     direct_array_words(count, element_bytes(element(type)), &payload_words);
        if (!basic(type) && !array) r_unsupported(e, fn->params[j].name, "this argument type");
        if (at >= i->arguments) r_unsupported(e, fn->name, "this function signature");
        bool by_value = array && payload_words <= 2;
        bool pair = string(type) || (by_value && payload_words == 2);
        f->slots[at + 1] = (RSlot){.written = true, .pair = pair, .real = floating(type) ? unqualified(type) : 0};
        if (array) {
            RSlot *slot = f->slots + at + 1;
            slot->array_count = count;
            slot->array_type = type;
            slot->array_root = (unsigned)at + 1;
            slot->array_indirect = !by_value;
            slot->addressed = by_value;
        }
        place_argument(e, f, at, type, pair, &gp, &fp, &stack);
        ++at;
    }
    if (at != i->arguments) r_unsupported(e, fn->name, "this function signature");
    f->incoming = stack > f->result_words ? stack : f->result_words;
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
    else if (op->op == ARRAY_STORAGE && array_mode(op->imm) == ARRAY_VALUES)
        count = (int)(op->imm >> 32);
    else if (op->op == POINTER_ADDRESS || op->op == COPY) count = value_slots(op->imm);
    if (op->a > 0 && count >= 0 && count <= native_body(f->instance)->slots - op->a)
        for (int j = 0; j < count; ++j) packet_read(f, op->a + j);
    packet_read(f, op->b);
    packet_read(f, op->c);
    if (op->op == VIEW && op->b) packet_read(f, op->b + 1);
    if (op->op == SET || op->op == POINTER_SET) packet_read(f, op->dst);
}

static void observe(Risc *e, RFunction *f, Instruction *op) {
    if (omitted_check(op) || op->op == DROP) return;
    if (op->dispatch && op->callee && op->callee->function->count && callable_view_rule(op->callee->args[0]))
        indirect_call(e, op->token, op->callee->args[0]);
    if (op->resource || op->dispatch) r_unsupported(e, op->token, "this call or resource");
    if (op->handled) e->recover = f->calls = f->handlers = true;
    bool pair = false;
    switch (op->op) {
    case LABEL: case JUMP: return;
    case IF_REASON: case IF_TAG: case CATCH: case PROPAGATE:
        e->recover = f->calls = f->handlers = true;
        if (typed_outcome_payload(op)) {
            r_observe_payload(e, f, op);
            return;
        }
        if (op->op != CATCH || !op->dst) return;
        pair = true;
        break;
    case IF_COMPARE: case IF_TRUE: case IF_FALSE:
        note(f, op->a);
        note(f, op->b);
        return;
    case FAIL:
        if (typed_outcome_payload(op)) {
            r_observe_payload(e, f, op);
            return;
        }
        if (!op->imm || op->imm >= R_COUNT || !!op->a != (op->imm == P_CUSTOM || op->imm == E_CUSTOM))
            r_unsupported(e, op->token, "this explicit failure");
        if (op->a || op->target) e->recover = true;
        if (op->dst) {
            RSlot *result = f->slots + op->dst;
            if (op->imm != R_ABSENT || result->addressed || result->bits) fatal("invalid absent result");
            result->written = result->constant = true;
        }
        note(f, op->a);
        return;
    case FINISH:
        note(f, op->a);
        for (int k = 1; op->a && f->result_words && k < record(unit_storage(f->instance->result))->slots; ++k)
            note(f, op->a + k);
        return;
    case TEXT: case TEXT16: pair = true; break;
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
        if (!string(type)) r_unsupported(e, op->token, "this sequence view");
        if (!wide_string(type) && unqualified(type) != UTF8) f->views = true;
        pair = true;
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
            if (source.array_count != count || source.array_type != type)
                r_unsupported(e, op->token, "copying into a fixed scalar array");
            note(f, op->a);
        }
        if (op->target) e->recover = f->calls = f->handlers = true;
        return;
    }
    case SET:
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
        if (!basic(op->imm)) r_unsupported(e, op->token, "copying this value");
        pair = string(op->imm);
        break;
    case COUNT: case FIND: case SUBSTRING: {
        Type type = instruction_type(op->imm);
        RSlot source = f->slots[op->a];
        Type fixed = source.array_count ? source.array_type : source.span_type;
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
        if (!string(op->imm >> 8) || ((method < STRIP || method > ENDS) && method != VALIDATE))
            r_unsupported(e, op->token, "this string method");
        if (method >= STRIP && method <= RSTRIP && op->b) f->calls = true;
        pair = method != STARTS && method != ENDS;
        break;
    }
    case REDUCE: {
        RSlot source = f->slots[op->a];
        unsigned method = (unsigned)(op->imm >> 8) & 255;
        Type type = source.array_count ? source.array_type : source.span_type;
        if (!type || !integer(element(type)) ||
            (op->imm >> 16) || (method != SUM && method != MINIMUM && method != MAXIMUM))
            r_unsupported(e, op->token, "this fixed array reduction");
        break;
    }
    case CONSTANT: case CONVERT: case MATH: case COMPARE: case INTRINSIC:
    case LENGTH: case GET: case CHECK_INDEX: case ITER_BEGIN: case ITER_END:
    case ITER_LOAD: case ITER_NEXT: break;
    case POWER_MOD:
        f->calls = e->powers = true;
        break;
    case UNIT_SCALE:
        if (floating(op->imm & 255)) break;
        if (!integer(op->imm & 255)) r_unsupported(e, op->token, "this unit conversion");
        e->scales = f->calls = e->powers = true;
        break;
    case PRINT:
        if (!basic(op->imm)) r_unsupported(e, op->token, "printing this value");
        e->writes = f->calls = true;
        if (integer(op->imm)) e->prints = f->decimal = true;
        if (floating(op->imm)) e->prints_real = f->shows_real = true;
        if (wide_string(op->imm)) e->prints_wide = f->shows_wide = true;
        break;
    case INVOKE: {
        RFunction *callee = r_callee(e, op->callee);
        if (!op->tail && callee->incoming > f->outgoing) f->outgoing = callee->incoming;
        for (int j = 0; j < op->callee->arguments; ++j) {
            RSlot actual = f->slots[op->a + j], formal = callee->slots[j + 1];
            if (actual.span_type) r_unsupported(e, op->token, "this scalar slice call layout");
            if (formal.array_count && (actual.array_type != formal.array_type ||
                                         actual.array_count != formal.array_count))
                r_unsupported(e, op->token, "this fixed array call layout");
            if (op->tail && formal.array_count) r_unsupported(e, op->token, "a fixed array in a tail call");
            if (j) note(f, op->a + j);
        }
        f->calls = true;
        pair = string(op->callee->result);
        Record *returned = callee->result_words ? record(unit_storage(op->callee->result)) : NULL;
        for (int k = 1; op->dst && returned && k < returned->slots; ++k) {
            RSlot *part = f->slots + op->dst + k;
            part->written = true;
            part->constant = false;
            part->pair |= string(unit_storage(returned->flat[k]));
            ++part->uses;
        }
        if (returned) pair = string(unit_storage(returned->flat[0]));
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
        slot->constant = !slot->written && !slot->addressed && op->op == CONSTANT;
        if (slot->constant) slot->bits = op->imm;
        slot->pair |= pair;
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
        if ((is_scalar_span(f, op->a) && !scalar_span_read(op->op)) ||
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
        // SET and array construction/copy are the only accepted writes
        // to inline scalar arrays in this backend.
        if (op->op != COPY && op->op != SET && op->op != ARRAY_STORAGE)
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

static void assign(Risc *e, RFunction *f) {
    // A move may share one payload only when both slot definitions are
    // unique. A later reinitialization must not overwrite the moved value.
    for (Instruction *op = f->first; op; op = op->next) {
        if ((op->op == ARRAY_STORAGE || op->op == COPY) && op->dst &&
            f->slots[op->dst].definitions < 2) ++f->slots[op->dst].definitions;
        packet_reads(f, op);
    }
    for (Instruction *op = f->first; op; op = op->next) observe(e, f, op);
    prove_scalar_spans(e, f);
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
                next + slot->pair >= limit) continue;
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
        if (slot->reg || slot->fp || slot->constant || (!slot->uses && !slot->written)) continue;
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
    for (int j = 1; j < n; ++j)
        if (f->slots[j].array_count) f->slots[j].offset = f->slots[f->slots[j].array_root].offset;
    Function *fn = f->instance->function;
    if (fn->stack) f->limit_slot = 8 * words++;
    if (fn->recursion) {
        if (e->depth_at + 8 > e->depth_end) fatal("unplanned recursion limit");
        f->depth_at = (unsigned)e->depth_at;
        e->depth_at += 8;
    }
    f->frame = (words * 8 + 15) & ~15u;
    e->program->risc[f->instance->ordinal].frame = f->frame;
}

typedef struct {
    Instance *head, *member;
    Instruction *next;
    size_t child, limit, peak;
} Walk;

static unsigned helper_stack(RFunction *f) {
    if (f->shows_real) return R_REAL_FRAME;
    if (f->shows_wide) return R_TEXT_FRAME;
    if (f->searches) return R_SEARCH_FRAME;
    return f->decimal ? 32 : 0;
}

static void visit(Risc *e, Walk *step, Instance *member) {
    RFunction *f = r_callee(e, member);
    step->member = member;
    step->next = f->first;
    step->child = step->limit = helper_stack(f);
}

static void limiting(RiscSize *size, Walk *step, Instruction *op, size_t cost) {
    if (cost <= step->limit) return;
    step->limit = cost;
    size->site = op->token;
    size->child = op->callee;
    size->tail = op->tail == TAIL_CALL;
}

static void finish_peak(Risc *e, Walk *step, const TailChain *chains) {
    for (Instance *i = step->head; i; i = chains ? chains[i->ordinal].next : NULL) {
        e->program->risc[i->ordinal].peak = step->peak;
        if (step->peak > 16384 && i->reachable) e->guard = true;
    }
}

/* Functions that jump to one another share one stack region, so a chain is
 * measured as a unit: only a call that returns adds to its peak. */
static void peaks(Risc *e) {
    Program *p = e->program;
    TailChain *chains = tail_chains(p);
    Walk *stack = allocate((size_t)p->instance_count * sizeof(*stack));
    uint8_t *seen = allocate((size_t)p->instance_count);
    for (Instance *i = p->instances; i; i = i->next) {
        Instance *head = chains ? chains[i->ordinal].head : i;
        if (!i->retained || seen[head->ordinal]) continue;
        stack[0] = (Walk){.head = head};
        visit(e, stack, head);
        seen[head->ordinal] = 1;
        int depth = 1;
        while (depth) {
            Walk *step = stack + depth - 1;
            Instruction *op = step->next;
            RiscSize *size = p->risc + step->member->ordinal;
            if (!op) {
                size_t peak = step->child > SIZE_MAX - size->frame ? SIZE_MAX : size->frame + step->child;
                if (step->peak < peak) step->peak = peak;
                Instance *next = chains ? chains[step->member->ordinal].next : NULL;
                if (next) {
                    visit(e, step, next);
                    continue;
                }
                finish_peak(e, step, chains);
                seen[step->head->ordinal] = 2;
                --depth;
                continue;
            }
            if (op->op == INVOKE && !op->inactive) {
                Instance *target = chains ? chains[op->callee->ordinal].head : op->callee;
                if (op->tail && target == step->head) limiting(size, step, op, SIZE_MAX);
                else if (!seen[target->ordinal]) {
                    seen[target->ordinal] = 1;
                    stack[depth] = (Walk){.head = target};
                    visit(e, stack + depth++, target);
                    continue;
                } else {
                    size_t cost = seen[target->ordinal] == 1 ? SIZE_MAX : p->risc[target->ordinal].peak;
                    size_t *bound = op->tail ? &step->peak : &step->child;
                    if (*bound < cost) *bound = cost;
                    limiting(size, step, op, cost);
                }
            }
            step->next = op->next;
        }
    }
}

/* A sibling jump leaves its target's stack arguments and results where this
 * function received its own, so every caller must reserve the larger area. */
static void share_incoming(Risc *e) {
    bool changed;
    do {
        changed = false;
        for (Instance *i = e->program->instances; i; i = i->next) {
            if (!i->retained || !i->tail_slots) continue;
            RFunction *f = r_callee(e, i);
            for (Instruction *op = f->first; op; op = op->next) {
                if (op->tail != TAIL_CALL || f->incoming >= r_callee(e, op->callee)->incoming) continue;
                f->incoming = r_callee(e, op->callee)->incoming;
                changed = true;
            }
        }
    } while (changed);
}

void r_prepare(Risc *e) {
    Program *p = e->program;
    e->functions = allocate((size_t)p->instance_count * sizeof(*e->functions));
    p->risc = allocate((size_t)p->instance_count * sizeof(*p->risc));
    for (Instance *i = p->instances; i; i = i->next)
        if (i->retained) signature(e, i);
    share_incoming(e);
    for (Instance *i = p->instances; i; i = i->next)
        if (i->retained) assign(e, r_callee(e, i));
    peaks(e);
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
    if (fn->stack) {
        Label *keep = r_label();
        r_step(e, RR_T1, RR_SP, -(int)fn->stack_limit);
        r_branch(e, RC_AT_LEAST, RR_T1, RR_LIMIT, keep);
        r_move(e, RR_T1, RR_LIMIT);
        r_bind(e, keep);
        r_step(e, RR_T0, RR_SP, -(int)f->frame);
        r_branch(e, RC_BELOW, RR_T0, RR_T1, r_failure(e, fn->name, P_STACK));
    }
}

static void enter_limits(Risc *e, RFunction *f) {
    Function *fn = f->instance->function;
    if (fn->stack) {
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
    if (fn->stack) r_memory(e, true, 8, RR_LIMIT, RR_SP, f->limit_slot);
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
    enter_limits(e, f);
    for (int j = 0; j < f->instance->arguments; ++j) {
        bool single = unqualified(f->arg_types[j]) == F32;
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
    RFunction *callee = r_callee(e, op->callee);
    unsigned area = op->tail ? f->frame : 0;
    for (int j = 0; j < op->callee->arguments; ++j) {
        bool single = unqualified(callee->arg_types[j]) == F32;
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
        release_frame(e, f);
        r_jump(e, &callee->entry);
        return;
    }
    r_call(e, &callee->entry);
    if (e->recover) r_branch(e, RC_NE, RR_A7, RR_ZERO, e->landing);
    if (!op->dst || op->discarded || op->callee->result == VOID) return;
    if (callee->result_words) {
        Record *r = record(unit_storage(op->callee->result));
        unsigned word = 0;
        for (int k = 0; k < r->slots; ++k)
            for (unsigned part = 0; part <= (unsigned)string(unit_storage(r->flat[k])); ++part, ++word) {
                r_memory(e, true, 8, RR_T0, RR_SP, 8 * word);
                r_write(e, f, op->dst + k, part, RR_T0);
            }
        return;
    }
    Type result = unqualified(unit_storage(op->callee->result));
    if (floating(result)) {
        r_from_float(e, RR_T0, r_argument_float(e, 0), result == F32);
        r_write(e, f, op->dst, 0, RR_T0);
    } else r_write(e, f, op->dst, 0, RR_A0);
    if (string(op->callee->result)) r_write(e, f, op->dst, 1, RR_A1);
}

void r_result(Risc *e, RFunction *f, Instruction *op) {
    if (op->a && f->result_words) {
        Record *r = record(unit_storage(f->instance->result));
        unsigned word = 0;
        for (int k = 0; k < r->slots; ++k)
            for (unsigned part = 0; part <= (unsigned)string(unit_storage(r->flat[k])); ++part, ++word)
                r_memory(e, false, 8, r_read(e, f, op->a + k, part, RR_T0), RR_SP, f->frame + 8 * word);
    } else if (op->a) {
        Type type = unqualified(unit_storage(f->instance->result));
        if (floating(type)) r_copy_real(e, f, op->a, r_argument_float(e, 0), type == F32);
        else r_move(e, RR_A0, r_read(e, f, op->a, 0, RR_T0));
        if (string(op->imm)) r_move(e, RR_A1, r_read(e, f, op->a, 1, RR_T1));
    }
    if (op->next) r_jump(e, &f->success);
}
