#include "amd64.h"
#include "relocation.h"

typedef struct {
    uint32_t start, target, removed;
    uint8_t opcode, original, length;
} Jump;

static size_t mapped(Jump *jumps, size_t count, size_t offset) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (jumps[mid].start >= offset) hi = mid;
        else lo = mid + 1;
    }
    return offset - (lo ? jumps[lo - 1].removed : 0);
}

static void relax(Jump *jumps, size_t count) {
    for (unsigned pass = 0; ; ++pass) {
        uint32_t removed = 0;
        for (size_t j = 0; j < count; ++j) {
            removed += jumps[j].original - jumps[j].length;
            jumps[j].removed = removed;
        }
        if (pass == 12) return;
        bool changed = false;
        for (size_t j = 0; j < count; ++j) {
            Jump *jump = jumps + j;
            if (!jump->length) continue;
            int64_t from = jump->start - (j ? jumps[j - 1].removed : 0);
            int64_t to = (int64_t)mapped(jumps, count, jump->target);
            int64_t disp = to - from - (jump->target > jump->start ? jump->length : 2);
            if (disp < INT8_MIN || disp > INT8_MAX) continue;
            uint8_t size = disp ? 2 : 0;
            if (jump->length == size) continue;
            jump->length = size;
            changed = true;
        }
        if (!changed) return;
    }
}

static void rewrite(Buffer *code, Jump *jumps, size_t count) {
    size_t src = 0, dst = 0;
    unsigned char *data = code->data;
    for (size_t j = 0; j < count; ++j) {
        Jump jump = jumps[j];
        if (jump.start < src) fatal("overlapping native branches");
        size_t prefix = jump.start - src;
        memmove(data + dst, data + src, prefix);
        dst += prefix;
        src = jump.start + jump.original;
        if (!jump.length) continue;
        int64_t delta = (int64_t)mapped(jumps, count, jump.target) - (int64_t)dst - jump.length;
        if (jump.length == 2) {
            if (delta < INT8_MIN || delta > INT8_MAX) fatal("short branch out of range");
            data[dst++] = jump.opcode == 0xe9 ? 0xeb : jump.opcode - 0x10;
            data[dst++] = (uint8_t)delta;
        } else {
            if (jump.original == 6) data[dst++] = 0x0f;
            data[dst++] = jump.opcode;
            if (!put_displacement32(data, code->size, dst, delta)) fatal("branch out of range");
            dst += 4;
        }
    }
    memmove(data + dst, data + src, code->size - src);
    code->size -= src - dst;
}

static void resolve_tables(Encoder *e, Jump *jumps, size_t count) {
    for (JumpTable *table = e->jumps; table; table = table->next) {
        if (table->origin >= e->code.size || table->offset > e->data.size ||
            table->count > (e->data.size - table->offset) / 4) fatal("invalid jump table");
        table->origin = mapped(jumps, count, table->origin);
        for (unsigned j = 0; j < table->count; ++j) {
            Label *target = table->targets[j];
            if (!target || !target->bound || target->position >= e->code.size)
                fatal("unresolved jump table target");
            size_t position = mapped(jumps, count, target->position);
            if (!put_relative32(e->data.data, e->data.size, table->offset + 4 * j, table->origin, position))
                fatal("jump table target out of range");
        }
    }
    e->jumps = NULL;
}

static void resolve_local_addresses(Encoder *e, Jump *jumps, size_t count) {
    Patch **tail = &e->patches;
    while (*tail) {
        Patch *p = *tail;
        if (!p->local_address) {
            tail = &p->next;
            continue;
        }
        if (!p->label || !p->label->bound || p->label->position >= e->code.size ||
            p->offset > e->code.size || e->code.size - p->offset < 4)
            fatal("invalid native local address");
        size_t from = mapped(jumps, count, p->offset);
        size_t to = mapped(jumps, count, p->label->position);
        int64_t delta = (int64_t)to - (int64_t)from - 4;
        if (!put_displacement32(e->code.data, e->code.size, p->offset, delta))
            fatal("native local address out of range");
        *tail = p->next;
    }
}

void resolve_branches(Encoder *e) {
    size_t count = 0;
    for (Patch *p = e->patches; p; p = p->next) count += p->label != NULL && !p->local_address;
    if (!count) {
        resolve_local_addresses(e, NULL, 0);
        if (e->jumps) resolve_tables(e, NULL, 0);
        return;
    }
    if (e->code.size > UINT32_MAX) fatal("function exceeds native code limit");
    Jump local[16];
    Jump *jumps = count <= 16 ? local : allocate(count * sizeof(Jump));
    size_t index = count;
    Patch **tail = &e->patches;
    while (*tail) {
        Patch *p = *tail;
        if (!p->label || p->local_address) {
            tail = &p->next;
            continue;
        }
        if (p->short_jump || !p->label->bound || p->label->position >= e->code.size ||
            !p->offset || p->offset + 4 > e->code.size) fatal("invalid function branch");
        uint8_t op = e->code.data[p->offset - 1];
        if (op != 0xe9 && (p->offset < 2 || e->code.data[p->offset - 2] != 0x0f ||
                          op < 0x80 || op > 0x8f)) fatal("invalid conditional branch");
        uint8_t length = op == 0xe9 ? 5 : 6;
        jumps[--index] = (Jump){.start = (uint32_t)(p->offset + 4 - length),
                               .target = (uint32_t)p->label->position,
                               .opcode = op, .original = length, .length = length};
        *tail = p->next;
    }
    if (!e->alignment) relax(jumps, count);
    if (e->jumps) resolve_tables(e, jumps, count);
    resolve_local_addresses(e, jumps, count);
    for (Patch *p = e->patches; p; p = p->next) p->offset = mapped(jumps, count, p->offset);
    rewrite(&e->code, jumps, count);
}
