#include "risc_frame.h"
#include "risc_float.h"
#include "native_ops.h"
#include "listing.h"
#include "heap_layout.h"
#include "direct_array_layout.h"

static void literal(Risc *e, RFunction *f, Instruction *op) {
    size_t width = op->op == TEXT16 ? 2 : 1;
    bool header = r_outcome_header_needed(f, op->dst);
    if (header) {
        uint64_t zero = 0, count = op->imm;
        if (e->data.size % TEXT_PREFIX) append(&e->data, &zero, TEXT_PREFIX - e->data.size % TEXT_PREFIX);
        append(&e->data, &count, TEXT_PREFIX);
    } else if (width == 2 && (e->data.size & 1)) append(&e->data, "", 1);
    RRegister data = r_destination(f, op->dst, RR_T0);
    size_t at = e->data.size;
    r_address(e, data, at);
    append(&e->data, op->text, op->imm * width);
    if (header || !op->imm) {
        uint16_t zero = 0;
        append(&e->data, &zero, header ? width : 1);
    }
    r_write(e, f, op->dst, 0, data);
    r_load(e, RR_T1, op->imm);
    r_write(e, f, op->dst, 1, RR_T1);
    RSlot *slot = f->slots + op->dst;
    if (slot->text_literal && !header) {
        slot->text_at = at;
        slot->text_count = op->imm;
        slot->text_ready = true;
    }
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
        else r_call(e, &e->writer);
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
    if (e->arm && !op->inactive && f->instance->reachable && !op->narrow) {
        count_blocks(e, done);
    }
    r_bind(e, loop);
    r_memory(e, true, 1, RR_T4, RR_T0, 0);
    r_step(e, RR_T0, RR_T0, 1);
    r_step(e, RR_T1, RR_T1, -1);
    r_set(e, RC_EQ, RR_T4, RR_T4, RR_T3);
    r_binary(e, ADD, RR_T2, RR_T2, RR_T4);
    r_branch(e, RC_NE, RR_T1, RR_ZERO, loop);
    r_bind(e, done);
    r_write(e, f, op->dst, 0, RR_T2);
}

static void decimal_digits(Risc *e, uint64_t limit, Label *fail, Label *done) {
    Label *loop = r_label();
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, fail);
    r_load(e, RR_T2, 0);
    r_bind(e, loop);
    r_memory(e, true, 1, RR_T4, RR_T0, 0);
    r_load(e, RR_T3, '0');
    r_binary(e, SUB, RR_T4, RR_T4, RR_T3);
    r_load(e, RR_T3, 9);
    r_branch(e, RC_BELOW, RR_T3, RR_T4, fail);
    r_load(e, RR_T3, limit / 10);
    r_branch(e, RC_BELOW, RR_T3, RR_T2, fail);
    r_load(e, RR_T3, 10);
    r_binary(e, MUL, RR_T2, RR_T2, RR_T3);
    r_binary(e, ADD, RR_T2, RR_T2, RR_T4);
    r_branch(e, RC_BELOW, RR_T2, RR_T4, fail);
    r_load(e, RR_T3, limit);
    r_branch(e, RC_BELOW, RR_T3, RR_T2, fail);
    r_step(e, RR_T0, RR_T0, 1);
    r_step(e, RR_T1, RR_T1, -1);
    r_branch(e, RC_NE, RR_T1, RR_ZERO, loop);
    r_jump(e, done);
}

