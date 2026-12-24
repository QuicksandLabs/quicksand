#include "amd64.h"
#include "foreign.h"
#include "unit.h"
#include "native_encoding.h"
#include "native_machine.h"
#include "native_pins.h"
#include "scalar_input.h"
#include "scalar_abi.h"

static bool scalar_type(Type type) {
    type = unit_storage(type);
    return type == ATOMIC_REF || integer(type) || floating(type) || unqualified(type) == BOOL;
}

static Type argument_type(Instance *i, int slot) {
    if (!i->compact_call) return i->args[slot];
    if (i->arguments == i->function->count && scalar_type(i->args[slot])) return i->args[slot];
    unsigned index = (unsigned)slot;
    for (int j = 0; j < i->function->count; ++j) {
        Type type = i->args[j];
        Record *r = record(type);
        unsigned count = r ? (unsigned)r->slots : 1;
        if (scalar_arg_span(count, &index)) return r ? r->flat[index] : type;
    }
    fatal("invalid compact argument");
}

typedef struct {
    uint8_t classes[2], offsets[SCALAR_AGGREGATE_BYTES];
    bool integral;
} AggregateResult;

static bool result_fields(Record *r, unsigned offset, unsigned first, AggregateResult *plan) {
    if (!r->count || r->packed || r->has_subclass) return false;
    for (int j = 0; j < r->count; ++j) {
        Field f = r->fields[j];
        unsigned at = offset + f.byte_offset, index = first + (unsigned)f.offset;
        Record *child = record(f.type);
        if (child) {
            if (!result_fields(child, at, index, plan)) return false;
            continue;
        }
        Type type = unit_storage(f.type);
        if (!scalar_type(type)) return false;
        unsigned bytes = (unsigned)layout_size(type, false);
        if (!scalar_result_field(at, bytes, index)) return false;
        uint8_t kind = floating(type) ? FOREIGN_REAL : FOREIGN_INTEGER;
        if (kind == FOREIGN_REAL) plan->integral = false;
        if (plan->classes[at / 8] < kind) plan->classes[at / 8] = kind;
        plan->offsets[index] = (uint8_t)at;
    }
    return true;
}

static bool aggregate_result(Instance *i, AggregateResult *plan) {
    Record *r = record(i->result);
    if (!r || !plain_result(i->result) || r->bytes > SCALAR_AGGREGATE_BYTES ||
        r->slots != i->results || r->slots > SCALAR_AGGREGATE_BYTES) return false;
    *plan = (AggregateResult){.integral = true};
    return result_fields(r, 0, 0, plan);
}

static bool memory_fields(Record *r, unsigned offset, unsigned first, unsigned bytes, unsigned slots) {
    if (!r->count || r->has_subclass) return false;
    for (int j = 0; j < r->count; ++j) {
        Field f = r->fields[j];
        unsigned at = offset + f.byte_offset, index = first + (unsigned)f.offset;
        Record *child = record(f.type);
        if (child) {
            if (!memory_fields(child, at, index, bytes, slots)) return false;
            continue;
        }
        Type type = unit_storage(f.type);
        if (!scalar_type(type) ||
            !scalar_memory_field(bytes, slots, at, (unsigned)layout_size(type, false), index)) return false;
    }
    return true;
}

unsigned scalar_memory_result(Instance *i) {
    Record *r = record(i->result);
    if (!r || !plain_result(i->result) || r->bytes <= SCALAR_AGGREGATE_BYTES || r->bytes > MAX_STACK / 2 ||
        r->slots != i->results || r->alignment > 8 ||
        !memory_fields(r, 0, 0, (unsigned)r->bytes, (unsigned)r->slots)) return 0;
    return (unsigned)scalar_outgoing_size(r->bytes);
}

bool scalar_aggregate_result(Instance *i) {
    AggregateResult plan;
    return aggregate_result(i, &plan) || scalar_memory_result(i);
}

static bool result_uses_dx(const AggregateResult *plan) {
    return plan->classes[0] == FOREIGN_INTEGER && plan->classes[1] == FOREIGN_INTEGER;
}

static unsigned convention(Instance *i, uint8_t *places);

static bool compact_input(Instruction *op) {
    const unsigned reasons = (1u << E_READ) | (1u << E_LONG) | (1u << E_INTEGER) |
                             (1u << E_DENIED) | (1u << E_REVOKED) | ABSENT_MASK;
    return op->op == INPUT_INT && op->dst && !op->a && !op->b && !op->c &&
           !op->target && !op->handled && !op->resource && op->reasons == reasons &&
           integer(op->imm & 255) && (op->imm >> 8) <= (1u << 20);
}

static bool eligible(Instance *i, bool *input) {
    if (i->profile || i->function->cpu_regions || i->pointers) return false;
    Function *f = i->function;
    bool optional = i->exported && (f->outcomes & NONE);
    if ((i->recursive && i->stack_bound == SIZE_MAX) || i->needs_cleanup ||
        f->stack || f->heap || f->recursion ||
        f->receiver || i->arguments != f->count || i->results != 1) return false;
    if (!scalar_type(i->result) && i->result != VOID && i->result != NEVER) return false;
    for (int j = 0; j < f->count; ++j)
        if (!scalar_type(i->args[j])) return false;
    i = native_body(i);
    Instruction **literals = allocate((size_t)i->slots * sizeof(*literals));
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->handled || op->dispatch || op->resource || (op->op == COPY && vector_type(op->imm))) return false;
        switch (op->op) {
        case INPUT_INT:
            if (!input || !compact_input(op)) return false;
            *input = true;
            break;
        case LABEL: case JUMP: case IF_COMPARE: case IF_TRUE: case IF_FALSE: case CHECK_SCOPE:
            continue;
        case TEXT:
            if (literals[op->dst]) return false;
            literals[op->dst] = op;
            break;
        case DROP:
            if (!literals[op->dst]) return false;
            break;
        case PRINT:
            if (string(op->imm)) {
                if (!literals[op->a]) return false;
            } else if (!scalar_type(op->imm)) return false;
            break;
        case FAIL:
            if (op->a || !op->imm || op->imm >= R_COUNT || (op->imm == R_ABSENT && !optional) ||
                op->imm == P_CUSTOM || op->imm == E_CUSTOM) return false;
            break;
        case ATOMIC_ADDRESS: case ATOMIC_OP: case CONSTANT: case COPY: case MATH: case COMPARE: case CONVERT: case INTRINSIC:
            if (!op->native) return false;
            break;
        case FINISH:
            if (op->a && !op->native) return false;
            break;
        case INVOKE:
            if (!op->callee) return false;
            if (op->tail && (op->callee->arguments != op->callee->function->count ||
                convention(op->callee, NULL) > convention(i, NULL))) return false;
            break;
        default:
            return false;
        }
        if (op->target) return false;
    }
    return true;
}

