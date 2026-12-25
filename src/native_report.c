#include "compiler.h"
#include "parallel.h"
#include "cpu.h"
#include "native_ops.h"
#include "native_slice_inline.h"
#include "fixed_span_inline.h"
#include "native_pins.h"
#include "native_placement.h"
#include "native_target.h"
#include "rows.h"
#include "risc_float.h"
#include "risc_frame.h"
#include "generic.h"

void native_forms(Program *p) {
    if (p->arch != ARCH_AMD64) {
        puts(target_label(p));
        if (p->arch == ARCH_AARCH64)
            puts("integer x + y    add\ninteger x - y    sub\nbranch           b.cond, cbz, cbnz\ncall             bl\n"
                 "scalar float     fadd, fsub, fmul, fdiv, fsqrt\nfma(x,y,z)       fmadd");
        else
            puts("integer x + y    add\ninteger x - y    sub\nbranch           beq, bne, blt, bge, bltu, bgeu\n"
                 "call             jal, auipc + jalr\nscalar float     fadd, fsub, fmul, fdiv, fsqrt (.s / .d)\n"
                 "fma(x,y,z)       fmadd.s, fmadd.d");
        return;
    }
    unsigned cpu = p->explicit_target ? p->cpu : 0;
    if (cpu) printf("x86-64-v%u\n", cpu);
    else puts("x86-64-v1  x86-64-v2  x86-64-v3  x86-64-v4");
    puts("integer x + y     add       isel(lea)\n"
         "integer x * k     imul/mul  isel(lea) for k in 2, 3, 4, 5, 8, 9\n"
         "                            isel(shift) for powers of two above one\n"
         "a if c else b     branch    isel(cmov) for scalar arms without effects or possible failures\n"
         "x / k                       avoid div for exact reciprocal powers of two\n"
         "floordiv(x,k), x % k        avoid div for nonzero integer constants");
    if (!cpu || cpu >= 3)
        puts("integer shifts    shl/sar/shr  isel(bmi2) on x86-64-v3 and x86-64-v4");
    puts("encoding(short)  encoding(ymm)");
    if (!cpu || cpu >= 3) puts("encoding(vex)    x86-64-v3 and x86-64-v4");
    if (!cpu || cpu >= 4) puts("encoding(evex)   x86-64-v4");
}

static const char *simd_instruction(Program *p, Instruction *op) {
    Type type = instruction_type(op->imm);
    Type lane = vector_scalar(type);
    unsigned profile = op->profile ? op->profile : p->cpu;
    unsigned level = profile_level(profile);
    unsigned kind = op->imm >> 8;
    unsigned bytes = vector_bytes(type), features = profile_features(profile);
    bool full = bytes == 64 && !capped_vector(op->encoding) && (features & CPU_HAS_AVX512F);
    bool extended = full || evex_only(op->encoding);
    bool wide = bytes >= 32 && level >= 3 && !(lane == F64 && (op->op == VECTOR_COMPARE || op->op == VECTOR_SELECT));
    if (wide_integer(op, lane) && !(features & CPU_HAS_AVX2)) wide = false;
    const char *short_prefix = vex_only(op->encoding) ? "v" : "";
    const char *prefix = extended ? "v" : bytes == 64 ? wide ? "2 x v" : format("4 x %s", short_prefix) :
                         wide ? "v" : bytes == 32 ? format("2 x %s", short_prefix) : short_prefix;
    const char *suffix = lane == F64 ? "pd" : "ps";
    const char *width = full ? " zmm" : extended ? (bytes >= 32 ? " ymm" : " xmm") : "";
    const char *name = NULL;
    switch (op->op) {
    case VECTOR_BUILD: return format("pack %s", type_string(type));
    case VECTOR_SPLAT:
        if (extended) return format("%s%s", lane == F64 ? bytes == 16 ? "vshufpd" : "vbroadcastsd" :
                                     "vbroadcastss", width);
        return format("broadcast %s", type_string(type));
    case VECTOR_SELECT:
        if (extended) return format("%svpternlogd%s", lane == F64 ? "vpmovsxdq, " : "", width);
        return format("%sandps, %sandnps, %sorps", prefix, prefix, prefix);
    case VECTOR_REDUCE:
        if (lane == BOOL) {
            const char *extract = evex_only(op->encoding) ? "vptestmd, kmovw" :
                                  op->narrow || !wide ? format("%smovmskps", short_prefix) : full ? "vptestmd, kmovw" :
                                  bytes == 64 ? "2 x vmovmskps" : "vmovmskps";
            const char *finish = kind == VECTOR_ANY ? "test" : kind == VECTOR_ALL ? "cmp" :
                                 features & CPU_HAS_POPCNT ? "popcnt" : "scalar bit count";
            return format("%s, %s", extract, finish);
        }
        if ((!op->narrow || evex_only(op->encoding)) && wide && unqualified(type) != VD3)
            return format("%s fixed tree sum, vshuf%s, vadd%s %s", type_string(type), suffix, suffix,
                          full ? "zmm" : "ymm");
        return format("%s fixed tree sum", type_string(type));
    case VECTOR_SQRT: name = "sqrt"; break;
    case VECTOR_FMA: return format("%svfmadd213%s%s", bytes == 64 && !extended ? "2 x " : "", suffix, width);
    case VECTOR_COMPARE:
        if (extended) {
            if (lane == BOOL) return format("vpternlogd%s", width);
            if (integer(lane)) return format("vpcmpd k1, vpternlogd%s", width);
            return format("vcmp%s k1, vpternlogd%s", suffix, width);
        }
        if (floating(lane)) name = "cmp";
        else return format("%s%s", prefix, kind == EQ || kind == NE ? "pcmpeqd" : "pcmpgtd");
        break;
    case VECTOR_MATH:
        if (extended && kind == NEG) {
            if (integer(lane)) return format("vpxord, vpsubd%s", width);
            return format("vpternlogd, vpsll%s, vpxord%s", lane == F64 ? "q" : "d", width);
        }
        if (extended && !floating(lane)) {
            name = kind == ADD ? "paddd" : kind == SUB ? "psubd" : kind == MUL ? "pmulld" :
                   kind == BIT_AND ? "pandd" : kind == BIT_OR ? "pord" : kind == BIT_XOR ? "pxord" : "pternlogd";
            return format("v%s%s", name, width);
        }
        if (floating(lane)) {
            if (kind == NEG) return format("%spxor", prefix);
            name = kind == ADD ? "add" : kind == SUB ? "sub" : kind == MUL ? "mul" : "div";
        } else {
            if (kind == MUL) return level >= 3 ? "vpmulld" : "pmuludq, shuffle";
            name = kind == ADD ? "paddd" : kind == SUB || kind == NEG ? "psubd" :
                   kind == BIT_AND ? "pand" : kind == BIT_OR ? "por" : "pxor";
            return format("%s%s", prefix, name);
        }
        break;
    default: return NULL;
    }
    return format("%s%s%s%s", prefix, name, suffix, width);
}