static void parse_integer(Risc *e, RFunction *f, Instruction *op) {
    Type type = unqualified((Type)op->imm);
    if (!integer(type) || maximum(type) < 9 || !f->slots[op->a].pair || (op->b && !f->slots[op->b].pair))
        r_unsupported(e, op->token, "parsing this integer");
    bool uns = unsigned_type(type);
    Label *fail = r_failure(e, op->token, E_INTEGER), *done = r_label(), *negated = r_label();
    Label *plus = r_label(), *minus = r_label();
    r_move(e, RR_T0, r_read(e, f, op->a, 0, RR_T0));
    r_move(e, RR_T1, r_length(e, f, op->a, RR_T1));
    if (op->b) {
        Label *loop = r_label(), *matched = r_label();
        r_move(e, RR_T2, r_read(e, f, op->b, 0, RR_T2));
        r_move(e, RR_T3, r_length(e, f, op->b, RR_T3));
        r_branch(e, RC_AT_LEAST, RR_T3, RR_T1, fail);
        r_binary(e, SUB, RR_T1, RR_T1, RR_T3);
        r_binary(e, ADD, RR_T4, RR_T0, RR_T1);
        r_branch(e, RC_EQ, RR_T3, RR_ZERO, matched);
        r_bind(e, loop);
        r_memory(e, true, 1, RR_T5, RR_T4, 0);
        r_memory(e, true, 1, RR_IP, RR_T2, 0);
        r_branch(e, RC_NE, RR_T5, RR_IP, fail);
        r_step(e, RR_T4, RR_T4, 1);
        r_step(e, RR_T2, RR_T2, 1);
        r_step(e, RR_T3, RR_T3, -1);
        r_branch(e, RC_NE, RR_T3, RR_ZERO, loop);
        r_bind(e, matched);
    }
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, fail);
    r_memory(e, true, 1, RR_T4, RR_T0, 0);
    r_load(e, RR_T3, '+');
    r_branch(e, RC_EQ, RR_T4, RR_T3, plus);
    r_load(e, RR_T3, '-');
    r_branch(e, RC_EQ, RR_T4, RR_T3, uns ? fail : minus);
    decimal_digits(e, maximum(type), fail, done);
    r_bind(e, plus);
    r_step(e, RR_T0, RR_T0, 1);
    r_step(e, RR_T1, RR_T1, -1);
    decimal_digits(e, maximum(type), fail, done);
    if (!uns) {
        r_bind(e, minus);
        r_step(e, RR_T0, RR_T0, 1);
        r_step(e, RR_T1, RR_T1, -1);
        decimal_digits(e, negative_limit(type), fail, negated);
        r_bind(e, negated);
        r_binary(e, SUB, RR_T2, RR_ZERO, RR_T2);
    }
    r_bind(e, done);
    r_write(e, f, op->dst, 0, RR_T2);
}

static void advance(Risc *e, Instruction *op, RRegister dst, RRegister p, unsigned width) {
    unsigned delta = op->cursor_bytes ? op->cursor_bytes : width;
    r_step(e, dst, p, (int)delta);
}

static void cursor(Risc *e, RFunction *f, Instruction *op) {
    Type type = instruction_type(op->imm);
    RSlot source = f->slots[op->a];
    bool fixed = source.array_count != 0;
    bool scalar = r_scalar_sequence(source);
    if (scalar) type = r_sequence_type(source);
    unsigned width = scalar ? element_bytes(element(type)) : (unsigned)text_width(type);
    if (!scalar && !string(type) && op->op != ITER_BEGIN) r_unsupported(e, op->token, "this sequence");
    RRegister dst = r_destination(f, op->dst, RR_T2);
    switch (op->op) {
    case ITER_BEGIN:
        dst = r_read(e, f, op->a, 0, RR_T0);
        if (!fixed && !source.pair) r_unsupported(e, op->token, "this sequence cursor");
        break;
    case ITER_END: {
        RRegister data = r_read(e, f, op->a, 0, RR_T0);
        RRegister len = r_length(e, f, op->a, RR_T1);
        if (width > 1) {
            r_shift(e, LEFT, RR_T1, len, (unsigned)__builtin_ctz(width));
            len = RR_T1;
        }
        r_binary(e, ADD, dst, data, len);
        break;
    }
    case ITER_NEXT:
        advance(e, op, dst, r_read(e, f, op->b, 0, RR_T0), width);
        break;
    case ITER_LOAD: {
        RRegister p = r_read(e, f, op->b, 0, RR_T0);
        r_memory(e, true, width, dst, p, op->cursor_bytes);
        Type item = element(type);
        if (scalar && integer(item) && !unsigned_type(item) && width < 8)
            r_extend(e, dst, dst, width * 8, false);
        break;
    }
    default: fatal("invalid cursor operation");
    }
    r_write(e, f, op->dst, 0, dst);
}

static void fixed_payload_copy(Risc *e, RFunction *f, RSlot out, int src) {
    unsigned width = element_bytes(element(out.array_type));
    if (out.array_count <= 4) {
        RRegister base = r_read(e, f, src, 0, RR_T1);
        for (unsigned j = 0; j < out.array_count; ++j) {
            r_memory(e, true, width, RR_T0, base, j * width);
            r_memory(e, false, width, RR_T0, RR_SP, out.offset + j * width);
        }
        return;
    }
    r_move(e, RR_T0, r_read(e, f, src, 0, RR_T0));
    r_step(e, RR_T1, RR_SP, (int)out.offset);
    r_load(e, RR_T2, out.array_count);
    Label *loop = r_label();
    r_bind(e, loop);
    r_memory(e, true, width, RR_T3, RR_T0, 0);
    r_memory(e, false, width, RR_T3, RR_T1, 0);
    r_step(e, RR_T0, RR_T0, (int)width);
    r_step(e, RR_T1, RR_T1, (int)width);
    r_step(e, RR_T2, RR_T2, -1);
    r_branch(e, RC_NE, RR_T2, RR_ZERO, loop);
}