bool scalar_program(Program *p) {
    p->scalar_input_offset = 0;
    if (!p->main || p->testing || p->library || p->main->stack_bound > 16384) return false;
    bool input = false;
    for (Instance *i = p->instances; i; i = i->next)
        if (i->retained && (typed_outcome_body(i) || !eligible(i, &input))) return false;
    if (input) {
        if (p->threaded || p->numa || p->has_context || p->has_tasks || p->trials ||
            p->allocator_mode || p->global_bytes > (128u << 20) - sizeof(ScalarInput) - 24) return false;
        unsigned offset = (p->global_bytes + 15u) & ~15u;
        p->scalar_input_offset = offset ? offset : 16;
    }
    return true;
}

static bool calls_helper(Instance *i) {
    for (Instruction *op = i->first; op; op = op->next) {
        if (omitted_check(op) || op->tail) continue;
        if (op->reasons || op->op == INVOKE || op->op == FAIL || op->op == PRINT) return true;
    }
    return false;
}

_Static_assert((unsigned)SYSV_GPRS == (unsigned)FOREIGN_GP && (unsigned)SYSV_SSE == (unsigned)FOREIGN_FP, "System V register counts");
_Static_assert(DI == 7 && SI == 6 && DX == 2 && CX == 1, "System V register numbers");

typedef struct {
    uint8_t dst, src;
    bool narrow;
    int slot;
} Transfer;

typedef struct ScalarSlot {
    Instruction *literal;
    uint16_t source;
    uint8_t accesses;
    bool staged : 1, forward : 1;
    uint16_t index;
    uint8_t precision, xmm;
} ScalarSlot;

unsigned scalar_offset(Encoder *e, int slot) {
    unsigned index = e->scalar_slots[slot].index;
    if (!index) fatal("unavailable scalar stack slot");
    return (index - 1) * 8;
}

unsigned scalar_real(Encoder *e, int slot, bool single) {
    ScalarSlot value = e->scalar_slots[slot];
    if (value.xmm && value.precision != (single ? F32 : F64)) fatal("inconsistent scalar register precision");
    return value.xmm;
}

static void precision(ScalarSlot *slot, Type type) {
    if (!type || (slot->precision && slot->precision != type)) slot->precision = UINT8_MAX;
    else slot->precision = (uint8_t)type;
}

static bool real_values(Instruction *op, ScalarSlot *slots) {
    if (op->op == CONVERT && integer(op->imm & 255) && floating(op->imm >> 8)) {
        precision(slots + op->dst, unqualified(op->imm >> 8));
        precision(slots + op->a, UNKNOWN);
        return true;
    }
    if (op->op == FINISH && op->a && plain_result(op->imm)) {
        Record *r = record(op->imm);
        bool real = false;
        for (int j = 0; j < r->slots; ++j) {
            Type type = unqualified(unit_storage(r->flat[j]));
            precision(slots + op->a + j, floating(type) ? type : UNKNOWN);
            real |= floating(type);
        }
        return real;
    }
    Type type = unqualified(op->op == COPY || op->op == FINISH ? unit_storage(op->imm) : op->imm & 255);
    unsigned kind = op->imm >> 8;
    bool arithmetic = op->op == MATH && kind <= DIV;
    bool intrinsic = op->op == INTRINSIC && (kind == SQUARE_ROOT || kind == FUSED_MULTIPLY_ADD);
    bool compare = op->op == COMPARE;
    bool candidate = floating(type) && (arithmetic || intrinsic || compare || op->op == COPY || op->op == FINISH);
    if (!candidate) type = UNKNOWN;
    if (op->dst) precision(slots + op->dst, compare ? UNKNOWN : type);
    if (op->a) precision(slots + op->a, type);
    if (op->b) precision(slots + op->b, type);
    if (op->c) precision(slots + op->c, type);
    return candidate;
}

static void real_registers(Instance *i, ScalarSlot *slots) {
    static const uint8_t registers[IMMEDIATE + 1] = {
        [DI] = 8, [8] = 9, [9] = 10, [10] = 11, [11] = 12, [BP] = 13, [14] = 14, [15] = 15
    };
    unsigned incoming = 0, available = 0xff00;
    for (int j = 1; j < i->slots; ++j) {
        bool arg = j <= i->arguments;
        unsigned src = arg && floating(unit_storage(argument_type(i, j - 1))) ? incoming++ : SYSV_SSE;
        if (!slots[j].precision || slots[j].precision == UINT8_MAX) continue;
        if (arg && slots[j].precision != unqualified(unit_storage(argument_type(i, j - 1)))) {
            slots[j].precision = UINT8_MAX;
            continue;
        }
        slots[j].xmm = src >= 3 && src <= 5 ? src : registers[i->storage[j].reg];
        available &= ~(1u << slots[j].xmm);
    }
    for (int j = 1; available && j < i->slots; ++j) {
        if (!slots[j].precision || slots[j].precision == UINT8_MAX || slots[j].xmm) continue;
        slots[j].xmm = __builtin_ctz(available);
        available &= available - 1;
    }
}