static const char *instruction(Program *p, Instruction *op) {
    if (vector_op(op)) return simd_instruction(p, op);
    if (path_indices(op)) {
        const char *action = op->op == SET && (op->imm & STREAM_STORE) ? "movnti, sfence" : "list mutation";
        return format("%s through %u indices, copy on write", action, path_indices(op));
    }
    bool narrow = p->library || op->inactive || op->narrow ||
                  !(profile_features(op->profile ? op->profile : p->cpu) & CPU_HAS_AVX2);
    if (probes_table(op->op)) {
        unsigned width = table_group(p->cpu, op->profile, p->library || op->inactive || op->narrow,
                                     capped_vector(op->encoding));
        const char *group = width == 64 ? "64 byte AVX512BW" : width == 32 ? "32 byte AVX2" :
                            width == 16 ? "16 byte SSE2" : "8 byte scalar";
        const char *action = op->op == TABLE_PUT ? "insert" : op->op == TABLE_GET ? "lookup" :
                             op->op == TABLE_EQUAL ? "compare" : op->op == TABLE_REMOVE ? "delete" :
                             op->op == TABLE_UPDATE ? "update" : "combine";
        return format("Swiss table %s, %s groups", action, group);
    }
    TextKernel kernel = text_kernel(op);
    if (kernel == TEXT_COUNT && !op->b) {
        if (narrow) return "scalar byte count";
        return p->explicit_target || op->profile ? "AVX2 byte count" : "AVX2 byte count with scalar fallback";
    }
    if (kernel) {
        static const char *const names[] = {
            "", "index", "count", "substring", "comparison", "affix", "split", "replace", "validation"
        };
        const char *variant = narrow ? "SSE2" : p->explicit_target || op->profile ? "AVX2" :
                              "AVX2 with SSE2 fallback";
        return format("text %s, %s", names[kernel], variant);
    }
    Type type = instruction_type(op->imm);
    switch (op->op) {
    case PIN: return format("pin %s to %s", op->token->text, pin_name(op));
    case UNPIN: return op->imm & EXPLICIT_RELEASE ? format("release %s from %s", op->token->text, pin_name(op)) : NULL;
    case CONVERT: return format("convert %s to %s", type_string(type), type_string(op->imm >> 8));
    case TABLE_NEW: return "allocate Swiss table, 7/8 maximum load";
    case TABLE_CLEAR: return "clear Swiss table";
    case TABLE_STEP: return "advance table cursor";
    case TABLE_READ: return "read table entry";
    case TABLE_REPLACE: return "replace table value";
    case TABLE_COLLECT: return "collect table column";
    case POWER_MOD: return "native scalar modular power";
    case CPU_VALUE: return "load startup CPU data";
    case CPU_HERE: return "query current core";
    case THREAD_AVAILABLE: return "processor affinity and CPU quota";
    case PAR_FOR: {
        unsigned flags = parallel_flags(op->imm);
        const char *packet = !op->callee->parallel_word_packet ? "" :
                             op->callee->parallel_output_packet ? ", native disjoint output span" :
                             op->callee->typed_list_arguments ? ", native scalar span packet" : ", native scalar word packet";
        if (flags & PAR_ADAPTIVE) return format("parallel counted loop, adaptive grain%s", packet);
        return format("parallel counted loop, %sgrain %u%s%s%s",
                      flags & PAR_DETERMINISTIC ? "deterministic " : "",
                      parallel_grain(op->imm) ? parallel_grain(op->imm) : PAR_DEFAULT_GRAIN,
                      flags & PAR_FIRST_TOUCH ? ", first touch" : "", flags & PAR_REDUCE ? ", reduce(+)" : "", packet);
    }
    case PAR_STORE: return "disjoint indexed store";
    case PAR_UNIQUE: return "prepare unique output";
    case ATOMIC_ADDRESS: return "borrow atomic storage";
    case ATOMIC_OP: return "atomic memory operation";
    case POINTER_ADDRESS: return "borrow storage";
    case OPEN_NODES: return "track linked nodes";
    case CLOSE_NODES: return "release remaining nodes";
    case NODE_NEW: return "allocate linked node";
    case NODE_LOAD: return "read node field";
    case NODE_STORE: return "write node field";
    case NODE_LINK: return "update reciprocal links";
    case NODE_FREE: return "free linked node";
    case POOL_NEW: return "allocate from a node pool";
    case ARENA_RESET: return "reset node arena";
    case NODE_READ_VALUE: return "read owned node field";
    case NODE_WRITE_VALUE: return "write owned node field";
    case POINTER_OFFSET: return "borrow field";
    case POINTER_LOAD: return "read through pointer";
    case POINTER_STORE: return "write through pointer";
    case POINTER_VIEW: return op->native_cell ? "form native cell address" : "borrow indexed storage";
    case POINTER_GET: return op->native_cell ? "load native cell" : "read borrowed element";
    case POINTER_SET: return op->native_cell ? "store native cell" : "write borrowed element";
    case POINTER_EQUAL: return op->native_cell ? "compare native addresses" : "compare borrowed elements";
    case SCHED_OPEN: return "open scheduler";
    case SCHED_CLOSE: return "finish scheduler";
    case TASK_SPAWN:
        if (!op->callee->task_word_packet) return "spawn task";
        if (op->callee->typed_text_unique_result) return "spawn task, native unique text result";
        if (!worker_packet_results(op->callee)) return "spawn task, native word packet, no result payload";
        if (op->callee->results > 1) return "spawn task, native product word packet";
        if (!op->callee->task_reason_values) return "spawn task, scalar word packet, reason codes";
        return op->callee->task_reason_owned ? "spawn task, scalar word packet, custom reason storage, transferable reason" :
                                              "spawn task, scalar word packet, custom reason storage, static reason header";
    case TASK_AWAIT: return !op->callee->task_word_packet ? "await task" :
                            op->callee->typed_text_unique_result ? "await task, native unique text result" :
                            !worker_packet_results(op->callee) ? "await task, no result payload" :
                            op->callee->results > 1 ? "await task, native product word result" : "await task, scalar word result";
    case THREAD_START: return op->callee->thread_word_packet ? "start OS thread, native word packet" : "start OS thread";
    case THREAD_JOIN: return op->callee->thread_word_packet ? "join OS thread, native word packet" : "join OS thread";
    case IF_CPU: return "CPU dispatch test";
    case INVOKE:
        if (op->tail == TAIL_LOOP) return format("tail loop %s", op->callee->function->name->text);
        if (op->tail == TAIL_CALL) return format("tail jump %s%s", op->callee->function->name->text,
                                               op->callee->typed_plain_packet ? ", native word exchange" : "");
        if (op->callee->function->parallel)
            return op->parallel_owner_slot && op->callee->parallel_output_packet ?
                "parallel counted loop, single chunk on caller, native disjoint output span" :
                "parallel counted loop, single chunk on caller";
        if (inline_call(op)) return format("inline %s", op->callee->function->name->text);
        if (op->callee->compact_call) {
            bool aggregate = record(op->callee->result) != NULL;
            for (int j = 0; j < op->callee->function->count; ++j)
                aggregate |= record(op->callee->args[j]) != NULL;
            return format("%s%s, %s register ABI", op->callee->function->inlining == NOINLINE_CALL ? "noinline " : "call ",
                          op->callee->function->name->text, aggregate ? "aggregate" : "scalar");
        }
        if (op->callee->typed_arguments) {
            return format("%s%s, typed argument frame ABI%s%s%s%s%s%s%s%s%s%s%s%s%s%s", op->callee->function->inlining == NOINLINE_CALL ? "noinline " : "call ",
                          op->callee->function->name->text, op->callee->typed_text_borrowed ? ", borrowed text leaf" : "",
                          op->callee->typed_list_take_arguments ? ", private native list argument transfer" :
                          op->callee->typed_list_arguments ? ", packed list arguments" : "",
                          op->callee->typed_table_arguments ? ", borrowed native table arguments (one pointer)" : "",
                          op->callee->typed_fixed_arguments ? ", pointer-only fixed array arguments" : "",
                          op->callee->typed_text_result == TEXT_HOME_STATIC ? ", whole-text result (static)" :
                          op->callee->typed_text_result == TEXT_HOME_OWNED ? ", whole-text result" :
                          op->callee->typed_text_result == TEXT_HOME_SLICE ? ", 16-byte owned-text slice result" : "",
                          op->callee->typed_list_borrowed_result ? ", native caller-borrowed list result" :
                          op->callee->typed_list_result ? ", packed list result" : "",
                          typed_product_result_mask(op->callee) ? (op->callee->typed_product_lists ? ", flat native unique packed-list product result" :
                          op->callee->typed_product_owned ? ", flat native scalar/unique-text product result" :
                          ", flat native scalar/static-text product result") : "",
                          op->callee->typed_piece_result ? (op->callee->text_result_aliases ? ", unique caller-borrowed text piece result" :
                          ", unique static text piece result") : "",
                          op->callee->typed_table_result == TABLE_RESULT_OWNED_TEXT ? ", unique native table result (owned text)" :
                          op->callee->typed_table_result == TABLE_RESULT_STATIC_TEXT ? ", unique native table result (static text)" :
                          op->callee->typed_table_result ? ", unique native table result" : "",
                          op->callee->typed_text_spans ? ", 16-byte borrowed text span" : "",
                          op->callee->typed_register_span_result ? ", register span result" :
                          op->callee->typed_register_result ? ", register scalar result" : "",
                          op->callee->typed_register_arguments == 1 ? ", 1-word register arguments" :
                          op->callee->typed_register_arguments == 2 ?
                              (constant_span_leaf_plan(native_body(op->callee), NULL) ?
                                  ", 2-word register arguments, register-only constant span leaf" : ", 2-word register arguments") : "",
                          (op->callee->typed_text_unique_result || op->callee->typed_list_unique_result) ? ", statically unique result owner" : "",
                          op->callee->typed_plain_packet && !op->callee->typed_register_result ? ", native word result packet" : "");
        }
        if (op->callee->native_frame_register_result)
            return format("%s%s, register scalar result", op->callee->function->inlining == NOINLINE_CALL ? "noinline " : "call ",
                          op->callee->function->name->text);
        if (op->callee->function->inlining == NOINLINE_CALL)
            return format("noinline %s", op->callee->function->name->text);
        return NULL;
    case INTRINSIC:
        switch ((Intrinsic)(op->imm >> 8)) {
        case BIT_COUNT: return "popcnt";
        case LEADING_ZEROS: return "lzcnt";
        case TRAILING_ZEROS: return "tzcnt";
        case SCALAR_BIT_COUNT: return "scalar bit count";
        case SCALAR_LEADING_ZEROS: return "bsr with zero case";
        case SCALAR_TRAILING_ZEROS: return "bsf with zero case";
        case MULTIPLY_HIGH: return unsigned_type(type) ? "mul high" : "imul high";
        case SELECT_VALUE: return "cmovne";
        case SQUARE_ROOT: return unqualified(type) == F32 ? "sqrtss" : "sqrtsd";
        case FUSED_MULTIPLY_ADD: return unqualified(type) == F32 ? "vfmadd213ss" : "vfmadd213sd";
        case SOFTWARE_MULTIPLY_ADD: return "native scalar software fma";
        case ABSOLUTE_VALUE: return floating(type) ? "btr sign" : "cqo, xor, sub";
        case GREATEST_DIVISOR: return "gcd by unsigned div";
        case INTEGER_LOG2: return "bsr";
        case INTEGER_SQRT: return floating(type) || width(type) == 64 ? "sqrtsd, exact integer correction" : "sqrtsd";
        case CHECKED_ADD: return "checked add";
        case CHECKED_SUB: return "checked sub";
        case CHECKED_MUL: return unsigned_type(type) && width(type) >= 32 ? "checked mul" : "checked imul";
        case SATURATING_ADD: return "saturating add, cmov";
        case SATURATING_SUB: return "saturating sub, cmov";
        case SATURATING_MUL: return "saturating multiply, cmov";
        default: return NULL;
        }
    case MATH: {
        Operator kind = op->imm >> 8;
        if (op->form == BMI2_SHIFT) return kind == LEFT ? "shlx" : unsigned_type(type) ? "shrx" : "sarx";
        if (op->form == CONSTANT_DIVISOR) {
            if (kind == DIV) return unqualified(type) == F32 ? "mulss" : "mulsd";
            bool neg = !unsigned_type(type) && (op->divisor >> 63);
            uint64_t divisor = neg ? -op->divisor : op->divisor;
            if (divisor == 1) return kind == MOD ? "xor" : neg ? "neg" : "copy";
            if (!(divisor & (divisor - 1))) {
                if (kind == MOD) return neg ? "neg, and, neg" : "and";
                return neg ? "neg, shr, xor" : unsigned_type(type) ? "shr" : "sar";
            }
            if (divisor > INT64_MAX) return kind == MOD ? "sub, cmovb" : "cmp, setae";
            return width(type) == 64 ? "mul high with remainder correction" : "mul high";
        }
        if (op->form) return op->form >= SHIFT_FORM ? "shl" : "lea";
        if (floating(type)) {
            bool single = unqualified(type) == F32;
            switch (kind) {
            case ADD: return single ? "addss" : "addsd";
            case SUB: return single ? "subss" : "subsd";
            case MUL: return single ? "mulss" : "mulsd";
            case DIV: return single ? "divss" : "divsd";
            case MOD: case FLOOR_DIV: return "rt_math";
            case NEG: return "btc";
            default: return NULL;
            }
        }
        switch (kind) {
        case ADD: return "add";
        case SUB: return "sub";
        case MUL:
            return unsigned_type(type) && (op->reasons & (1u << P_OVERFLOW)) && width(type) >= 32 ?
                   "mul" : "imul";
        case DIV: return "cvtsi2sd, divsd";
        case MOD: case FLOOR_DIV: return unsigned_type(type) ? "div" : "idiv with floor correction";
        case NEG: return "neg";
        case LEFT: return "shl";
        case RIGHT: return unsigned_type(type) ? "shr" : "sar";
        case BIT_AND: return "and";
        case BIT_OR: return "or";
        case BIT_XOR: case NOT: return "xor";
        case INVERT: return "not";
        default: return NULL;
        }
    }
    case IF_COMPARE:
        if (index_table(op)) return "indexed jump table";
        if (tag_arm(op)) return op->imm & TAG_FIRST ? "checked tag jump table" : NULL;
        if ((op->imm >> 16) == 1) return "cmp, jcc likely";
        if ((op->imm >> 16) == 2) return "cmp, jcc unlikely";
        return "cmp, jcc";
    case JUMP: return op->imm == GOTO_DIRECT ? "direct goto" : NULL;
    case FINISH:
        if (op->split_result) return "return scalar fields directly";
        return op->native && record(op->imm) ? "return contiguous fields directly" : NULL;
    case FAIL: return op->imm == P_PRECHECK ? "precheck" : NULL;
    case IF_TRUE: case IF_FALSE: return op->imm == 1 ? "likely" : op->imm == 2 ? "unlikely" : NULL;
    case LABEL:
        if (loop_directive(op->target)) {
            Label *l = op->target;
            const char *text = l->peel ? format("peel(%u)", l->peel) : "";
            if (l->unroll)
                text = format("%s%s%s(%u)", text, *text ? ", " : "",
                              l->interleave ? "interleave" : "unroll", l->unroll);
            if (l->alignment) text = format("%s%salign_loop(%u)", text, *text ? ", " : "", l->alignment);
            if (l->hoist) text = format("%s%shoist", text, *text ? ", " : "");
            if (l->switch_slot) text = format("%s%sunswitch", text, *text ? ", " : "");
            return text;
        }
        return op->target->detached ? "out-of-line path" : NULL;
    case GET: return op->native ? "indexed load" : "rt_get";
    case ROW_GET: return op->native ? "indexed field load" : "rt_rows_get";
    case ROW_SET: return op->native ? "indexed field store, copy on write" : "rt_rows_set";
    case ROW_SORT: return "stable row permutation";
    case CHECK_INDEX: return "index before assignment";
    case TEXT_FORMAT:
        return op->imm >> 16 ? format("interpolate, %u stack bytes", (unsigned)(op->imm >> 16) * 16) :
                               "interpolate, dynamic allocation";
    case ARRAY_STORAGE:
        return format("fixed %s, %u units, %s storage%s", type_string(stack_type(op)), (unsigned)(op->imm >> 32),
                      op->imm & PACK_OWNED ? "escaping heap" : "inline stack",
                      op->imm & PACK_LAZY ? ", lazy zero" : !op->native ? "" :
                      array_mode(op->imm) == ARRAY_ZERO ? ", zero fill" : ", packed stores");
    case STACK_ARGS:
        return format("%s %s arguments on stack, at most %u elements",
                      op->native ? "pack" : op->contract ? "rt_stack_rows pack" : "rt_stack_args pack",
                      type_string(element(stack_type(op))),
                      (unsigned)(op->imm >> 32));
    case PREFETCH: {
        static const char *names[] = {"prefetchnta", "prefetcht2", "prefetcht1", "prefetcht0"};
        return names[(op->imm >> 24) & 3];
    }
    case ITER_LOAD: return "cursor load";
    case ITER_NEXT: return "advance cursor by static element width";
    case SET:
        if (op->imm & STREAM_STORE) return "movnti, sfence, copy on write";
        return op->native ? "indexed store, copy on write" : "rt_set";
    case APPEND: return op->native ? "append, checked growth" : "rt_append";
    case REDUCE:
        if (op->imm >> 16)
            return format("sum %s, split(%u)%s", type_string(element(type)), (unsigned)(op->imm >> 16),
                          floating(element(type)) ? ", reassociate" : "");
        if ((op->imm >> 8) == SUM && (op->imm & WRAP))
            return !narrow ? "AVX2 or SSE2 sum for contiguous data" :
                   "SSE2 sum for contiguous data";
        if ((op->imm >> 8) == SUM) return format("sum %s", type_string(element(type)));
        return (op->imm >> 8) == MINIMUM ? "min" : "max";
    default: return NULL;
    }
}