static void fixed_array_copy(Risc *e, RFunction *f, int dst, int src) {
    RSlot out = f->slots[dst], in = f->slots[src];
    if (!out.array_count || out.array_count != in.array_count ||
        out.array_type != in.array_type) fatal("incompatible fixed array homes");
    if (out.array_root != in.array_root) fixed_payload_copy(e, f, out, src);
}

static void fixed_span_copy(Risc *e,RFunction *f,Instruction *op) {
    RSlot out=f->slots[op->dst],source=f->slots[op->a];
    if (!out.array_count || source.span_type!=out.array_type)
        fatal("incompatible native fixed span copy");
    // Check the exact target extent before any destination byte is
    // written. The input span is a read-only loan, ending at this copy.
    if (op->reasons & (1u<<P_INDEX)) {
        r_move(e,RR_T1,r_length(e,f,op->a,RR_T1));
        r_load(e,RR_T2,out.array_count);
        r_branch(e,RC_NE,RR_T1,RR_T2,r_failure(e,op->token,P_INDEX));
    }
    fixed_payload_copy(e,f,out,op->a);
}

static void fixed_array_storage(Risc *e, RFunction *f, Instruction *op) {
    RSlot out = f->slots[op->dst];
    unsigned width = element_bytes(element(out.array_type));
    switch (array_mode(op->imm)) {
    case ARRAY_VALUES:
        for (unsigned j = 0; j < out.array_count; ++j) {
            RRegister bits = r_read(e, f, op->a + (int)j, 0, RR_T0);
            r_memory(e, false, width, bits, RR_SP, out.offset + j * width);
        }
        return;
    case ARRAY_COPY:
        if (f->slots[op->a].span_type) fixed_span_copy(e,f,op);
        else fixed_array_copy(e, f, op->dst, op->a);
        return;
    case ARRAY_ZERO:
        if (out.array_count <= 4) {
            for (unsigned j = 0; j < out.array_count; ++j)
                r_memory(e, false, width, RR_ZERO, RR_SP, out.offset + j * width);
        } else {
            r_step(e, RR_T0, RR_SP, (int)out.offset);
            r_load(e, RR_T1, out.array_count);
            Label *loop = r_label();
            r_bind(e, loop);
            r_memory(e, false, width, RR_ZERO, RR_T0, 0);
            r_step(e, RR_T0, RR_T0, (int)width);
            r_step(e, RR_T1, RR_T1, -1);
            r_branch(e, RC_NE, RR_T1, RR_ZERO, loop);
        }
        return;
    default: fatal("invalid fixed array storage");
    }
}

static void fixed_array_reverse(Risc *e,RFunction *f,Instruction *op) {
    RSlot array=f->slots[op->dst];
    unsigned width=element_bytes(element(array.array_type));
    uint32_t count=array.array_count;
    DirectArrayReverse plan;
    if (!direct_array_reverse(count,width,&plan)) fatal("invalid native fixed reverse payload");
    if (!plan.pairs) return;
    r_move(e,RR_T0,r_read(e,f,op->dst,0,RR_T0));
    if (count<=8) {
        for (unsigned j=0;j<plan.pairs;++j) {
            unsigned first=j*width,last=(unsigned)plan.last_offset-first;
            r_memory(e,true,width,RR_T1,RR_T0,first);
            r_memory(e,true,width,RR_T2,RR_T0,last);
            r_memory(e,false,width,RR_T2,RR_T0,first);
            r_memory(e,false,width,RR_T1,RR_T0,last);
        }
        return;
    }
    r_step(e,RR_T1,RR_T0,(int)plan.last_offset);
    r_load(e,RR_T2,plan.pairs);
    Label *loop=r_label();
    r_bind(e,loop);
    r_memory(e,true,width,RR_T3,RR_T0,0);
    r_memory(e,true,width,RR_T4,RR_T1,0);
    r_memory(e,false,width,RR_T4,RR_T0,0);
    r_memory(e,false,width,RR_T3,RR_T1,0);
    r_step(e,RR_T0,RR_T0,(int)width);
    r_step(e,RR_T1,RR_T1,-(int)width);
    r_step(e,RR_T2,RR_T2,-1);
    r_branch(e,RC_NE,RR_T2,RR_ZERO,loop);
}