static unsigned convention(Instance *i, uint8_t *places) {
    _Static_assert(ARG_STACK + MAX_ARGS <= UINT8_MAX, "System V arguments");
    ScalarCallLayout layout = {0};
    for (int j = 0; j < i->arguments; ++j) {
        unsigned reg = scalar_arg_place(&layout, floating(unit_storage(argument_type(i, j))));
        if (places) places[j] = (uint8_t)reg;
    }
    return layout.stack * 8;
}

unsigned scalar_call_stack(Instance *i) {
    return (unsigned)scalar_outgoing_size(convention(i, NULL)) + scalar_memory_result(i);
}

bool scalar_export(Instance *i) {
    if (typed_outcome_body(i) || i->entry_dispatch || i->external_variant || i->reads_cpu ||
        i->tail_slots || i->thread_entry || !eligible(i, NULL)) return false;
    Function *f = i->function;
    bool tagged = i->exported && f->outcomes;
    if (f->single_thread || (tagged && (i->caller_count || (f->reason_mask & (1u << E_BAD_VALUE))))) return false;
    unsigned allowed = tagged ? f->reason_mask | (f->outcomes & NONE ? ABSENT_MASK : 0) : 0;
    if ((i->reason_mask & ~allowed) || (i->outcomes && !tagged)) return false;
    for (Instruction *op = native_body(i)->first; op; op = op->next) {
        if (omitted_check(op)) continue;
        if ((op->reasons & ~allowed) || op->op == PRINT || (tagged && op->op == INVOKE)) return false;
        if (op->op == FAIL && !(allowed & (1u << op->imm))) return false;
    }
    return true;
}

static void normalize(Encoder *e, Type type, unsigned reg, unsigned stack) {
    Type t = unqualified(unit_storage(type)) & ~WRAP;
    bool wide = t == I8 || t == I16 || t == I32 || t == I64 || t == U64 || floating(t);
    if (!stack && (t == I64 || t == U64 || floating(t))) return;
    unsigned rex = (wide ? 0x48 : 0x40) | (reg >= 8 ? 5 : 0);
    if (rex != 0x40 || reg >= 4) byte(e, rex);
    if (t == BOOL || t == U8 || t == I8) encode(e, 0x0f, wide ? 0xbe : 0xb6);
    else if (t == I16 || t == U16) encode(e, 0x0f, wide ? 0xbf : 0xb7);
    else byte(e, t == I32 ? 0x63 : 0x8b);
    if (stack) address_bytes(e, SP, reg, stack);
    else byte(e, 0xc0 | (reg & 7) * 9);
    if (t == BOOL) {
        if (reg >= 8) byte(e, 0x41);
        encode(e, 0x83, 0xe0 | (reg & 7), 1);
    }
}

void scalar_boundary(Encoder *e, Instance *i, bool result) {
    if (result) {
        if (export_outcomes(i->function)) return;
        Type t = unqualified(unit_storage(i->result)) & ~WRAP;
        if (t == BOOL || (t >= I8 && t <= U16)) normalize(e, t, AX, 0);
        return;
    }
    uint8_t places[MAX_ARGS];
    unsigned reserve = foreign_reserve(i->args, i->arguments, unit_storage);
    if (convention(i, places) > reserve - 8) fatal("insufficient C argument space");
    for (int j = 0; j < i->arguments; ++j) {
        unsigned src = places[j];
        if (src < ARG_SSE) normalize(e, i->args[j], src, 0);
        if (src >= ARG_STACK) {
            unsigned offset = (src - ARG_STACK) * 8;
            normalize(e, i->args[j], AX, reserve + 8 + offset);
            encode(e, 0x48, 0x89);
            address_bytes(e, SP, AX, offset);
        }
    }
}

static void transfer(Encoder *e, Transfer *pending, unsigned count) {
    while (count) {
        unsigned sources = 0;
        for (unsigned j = 0; j < count; ++j) sources |= 1u << pending[j].src;
        unsigned at = 0;
        while (at < count && (sources & (1u << pending[at].dst))) ++at;
        if (at == count) {
            unsigned reg = pending[0].src;
            move_scalar(e, AX, reg, false);
            for (unsigned j = 0; j < count; ++j)
                if (pending[j].src == reg) pending[j].src = AX;
            continue;
        }
        Transfer m = pending[at];
        pending[at] = pending[--count];
        if (m.src == IMMEDIATE) load_scalar(e, m.dst, m.slot);
        else move_scalar(e, m.dst, m.src, m.narrow);
    }
}

static void unsigned_field(Encoder *e, unsigned reg, unsigned bytes) {
    if (bytes <= 2) encode(e, 0x0f, bytes == 1 ? 0xb6 : 0xb7, 0xc0 | reg * 9);
    else if (bytes == 4) encode(e, 0x89, 0xc0 | reg * 9);
}

