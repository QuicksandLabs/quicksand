#include "amd64.h"
#include "native_ops.h"
#include "numeric.h"
#include "x86.h"
#include <stdlib.h>

typedef struct {
    uint64_t key;
    Label *target;
} TaggedArm;

static int by_key(const void *x, const void *y) {
    const TaggedArm *a = x, *b = y;
    return (a->key > b->key) - (a->key < b->key);
}

static JumpTable *targets(Encoder *e, unsigned count) {
    if (!count || count > MAX_SLOTS) fatal("invalid jump table extent");
    JumpTable *table = allocate(sizeof(*table) + count * sizeof(Label *));
    table->count = count;
    table->next = e->jumps;
    e->jumps = table;
    table->offset = e->data.size;
    size_t bytes = count * sizeof(int32_t);
    append(&e->data, allocate(bytes), bytes);
    encode(e, 0x48, 0x8d, 0x15, 0, 0, 0, 0);
    table->origin = e->code.size;
    encode(e, 0x48, 0x01, 0xd1, 0xff, 0xe1);
    return table;
}

static void dense(Encoder *e, int slot, TaggedArm *arms, unsigned count, uint64_t base, unsigned length, bool check) {
    load_scalar(e, AX, slot);
    if (base) {
        if (signed_bits(base) >= INT8_MIN && signed_bits(base) <= INT8_MAX)
            encode(e, 0x48, 0x83, 0xe8, (unsigned char)base);
        else {
            load_constant(e, CX, base);
            encode(e, 0x48, 0x29, 0xc8);
        }
    }
    Label *invalid = allocate(sizeof(Label));
    if (check) {
        if (length - 1 <= INT8_MAX) encode(e, 0x48, 0x83, 0xf8, length - 1);
        else {
            encode(e, 0x48, 0x3d);
            word(e, length - 1);
        }
        branch(e, 0x87, invalid);
    }
    table_address(e);
    encode(e, 0x48, 0x63, 0x0c, 0x82);
    JumpTable *table = targets(e, length);
    for (unsigned j = 0; j < length; ++j) table->targets[j] = invalid;
    for (unsigned j = 0; j < count; ++j) table->targets[arms[j].key - base] = arms[j].target;
    mark(e, invalid);
}

static void sparse(Encoder *e, int slot, TaggedArm *arms, unsigned count) {
    unsigned length = 1;
    while (length < count) length *= 2;
    load_scalar(e, CX, slot);
    table_address(e);
    for (unsigned j = 0; j < length; ++j) {
        uint64_t key = arms[j < count ? j : count - 1].key;
        append(&e->data, &key, sizeof(key));
    }
    load_constant(e, AX, 0);
    for (unsigned step = length / 2; step; step /= 2)
        encode(e, 0x8d, 0x70, step, 0x48, 0x3b, 0x0c, 0xf2, 0x0f, 0x43, 0xc6);
    Label *invalid = allocate(sizeof(Label));
    encode(e, 0x48, 0x3b, 0x0c, 0xc2);
    branch(e, 0x85, invalid);
    encode(e, 0x48, 0x63, 0x8c, 0x82);
    word(e, length * 8);
    JumpTable *table = targets(e, length);
    for (unsigned j = 0; j < length; ++j) table->targets[j] = arms[j < count ? j : count - 1].target;
    mark(e, invalid);
}

void jump_table(Encoder *e, Instruction *first) {
    bool indexed = index_table(first);
    unsigned limit = indexed ? (unsigned)(first->imm >> 32) : MAX_ARGS;
    if (!limit || limit > MAX_SLOTS) fatal("invalid jump table limit");
    TaggedArm local[MAX_ARGS];
    TaggedArm *arms = limit > MAX_ARGS ? allocate(limit * sizeof(*arms)) : local;
    unsigned count = 0;
    Instruction *op = first;
    for (; op && tag_arm(op); op = op->next) {
        if (count == limit || !op->target || op->a != first->a || ((op->imm >> 8) & 255) != EQ ||
            e->function->storage[op->b].reg != IMMEDIATE) fatal("invalid tag dispatch");
        uint64_t key = e->function->storage[op->b].immediate;
        if (indexed && key != count) fatal("noncontiguous indexed jump table");
        arms[count++] = (TaggedArm){key, op->target};
    }
    while (op && op->op == DROP) op = op->next;
    if (!count || !op || op->op != FAIL || op->imm != (indexed ? P_INDEX : E_ENCODING))
        fatal("missing invalid dispatch path");
    if (indexed) {
        if (count != limit) fatal("incomplete indexed jump table");
        dense(e, first->a, arms, count, 0, count, !omitted_check(op));
        return;
    }
    qsort(arms, count, sizeof(*arms), by_key);
    unsigned start = 0;
    uint64_t span = arms[count - 1].key - arms[0].key;
    for (unsigned j = 1; j < count; ++j) {
        uint64_t distance = arms[j - 1].key - arms[j].key;
        if (!distance) fatal("duplicate tag in jump table");
        if (distance < span) {
            start = j;
            span = distance;
        }
    }
    if (span < 2 * count) dense(e, first->a, arms, count, arms[start].key, (unsigned)span + 1, true);
    else sparse(e, first->a, arms, count);
}

void check_jump_tables(Encoder *e, JumpTable *tables) {
    uint8_t *starts = allocate((e->code.size + 7) / 8);
    for (size_t at = 0; at < e->code.size;) {
        X86 instruction;
        if (!x86_decode(e->code.data + at, e->code.size - at, &instruction))
            fatal("unknown instruction before jump table validation");
        starts[at / 8] |= 1u << (at % 8);
        at += instruction.length;
    }
    for (JumpTable *table = tables; table; table = table->next) {
        for (unsigned j = 0; j < table->count; ++j) {
            int32_t distance;
            memcpy(&distance, e->data.data + table->offset + 4 * j, 4);
            int64_t at = (int64_t)table->origin + distance;
            if (at < 0 || (uint64_t)at >= e->code.size || !(starts[at / 8] & (1u << (at % 8))))
                fatal("jump table misses instruction boundary");
        }
    }
}
