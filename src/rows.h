#ifndef QS_ROWS_H
#define QS_ROWS_H

#include "compiler.h"
#include "generic.h"
#include "row_layout.h"

static inline Record *row_record(Type type) {
    if (!(type & LIST) || type >= TYPE_VARIABLE || (type < 256 && !vector_type(element(type)))) return NULL;
    Record *r = record(element(type));
    return r && !r->view_of ? r : NULL;
}

static inline bool nested_rows(Type type) {
    return (type & LIST) && (type & LIST_LEVELS) && !(type & TYPE_VARIABLE) && record(list_leaf(type));
}

static inline bool row_operation(Instruction *op) {
    return op->op >= ROW_NEW && op->op <= ROW_SORT;
}

static inline Type stack_type(Instruction *op) {
    return op->contract ? op->contract->type | ((Type)op->imm & 255) : instruction_type(op->imm);
}

static inline uint64_t array_info(Type type, uint32_t shape, unsigned mode, Record *row) {
    Type tag = row ? type & 255 : type;
    return ((uint64_t)shape << 32) | (mode << 8) | tag;
}

static inline int stack_width(Instruction *op, unsigned index) {
    return op->contract && !(op->spreads & (UINT64_C(1) << index)) ? op->contract->slots : 1;
}

static inline int stack_slots(Instruction *op) {
    int count = (int)stack_count(op->imm);
    if (!op->contract) return count;
    int lists = __builtin_popcountll(op->spreads);
    return (count - lists) * op->contract->slots + lists;
}

static inline char *row_bytes(Instruction *op) {
    return op->op == STACK_ARGS || op->op == ARRAY_STORAGE ? op->pack_layout : op->text;
}

static inline size_t row_metadata(Instruction *op) {
    const RowLayout *layout = (const RowLayout *)row_bytes(op);
    return row_layout_size(layout->count, layout->slots);
}

static inline bool row_mutation(Opcode op) {
    return op == ROW_CLEAR || op == ROW_SET || op == ROW_APPEND || op == ROW_EXTEND ||
           op == ROW_INSERT || op == ROW_REVERSE || op == ROW_SORT;
}

static inline int row_column(Instruction *op) {
    return (int)(op->imm / ROW_COLUMN) - 1;
}

static inline Type row_operand(Instruction *op) {
    int column = row_column(op);
    Record *r = op->contract;
    return column < 0 ? r->type : r->fields[column].type;
}

static inline int row_slots(Instruction *op, int operand) {
    if ((!operand && (op->op == ROW_GET || op->op == ROW_REMOVE)) ||
        (operand == 1 && (op->op == ROW_SET || op->op == ROW_INSERT || op->op == ROW_APPEND)))
        return value_slots(row_operand(op));
    return 1;
}

static inline const uint32_t *row_inline_sizes(Instruction *op) {
    Record *r = op->contract;
    if (!r->inline_sizes) return NULL;
    int column = row_column(op);
    return r->inline_sizes + (column < 0 ? 0 : r->fields[column].offset);
}

/* Unique row containers reuse the two-word owning list home, but
 * deliberately never masquerade as packed scalar arrays. */
static inline bool unique_row_home(Storage slot) {
    return slot.list_home && slot.unique_owner && !slot.packed;
}

static inline bool native_row_home(Storage slot) {
    return unique_row_home(slot) || (slot.list_home && slot.borrowed_list && !slot.packed);
}

static inline bool row_span_home(Storage slot) {
    return native_row_home(slot) && slot.borrowed_list && slot.slice_home;
}

typedef struct RowBorrow {
    const RowLayout *layout;
    int owner;
} RowBorrow;

static inline const RowLayout *native_row_layout(Storage slot) {
    return row_span_home(slot) ? slot.row_borrow->layout : (const RowLayout *)slot.row_layout;
}

static inline bool native_nested_header_home(Storage slot) {
    return native_row_home(slot) && !row_span_home(slot) && native_nested_header_layout(native_row_layout(slot));
}

static inline bool row_anchor_home(Storage slot) {
    return row_span_home(slot) && native_row_layout(slot)->block != 1;
}




void require_row(Token *site, Record *r);
char *row_layout_data(Check *s, Token *site, Record *r, uint8_t policy);
void row_creation(Check *s, Instruction *op, Record *r, uint8_t layout, unsigned capacity);
Instruction *row_instruction(Check *s, Token *t, Record *r, Opcode op, int dst, int a, int b, unsigned flags);
int row_order(Check *s, Token *site, Type type, int source);
void plan_rows(Instance *fn);
int row_layout_address(Encoder *e, const RowLayout *layout, unsigned field, Label *shared, unsigned *offset);
int unique_row_address(Encoder *e, const RowLayout *layout, unsigned field, unsigned base, unsigned *offset);
int row_address(Encoder *e, Instruction *op, Label *shared, unsigned *offset);

#endif