static void pack_result(Encoder *e, Instance *i, int src) {
    AggregateResult plan;
    if (!aggregate_result(i, &plan)) fatal("invalid aggregate result");
    Record *r = record(i->result);
    unsigned words[2] = {plan.integral ? AX : CX, DX};
    bool direct[2] = {false, false};
    unsigned fp_word = 0;
    for (unsigned word = 0; word < 2; ++word) {
        if (plan.classes[word] != FOREIGN_REAL) continue;
        int only = -1;
        unsigned count = 0;
        for (int j = 0; j < r->slots; ++j) {
            if (plan.offsets[j] / 8 != word) continue;
            only = j;
            ++count;
        }
        if (count == 1 && plan.offsets[only] % 8 == 0) {
            load_real(e, fp_word, src + only, unqualified(unit_storage(r->flat[only])) == F32);
            direct[word] = true;
        }
        ++fp_word;
    }
    for (unsigned word = 0; word < 2; ++word) {
        if (!plan.classes[word] || direct[word]) continue;
        unsigned reg = words[word];
        bool assigned = false;
        for (int j = 0; j < r->slots; ++j) {
            unsigned offset = plan.offsets[j];
            if (offset / 8 != word) continue;
            unsigned target = assigned ? (plan.integral ? CX : AX) : reg;
            Type type = unit_storage(r->flat[j]);
            if (floating(type)) {
                bool single = unqualified(type) == F32;
                load_real(e, 2, src + j, single);
                xmm(e, !single, 1, 0x7e, 2, 0, target);
            } else {
                load_scalar(e, target, src + j);
                unsigned_field(e, target, (unsigned)layout_size(type, false));
            }
            unsigned shift = scalar_field_shift(offset);
            if (shift) encode(e, 0x48, 0xc1, 0xe0 | target, shift);
            if (assigned) encode(e, 0x48, 0x09, 0xc0 | (target << 3) | reg);
            assigned = true;
        }
    }
    unsigned gp = 0, fp = 0;
    for (unsigned word = 0; word < 2; ++word) {
        if (plan.classes[word] == FOREIGN_INTEGER)
            move_scalar(e, gp++ ? DX : AX, words[word], false);
        else if (plan.classes[word] == FOREIGN_REAL) {
            if (!direct[word]) xmm(e, true, 1, 0x6e, fp, 0, words[word]);
            ++fp;
        }
    }
}

static void unpack_result(Encoder *e, Instance *callee, const AggregateResult *plan, int dst) {
    if (!dst) return;
    Record *r = record(callee->result);
    unsigned regs[2] = {0}, gp = 0, fp = 0;
    int last[2] = {-1, -1};
    for (unsigned word = 0; word < 2; ++word) {
        if (plan->classes[word] == FOREIGN_INTEGER) regs[word] = gp++ ? DX : AX;
        else if (plan->classes[word] == FOREIGN_REAL) regs[word] = fp++;
    }
    for (int j = 0; j < r->slots; ++j) last[plan->offsets[j] / 8] = j;
    for (int j = 0; j < r->slots; ++j) {
        unsigned offset = plan->offsets[j], word = offset / 8, reg = regs[word];
        Type type = unit_storage(r->flat[j]);
        if (plan->classes[word] == FOREIGN_REAL && floating(type) && offset % 8 == 0) {
            store_real(e, dst + j, reg, unqualified(type) == F32);
            continue;
        }
        unsigned target = CX;
        if (plan->classes[word] == FOREIGN_REAL)
            xmm(e, true, 1, 0x7e, reg, 0, target);
        else {
            if (last[word] == j) target = reg;
            if (target != reg) move_scalar(e, target, reg, false);
        }
        unsigned shift = scalar_field_shift(offset);
        if (shift) encode(e, 0x48, 0xc1, 0xe8 | target, shift);
        if (floating(type)) {
            bool single = unqualified(type) == F32;
            xmm(e, !single, 1, 0x6e, 2, 0, target);
            store_real(e, dst + j, 2, single);
        } else {
            normalize(e, type, target, 0);
            store_scalar(e, dst + j, target);
        }
    }
}

static void native_result_pointer(Encoder *e, unsigned reg, unsigned offset, bool temporary) {
    if (temporary) {
        encode(e, reg >= 8 ? 0x4c : 0x48, 0x8d);
        address_bytes(e, SP, reg, offset);
    } else frame_access(e, 0x8d, reg, offset);
}

static void copy_memory_field(Encoder *e, unsigned offset, Type type, int slot, bool output) {
    type = unqualified(unit_storage(type)) & ~WRAP;
    if (floating(type)) {
        bool single = type == F32;
        if (output) load_real(e, 2, slot, single);
        encode(e, single ? 0xf3 : 0xf2, 0x0f, output ? 0x11 : 0x10);
        address_bytes(e, SI, 2, offset);
        if (!output) store_real(e, slot, 2, single);
        return;
    }
    if (output) {
        load_scalar(e, AX, slot);
        unsigned bytes = (unsigned)layout_size(type, false);
        if (bytes == 8) byte(e, 0x48);
        else if (bytes == 2) byte(e, 0x66);
        byte(e, bytes == 1 ? 0x88 : 0x89);
    } else switch (type) {
    case I8: encode(e, 0x48, 0x0f, 0xbe); break;
    case U8: case BOOL: encode(e, 0x0f, 0xb6); break;
    case I16: encode(e, 0x48, 0x0f, 0xbf); break;
    case U16: encode(e, 0x0f, 0xb7); break;
    case I32: encode(e, 0x48, 0x63); break;
    case U32: byte(e, 0x8b); break;
    default: encode(e, 0x48, 0x8b); break;
    }
    address_bytes(e, SI, AX, offset);
    if (!output) store_scalar(e, slot, AX);
}

static bool memory_word_layout(Record *r, unsigned offset, unsigned first) {
    for (int j = 0; j < r->count; ++j) {
        Field f = r->fields[j];
        unsigned at = offset + f.byte_offset, index = first + (unsigned)f.offset;
        Record *child = record(f.type);
        if (child) {
            if (!memory_word_layout(child, at, index)) return false;
        } else if (layout_size(f.type, false) != 8 || at != index * 8) return false;
    }
    return true;
}

static bool memory_word_slot(Encoder *e, int slot, Type type) {
    Storage storage = e->function->storage[slot];
    return !storage.reg && (storage.offset || storage.zero_offset) &&
           (!e->scalar || !floating(unit_storage(type)) || !scalar_real(e, slot, false));
}

static void indexed_word(Encoder *e, unsigned opcode, unsigned base, unsigned offset) {
    unsigned mode = offset || base == BP ? (offset < 128 ? 0x40 : 0x80) : 0;
    encode(e, 0x48, opcode, mode | 4, (CX << 3) | base);
    if (mode == 0x40) byte(e, offset);
    else if (mode == 0x80) word(e, offset);
}