static const char *risc_real_operation(Program *p, Instruction *op) {
    Type type = unqualified(op->imm & 255);
    if (!floating(type)) return NULL;
    unsigned kind = (unsigned)(op->imm >> 8);
    bool single = type == F32;
    RFOperation code;
    if (op->op == MATH) {
        if (kind > DIV) return NULL;
        code = (RFOperation)((single ? RF_S_ADD : RF_D_ADD) + kind);
    } else if (kind == SQUARE_ROOT) code = single ? RF_S_SQRT : RF_D_SQRT;
    else if (kind == FUSED_MULTIPLY_ADD || kind == SOFTWARE_MULTIPLY_ADD)
        code = single ? RF_S_FMA : RF_D_FMA;
    else return NULL;
    const RFForm *form = real_instructions + code;
    return p->arch == ARCH_AARCH64 ? form->arm_name : form->rv_name;
}

const char *native_decision(Program *p, Instruction *op) {
    if (p->arch != ARCH_AMD64) {
        switch (op->op) {
        case INVOKE:
            if (op->callee && !inline_call(op))
                for (int j = 0; j < op->callee->function->count; ++j) {
                    Type type = op->callee->args[j];
                    if (r_fixed_array_type(type) && !op->callee->function->params[j].copy) {
                        uint64_t bytes = (uint64_t)parameter_shape(op->callee, j) * element_bytes(element(type));
                        if (bytes > 16) return "one-word fixed-array argument, static extent";
                        if (bytes) return bytes <= 8 ? "one-word by-value fixed-array argument" :
                                                       "two-word by-value fixed-array argument";
                    }
                }
            return inline_call(op) ? "inline" : p->arch == ARCH_AARCH64 ? "bl" : "jal or jalr";
        case MATH: case INTRINSIC: return risc_real_operation(p, op);
        case ARRAY_STORAGE:
            if (!op->contract && (stack_type(op) & LIST) && list_depth(stack_type(op)) == 1 &&
                element_bytes(element(stack_type(op))) <= 8 && !(op->imm & PACK_OWNED))
                return format("%zu-byte direct fixed-array stack payload, no descriptor",
                              (size_t)(op->imm >> 32) * element_bytes(element(stack_type(op))));
            return NULL;
        case REVERSE:
            return "direct fixed-array scalar reverse, no owner header or allocation";
        case REDUCE:
            return (instruction_type(op->imm) & LIST) ? "direct fixed-array integer reduction" : NULL;
        case POINTER_VIEW:
            if (!op->contract && op->cell_extent && op->cell_extent <= 8)
                return "one-word native cell address, no projection descriptor";
            return NULL;
        case POINTER_GET: case POINTER_SET:
            return op->cell_type ? "direct native cell access" : NULL;
        case POINTER_EQUAL: return "compare native addresses";
        case VIEW:
            if (r_fixed_array_type(instruction_type(op->imm))) return "16-byte borrowed contiguous scalar slice";
            if (wide_string(instruction_type(op->imm))) return "UTF-16 view, check surrogate boundaries";
            if (unqualified(instruction_type(op->imm)) == UTF8) return "UTF-8 view, check code point boundaries";
            return byte_string(instruction_type(op->imm)) ? "contiguous byte view" : NULL;
        case SUBSTRING: return op->imm & WIDE_TEXT ? "rt_search16" : "rt_search8";
        case FIND: case COUNT:
            if (!string(instruction_type(op->imm))) return NULL;
            if (op->b) return wide_string(instruction_type(op->imm)) ? "rt_search16" : "rt_search8";
            if (op->op != COUNT || !byte_string(instruction_type(op->imm))) return NULL;
            return p->arch == ARCH_AARCH64 && !op->inactive && !op->narrow ?
                   "NEON cmeq, saddlp, sadalp and scalar tail" : "scalar byte count";
        case FINISH: return "ret";
        case IF_TRUE: return p->arch == ARCH_AARCH64 ? "cbnz" : "bne";
        case IF_FALSE: return p->arch == ARCH_AARCH64 ? "cbz" : "beq";
        default: return NULL;
        }
    }
    const char *name = instruction(p, op);
    if (!name || !op->encoding) return name;
    static const char *const encodings[] = {
        "", "short", "vex", "evex", "ymm", "ymm, short", "ymm, vex", "ymm, evex"
    };
    bool scalar = (op->op == MATH && (op->imm >> 8) <= DIV && floating(op->imm & 255)) ||
                  (op->op == INTRINSIC && (op->imm >> 8) == SQUARE_ROOT);
    const char *prefix = scalar && (vex_only(op->encoding) || evex_only(op->encoding)) ? "v" : "";
    if (evex_only(op->encoding) && capped_vector(op->encoding) && vector_op(op) &&
        vector_bytes(op->imm & 255) == 64) prefix = "2 x ";
    return format("%s%s  encoding(%s)", prefix, name, encodings[op->encoding]);
}