static void fixed_array_position(Risc *e, RFunction *f, Instruction *op,
                                 int source, unsigned width, bool relative) {
    RRegister index = r_read(e, f, op->b, 0, RR_T0);
    if (relative || (op->reasons & (1u << P_INDEX))) {
        r_move(e, RR_T1, r_length(e, f, source, RR_T1));
        if (relative) {
            r_binary(e, ADD, RR_T0, index, RR_T1);
            index = RR_T0;
        }
        if (op->reasons & (1u << P_INDEX))
            r_branch(e, RC_AT_LEAST, index, RR_T1, r_failure(e, op->token, P_INDEX));
    }
    if (op->op == CHECK_INDEX) return;
    if (width > 1) {
        r_shift(e, LEFT, RR_T0, index, (unsigned)__builtin_ctz(width));
        index = RR_T0;
    }
    r_move(e, RR_T3, r_read(e, f, source, 0, RR_T3));
    r_binary(e, ADD, RR_T3, RR_T3, index);
}

static void fixed_array_index(Risc *e, RFunction *f, Instruction *op) {
    bool store = op->op == SET, address = op->op == POINTER_VIEW;
    int source = store ? op->dst : op->a;
    RSlot array = f->slots[source];
    Type item = element(r_sequence_type(array));
    bool items = r_text_list_type(r_sequence_type(array));
    unsigned width = items ? 16 : element_bytes(item);
    bool relative = (op->imm & (address ? UINT64_C(0x80000000) : RELATIVE)) != 0;
    if (items && (store || address)) fatal("invalid native text item store");
    fixed_array_position(e, f, op, source, width, relative);
    if (op->op == CHECK_INDEX) return;
    if (items && f->slots[op->dst].heap_owned) {
        r_memory(e, true, 8, RR_A0, RR_T3, 0);
        r_memory(e, true, 8, RR_A1, RR_T3, 8);
        r_heap_take_copy(e, f, op, op->dst);
        return;
    }
    if (items) {
        r_memory(e, true, 8, RR_T2, RR_T3, 0);
        r_memory(e, true, 8, RR_T4, RR_T3, 8);
        r_write(e, f, op->dst, 0, RR_T2);
        r_write(e, f, op->dst, 1, RR_T4);
        return;
    }
    if (address) {
        r_write(e, f, op->dst, 0, RR_T3);
        return;
    }
    if (store) {
        r_memory(e, false, width, r_read(e, f, op->a, 0, RR_T2), RR_T3, 0);
        return;
    }
    RRegister dst = r_destination(f, op->dst, RR_T2);
    r_memory(e, true, width, dst, RR_T3, 0);
    if (integer(item) && !unsigned_type(item) && width < 8) r_extend(e, dst, dst, width * 8, false);
    r_write(e, f, op->dst, 0, dst);
}

static void fixed_cell(Risc *e, RFunction *f, Instruction *op) {
    RRegister dst = r_destination(f, op->dst, RR_T2);
    if (op->op == POINTER_EQUAL) {
        RRegister a = r_read(e, f, op->a, 0, RR_T0);
        RRegister b = r_read(e, f, op->b, 0, RR_T1);
        r_set(e, op->imm ? RC_NE : RC_EQ, dst, a, b);
    } else {
        unsigned width = element_bytes(op->cell_type);
        if (op->op == POINTER_SET) {
            RRegister base = r_read(e, f, op->dst, 0, RR_T0);
            r_memory(e, false, width, r_read(e, f, op->a, 0, RR_T1), base, 0);
            return;
        }
        RRegister base = r_read(e, f, op->a, 0, RR_T0);
        r_memory(e, true, width, dst, base, 0);
        if (integer(op->cell_type) && !unsigned_type(op->cell_type) && width < 8)
            r_extend(e, dst, dst, width * 8, false);
    }
    r_write(e, f, op->dst, 0, dst);
}

static void fixed_array_search(Risc *e, RFunction *f, Instruction *op) {
    RSlot array = f->slots[op->a];
    Type item = element(r_sequence_type(array));
    unsigned width = element_bytes(item), bits = width * 8;
    bool uns = unsigned_type(item) || unqualified(item) == BOOL, count = op->op == COUNT;
    Label *loop = r_label(), *next = r_label(), *done = r_label();
    r_move(e, RR_T4, r_read(e, f, op->b, 0, RR_T4));
    r_move(e, RR_T0, r_read(e, f, op->a, 0, RR_T0));
    if (array.array_count) r_load(e, RR_T1, array.array_count);
    else r_move(e, RR_T1, r_length(e, f, op->a, RR_T1));
    r_load(e, RR_T2, 0);
    Label *absent = count ? done : r_label();
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, absent);
    r_bind(e, loop);
    r_memory(e, true, width, RR_T3, RR_T0, 0);
    if (!uns && width < 8) r_extend(e, RR_T3, RR_T3, bits, false);
    r_branch(e, RC_NE, RR_T3, RR_T4, next);
    if (!count) r_jump(e, done);
    else r_step(e, RR_T2, RR_T2, 1);
    r_bind(e, next);
    r_step(e, RR_T0, RR_T0, (int)width);
    if (!count) r_step(e, RR_T2, RR_T2, 1);
    r_step(e, RR_T1, RR_T1, -1);
    r_branch(e, RC_NE, RR_T1, RR_ZERO, loop);
    if (!count) {
        r_bind(e, absent);
        if (op->reasons & ABSENT_MASK) r_jump(e, r_failure(e, op->token, R_ABSENT));
        else r_load(e, RR_T2, (uint64_t)-1);
    }
    r_bind(e, done);
    r_write(e, f, op->dst, 0, RR_T2);
}