static void copy_memory_words(Encoder *e, Record *r, int first, bool output) {
    for (int j = 0; j < r->slots;) {
        int slot = first + j, count = 0;
        unsigned frame = 0;
        if (memory_word_slot(e, slot, r->flat[j])) {
            frame = displacement(e, slot);
            while (j + count < r->slots && memory_word_slot(e, slot + count, r->flat[j + count]) &&
                   displacement(e, slot + count) == frame + (unsigned)count * 8) ++count;
        }
        if (count < 4) {
            copy_memory_field(e, (unsigned)j * 8, r->flat[j], slot, output);
            ++j;
            continue;
        }
        if (e->frame_base == SP) frame += e->temporary_stack;
        unsigned native = (unsigned)j * 8;
        load_constant(e, CX, 0);
        Label *loop = allocate(sizeof(Label));
        mark(e, loop);
        indexed_word(e, 0x8b, output ? e->frame_base : SI, output ? frame : native);
        indexed_word(e, 0x89, output ? SI : e->frame_base, output ? native : frame);
        encode(e, 0x48, 0x83, 0xc1, 8, 0x48, 0x81, 0xf9);
        word(e, (unsigned)count * 8);
        branch(e, 0x85, loop);
        j += count;
    }
}

static void copy_memory_result(Encoder *e, Record *r, unsigned offset, int first, bool output) {
    if (!offset && r->slots > 4 && r->bytes == (size_t)r->slots * 8 && memory_word_layout(r, 0, 0)) {
        copy_memory_words(e, r, first, output);
        return;
    }
    for (int j = 0; j < r->count; ++j) {
        Field f = r->fields[j];
        Record *child = record(f.type);
        unsigned at = offset + f.byte_offset;
        int slot = first + f.offset;
        if (child) copy_memory_result(e, child, at, slot, output);
        else copy_memory_field(e, at, f.type, slot, output);
    }
}

static void aggregate_status(Encoder *e, const AggregateResult *plan) {
    if (!result_uses_dx(plan)) encode(e, 0x85, 0xd2);
    else if (uses_pin(e->function, PIN_STATE)) {
        frame_access(e, 0x8b, CX, e->function->frame_bytes - 16);
        encode(e, 0x83, 0x39, 0);
    } else encode(e, 0x41, 0x83, 0x3c, 0x24, 0);
}

void scalar_direct_invoke(Encoder *e, Instruction *op) {
    Instance *callee = op->callee;
    uint8_t places[MAX_ARGS];
    AggregateResult result_plan;
    bool aggregate = aggregate_result(callee, &result_plan);
    unsigned memory = scalar_memory_result(callee);
    unsigned reserve = (unsigned)scalar_outgoing_size(convention(callee, places)) + memory;
    if (reserve > e->function->call_stack_bytes || e->temporary_stack) fatal("invalid compact call stack");
    if (op->pins) preserve_pins(e, op->pins, false);
    adjust_frame(e, reserve, true);
    e->temporary_stack = reserve;
    Transfer pending[SYSV_GPRS];
    unsigned count = 0;
    for (int j = 0; j < callee->arguments; ++j) {
        int slot = op->a + j;
        unsigned reg = places[j];
        bool single = unqualified(unit_storage(argument_type(callee, j))) == F32;
        if (reg < ARG_SSE) {
            Storage src = e->function->storage[slot];
            if (reg != src.reg || src.narrow)
                pending[count++] = (Transfer){reg, src.reg ? src.reg : IMMEDIATE, src.narrow, slot};
        } else if (reg < ARG_STACK) load_real(e, reg - ARG_SSE, slot, single);
        else {
            unsigned offset = (reg - ARG_STACK) * 8;
            if (single) {
                load_real(e, 8, slot, true);
                unsigned base = e->frame_base;
                e->frame_base = SP;
                e->temporary_stack = 0;
                vector_frame(e, false, 2, 0x11, 8, offset);
                e->frame_base = (uint8_t)base;
                e->temporary_stack = reserve;
            } else {
                load_scalar(e, AX, slot);
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, AX, offset);
            }
        }
    }
    transfer(e, pending, count);
    if (memory) native_result_pointer(e, 11, reserve - memory, true);
    if (uses_pin(e->function, PIN_STATE)) frame_access(e, 0x8b, 10, e->function->frame_bytes - 16);
    else encode(e, 0x4d, 0x89, 0xe2);
    call_instance(e, callee);
    if (memory) {
        if (op->pins) preserve_pins(e, op->pins, true);
        encode(e, 0x85, 0xd2);
        Label *success = allocate(sizeof(Label));
        branch(e, 0x84, success);
        adjust_frame(e, reserve, false);
        branch(e, 0, op->target);
        mark(e, success);
        if (op->dst) {
            native_result_pointer(e, SI, reserve - memory, true);
            copy_memory_result(e, record(callee->result), 0, op->dst, false);
        }
        adjust_frame(e, reserve, false);
        e->temporary_stack = 0;
        return;
    }
    adjust_frame(e, reserve, false);
    e->temporary_stack = 0;
    if (op->pins) preserve_pins(e, op->pins, true);
    if (aggregate) {
        aggregate_status(e, &result_plan);
        branch(e, 0x85, op->target);
        unpack_result(e, callee, &result_plan, op->dst);
        return;
    }
    encode(e, 0x85, 0xd2);
    branch(e, 0x85, op->target);
    if (op->dst && callee->result != VOID && callee->result != NEVER) {
        Type result = unit_storage(callee->result);
        if (floating(result)) store_real(e, op->dst, 0, unqualified(result) == F32);
        else store_scalar(e, op->dst, AX);
    }
}