void native_report(Program *p, Instance *i) {
    const char *placement = placement_text(i->function);
    if (placement) printf("  line %u  %s\n", i->function->name->line, placement);
    ScalarLocals *locals = i->scalar_locals;
    for (unsigned j = 0; locals && j < locals->count; ++j) {
        ScalarLocal *local = locals->items + j;
        printf("  line %u  %s\n", local->name->line, scalar_description(local));
    }
    if (i->lowered) printf("  expanded to %u operations\n", i->lowered->count);
    for (Instruction *op = i->first; op; op = op->next) {
        const char *name = native_decision(p, op);
        if (i->storage && op->op == THREAD_START && i->storage[op->dst].raw_handle)
            name = op->callee->thread_word_packet ? "start OS thread, native handle, native word packet" : "start OS thread, native handle";
        if (i->storage && op->op == THREAD_JOIN && i->storage[op->a].raw_handle)
            name = op->callee->thread_word_packet ? "join OS thread, native handle, native word packet" : "join OS thread, native handle";
        if (op->op == THREAD_START && native_thread_span_packet(op->callee))
            name = format(op->callee->typed_list_take_arguments ?
                          "%s, scalar %s span copied into worker-owned list" :
                          "%s, scalar %s span copied into worker workspace", name,
                          op->callee->function->rest ? "rest" : op->native_thread_whole_span ? "whole list" : "slice");
        if ((op->op == THREAD_START || op->op == THREAD_JOIN) && op->callee->thread_word_packet &&
            op->callee->typed_text_unique_result)
            name = format("%s, native unique text result", name);
        if ((op->op == THREAD_START || op->op == THREAD_JOIN) && native_thread_list_result(op->callee))
            name = format("%s, native unique scalar list result", name);
        if (((op->op == TASK_SPAWN && op->callee->task_word_packet) ||
             (op->op == THREAD_START && op->callee->thread_word_packet)) && op->callee->typed_text_arguments)
            name = format("%s, static text headers", name);
        if (((op->op == TASK_AWAIT && op->callee->task_word_packet) ||
             (op->op == THREAD_JOIN && op->callee->thread_word_packet)) && op->callee->typed_text_result == TEXT_HOME_STATIC)
            name = format("%s, static text result header", name);
        if (op->op == STACK_ARGS && i->storage && i->storage[op->dst].borrowed_list)
            name = format("native pointer/count pack %s arguments on stack, at most %u elements",
                          type_string(element(stack_type(op))), (unsigned)(op->imm >> 32));
        if (op->op == COPY && i->storage && i->storage[op->dst].borrowed_list &&
            i->storage[op->a].borrowed_list && i->storage[op->dst].packed && i->storage[op->a].packed &&
            !i->storage[op->dst].length_reg && i->storage[op->a].offset == i->storage[op->dst].offset)
            name = "shared borrowed span home, no pointer/count copy";
        if (op->op == COPY && i->storage && native_table_home(i->storage[op->dst]) &&
            i->storage[op->dst].borrowed_list)
            name = "static table alias to owner slot, no runtime copy";
        if (op->op == COPY && i->storage && static_header_list_alias(i->storage[op->dst]))
            name = "static header list alias to owner slot, no runtime copy";
        if (op->op == COPY && ((i->whole_text_borrows && i->whole_text_borrows[op->dst]) ||
            (i->worker_borrowed_text_slots && i->worker_borrowed_text_slots[op->dst])))
            name = "borrow whole-text header, statically bounded lifetime";
        if (i->storage && native_table_operation(i->storage, op)) {
            bool owns_keys = native_table_owned_keys(i->storage[native_table_slot(op)]);
            bool text_items = native_text_item_table_type(native_table_operation(i->storage, op));
            bool owns_items = native_table_owned_items(i->storage[native_table_slot(op)]);
            if (op->op == TABLE_NEW || op->op == TABLE_CLEAR)
                name = owns_keys ? "16-byte statically owned Swiss table with unique text keys" :
                                   owns_items ? "16-byte statically owned Swiss table with unique text items" :
                                   "16-byte statically owned Swiss table, no managed prefix";
            else if (op->op == CLONE) name = owns_keys ? "explicit independent native owning text key table copy" :
                owns_items ? "explicit independent native owning text item table copy" :
                native_text_key_table_type(native_table_operation(i->storage, op)) ?
                "explicit independent native static text key table copy" : text_items ?
                "explicit independent native static text item table copy" : "explicit independent native scalar table copy";
            else if (op->op == PRINT) name = owns_keys ? "print native owning text key table without retain" :
                owns_items ? "print native owning text item table without retain" :
                native_text_key_table_type(native_table_operation(i->storage, op)) ?
                "print native static text key table without retain" : text_items ?
                "print native static text item table without retain" : "print native scalar table without retain";
            else if ((op->op == TABLE_READ || op->op == TABLE_GET) &&
                     i->storage[op->dst].text_home == TEXT_HOME_BORROWED_HEADER)
                name = owns_items ? "borrow native table item header, statically bounded lifetime" :
                                    "borrow native table key header, statically bounded lifetime";
            else if (op->op == TABLE_REMOVE && owns_items)
                name = "move uniquely owned table item header to result slot";
            else if (name) name = format("%s, %s", name,
                                        indirect_table_home(i, native_table_slot(op)) && owns_keys ? "borrowed nullable text key cells" :
                                        indirect_table_home(i, native_table_slot(op)) && owns_items ? "borrowed nullable text item cells" :
                                        owns_keys ? "native uniquely owned text key cells" :
                                        owns_items ? "native uniquely owned text item cells" :
                                        native_text_key_table_type(native_table_operation(i->storage, op)) ?
                                        "native static text key cells" : text_items ? "native static text item cells" : "native scalar cells");
        }
        if (i->storage && unique_row_home(i->storage[op->dst])) {
            if (op->op == ROW_NEW) name = "16-byte statically owned row list, no managed prefix";
            else if (op->op == ROW_APPEND) name = "append from native scalar row packet";
            else if (op->op == ROW_SET) name = op->native ? "native indexed field store, statically unique row owner" :
                "write plain aggregate through native scalar row packet";
            else if (op->op == ROW_REVERSE) name = "reverse plain row list, statically unique owner";
            else if (op->op == ROW_INSERT) name = "insert from native scalar row packet";
            else if (op->op == ROW_CLONE) name = "explicit independent native row copy";
            else if (op->op == ROW_EXTEND) name = "extend native unique rows";
        }

        if (i->storage && native_nested_header_home(i->storage[op->dst])) {
            if (op->op==NEW_LIST) name="16-byte native nested header owner, 16-byte child packets";
            else if (op->op==APPEND) name="move native whole-header child packet";
            else if (op->op==CLONE) name="explicit independent nested header copy";
        }
        if (op->native_header_slice_source) name = "16-byte independent native header-list range snapshot";
        if (op->native_outcome_row_slice) name = "16-byte independent native row snapshot, typed header layout";
        else if (op->row_slice_plan == SLICE_COPY) name = "16-byte independent native row snapshot, source layout preserved";
        else if (op->row_slice_plan == SLICE_BORROW) name = row_anchor_home(i->storage[op->dst]) ?
            "16-byte source-anchored split-row slice, logical first and count" : "native AoS row slice pointer and length";
        if (op->native_owner_move && op->op!=VIEW) name = "move private row sort buffer without retain";
        if (op->op == ROW_ORDER && i->storage && unique_row_home(i->storage[op->a]) &&
            i->storage[op->dst].unique_owner) name = "native unique row ordering buffer";
        if (op->op == ROW_SORT && i->storage && unique_row_home(i->storage[op->dst]))
            name = "stable native row permutation, statically unique owner";
        if (op->op == COPY && i->storage && i->storage[op->dst].borrowed_list &&
            native_row_home(i->storage[op->dst])) name = "16-byte compile-time read-only row loan";
        if (i->storage && native_row_home(i->storage[op->a])) {
            if (op->op == ROW_GET && !op->native) name = "read plain aggregate through native scalar row packet";
            else if (op->op == ROW_REMOVE) name = "remove into native scalar row packet";
        }
        if (op->op == VIEW && i->storage && native_nested_list_home(i->storage[op->dst]))
            name = i->storage[op->dst].borrowed_list ? "native contiguous nested-list borrow" :
                   "independent native nested-list snapshot";
        if (op->op == PRINT && i->storage && native_nested_list_home(i->storage[op->a]))
            name = i->storage[op->a].borrowed_list ? "native borrowed nested scalar list print" :
                   "native nested scalar list print";
        if (nested_scalar_path(op) && i->storage && native_nested_list_home(i->storage[op->dst]))
            name = op->op == SET ? (op->imm & STREAM_STORE ? "movnti, sfence through 1 native nested scalar cell" :
                   "set native nested scalar cell") : op->op == EXTEND ? "extend native nested scalar cell through static cell loan" :
                   "append native nested scalar cell";
        if (nested_list_store_operand(op) && i->storage && native_nested_list_home(i->storage[op->dst]))
            name = op->op == SET ? "replace native nested scalar-list owner" :
                   op->op == INSERT ? "insert native nested scalar-list owner" : "transfer native nested scalar-list owner";
        if ((op->op == POP || op->op == REMOVE) && i->storage && native_nested_list_home(i->storage[op->a]))
            name = "transfer removed native nested scalar-list owner";
        if (op->op == REVERSE && i->storage && native_nested_list_home(i->storage[op->dst]))
            name = "reverse native nested scalar-list cells";
        if (op->op == GET && i->storage && native_nested_list_home(i->storage[op->a]))
            name = op->nested_extension_plan == NESTED_EXTENSION_CELL ? "borrow native nested child-cell address" :
                   i->storage[op->dst].unique_owner ? "take last-use native nested scalar-list owner" :
                   "borrow native nested scalar-list span";
        if (op->op==NEW_LIST && i->storage && i->storage[op->dst].header_list_home)
            name="16-byte native whole-header list, static destruction layout";
        if (op->op==APPEND && i->storage && i->storage[op->dst].header_list_home)
            name="append native whole-header pointer, statically selected transfer";
        if (op->op == INSERT && i->storage && i->storage[op->dst].header_list_home)
            name = "insert native string-header cell without retaining";
        if (op->op == SORT && i->storage && i->storage[op->dst].header_list_home)
            name = "sort native owning string-header cells without copying";
        if (i->storage && header_search_list(op) && i->storage[header_search_list(op)].header_list_home)
            name = "search native string-header cells with typed query span";
        if (op->op == GET && i->storage && i->storage[op->a].header_list_home)
            name = "native text header cell with compile-time read loan";
        if (op->op == SET && i->storage && i->storage[op->dst].header_list_home)
            name = i->storage[op->dst].header_list_static ? "native static text header cell store" : "replace native unique text cell";
        if ((op->op == POP || op->op == REMOVE) && i->storage && i->storage[op->a].header_list_home)
            name = i->storage[op->a].header_list_static ? "remove static text header cell" : "transfer native text cell owner";
        if (op->op == CATCH && op->dst && i->storage && i->storage[op->dst].text_home == TEXT_HOME_SPAN)
            name = p->reason_span_mode == REASON_SPANS_NATIVE_HEADERS ?
                   "caught static native diagnostic header as immutable span" :
                   p->reason_span_mode == REASON_SPANS_HEADERS ?
                   "caught static reason header as native immutable span" :
                   "caught built-in reason as native immutable span";
        else if (op->op == FAIL && op->a && i->storage && (op->imm == P_CUSTOM || op->imm == E_CUSTOM) &&
            (i->storage[op->a].text_home == TEXT_HOME_STATIC || i->storage[op->a].text_home == TEXT_HOME_LITERAL))
            name = "static failure reason header";
        else if (op->op == FAIL && op->a && i->storage && (op->imm == P_CUSTOM || op->imm == E_CUSTOM) &&
                 i->storage[op->a].text_home == TEXT_HOME_OWNED) name = "owned failure reason header";
        else if (native_format_words(op) && i->storage && i->storage[op->dst].text_home ==
            (op->imm >> 16 ? TEXT_HOME_STATIC : TEXT_HOME_OWNED))
            name = op->imm >> 16 ? "interpolate using native packet and fixed stack buffer" :
                                    "interpolate using native scalar and byte-span packet";
        else if (op->op == TEXT_REPEAT && i->storage && i->storage[op->dst].text_home == TEXT_HOME_OWNED)
            name = "repeat into native whole-text header";
        else if (op->op == TRANSCODE && i->storage && i->storage[op->dst].text_home == TEXT_HOME_OWNED)
            name = "transcode into native whole-text header";
        else if (op->op == STRING_OP && (op->imm & 255) == REPLACE && i->storage &&
                 i->storage[op->dst].text_home == TEXT_HOME_OWNED)
            name = "replace into native whole-text header";
        else if (op->op == STRING_OP && (op->imm & 255) >= STRIP && (op->imm & 255) <= RSTRIP &&
                 i->storage && (i->storage[op->dst].text_home == TEXT_HOME_SPAN ||
                                i->storage[op->dst].text_home == TEXT_HOME_SLICE))
            name = i->storage[op->dst].text_home == TEXT_HOME_SPAN ?
                "trim into 16-byte borrowed text span" : "trim into 16-byte retained text slice";
        else if (text_kernel(op) == TEXT_VALIDATE && i->storage && i->storage[op->dst].text_home)
            name = "validate native text span without allocation";
        else if (op->op == CLONE && string((Type)op->imm) && i->storage &&
                 i->storage[op->dst].text_home == TEXT_HOME_OWNED)
            name = "explicit copy into native whole-text header";
        else if (op->op == STRING_OP && (op->imm & 255) == TEXT_REVERSED && i->storage &&
                 i->storage[op->dst].text_home == TEXT_HOME_OWNED)
            name = "reverse into native whole-text header";
        else if (op->op == STRING_OP && (op->imm & 255) <= LOWER && i->storage &&
                 i->storage[op->dst].text_home == TEXT_HOME_OWNED)
            name = "case conversion into native whole-text header";
        else if (typed_scalar_format(op) && i->storage && i->storage[op->dst].text_home == TEXT_HOME_OWNED)
            name = "scalar formatting into native whole-text header";
        else if (wide_text_kernel(op) && i->storage && op->a && op->b &&
                 i->storage[op->a].text_home && i->storage[op->b].text_home)
            name = i->storage[op->a].text_home == TEXT_HOME_SPAN || i->storage[op->a].text_home == TEXT_HOME_SLICE ||
                   i->storage[op->b].text_home == TEXT_HOME_SPAN || i->storage[op->b].text_home == TEXT_HOME_SLICE ?
                "UTF-16 predicate using native spans" : "UTF-16 predicate using native whole-text headers";
        else if (op->op == VIEW && i->storage && i->storage[op->dst].text_home == TEXT_HOME_SPAN)
            name = i->storage[op->dst].text_wide ? "16-byte borrowed UTF-16 subview" : "16-byte borrowed text subview";
        else if (op->op == VIEW && i->storage && i->storage[op->dst].text_home == TEXT_HOME_SLICE)
            name = i->storage[op->dst].text_wide ? "16-byte owned UTF-16 slice, static two-byte code-unit width" :
                   "16-byte owned text slice, static element width";
        else if (op->op==VIEW && op->native_owner_move)
            name="move dead scalar owner into independent range, no allocation";
        else if (op->op == VIEW && op->slice_plan == SLICE_COPY && i->storage && i->storage[op->dst].unique_owner)
            name = "16-byte statically selected independent scalar snapshot";
        else if (op->op == VIEW && op->slice_plan == SLICE_BORROW && i->storage && i->storage[op->dst].borrowed_list)
            name = "16-byte statically selected borrowed scalar snapshot";
        else if (op->op == VIEW && !op->row_slice_plan && i->storage && i->storage[op->dst].borrowed_list &&
                 !native_nested_list_home(i->storage[op->dst]))
            name = format("16-byte borrowed subview, static element width %u", i->storage[op->dst].slice_width);
        else if (op->op == VIEW && !op->row_slice_plan && i->storage && i->storage[op->dst].slice_home)
            name = i->storage[op->dst].packed ? "16-byte contiguous scalar slice, static element width" :
                   format("16-byte scalar slice, static element width %u", i->storage[op->dst].slice_width);
        if (p->arch == ARCH_AMD64 && i->storage) {
            if (inline_absolute_borrowed_slice(i, op))
                name = format("%s, inline absolute bounds", name);
            if (op->native_fixed_owner)
                name = format("%s, statically unique scalar owner", name);
            else if (op->op == ARRAY_STORAGE && i->storage[op->dst].fixed_array)
                name = i->storage[op->dst].fixed_origin == op ? format("%s, descriptor-free frame", name) :
                       "read-only fixed-array alias, no payload copy";
            else if (op->op == SET && i->storage[op->dst].fixed_array)
                name = "direct fixed-array store, no copy on write";
            else if (op->op == REVERSE && i->storage[op->dst].fixed_array)
                name = "direct fixed-array reverse, no owner header or allocation";
            else if (op->op == SORT && i->storage[op->dst].fixed_array)
                name = "direct fixed-array sort, native scalar cells and optional scratch";
            else if (op->op == SET && i->storage[op->dst].list_home && i->storage[op->dst].unique_owner &&
                     !native_nested_list_home(i->storage[op->dst]))
                name = op->imm & STREAM_STORE ? "movnti, sfence, statically unique owner" :
                       "native indexed store, statically unique owner";
            int searched = packed_search_list(op);
            if (searched && i->storage[searched].fixed_array)
                name = format("direct fixed-array %s", op->op == COUNT ? "count" : op->op == FIND ? "index" : "membership");
            else if (searched && (i->storage[searched].list_home || i->storage[searched].slice_home))
                name = format("typed contiguous scalar list %s", op->op == COUNT ? "count" : op->op == FIND ? "index" : "membership");
            if (op->op == REDUCE && i->storage[op->a].fixed_array)
                name = format("%s, direct fixed-array span", name);
            if (inline_fixed_sum_supported(i, op) && !small_fixed_span_count(i, op->a))
                name = format("%s, inline proven extent (%d elements)", name, small_inline_sum_count(i, op));
            else if (inline_fixed_search_supported(i, op) || inline_fixed_sum_supported(i, op))
                name = format("%s, inline fixed extent", name);
            if (packed_comparison(op) && (i->storage[op->a].fixed_array || i->storage[op->b].fixed_array))
                name = "direct fixed-array comparison";
            else if (packed_comparison(op) && (i->storage[op->a].list_home || i->storage[op->a].slice_home) &&
                (i->storage[op->b].list_home || i->storage[op->b].slice_home))
                name = i->storage[op->a].borrowed_list || i->storage[op->b].borrowed_list ?
                       "typed borrowed scalar span comparison" : "typed scalar list comparison";
            if (packed_extension(op) && (i->storage[op->a].list_home || i->storage[op->a].slice_home) &&
                (i->storage[op->dst].list_home || i->storage[op->dst].slice_home))
                name = i->storage[op->dst].unique_owner ? "typed scalar list extension, statically unique owner" :
                       "typed scalar list extension, copy on write";
            int mutated = packed_mutation_list(op);
            if (mutated && (i->storage[mutated].list_home || i->storage[mutated].slice_home) && name)
                name = format("%s, %s", name, i->storage[mutated].unique_owner ?
                              "statically unique scalar list" : "typed scalar list");
            TextKernel kernel = text_kernel(op);
            if (name && (kernel == TEXT_FIND || kernel == TEXT_COUNT || kernel == TEXT_CONTAINS) &&
                i->storage[op->a].text_home && (!op->b || i->storage[op->b].text_home))
                name = format("%s, %s", name, i->storage[op->a].text_home == TEXT_HOME_SLICE ||
                    (op->b && i->storage[op->b].text_home == TEXT_HOME_SLICE) ? "owned text slice" :
                    i->storage[op->a].text_home == TEXT_HOME_SPAN ||
                    (op->b && i->storage[op->b].text_home == TEXT_HOME_SPAN) ? "borrowed text span" : "whole-text header");
        }
        if (!name) continue;
        printf("  line %u  %s", op->token->line, name);
        if (inline_call(op)) {
            Token *definition = op->callee->function->name;
            printf("  %s:%u", definition->source->path, definition->line);
        }
        if (op->op == APPEND && i->storage && i->storage[op->dst].length_reg)
            printf("  cached length");
        if (op->op == ITER_LOAD && i->storage && i->storage[op->dst].memory_operand)
            printf("  arithmetic memory operand");
        Instruction *condition = op;
        if (index_table(op)) {
            while (condition && tag_arm(condition)) condition = condition->next;
            while (condition && condition->op == DROP) condition = condition->next;
            if (!condition || condition->op != FAIL || condition->imm != P_INDEX)
                fatal("missing checked index dispatch failure");
        }
        if (condition->reasons & ABSENT_MASK) printf("  check none");
        for (Reason reason = P_OVERFLOW; reason < P_CUSTOM; ++reason)
            if (condition->reasons & (1u << reason)) printf("  check %s", reason_name(reason));
        for (Reason reason = P_OVERFLOW; reason < P_CUSTOM; ++reason)
            if (condition->discharged & (1u << reason)) printf("  proved %s", reason_name(reason));
        putchar('\n');
    }
    if (p->arch == ARCH_AMD64) upper_report(p, i);
}

