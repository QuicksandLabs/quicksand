#include "amd64.h"
#include "relocation.h"
#include <assert.h>

static void emit_jump(Encoder *e, uint8_t opcode, Label *target, Patch *p) {
    if (opcode != 0xe9) byte(e, 0x0f);
    byte(e, opcode);
    *p = (Patch){.offset = e->code.size, .label = target, .next = e->patches};
    e->patches = p;
    word(e, 0);
}

static size_t decode(Buffer code, size_t at, uint8_t opcode) {
    uint8_t first = code.data[at++];
    if (first == 0xeb || (first & 0xf0) == 0x70) {
        assert(first == (opcode == 0xe9 ? 0xeb : opcode - 0x10));
        int8_t delta;
        memcpy(&delta, code.data + at, 1);
        return at + 1 + delta;
    }
    if (first == 0x0f) first = code.data[at++];
    assert(first == opcode);
    int32_t delta;
    memcpy(&delta, code.data + at, 4);
    return at + 4 + delta;
}

static void boundary(unsigned space, bool forward, uint8_t opcode, unsigned align) {
    Encoder e = {.alignment = align};
    Label label = {.bound = true};
    Patch patch;
    if (forward) emit_jump(&e, opcode, &label, &patch);
    for (unsigned i = 0; i < space; ++i) byte(&e, 0x90);
    if (forward) label.position = e.code.size;
    else emit_jump(&e, opcode, &label, &patch);
    byte(&e, 0xc3);
    size_t original = e.code.size;
    resolve_branches(&e);
    assert(!e.patches && e.code.data[e.code.size - 1] == 0xc3);
    if (!align && forward && !space) {
        assert(e.code.size == 1);
        return;
    }
    bool small = !align && space <= (forward ? 127u : 126u);
    assert(e.code.size == (small ? space + 3 : original));
    assert(decode(e.code, forward ? 0 : space, opcode) == (forward ? e.code.size - 1 : 0));
}

static void crossing(unsigned seed) {
    enum { N = 96 };
    Encoder e = {0};
    Label labels[N];
    Patch jumps[N], external[N];
    uint8_t opcodes[N];
    unsigned targets[N];
    JumpTable *table = allocate(sizeof(*table) + sizeof(Label *) * N);
    table->count = N;
    table->offset = 4;
    e.jumps = table;
    uint32_t empty[N + 1] = {0};
    append(&e.data, empty, sizeof(empty));
    for (unsigned i = 0; i < N; ++i) {
        seed = seed * 1664525u + 1013904223u;
        opcodes[i] = seed & 1 ? 0xe9 : 0x80 | ((seed >> 8) & 15);
        targets[i] = (i + N + (seed >> 24) % 39 - 19) % N;
        table->targets[i] = labels + targets[i];
        labels[i] = (Label){.bound = true, .position = e.code.size};
        external[i] = (Patch){.offset = e.code.size, .data = i, .next = e.patches};
        e.patches = external + i;
        word(&e, i);
        emit_jump(&e, opcodes[i], labels + targets[i], jumps + i);
    }
    unsigned base = seed % N;
    table->origin = labels[base].position;
    resolve_branches(&e);
    assert(!e.jumps);
    size_t count = 0;
    for (Patch *p = e.patches; p; p = p->next) {
        unsigned id;
        memcpy(&id, e.code.data + p->offset, 4);
        assert(id == p->data && p == &external[id]);
        size_t expected = external[targets[id]].offset;
        int32_t distance;
        memcpy(&distance, e.data.data + table->offset + 4 * id, 4);
        assert((int64_t)external[base].offset + distance == (int64_t)expected);
        if (targets[id] == id + 1) assert(expected == p->offset + 4);
        else assert(decode(e.code, p->offset + 4, opcodes[id]) == expected);
        ++count;
    }
    assert(count == N);
}

static void relocation_limits(void) {
    uint8_t data[9];
    uint8_t expected[9];
    memset(data, 0xa5, sizeof(data));
    memset(expected, 0xa5, sizeof(expected));
    assert(!put_relative32(NULL, 0, 0, 0, 0));
    const uint64_t addresses[] = {
        0, 1, INT32_MAX, UINT64_C(1) << 31, (UINT64_C(1) << 31) + 1,
        UINT64_MAX - INT32_MAX - 1, UINT64_MAX - INT32_MAX, UINT64_MAX
    };
    const size_t offsets[] = {0, 1, 4, 5, 6, SIZE_MAX - 3, SIZE_MAX};
    for (size_t n = 0; n <= sizeof(data); ++n) {
        for (size_t slot = 0; slot < sizeof(offsets) / sizeof(*offsets); ++slot) {
            size_t at = offsets[slot];
            for (size_t i = 0; i < sizeof(addresses) / sizeof(*addresses); ++i) {
                for (size_t j = 0; j < sizeof(addresses) / sizeof(*addresses); ++j) {
                    uint64_t origin = addresses[i];
                    uint64_t target = addresses[j];
                    uint32_t bits = (uint32_t)(target - origin);
                    int32_t signed_value;
                    memcpy(&signed_value, &bits, sizeof(bits));
                    bool fits = signed_value < 0
                        ? target <= origin && origin - target == (uint64_t)-(int64_t)signed_value
                        : target >= origin && target - origin == (uint32_t)signed_value;
                    bool accept = fits && at <= n && n - at >= 4;
                    assert(put_relative32(data, n, at, origin, target) == accept);
                    if (accept) memcpy(expected + at, &bits, sizeof(bits));
                    assert(!memcmp(data, expected, sizeof(data)));
                }
            }
        }
    }
    const int64_t rejected[] = {INT64_MIN, (int64_t)INT32_MIN - 1, (int64_t)INT32_MAX + 1, INT64_MAX};
    for (size_t i = 0; i < sizeof(rejected) / sizeof(*rejected); ++i) {
        assert(!put_displacement32(data, sizeof(data), 1, rejected[i]));
        assert(!memcmp(data, expected, sizeof(data)));
    }
}

int main(void) {
    relocation_limits();
    for (unsigned n = 0; n <= 260; ++n) {
        for (unsigned op = 0x80; op <= 0x90; ++op) {
            unsigned code = op == 0x90 ? 0xe9 : op;
            boundary(n, true, code, 0);
            boundary(n, false, code, 0);
            boundary(n, true, code, 32);
            boundary(n, false, code, 32);
        }
        crossing(n);
        release_all();
    }
    puts("Native branch boundaries and crossing relocations passed");
}