static void arguments(Encoder *e, Instance *i, unsigned stack) {
    uint8_t places[MAX_ARGS];
    convention(i, places);
    Transfer pending[SYSV_GPRS];
    unsigned count = 0;
    for (int j = 0; j < i->arguments; ++j) {
        unsigned src = places[j];
        unsigned reg = i->storage[j + 1].reg;
        if (!reg && !e->scalar_slots[j + 1].index && !e->scalar_slots[j + 1].xmm) continue;
        if (src >= ARG_SSE || reg == src) continue;
        if (reg) pending[count++] = (Transfer){.dst = reg, .src = src};
        else frame_access(e, 0x89, src, displacement(e, j + 1));
    }
    transfer(e, pending, count);
    for (int j = 0; j < i->arguments; ++j) {
        unsigned src = places[j];
        if (!i->storage[j + 1].reg && !e->scalar_slots[j + 1].index && !e->scalar_slots[j + 1].xmm) continue;
        if (src < ARG_SSE) continue;
        bool single = unqualified(unit_storage(argument_type(i, j))) == F32;
        if (src < ARG_STACK) {
            unsigned reg = src - ARG_SSE;
            if (single && !scalar_real(e, j + 1, true)) {
                xmm(e, false, 2, 0x5a, reg, reg, reg);
                single = false;
            }
            store_real(e, j + 1, reg, single);
        } else {
            unsigned offset = stack + (src - ARG_STACK) * 8;
            if (single || scalar_real(e, j + 1, false)) {
                vector_frame(e, false, single ? 2 : 3, 0x10, 7, offset);
                store_real(e, j + 1, 7, single);
            } else {
                unsigned reg = i->storage[j + 1].reg;
                frame_access(e, 0x8b, reg, offset);
                if (!reg) frame_access(e, 0x89, AX, displacement(e, j + 1));
            }
        }
    }
}

typedef struct {
    unsigned stack, frame;
    bool state, result, save_base;
} ScalarFrame;

static void restore(Encoder *e, ScalarFrame layout) {
    Instance *i = e->function;
    adjust_frame(e, layout.frame, false);
    if (i->saved >= 3) encode(e, 0x41, 0x5f);
    if (i->saved >= 2) encode(e, 0x41, 0x5e);
    if (i->saved >= 1) byte(e, 0x5d);
    if (layout.result) encode(e, 0x41, 0x5d);
    if (layout.state) encode(e, 0x41, 0x5c);
    if (layout.save_base) byte(e, 0x5b);
}

static void invoke(Encoder *e, Instruction *op, ScalarSlot *slots, ScalarFrame layout) {
    if (op->pins && !op->tail) preserve_pins(e, op->pins, false);
    Instance *callee = op->callee;
    uint8_t places[MAX_ARGS];
    unsigned available = op->tail ? convention(e->function, NULL) : e->outgoing;
    AggregateResult result_plan;
    bool aggregate = aggregate_result(callee, &result_plan);
    unsigned memory = scalar_memory_result(callee);
    bool forward = op->dst && slots[op->dst].forward;
    unsigned incoming = convention(callee, places);
    if (incoming + (forward ? 0 : memory) > available) fatal("invalid outgoing scalar frame");
    Transfer pending[SYSV_GPRS];
    unsigned count = 0;
    for (int j = 0; j < callee->arguments; ++j) {
        int id = op->a + j;
        int slot = slots[id].staged ? slots[id].source : id;
        unsigned reg = places[j];
        bool single = unqualified(unit_storage(argument_type(callee, j))) == F32;
        if (reg < ARG_SSE) {
            Storage src = e->function->storage[slot];
            if (reg != src.reg || src.narrow)
                pending[count++] = (Transfer){reg, src.reg ? src.reg : IMMEDIATE, src.narrow, slot};
        } else if (reg < ARG_STACK) load_real(e, reg - ARG_SSE, slot, single);
        else {
            unsigned offset = (reg - ARG_STACK) * 8;
            if (op->tail) offset += layout.stack;
            if (single) {
                load_real(e, 8, slot, true);
                vector_frame(e, false, 2, 0x11, 8, offset);
            } else {
                load_scalar(e, AX, slot);
                frame_access(e, 0x89, AX, offset);
            }
        }
    }
    transfer(e, pending, count);
    if (op->tail) {
        restore(e, layout);
        jump_instance(e, callee);
        return;
    }
    if (memory) {
        if (forward) move_scalar(e, 11, 13, false);
        else native_result_pointer(e, 11, e->outgoing - memory, false);
    }
    if (e->compact_call) {
        if (!callee->compact_call) fatal("invalid scalar call graph");
        encode(e, 0x4d, 0x89, 0xe2);
    }
    call_instance(e, callee);
    if (memory) {
        if (op->pins) preserve_pins(e, op->pins, true);
        encode(e, 0x85, 0xd2);
        branch(e, 0x85, e->leave);
        if (op->dst && !forward) {
            native_result_pointer(e, SI, e->outgoing - memory, false);
            copy_memory_result(e, record(callee->result), 0, op->dst, false);
        }
        return;
    }
    if (aggregate) {
        if (op->pins) preserve_pins(e, op->pins, true);
        aggregate_status(e, &result_plan);
        branch(e, 0x85, e->leave);
        if (!forward) unpack_result(e, callee, &result_plan, op->dst);
        return;
    }
    if (op->pins) preserve_pins(e, op->pins, true);
    if (e->compact_call) {
        encode(e, 0x85, 0xd2);
        branch(e, 0x85, e->leave);
    }
    if (slots[op->dst].forward) return;
    Type result = unit_storage(callee->result);
    if (floating(result)) store_real(e, op->dst, 0, unqualified(result) == F32);
    else if (op->imm != VOID && op->imm != NEVER) store_scalar(e, op->dst, AX);
}

static void access_value(ScalarSlot *slot) {
    if (slot->accesses < 3) ++slot->accesses;
}