static bool small_call(Instruction *op) {
    if (op->op != INVOKE || op->dispatch || op->inactive) return false;
    Instance *callee = op->callee;
    Function *f = callee->function;
    if (callee->recursive || callee->resources || callee->needs_cleanup || f->inlining ||
        f->stack || f->recursion || (f->heap && !f->heap_static)) return false;
    unsigned count = 0;
    for (Instruction *i = callee->first; i; i = i->next)
        if (++count > 8 || (!i->native && i->op != FINISH)) return false;
    return true;
}

static void loop_hint(Instance *i, Instruction *start) {
    if (start->inactive) return;
    unsigned count = 0;
    Instruction *candidate = NULL;
    for (Instruction *op = start->next; op && count < 24; op = op->next) {
        if (op->target == start->target && (op->op == IF_COMPARE || op->op == JUMP)) {
            if (!start->target->unroll && count && !candidate)
                printf("  %s line %u  Short loop with %u operations. Measure unroll(4) if this loop runs often.\n",
                       i->function->name->text, op->token->line, count);
            if (candidate)
                printf("  %s line %u  Small loop call to %s. Measure inline on that function if the loop is hot.\n",
                       i->function->name->text, candidate->token->line, candidate->callee->function->name->text);
            return;
        }
        if (op->op == INVOKE) {
            if (!small_call(op)) return;
            candidate = op;
        } else if (op->op != LABEL && !op->native) return;
        ++count;
    }
}

