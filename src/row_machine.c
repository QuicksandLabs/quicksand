#include "amd64.h"
#include "rows.h"

typedef struct {
    char *layout;
    int origin;
} Shape;

static void definition(Instruction *op, Shape *shapes) {
    if (!op->dst || op->op == DROP || row_mutation(op->op)) return;
    Shape *dst = shapes + op->dst;
    if (op->op == ROW_CLONE && op->dst == op->a) return;
    if (!dst->origin) {
        if (op->op == ROW_NEW || (op->op == ARRAY_STORAGE && op->contract)) {
            *dst = (Shape){row_bytes(op), -1};
            return;
        }
        if (op->op == ROW_CLONE || (op->op == COPY && row_record((Type)op->imm))) {
            dst->origin = op->a;
            return;
        }
    }
    int count = 1;
    if (op->op == INVOKE) count = op->callee->results;
    else if (row_operation(op)) count = row_slots(op, 0);
    else if (op->op == OPEN_VIEW) count = value_slots(op->imm);
    else if (op->op == DB_READ || op->op == DB_OPEN) count = (int)op->imm;
    for (int j = 0; j < count; ++j) dst[j] = (Shape){NULL, -1};
}

void plan_rows(Instance *fn) {
    Shape *shapes = allocate((size_t)fn->slots * sizeof(*shapes));
    for (Instruction *op = fn->first; op; op = op->next) definition(op, shapes);
    for (int j = fn->arguments + 1; j < fn->slots; ++j) {
        int source = shapes[j].origin;
        if (source > fn->arguments && source < j) shapes[j].layout = shapes[source].layout;
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op != ROW_GET && op->op != ROW_SET) continue;
        op->text = NULL;
        int base = op->op == ROW_GET ? op->a : op->dst;
        if (base <= fn->arguments || !shapes[base].layout) continue;
        op->text = shapes[base].layout;
    }
}

static void multiply(Encoder *e, unsigned reg, unsigned factor) {
    if (factor == 1) return;
    unsigned operand = 0xc0 | (reg << 3) | reg;
    if (factor <= 127) encode(e, 0x48, 0x6b, operand, factor);
    else {
        encode(e, 0x48, 0x69, operand);
        word(e, factor);
    }
}

int row_address(Encoder *e, Instruction *op, Label *shared, unsigned *offset) {
    _Static_assert(MANAGED_PREFIX + ALLOCATION_HEADER <= 128, "short row displacement");
    const RowLayout *layout = (const RowLayout *)op->text;
    const RowColumn *column = layout->columns + row_column(op);
    if (shared) {
        encode(e, 0x83, 0x7a, (unsigned char)(-MANAGED_PREFIX - ALLOCATION_HEADER), 1);
        branch(e, 0x85, shared);
    }
    int scale = __builtin_ctz(column->width);
    if (!layout->block) {
        if (column->offset) {
            encode(e, 0x8b, 0x42, (unsigned char)(ROW_CAPACITY_OFFSET - MANAGED_PREFIX));
            multiply(e, AX, column->offset);
            encode(e, 0x48, 0x01, 0xc2);
        }
        *offset = 0;
        return scale;
    }
    *offset = column->offset;
    if (layout->block == 1) {
        if (layout->pitch <= 8 && !(layout->pitch & (layout->pitch - 1))) return __builtin_ctz(layout->pitch);
        multiply(e, CX, layout->pitch);
        return 0;
    }
    if (layout->pitch == layout->block * column->width) return scale;
    encode(e, 0x48, 0x89, 0xc8, 0x48, 0xc1, 0xe8, __builtin_ctz(layout->block));
    if (layout->block <= 128) encode(e, 0x83, 0xe1, layout->block - 1);
    else {
        encode(e, 0x81, 0xe1);
        word(e, layout->block - 1);
    }
    multiply(e, AX, layout->pitch);
    encode(e, 0x48, 0x01, 0xc2);
    return scale;
}
