#ifndef QS_RISC_FRAME_H
#define QS_RISC_FRAME_H

#include "risc.h"

enum { R_REAL_FRAME = 496, R_TEXT_FRAME = 304, R_SEARCH_FRAME = 48 };

typedef struct {
    uint64_t bits;
    unsigned offset, uses;
    uint32_t array_count, array_root, span_root, word_alias, loan_root, row_words;
    Type table_type;
    Type array_type, span_type, list_type;
    uint8_t reg, fp, real, definitions, packet_reads;
    // A static text span points to immutable executable storage, never
    // a frame or a mutable allocation. This is a compiler fact only.
    bool constant, written, pair, addressed, array_indirect, array_packet, static_text;
    bool text_literal, text_ready;
    bool heap_owned, heap_borrowed, wide, snapshot;
    size_t text_at, text_count;
} RSlot;

typedef struct {
    unsigned index;
    bool fp, single;
} RArgument;

typedef struct RFunction {
    Instance *instance;
    Instruction *first;
    Label entry, success, leave;
    RSlot *slots;
    RArgument *args;
    size_t header_base, header_result;
    uint8_t *header_origins;
    unsigned incoming, outgoing, saved, frame, result_words, limit_slot, budget_slot, depth_at;
    unsigned outcome_bytes, outcome_at, outcome_return_bytes, outcome_return_at;
    bool calls, decimal, shows_real, shows_wide, searches, views, handlers, uses_real;
    bool outcome_catches, outcome_forward;
    bool *heap_skip;
    int *heap_release;
} RFunction;

typedef struct RFailure {
    Label label;
    Label *landing;
    Token *token;
    Reason reason;
    struct RFailure *next;
} RFailure;

static inline RFunction *r_callee(Risc *e, Instance *instance) {
    if (!instance || !instance->retained || instance->ordinal >= (unsigned)e->program->instance_count)
        fatal("invalid native call target");
    return e->functions + instance->ordinal;
}

/* Fixed scalar arrays occupy their payload directly in this native frame.
 * Array slots are compiler layout facts, not runtime pointer/count cells. */
static inline bool r_fixed_array_type(Type type) {
    Type item = element(type);
    return (type & LIST) && list_depth(type) == 1 &&
           (integer(item) || floating(item) || unqualified(item) == BOOL) &&
           element_bytes(item) <= 8;
}

static inline bool r_text_list_type(Type type) {
    Type item = unqualified(element(type) & ~(Type)TAINT);
    return (type & LIST) && list_depth(type) == 1 && type < TYPE_VARIABLE &&
           (byte_string(item) || item == ASCII_VIEW || item == UTF8_VIEW || item == STR_VIEW);
}

static inline bool r_heap_list_type(Type type) {
    return (r_fixed_array_type(type) && (!floating(element(type)) || element_bytes(element(type)) == 8)) ||
           r_text_list_type(type);
}

static inline bool r_heap_owned_method(Instruction *op) {
    unsigned method = op->imm & 255;
    Type type = (Type)(op->imm >> 8);
    if (op->b || op->c || !string(type)) return false;
    if (method == TEXT_REVERSED) return true;
    return method == UPPER || method == LOWER;
}

static inline Type r_sequence_type(RSlot slot) {
    return slot.array_count ? slot.array_type : slot.span_type ? slot.span_type : slot.list_type;
}

static inline bool r_scalar_sequence(RSlot slot) {
    return slot.array_count || slot.span_type || (slot.list_type && !slot.row_words);
}

static inline RRegister r_reg(RSlot slot, unsigned part) {
    return (RRegister)(slot.reg - 1 + part);
}

static inline RRegister r_destination(RFunction *f, int slot, RRegister scratch) {
    RSlot dst = f->slots[slot];
    return dst.reg ? r_reg(dst, 0) : scratch;
}