void cpu_hints(Program *p) {
    unsigned facilities = cpu_facilities();
    unsigned host = facility_level(facilities);
    static const char *const features[] = {
        "", "SSE2", "SSE4.2, POPCNT", "AVX2, FMA, BMI1/2, LZCNT, MOVBE", "AVX-512F, BW, CD, DQ, VL"
    };
    printf("Host x86-64-v%u", host);
    for (unsigned i = 1; i <= host; ++i) printf("%s%s", i == 1 ? "  " : ", ", features[i]);
    printf("\nTarget %s  %u-byte vectors\n", target_label(p), target_width(p));
    if (p->cpu_regions) variant_hints(p, facilities);
    printf("Machine constants use the %s profile, with conservative defaults for unknown sizes.\n",
           machine_name(p->model));
    if (p->cpu > host) printf("Use --target=v%u to limit all generated code to this host's CPU tier.\n", host);
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->reachable) continue;
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->inactive) continue;
            const char *name = NULL;
            if (op->op == LABEL) loop_hint(i, op);
            if (op->op == CONSTANT && op->token && op->token->kind == NUMBER) {
                const char *field = machine_hint(p, op->imm);
                if (field) printf("  %s line %u  If %s is a machine size, consider %s.\n",
                                  i->function->name->text, op->token->line, op->token->text, field);
            }
            if (op->loaded_branch)
                printf("  %s line %u  Loop branch depends on loaded data. Consider select when both alternatives are safe to evaluate, or likely or unlikely for a known bias.\n",
                       i->function->name->text, op->token->line);
            if (op->op == CPU_VALUE || op->op == CPU_HERE || op->op == INTRINSIC ||
                op->op == REDUCE || op->op == POWER_MOD || op->op == PREFETCH ||
                (op->op == LABEL && loop_directive(op->target)) ||
                (op->op == INVOKE && op->callee->function->inlining) || vector_op(op))
                name = native_decision(p, op);
            if (name) printf("  %s line %u  %s\n", i->function->name->text, op->token->line, name);
        }
    }
}
