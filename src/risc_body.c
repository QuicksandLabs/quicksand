#include "risc_frame.h"
#include "risc_float.h"
#include "native_ops.h"
#include "listing.h"

static void literal(Risc *e, RFunction *f, Instruction *op) {
    size_t width = op->op == TEXT16 ? 2 : 1;
    if (width == 2 && (e->data.size & 1)) append(&e->data, "", 1);
    RRegister data = r_destination(f, op->dst, RR_T0);
    r_address(e, data, e->data.size);
    append(&e->data, op->text, op->imm * width);
    if (!op->imm) append(&e->data, "", 1);
    r_write(e, f, op->dst, 0, data);
    r_load(e, RR_T1, op->imm);
    r_write(e, f, op->dst, 1, RR_T1);
}

static void print_bool(Risc *e, RRegister value) {
    Label *done = r_label();
    r_address(e, RR_A1, e->data.size);
    append(&e->data, "truefalse", 9);
    r_load(e, RR_A2, 4);
    r_branch(e, RC_NE, value, RR_ZERO, done);
    r_step(e, RR_A1, RR_A1, 4);
    r_step(e, RR_A2, RR_A2, 1);
    r_bind(e, done);
}

static void output(Risc *e, RFunction *f, Instruction *op) {
    Type type = (Type)op->imm;
    RRegister a = r_read(e, f, op->a, 0, RR_T0);
    if (integer(type)) {
        r_move(e, RR_A0, a);
        if (unsigned_type(type)) r_move(e, RR_A1, RR_ZERO);
        else r_set(e, RC_LT, RR_A1, a, RR_ZERO);
        r_call(e, &e->decimal);
    } else if (floating(type)) {
        r_move(e, RR_A0, a);
        r_load(e, RR_A1, unqualified(type) == F32);
        r_call(e, &e->real);
    } else {
        if (string(type)) {
            r_move(e, RR_A1, a);
            r_move(e, RR_A2, r_read(e, f, op->a, 1, RR_T1));
        } else if (unqualified(type) == BOOL) print_bool(e, a);
        else r_unsupported(e, op->token, "printing this type");
        r_load(e, RR_A0, 1);
        if (wide_string(type)) r_call(e, &e->wide_writer);
        else r_call(e, e->strided && byte_string(type) ? &e->span_writer : &e->writer);
    }
    r_branch(e, RC_NE, RR_A0, RR_ZERO, r_failure(e, op->token, E_WRITE));
    if (f->handlers) r_success(e);
}

static void count_blocks(Risc *e, Label *done) {
    Label *tail = r_label(), *loop = r_label();
    unsigned byte = r_temporary_float(e, 0), text = r_temporary_float(e, 1), sum = r_temporary_float(e, 2);
    r_load(e, RR_T5, 16);
    r_branch(e, RC_BELOW, RR_T1, RR_T5, tail);
    r_neon(e, RN_DUP_BYTES, byte, r_physical(e, RR_T3), 0);
    r_neon(e, RN_ZERO_WORDS, sum, 0, 0);
    r_bind(e, loop);
    r_neon(e, RN_LOAD_BYTES, text, r_physical(e, RR_T0), 0);
    r_step(e, RR_T1, RR_T1, -16);
    r_neon(e, RN_EQ_BYTES, text, text, byte);
    r_neon(e, RN_SUM_BYTES, text, text, 0);
    r_neon(e, RN_ACCUMULATE, sum, text, 0);
    r_branch(e, RC_AT_LEAST, RR_T1, RR_T5, loop);
    r_neon(e, RN_SUM_WORDS, sum, sum, 0);
    r_neon(e, RN_EXTRACT, r_physical(e, RR_T2), sum, 0);
    r_binary(e, SUB, RR_T2, RR_ZERO, RR_T2);
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, done);
    r_bind(e, tail);
}

static void count_byte(Risc *e, RFunction *f, Instruction *op) {
    if (op->b || !byte_string(instruction_type(op->imm))) r_unsupported(e, op->token, "this count");
    Label *loop = r_label(), *done = r_label();
    r_move(e, RR_T0, r_read(e, f, op->a, 0, RR_T0));
    r_move(e, RR_T1, r_length(e, f, op->a, RR_T1));
    r_load(e, RR_T2, 0);
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, done);
    r_load(e, RR_T3, (op->imm >> 8) & 255);
    if (e->strided) r_stride(e, f, op->a, RR_T5);
    if (e->arm && !op->inactive && f->instance->reachable && !op->narrow) {
        if (e->strided) {
            r_step(e, RR_T4, RR_T5, -1);
            r_branch(e, RC_NE, RR_T4, RR_ZERO, loop);
        }
        count_blocks(e, done);
        if (e->strided) r_load(e, RR_T5, 1);
    }
    r_bind(e, loop);
    r_memory(e, true, 1, RR_T4, RR_T0, 0);
    if (e->strided) r_binary(e, ADD, RR_T0, RR_T0, RR_T5);
    else r_step(e, RR_T0, RR_T0, 1);
    r_step(e, RR_T1, RR_T1, -1);
    r_set(e, RC_EQ, RR_T4, RR_T4, RR_T3);
    r_binary(e, ADD, RR_T2, RR_T2, RR_T4);
    r_branch(e, RC_NE, RR_T1, RR_ZERO, loop);
    r_bind(e, done);
    r_write(e, f, op->dst, 0, RR_T2);
}