static ScalarSlot *plan_calls(Encoder *e, Instance *i, Instruction *first) {
    _Static_assert(MAX_SLOTS + MAX_ARGS <= UINT16_MAX, "compact scalar frame locations");
    ScalarSlot *slots = allocate((size_t)i->slots * sizeof(*slots));
    bool leaf = true, real = false;
    for (Instruction *op = first; op; op = op->next) {
        access_value(slots + op->dst);
        access_value(slots + op->a);
        access_value(slots + op->b);
        access_value(slots + op->c);
        if (op->op == TEXT) slots[op->dst].literal = op;
        if (op->op == INVOKE || op->op == PRINT || op->op == INPUT_INT) leaf = false;
        if (leaf) real |= real_values(op, slots);
        if (op->op == FINISH && op->a && scalar_aggregate_result(i))
            for (int j = 1; j < i->results; ++j) access_value(slots + op->a + j);
        if (op->op != INVOKE) continue;
        if (scalar_aggregate_result(op->callee)) {
            if (op->dst)
                for (int j = 1; j < op->callee->results; ++j) access_value(slots + op->dst + j);
        }
        if (op->tail) slots[op->dst].forward = true;
        for (int j = 1; j < op->callee->arguments; ++j) access_value(slots + op->a + j);
    }
    if (leaf && real) real_registers(i, slots);
    int previous = 0, copies = 0;
    for (Instruction *op = first; op; op = op->next) {
        if (op->op == COPY && op->native && !op->target && !op->reasons && op->a) {
            copies = op->dst == previous + 1 ? copies + 1 : 1;
            previous = op->dst;
            slots[previous].source = op->a;
            continue;
        }
        if (op->op == INVOKE && op->a && copies >= op->callee->arguments &&
            previous == op->a + op->callee->arguments - 1) {
            bool safe = true;
            for (int j = op->a; j <= previous; ++j)
                if (slots[j].accesses != 2 || slots[j].source >= op->a) safe = false;
            if (safe) for (int j = op->a; j <= previous; ++j) slots[j].staged = true;
        }
        if (op->op == INVOKE && op->dst && op->next && op->next->op == FINISH &&
            op->next->a == op->dst && op->imm == op->next->imm) {
            int count = op->callee->results;
            bool safe = true;
            for (int j = 0; j < count; ++j)
                if (slots[op->dst + j].accesses != 2) safe = false;
            if (safe) {
                for (int j = 0; j < count; ++j) slots[op->dst + j].forward = true;
            }
        }
        copies = 0;
    }
    e->outgoing = 0;
    for (Instruction *op = first; op; op = op->next) {
        if (op->op != INVOKE || op->tail) continue;
        unsigned stack = convention(op->callee, NULL);
        if (!op->dst || !slots[op->dst].forward) stack += scalar_memory_result(op->callee);
        if (e->outgoing < stack) e->outgoing = stack;
    }
    return slots;
}

static Label *output_error(Encoder *e, Instruction *op) {
    if (e->cold && e->cold->reason == E_WRITE && e->cold->op->token->line == op->token->line)
        return &e->cold->start;
    Cold *c = allocate(sizeof(Cold));
    c->op = op;
    c->reason = E_WRITE;
    c->next = e->cold;
    e->cold = c;
    return &c->start;
}

static void success(Encoder *e) {
    Function *f = e->function->function;
    Type t = unqualified(f->result) & ~WRAP;
    if (t == VOID || t == I64 || t == U64 || t == F64) {
        if (t == I64 || t == U64) encode(e, 0x48, 0x89, 0xc2);
        if (t == F64 && f->outcomes != NONE) encode(e, 0x66, 0x48, 0x0f, 0x7e, 0xc2);
        encode(e, 0x31, 0xc0);
        return;
    }
    if (t == F32) encode(e, 0x66, 0x0f, 0x7e, 0xc0);
    if (t == BOOL || t == I8 || t == U8) encode(e, 0x0f, 0xb6, 0xc0);
    if (t == I16 || t == U16) encode(e, 0x0f, 0xb7, 0xc0);
    unsigned shift = f->outcomes == NONE ? (unsigned)layout_size(t, false) * 8 : 32;
    encode(e, 0x48, 0xc1, 0xe0, shift);
}

static void failed(Encoder *e, Token *site, Reason reason, ScalarFrame layout) {
    if (e->compact_call) {
        if (e->function->no_calls) {
            compact_scalar_failure_args(e, site, reason);
            restore(e, layout);
            compact_scalar_tail_failure(e);
        } else compact_scalar_failure(e, site, reason);
        return;
    }
    if (!e->tagged) {
        scalar_failure(e, site, reason);
        return;
    }
    Function *f = e->function->function;
    Type t = unqualified(f->result) & ~WRAP;
    bool wide = t == I64 || t == U64 || t == F64;
    if (reason == R_ABSENT) {
        if (t == F64 && f->outcomes == NONE) encode(e, 0x0f, 0x57, 0xc0);
        else if (wide) encode(e, 0x31, 0xd2);
        load_constant(e, AX, f->outcomes == NONE ? 1 : 0x4000);
    } else {
        unsigned tag = function_reason_tag(f, reason);
        if (wide) {
            load_constant(e, AX, tag);
            load_constant(e, DX, site->line);
        } else load_constant(e, AX, ((uint64_t)site->line << 32) | tag);
    }
    branch(e, 0, e->leave);
}