_Noreturn void r_unsupported(Risc *e, Token *site, const char *feature);
Label *r_failure(Risc *e, Token *site, Reason reason);
void r_arithmetic(Risc *e, Type type, Operator kind, RRegister a, RRegister b, RRegister dst, Label *fail);
void r_prepare(Risc *e);
void r_success(Risc *e);
void r_prologue(Risc *e, RFunction *f);
void r_epilogue(Risc *e, RFunction *f);
void r_invoke(Risc *e, RFunction *f, Instruction *op);
void r_heap_helpers(Risc *e);
void r_heap_release_slot(Risc *e, RFunction *f, int slot);
void r_heap_store(Risc *e, RFunction *f, int slot);
void r_heap_instruction(Risc *e, RFunction *f, Instruction *op);
bool r_heap_scan(Program *p);
void r_heap_slots(Risc *e, RFunction *f);
void r_heap_deferred(Risc *e, RFunction *f, Instruction *op, int position);
void r_heap_parameters(RFunction *f);
void r_heap_row(Risc *e, RFunction *f, Instruction *op);
void r_wide_scalar(Risc *e, Label *invalid);
void r_heap_list_change(Risc *e, RFunction *f, Instruction *op);
void r_heap_note_sort(Risc *e, RSlot list);
unsigned r_heap_row_words(Type type);
unsigned r_table_bytes(Type type);
bool r_table_text(Type type);
bool r_heap_table_text_result(RFunction *f, Instruction *op);
void r_heap_release_table(Risc *e, RFunction *f, int slot);
void r_heap_table(Risc *e, RFunction *f, Instruction *op);
void r_heap_print_table(Risc *e, RFunction *f, Instruction *op);
void r_heap_note_table(Risc *e, Type type);
void r_heap_note_table_print(Risc *e, Type type);
void r_heap_note_collect(Risc *e, Type list);
void r_heap_join_items(Risc *e, RFunction *f, Instruction *op);
void r_heap_split(Risc *e, RFunction *f, Instruction *op);
void r_heap_repeat(Risc *e, RFunction *f, Instruction *op);
void r_heap_take_copy(Risc *e, RFunction *f, Instruction *op, int slot);
void r_heap_note_text_method(Risc *e, Instruction *op);
void r_unicode_case(Risc *e, bool wide);
void r_heap_text_method(Risc *e, RFunction *f, Instruction *op);
bool r_heap_items_compare(Risc *e, RFunction *f, Instruction *op);
bool r_heap_items_search(Risc *e, RFunction *f, Instruction *op);
void r_heap_duplicate(Risc *e, RFunction *f, Instruction *op, int slot);
void r_heap_print_list(Risc *e, RFunction *f, Instruction *op);
void r_heap_note_list_print(Risc *e, RSlot list);
Instance *r_view_target(Program *p, Record *receiver, Record *contract);
bool r_function_view(Type type);
bool r_pair_type(Type type);
unsigned r_receiver_tag(Program *p, Record *receiver);
void r_result(Risc *e, RFunction *f, Instruction *op);
RRegister r_read(Risc *e, RFunction *f, int slot, unsigned part, RRegister scratch);
void r_write(Risc *e, RFunction *f, int slot, unsigned part, RRegister source);
void r_math(Risc *e, RFunction *f, Instruction *op);
void r_comparison(Risc *e, RFunction *f, Instruction *op);
void r_convert(Risc *e, RFunction *f, Instruction *op);
void r_intrinsic(Risc *e, RFunction *f, Instruction *op);
void r_integer(Risc *e, Instruction *op, RRegister a, RRegister b);
void r_integer_root(Risc *e, Instruction *op, Type type, RRegister x, bool logarithm);
void r_real_math(Risc *e, RFunction *f, Instruction *op, RRegister a, RRegister b);
void r_real_comparison(Risc *e, RFunction *f, Instruction *op);
void r_real_convert(Risc *e, RFunction *f, Instruction *op);
void r_real_intrinsic(Risc *e, RFunction *f, Instruction *op, RRegister a, RRegister b);
void r_real_scale(Risc *e, RFunction *f, Instruction *op);
void r_place_reals(Risc *e, RFunction *f);
bool r_direct_real(Risc *e, RFunction *f, Instruction *op);
void r_copy_real(Risc *e, RFunction *f, int slot, unsigned dst, bool single);
void r_power(Risc *e, RFunction *f, Instruction *op);
void r_scale(Risc *e, RFunction *f, Instruction *op);
void r_product(Risc *e);
void r_real_output(Risc *e);
void r_wide_output(Risc *e);
void r_view(Risc *e, RFunction *f, Instruction *op);
void r_search(Risc *e, RFunction *f, Instruction *op);
void r_search_helper(Risc *e, unsigned width);
void r_text_compare(Risc *e, RFunction *f, Instruction *op);
void r_text_method(Risc *e, RFunction *f, Instruction *op);
RRegister r_length(Risc *e, RFunction *f, int slot, RRegister scratch);
void r_function(Risc *e, RFunction *f);
void r_startup(Risc *e);
void r_runtime(Risc *e);
void r_prepare_outcomes(Risc *e);
void r_prepare_outcome_headers(Risc *e);
bool r_outcome_header_proven(RFunction *f, int slot);
bool r_outcome_header_needed(RFunction *f, int slot);
unsigned r_outcome_wide_bytes(OutcomeRow row);
void r_observe_outcome(Risc *e, RFunction *f, Instruction *op);
void r_fail_outcome(Risc *e, RFunction *f, Instruction *op);
void r_catch_outcome(Risc *e, RFunction *f, Instruction *op);
void r_test_outcome(Risc *e, Instruction *op);
void r_return_outcome(Risc *e, RFunction *f);
void r_outcome_address(Risc *e, RFunction *f, RRegister dst);
void r_report_outcome(Risc *e);

#endif