static void advance(Risc *e, RFunction *f, Instruction *op, RRegister dst, RRegister p, unsigned width) {
    unsigned delta = op->cursor_bytes ? op->cursor_bytes : width;
    if (e->strided && width == 1) {
        r_stride(e, f, op->a, RR_T1);
        if (delta != 1) {
            r_load(e, RR_T3, delta);
            r_binary(e, MUL, RR_T1, RR_T1, RR_T3);
        }
        r_binary(e, ADD, dst, p, RR_T1);
    } else r_step(e, dst, p, (int)delta);
}

static void cursor(Risc *e, RFunction *f, Instruction *op) {
    Type type = instruction_type(op->imm);
    unsigned width = (unsigned)text_width(type);
    if (!string(type) && op->op != ITER_BEGIN) r_unsupported(e, op->token, "this sequence");
    RRegister dst = r_destination(f, op->dst, RR_T2);
    switch (op->op) {
    case ITER_BEGIN:
        dst = r_read(e, f, op->a, 0, RR_T0);
        if (!f->slots[op->a].pair) r_unsupported(e, op->token, "this sequence cursor");
        break;
    case ITER_END: {
        RRegister data = r_read(e, f, op->a, 0, RR_T0);
        RRegister len = r_length(e, f, op->a, RR_T1);
        if (width == 2) {
            r_shift(e, LEFT, RR_T1, len, 1);
            len = RR_T1;
        } else if (e->strided) {
            r_stride(e, f, op->a, RR_T3);
            r_binary(e, MUL, RR_T1, len, RR_T3);
            len = RR_T1;
        }
        r_binary(e, ADD, dst, data, len);
        break;
    }
    case ITER_NEXT:
        advance(e, f, op, dst, r_read(e, f, op->b, 0, RR_T0), width);
        break;
    case ITER_LOAD: {
        RRegister p = r_read(e, f, op->b, 0, RR_T0);
        if (e->strided && width == 1 && op->cursor_bytes) {
            advance(e, f, op, RR_T0, p, width);
            r_memory(e, true, width, dst, RR_T0, 0);
        } else r_memory(e, true, width, dst, p, op->cursor_bytes);
        break;
    }
    default: fatal("invalid cursor operation");
    }
    r_write(e, f, op->dst, 0, dst);
}

static void index_text(Risc *e, RFunction *f, Instruction *op) {
    Type type = instruction_type(op->imm);
    if (!string(type)) r_unsupported(e, op->token, "indexing this value");
    unsigned width = (unsigned)text_width(type);
    RRegister index = r_read(e, f, op->b, 0, RR_T0);
    if ((op->imm & RELATIVE) || (op->reasons & (1u << P_INDEX))) {
        RRegister len = r_length(e, f, op->a, RR_T1);
        if (op->imm & RELATIVE) {
            r_binary(e, ADD, RR_T0, index, len);
            index = RR_T0;
        }
        if (op->reasons & (1u << P_INDEX))
            r_branch(e, RC_AT_LEAST, index, len, r_failure(e, op->token, P_INDEX));
    }
    if (op->op == CHECK_INDEX) return;
    RRegister data = r_read(e, f, op->a, 0, RR_T1);
    if (width == 2) {
        r_shift(e, LEFT, RR_T0, index, 1);
        index = RR_T0;
    } else if (e->strided) {
        r_stride(e, f, op->a, RR_T3);
        r_binary(e, MUL, RR_T0, index, RR_T3);
        index = RR_T0;
    }
    r_binary(e, ADD, RR_T3, data, index);
    RRegister dst = r_destination(f, op->dst, RR_T2);
    r_memory(e, true, width, dst, RR_T3, 0);
    r_write(e, f, op->dst, 0, dst);
}

static void pointer(Risc *e, RFunction *f, Instruction *op) {
    RRegister dst = r_destination(f, op->dst, RR_T2);
    if (op->op == POINTER_ADDRESS) {
        RSlot slot = f->slots[op->a];
        int count = value_slots(op->imm);
        for (int j = 0; j < count; ++j) {
            RSlot part = f->slots[op->a + j];
            if (!part.addressed || part.reg || part.pair || part.offset != slot.offset + 8u * j)
                fatal("invalid addressable slot");
        }
        r_step(e, dst, RR_SP, (int)slot.offset);
    } else {
        RRegister base = r_read(e, f, op->a, 0, RR_T0);
        unsigned offset = 8u * (unsigned)op->imm;
        if (op->op == POINTER_STORE) {
            r_memory(e, false, 8, r_read(e, f, op->b, 0, RR_T1), base, offset);
            return;
        }
        if (op->op == POINTER_OFFSET) r_step(e, dst, base, (int)offset);
        else r_memory(e, true, 8, dst, base, offset);
    }
    r_write(e, f, op->dst, 0, dst);
}