static void typed_input(Encoder *e, Instruction *op) {
    if (!e->scalar_input_offset || !compact_input(op)) fatal("invalid scalar input");
    if (op->pins) preserve_pins(e, op->pins, false);
    encode(e, 0x48, 0x8d, 0x3d);
    global_reference(e, e->scalar_input_offset);
    load_constant(e, SI, op->imm & 255);
    load_constant(e, DX, op->imm >> 8);
    scalar_read_helper(e);
    Label *success = allocate(sizeof(Label));
    encode(e, 0x85, 0xd2);
    branch(e, 0x84, success);
    const Reason reasons[] = {E_INTEGER, E_LONG, R_ABSENT};
    for (unsigned k = 0; k < sizeof(reasons) / sizeof(*reasons); ++k) {
        Label *next = allocate(sizeof(Label));
        encode(e, 0x83, 0xfa, reasons[k]);
        branch(e, 0x85, next);
        scalar_failure(e, op->token, reasons[k]);
        mark(e, next);
    }
    scalar_failure(e, op->token, E_READ);
    mark(e, success);
    if (op->pins) preserve_pins(e, op->pins, true);
    store_scalar(e, op->dst, AX);
}

static void body(Encoder *e, Instruction *first, ScalarSlot *slots, ScalarFrame layout) {
    for (Instruction *op = first; op; op = op->next) {
        if (omitted_check(op)) continue;
        if (op->op == COPY && slots[op->dst].staged) continue;
        unsigned features = e->features;
        e->encoding = op->encoding;
        switch (op->op) {
        case INPUT_INT: typed_input(e, op); break;
        case TEXT: case DROP: break;
        case PRINT: {
            Instruction *text = slots[op->a].literal;
            if (!text || text->imm) {
                if (op->pins) preserve_pins(e, op->pins, false);
                scalar_print(e, op, text, output_error(e, op));
                if (op->pins) preserve_pins(e, op->pins, true);
            }
            break;
        }
        case INVOKE: invoke(e, op, slots, layout); break;
        case FINISH:
            if (op->a && scalar_memory_result(e->function)) {
                if (!slots[op->a].forward) {
                    move_scalar(e, SI, 13, false);
                    copy_memory_result(e, record(e->function->result), 0, op->a, true);
                }
            } else if (op->a && scalar_aggregate_result(e->function)) {
                if (!slots[op->a].forward) pack_result(e, e->function, op->a);
            } else if (op->a && !slots[op->a].forward) {
                Type result = unit_storage(op->imm);
                if (floating(result)) load_real(e, 0, op->a, unqualified(result) == F32);
                else load_scalar(e, AX, op->a);
            }
            if (e->tagged) success(e);
            if (op->next) branch(e, 0, e->leave);
            break;
        case FAIL: failed(e, op->token, (Reason)op->imm, layout); break;
        case LABEL: mark(e, op->target); break;
        case JUMP: branch(e, 0, op->target); break;
        default: machine_op(e, op); break;
        }
        if (op->inactive) e->features = features;
    }
}

void scalar_function(Encoder *e, Instance *i) {
    e->function = i;
    e->frame_base = uses_pin(i, PIN_BX) ? SP : BX;
    e->leave = allocate(sizeof(Label));
    Instruction *first = native_order(i);
    ScalarSlot *slots = plan_calls(e, i, first);
    e->scalar_slots = slots;
    unsigned words = e->outgoing / 8;
    if (i->pin_slots) {
        for (unsigned k = 0; k < PIN_COUNT; ++k) {
            if (i->pin_slots[k]) slots[i->pin_slots[k]].index = ++words;
        }
    }
    for (int j = 1; j < i->slots; ++j) {
        if ((!i->storage[j].offset && !i->storage[j].zero_offset) || i->storage[j].reg || slots[j].xmm ||
            slots[j].staged || slots[j].forward || slots[j].literal) continue;
        slots[j].index = ++words;
    }
    unsigned used = words * 8;
    bool state = e->compact_call || uses_pin(i, PIN_STATE), result = uses_pin(i, PIN_RESULT) || scalar_memory_result(i);
    unsigned odd = (i->saved + state + result) & 1;
    bool save_base = used || e->frame_base == SP || (!odd && !e->tagged && calls_helper(i));
    unsigned frame = (unsigned)scalar_aligned_frame(used, save_base, odd);
    unsigned stack = frame + 8 * (1 + save_base + state + result + i->saved);
    if (stack > frame_size(i)) fatal("invalid scalar frame size");
    if (e->compact_call) compact_scalar_guard(e, frame_size(i));
    if (save_base) byte(e, 0x53);
    if (state) encode(e, 0x41, 0x54);
    if (e->compact_call) encode(e, 0x4d, 0x89, 0xd4);
    if (result) encode(e, 0x41, 0x55);
    if (scalar_memory_result(i)) encode(e, 0x4d, 0x89, 0xdd);
    if (i->saved >= 1) byte(e, 0x55);
    if (i->saved >= 2) encode(e, 0x41, 0x56);
    if (i->saved >= 3) encode(e, 0x41, 0x57);
    adjust_frame(e, frame, true);
    if (!used) e->frame_base = SP;
    if (e->frame_base == BX) encode(e, 0x48, 0x89, 0xe3);
    if (i->arguments) arguments(e, i, stack);
    bool charge = e->compact_call && !i->no_calls && !i->static_stack;
    if (charge) {
        encode(e, 0x49, 0x81, 0x44, 0x24, STACK_OFFSET + (e->threaded ? THREAD_STATE_BYTES : 0));
        word(e, frame_size(i));
    }
    ScalarFrame layout = {stack, frame, state, result, save_base};
    body(e, first, slots, layout);
    mark(e, e->leave);
    if (charge) {
        encode(e, 0x49, 0x81, 0x6c, 0x24, STACK_OFFSET + (e->threaded ? THREAD_STATE_BYTES : 0));
        word(e, frame_size(i));
    }
    AggregateResult result_plan;
    if (e->compact_call && (!aggregate_result(i, &result_plan) || !result_uses_dx(&result_plan)))
        encode(e, 0x41, 0x8b, 0x14, 0x24);
    restore(e, layout);
    byte(e, 0xc3);
    for (Cold *c = e->cold; c; c = c->next) {
        mark(e, &c->start);
        failed(e, c->op->token, c->reason, layout);
    }
    e->cold = NULL;
}