static void fixed_array_reduce(Risc *e, RFunction *f, Instruction *op) {
    RSlot array = f->slots[op->a];
    Type item = element(r_sequence_type(array));
    unsigned width = element_bytes(item), bits = width * 8;
    unsigned method = (unsigned)(op->imm >> 8) & 255;
    bool uns = unsigned_type(item), sum = method == SUM;
    Label *loop = r_label(), *done = r_label();
    Label *fail = sum && (op->reasons & (1u << P_OVERFLOW)) ?
                  r_failure(e, op->token, P_OVERFLOW) : NULL;
    r_move(e, RR_T0, r_read(e, f, op->a, 0, RR_T0));
    if (array.array_count)
        r_load(e, RR_T1, sum ? array.array_count : array.array_count - 1);
    else {
        r_move(e, RR_T1, r_length(e, f, op->a, RR_T1));
        if (!sum) {
            if (op->reasons & ABSENT_MASK)
                r_branch(e, RC_EQ, RR_T1, RR_ZERO, r_failure(e, op->token, R_ABSENT));
            r_step(e, RR_T1, RR_T1, -1);
        }
    }
    if (sum) {
        r_load(e, RR_T2, 0);
        if (!array.array_count) r_branch(e, RC_EQ, RR_T1, RR_ZERO, done);
    } else {
        r_memory(e, true, width, RR_T2, RR_T0, 0);
        if (!uns && width < 8) r_extend(e, RR_T2, RR_T2, bits, false);
        r_step(e, RR_T0, RR_T0, (int)width);
        r_branch(e, RC_EQ, RR_T1, RR_ZERO, done);
    }
    r_bind(e, loop);
    r_memory(e, true, width, RR_T3, RR_T0, 0);
    if (!uns && width < 8) r_extend(e, RR_T3, RR_T3, bits, false);
    if (sum) {
        if (fail && bits == 64 && e->arm) r_checked(e, ADD, RR_T4, RR_T2, RR_T3, uns, fail);
        else {
            r_binary(e, ADD, RR_T4, RR_T2, RR_T3);
            if (bits < 64) {
                r_extend(e, RR_T5, RR_T4, bits, uns);
                if (fail) r_branch(e, RC_NE, RR_T4, RR_T5, fail);
                r_move(e, RR_T4, RR_T5);
            } else if (fail) {
                if (uns) r_branch(e, RC_BELOW, RR_T4, RR_T2, fail);
                else {
                    r_binary(e, BIT_XOR, RR_T5, RR_T2, RR_T4);
                    r_binary(e, BIT_XOR, RR_T3, RR_T3, RR_T4);
                    r_binary(e, BIT_AND, RR_T5, RR_T5, RR_T3);
                    r_branch(e, RC_LT, RR_T5, RR_ZERO, fail);
                }
            }
        }
        r_move(e, RR_T2, RR_T4);
    } else {
        Label *keep = r_label();
        RCondition less = uns ? RC_BELOW : RC_LT;
        if (method == MINIMUM) r_branch(e, less, RR_T2, RR_T3, keep);
        else r_branch(e, less, RR_T3, RR_T2, keep);
        r_move(e, RR_T2, RR_T3);
        r_bind(e, keep);
    }
    r_step(e, RR_T0, RR_T0, (int)width);
    r_step(e, RR_T1, RR_T1, -1);
    r_branch(e, RC_NE, RR_T1, RR_ZERO, loop);
    r_bind(e, done);
    r_write(e, f, op->dst, 0, RR_T2);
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

typedef struct {
    Type type;
    unsigned bytes, shift;
    bool masked;
} Exclusive;

static void exclusive(Risc *e, bool load, unsigned bytes, RRegister value, RRegister status) {
    unsigned scale = (unsigned)__builtin_ctz(bytes), base = r_physical(e, RR_T0), v = r_physical(e, value);
    if (e->arm) {
        if (load) r_word(e, 0x085ffc00 | (scale << 30) | (base << 5) | v);
        else r_word(e, 0x0800fc00 | (scale << 30) | (r_physical(e, status) << 16) | (base << 5) | v);
    } else if (load) r_word(e, 0x1600002f | ((scale == 3 ? 3u : 2u) << 12) | (base << 15) | (v << 7));
    else r_word(e, 0x1a00002f | ((scale == 3 ? 3u : 2u) << 12) | (v << 20) | (base << 15) | (r_physical(e, status) << 7));
}

static void load_exclusive(Risc *e, Exclusive x) {
    bool uns = x.type == BOOL || unsigned_type(x.type);
    if (x.masked) {
        exclusive(e, true, 4, RR_T4, RR_ZERO);
        if (x.shift) r_shift(e, R_LSR, RR_T2, RR_T4, x.shift);
        else r_move(e, RR_T2, RR_T4);
        r_extend(e, RR_T2, RR_T2, x.bytes * 8, uns);
        return;
    }
    exclusive(e, true, x.bytes, RR_T2, RR_ZERO);
    if (x.bytes == 8 || (e->arm && uns) || (!e->arm && !uns)) return;
    r_extend(e, RR_T2, RR_T2, x.bytes * 8, uns);
}

static void store_exclusive(Risc *e, Exclusive x, RRegister value, Label *retry) {
    if (x.masked) {
        uint64_t field = (UINT64_C(1) << (x.bytes * 8)) - 1;
        r_load(e, RR_T3, ~(field << x.shift));
        r_binary(e, BIT_AND, RR_T4, RR_T4, RR_T3);
        r_load(e, RR_T3, field);
        r_binary(e, BIT_AND, RR_T3, value, RR_T3);
        if (x.shift) r_shift(e, LEFT, RR_T3, RR_T3, x.shift);
        r_binary(e, BIT_OR, RR_T4, RR_T4, RR_T3);
        exclusive(e, false, 4, RR_T4, RR_T3);
    } else exclusive(e, false, x.bytes, value, RR_T3);
    r_branch(e, RC_NE, RR_T3, RR_ZERO, retry);
}

static void atomic_update(Risc *e, RFunction *f, Instruction *op, Type type, unsigned bytes, AtomicAction action,
                          unsigned low) {
    Exclusive x = {.type = type, .bytes = bytes, .masked = !e->arm && bytes < 4, .shift = low * 8};
    if (x.masked) {
        r_load(e, RR_T3, ~UINT64_C(3));
        r_binary(e, BIT_AND, RR_T0, RR_T0, RR_T3);
    }
    Label *retry = r_label();
    r_move(e, RR_T1, r_read(e, f, op->a, 0, RR_T1));
    RRegister dst = op->dst ? r_destination(f, op->dst, RR_T2) : RR_T2;
    if (action == ATOM_CAS) {
        r_move(e, RR_IP, r_read(e, f, op->b, 0, RR_IP));
        r_bind(e, retry);
        load_exclusive(e, x);
        Label *differ = r_label(), *done = r_label();
        r_branch(e, RC_NE, RR_T2, RR_T1, differ);
        store_exclusive(e, x, RR_IP, retry);
        r_load(e, dst, 1);
        r_jump(e, done);
        r_bind(e, differ);
        r_load(e, dst, 0);
        r_bind(e, done);
        if (op->dst) r_write(e, f, op->dst, 0, dst);
        return;
    }
    bool fetch = action == ATOM_FETCH_ADD || action == ATOM_FETCH_SUB || action == ATOM_SWAP;
    bool subtract = action == ATOM_SUB || action == ATOM_FETCH_SUB;
    Label *fail = !(type & WRAP) && (op->reasons & (1u << P_OVERFLOW)) ? r_failure(e, op->token, P_OVERFLOW) : NULL;
    r_bind(e, retry);
    load_exclusive(e, x);
    RRegister next = RR_T1;
    if (action != ATOM_SWAP) {
        next = RR_IP;
        r_arithmetic(e, type, subtract ? SUB : ADD, RR_T2, RR_T1, next, fail);
    }
    store_exclusive(e, x, next, retry);
    if (op->dst) {
        r_move(e, dst, fetch ? RR_T2 : next);
        r_write(e, f, op->dst, 0, dst);
    }
}

static void global_atomic(Risc *e, RFunction *f, Instruction *op) {
    Type type = op->imm & 255;
    AtomicAction action = (op->imm >> 8) & 255;
    AtomicOrder order = (op->imm >> 16) & 255;
    unsigned bytes = type == BOOL ? 1 : width(type) / 8, scale = (unsigned)__builtin_ctz(bytes);
    unsigned low = 0;
    if (op->cell) {
        r_global(e, RR_T0, op->cell->offset);
        low = op->cell->offset & 3;
    } else if (op->imm & ATOMIC_INDIRECT) r_move(e, RR_T0, r_read(e, f, op->c, 0, RR_T0));
    else {
        RSlot slot = f->slots[op->c];
        if (!slot.addressed || slot.reg) fatal("invalid local atomic home");
        r_step(e, RR_T0, RR_SP, (int)slot.offset);
    }
    unsigned base = r_physical(e, RR_T0);
    if (action != ATOM_LOAD && action != ATOM_STORE) {
        atomic_update(e, f, op, type, bytes, action, low);
        return;
    }
    if (action == ATOM_STORE) {
        RRegister value = r_read(e, f, op->a, 0, RR_T1);
        if (order == RELAXED || order == ACQUIRE_ORDER) r_memory(e, false, bytes, value, RR_T0, 0);
        else if (e->arm) r_word(e, 0x089ffc00 | (scale << 30) | (base << 5) | r_physical(e, value));
        else {
            r_word(e, 0x0310000f);
            r_memory(e, false, bytes, value, RR_T0, 0);
        }
        return;
    }
    RRegister dst = r_destination(f, op->dst, RR_T2);
    if (order == RELAXED || order == RELEASE_ORDER) r_memory(e, true, bytes, dst, RR_T0, 0);
    else if (e->arm) r_word(e, 0x08dffc00 | (scale << 30) | (base << 5) | r_physical(e, dst));
    else {
        if (order == SEQUENTIAL) r_word(e, 0x0330000f);
        r_memory(e, true, bytes, dst, RR_T0, 0);
        r_word(e, 0x0230000f);
    }
    if (integer(type) && !unsigned_type(type) && bytes < 8) r_extend(e, dst, dst, bytes * 8, false);
    r_write(e, f, op->dst, 0, dst);
}

static bool next_label(Instruction *op) {
    for (Instruction *next = op->next; next && next->op == LABEL; next = next->next)
        if (op->target == next->target) return true;
    return false;
}

static void instruction(Risc *e, RFunction *f, Instruction *op) {
    e->landing = op->target ? op->target : &f->leave;
    if (op->op == COPY && op->dst && f->slots[op->dst].word_alias) return;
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
    case TEXT: case TEXT16:
        if (f->slots[op->dst].heap_owned) r_heap_release_slot(e, f, op->dst);
        literal(e, f, op);
        break;
    case ROW_GET: case ROW_SET: r_heap_row(e, f, op); break;
    case ROW_CLONE: break;
    case TABLE_CLEAR: case TABLE_NEW: case TABLE_PUT: case TABLE_GET: case TABLE_REMOVE: case TABLE_STEP:
    case TABLE_READ: case TABLE_EQUAL: case TABLE_COLLECT:
        r_heap_table(e, f, op);
        break;
    case INSERT: case REMOVE: case POP: case SORT: case EXTEND: r_heap_list_change(e, f, op); break;
    case CONCAT: case TEXT_EXTEND: case TEXT_JOIN: case TEXT_FORMAT: case FORMAT: case NEW_LIST: case APPEND:
    case ROW_NEW: case ROW_APPEND: case TRANSCODE:
        r_heap_instruction(e, f, op);
        break;
    case ARRAY_STORAGE: fixed_array_storage(e, f, op); break;
    case REVERSE:
        if (f->slots[op->dst].array_count) fixed_array_reverse(e, f, op);
        else r_heap_list_change(e, f, op);
        break;
    case CLONE: case COPY:
        if (op->dst == op->a) return;
        if (f->slots[op->dst].heap_owned) {
            r_heap_instruction(e, f, op);
            break;
        }
        if (f->slots[op->dst].array_count) {
            fixed_array_copy(e, f, op->dst, op->a);
            break;
        }
        for (unsigned k = 0; k <= (unsigned)(string(op->imm) || r_function_view(op->imm) || f->slots[op->dst].span_type ||
                                            f->slots[op->dst].list_type); ++k) {
            RRegister value = r_read(e, f, op->a, k, RR_T0);
            r_write(e, f, op->dst, k, value);
        }
        if (op->op == CLONE && f->handlers) r_success(e);
        break;
    case LENGTH:
        r_write(e, f, op->dst, 0, r_length(e, f, op->a, RR_T0));
        break;
    case VIEW: r_view(e, f, op); break;
    case COUNT: case FIND: case SUBSTRING:
        if (op->op != SUBSTRING && r_heap_items_search(e, f, op)) break;
        if (op->op != SUBSTRING && op->b && r_scalar_sequence(f->slots[op->a]))
            fixed_array_search(e, f, op);
        else if (op->op == COUNT && !op->b) count_byte(e, f, op);
        else r_search(e, f, op);
        break;
    case TEXT_REPEAT: r_heap_repeat(e, f, op); break;
    case STRING_OP:
        if ((op->imm & 255) == JOIN) r_heap_join_items(e, f, op);
        else if ((op->imm & 255) == SPLIT) r_heap_split(e, f, op);
        else if (r_heap_owned_method(op)) r_heap_text_method(e, f, op);
        else r_text_method(e, f, op);
        break;
    case PARSE_INT: parse_integer(e, f, op); break;
    case ITER_BEGIN: case ITER_END: case ITER_LOAD: case ITER_NEXT: cursor(e, f, op); break;
    case GET: case CHECK_INDEX:
        if (op->op == CHECK_INDEX && f->slots[op->a].row_words) r_heap_row(e, f, op);
        else if (r_scalar_sequence(f->slots[op->a])) fixed_array_index(e, f, op);
        else index_text(e, f, op);
        break;
    case SET:
        if (r_text_list_type(f->slots[op->dst].list_type)) r_heap_list_change(e, f, op);
        else fixed_array_index(e, f, op);
        break;
    case POINTER_VIEW: fixed_array_index(e, f, op); break;
    case POINTER_GET: case POINTER_SET: case POINTER_EQUAL: fixed_cell(e, f, op); break;
    case REDUCE: fixed_array_reduce(e, f, op); break;
    case POINTER_ADDRESS: case POINTER_OFFSET: case POINTER_LOAD: case POINTER_STORE:
        pointer(e, f, op);
        break;
    case PRINT:
        if (f->slots[op->a].table_type || f->slots[op->a].list_type) {
            if (f->slots[op->a].table_type) r_heap_print_table(e, f, op);
            else r_heap_print_list(e, f, op);
            r_branch(e, RC_NE, RR_A0, RR_ZERO, r_failure(e, op->token, E_WRITE));
            if (f->handlers) r_success(e);
        } else output(e, f, op);
        break;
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
        if (typed_outcome_payload(op)) { r_fail_outcome(e, f, op); break; }
        if (op->a) {
            r_move(e, RR_T0, r_read(e, f, op->a, 0, RR_T0));
            r_move(e, RR_T1, r_read(e, f, op->a, 1, RR_T1));
        }
        r_jump(e, r_failure(e, op->token, (Reason)op->imm));
        break;
    case IF_TAG: case IF_REASON:
        if (typed_outcome_payload(op)) { r_test_outcome(e, op); break; }
        if (op->a) r_load(e, RR_T0, (unsigned)op->a);
        r_branch(e, RC_EQ, op->op == IF_TAG ? RR_A7 : RR_A6, op->a ? RR_T0 : RR_ZERO, op->target);
        break;
    case CATCH:
        if (typed_outcome_payload(op)) { r_catch_outcome(e, f, op); break; }
        if (op->dst) {
            r_write(e, f, op->dst, 0, RR_A5);
            r_write(e, f, op->dst, 1, RR_A4);
        }
        r_success(e);
        break;
    case PROPAGATE: r_jump(e, e->landing); break;
    case DROP:
        if (op->dst > 0 && f->slots[op->dst].heap_owned) r_heap_instruction(e, f, op);
        break;
    case ATOMIC_OP: global_atomic(e, f, op); break;
    case BORROW_VIEW:
        r_write(e, f, op->dst, 0, RR_ZERO);
        r_load(e, RR_T1, r_receiver_tag(e->program, op->receiver));
        r_write(e, f, op->dst, 1, RR_T1);
        break;
    case ATOMIC_ADDRESS: {
        RRegister dst = r_destination(f, op->dst, RR_T2);
        if (op->cell) r_global(e, dst, op->cell->offset);
        else {
            RSlot slot = f->slots[op->c];
            if (!slot.addressed || slot.reg) fatal("invalid local atomic home");
            r_step(e, dst, RR_SP, (int)slot.offset);
        }
        r_write(e, f, op->dst, 0, dst);
        break;
    }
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
    int position = 1;
    for (Instruction *op = f->first; op; op = op->next) {
        ++position;
        if (f->heap_skip && f->heap_skip[position]) continue;
        if (!omitted_check(op)) instruction(e, f, op);
        r_heap_deferred(e, f, op, position);
    }
    r_epilogue(e, f);
    RiscSize *part = e->program->risc + i->ordinal;
    part->code = e->code.size - start;
    part->data = e->data.size - constants;
    list_function(e->program, start, e->code.size, name->text, name);
    list_data(e->program, constants, e->data.size, name->text, name);
}