static bool next_label(Instruction *op) {
    for (Instruction *next = op->next; next && next->op == LABEL; next = next->next)
        if (op->target == next->target) return true;
    return false;
}

static void instruction(Risc *e, RFunction *f, Instruction *op) {
    e->landing = op->target ? op->target : &f->leave;
    if (!f->calls && op->dst && f->slots[op->dst].fp && r_direct_real(e, f, op)) return;
    switch (op->op) {
    case LABEL:
        if (op->target->alignment) {
            e->aligned = true;
            while (e->code.size % op->target->alignment) r_word(e, e->arm ? 0xd503201f : 0x13);
        }
        r_bind(e, op->target);
        break;
    case JUMP:
        if (!next_label(op)) r_jump(e, op->target ? op->target : &f->success);
        break;
    case IF_TRUE: case IF_FALSE:
        r_branch(e, op->op == IF_TRUE ? RC_NE : RC_EQ, r_read(e, f, op->a, 0, RR_T0), RR_ZERO, op->target);
        break;
    case IF_COMPARE: case COMPARE: r_comparison(e, f, op); break;
    case CONSTANT:
        if (!f->slots[op->dst].constant) {
            RRegister dst = r_destination(f, op->dst, RR_T0);
            r_load(e, dst, op->imm);
            r_write(e, f, op->dst, 0, dst);
        }
        break;
    case TEXT: case TEXT16: literal(e, f, op); break;
    case COPY:
        if (op->dst == op->a) return;
        for (unsigned k = 0; k <= (unsigned)string(op->imm); ++k) {
            RRegister value = r_read(e, f, op->a, k, RR_T0);
            r_write(e, f, op->dst, k, value);
        }
        break;
    case LENGTH:
        r_write(e, f, op->dst, 0, r_length(e, f, op->a, RR_T0));
        break;
    case VIEW: r_view(e, f, op); break;
    case COUNT: case FIND: case SUBSTRING:
        if (op->op == COUNT && !op->b) count_byte(e, f, op);
        else r_search(e, f, op);
        break;
    case STRING_OP: r_text_method(e, f, op); break;
    case ITER_BEGIN: case ITER_END: case ITER_LOAD: case ITER_NEXT: cursor(e, f, op); break;
    case GET: case CHECK_INDEX: index_text(e, f, op); break;
    case POINTER_ADDRESS: case POINTER_OFFSET: case POINTER_LOAD: case POINTER_STORE:
        pointer(e, f, op);
        break;
    case PRINT: output(e, f, op); break;
    case MATH: r_math(e, f, op); break;
    case CONVERT: r_convert(e, f, op); break;
    case INTRINSIC: r_intrinsic(e, f, op); break;
    case POWER_MOD: r_power(e, f, op); break;
    case UNIT_SCALE:
        if (floating(op->imm & 255)) r_real_scale(e, f, op);
        else r_scale(e, f, op);
        break;
    case INVOKE: r_invoke(e, f, op); break;
    case FINISH: r_result(e, f, op); break;
    case FAIL:
        if (op->a) {
            r_move(e, RR_T0, r_read(e, f, op->a, 0, RR_T0));
            r_move(e, RR_T1, r_read(e, f, op->a, 1, RR_T1));
        }
        r_jump(e, r_failure(e, op->token, (Reason)op->imm));
        break;
    case IF_TAG: case IF_REASON:
        if (op->a) r_load(e, RR_T0, (unsigned)op->a);
        r_branch(e, RC_EQ, op->op == IF_TAG ? RR_A7 : RR_A6, op->a ? RR_T0 : RR_ZERO, op->target);
        break;
    case CATCH:
        if (op->dst) {
            r_write(e, f, op->dst, 0, RR_A5);
            r_write(e, f, op->dst, 1, RR_A4);
        }
        r_success(e);
        break;
    case PROPAGATE: r_jump(e, e->landing); break;
    case DROP: break;
    default: fatal("invalid native instruction");
    }
}

void r_function(Risc *e, RFunction *f) {
    Instance *i = f->instance;
    Token *name = i->function->name;
    size_t start = e->code.size, constants = e->data.size;
    i->address = start;
    r_bind(e, &f->entry);
    r_prologue(e, f);
    for (Instruction *op = f->first; op; op = op->next)
        if (!omitted_check(op)) instruction(e, f, op);
    r_epilogue(e, f);
    RiscSize *part = e->program->risc + i->ordinal;
    part->code = e->code.size - start;
    part->data = e->data.size - constants;
    list_function(e->program, start, e->code.size, name->text, name);
    list_data(e->program, constants, e->data.size, name->text, name);
}
