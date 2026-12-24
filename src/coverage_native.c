#include "coverage_data.h"
#include "amd64.h"
#include "native_pins.h"
#include "native_machine.h"
#include "samples.h"

unsigned cover_slots(Program *p) {
    size_t n = p->coverage->count;
    size_t slots = p->cpu_tables + (p->coverage->required_only ? (n + 7) / 8 : n + (n + 511) / 512);
    slots += sample_space(p->coverage->sample_count, p->coverage->categories);
    if (slots > INT32_MAX / 8) fatal("coverage instrumentation exceeds the native displacement limit");
    return (unsigned)slots;
}

static void trace_counter(Encoder *e, unsigned slot, unsigned index) {
    Label *full = allocate(sizeof(Label));
    encode(e, 0x51, 0x48, 0x8b, 0x88);
    word(e, slot * 8);
    encode(e, 0x48, 0x3b, 0x88);
    word(e, (slot + 1) * 8);
    branch(e, 0x83, full);
    encode(e, 0x48, 0xc7, 0x01);
    word(e, index);
    encode(e, 0x48, 0x83, 0x80);
    word(e, slot * 8);
    byte(e, 8);
    mark(e, full);
    byte(e, 0x59);
}

static void increment(Encoder *e, unsigned index) {
    Coverage *all = e->coverage->all;
    if (all->required_only) {
        encode(e, 0xc6, 0x80);
        word(e, all->offset * 8 + index);
        byte(e, 1);
        return;
    }
    encode(e, 0xf0, 0x48, 0xff, 0x80);
    word(e, (all->offset + index) * 8);
    encode(e, 0xc6, 0x80);
    word(e, (all->offset + all->count) * 8 + (index >> 6));
    byte(e, 1);
    if (all->trace_slot) trace_counter(e, all->trace_slot, index);
}

static void save_state(Encoder *e) {
    encode(e, 0x9c, 0x50);
    if (uses_pin(e->function, PIN_STATE)) {
        unsigned offset = e->function->frame_bytes - 16;
        frame_access(e, 0x8b, AX, offset + (e->frame_base == SP ? 16 : 0));
    } else encode(e, 0x4c, 0x89, 0xe0);
}

static void counters(Encoder *e, unsigned a, unsigned b, unsigned c) {
    if (!a && !b && !c) return;
    save_state(e);
    encode(e, 0x48, 0x8b, 0x40, TARGETS_OFFSET);
    if (a) increment(e, a);
    if (b) increment(e, b);
    if (c) increment(e, c);
    encode(e, 0x58, 0x9d);
}

void cover_entry(Encoder *e) {
    counters(e, e->coverage->entry, 0, 0);
}

static bool reversed(Probe *probe, Instruction *op) {
    return probe->relation && op->op == IF_COMPARE && probe->relation != ((op->imm >> 8) & 255);
}

static void dense_tags(Encoder *e, unsigned first, unsigned count, uint64_t base, Label *done) {
    Coverage *all = e->coverage->all;
    if (base) {
        load_constant(e, CX, base);
        encode(e, 0x48, 0x29, 0xca);
    }
    Label *valid = allocate(sizeof(Label));
    encode(e, 0x48, 0x83, 0xfa, count);
    branch(e, 0x82, valid);
    increment(e, 0);
    branch(e, 0, done);
    mark(e, valid);
    encode(e, 0xf0, 0x48, 0xff, 0x84, 0xd0);
    word(e, (all->offset + first) * 8);
    encode(e, 0x81, 0xc2);
    word(e, first);
    encode(e, 0xc1, 0xea, 6, 0xc6, 0x84, 0x10);
    word(e, (all->offset + all->count) * 8);
    byte(e, 1);
}

static void variant_counters(Encoder *e, Instruction *op, Probe *probe) {
    Record *r = record((Type)op->imm);
    size_t width = layout_size(r->tag_type, false);
    if (!width || width > 8) fatal("invalid match tag width");
    uint64_t mask = UINT64_MAX >> (8 * (8 - width));
    uint64_t base = r->fields[__builtin_ctzll(op->variant_mask)].tag & mask;
    unsigned count = 0;
    bool dense = true;
    for (uint64_t bits = op->variant_mask; bits; bits &= bits - 1) {
        uint64_t tag = r->fields[__builtin_ctzll(bits)].tag & mask;
        if (tag != base + count) dense = false;
        ++count;
    }
    save_state(e);
    encode(e, 0x51, 0x52);
    encode(e, 0x48, 0x8b, 0x40, TARGETS_OFFSET);
    if (probe->before) increment(e, probe->before);
    unsigned offset = displacement(e, op->a);
    frame_access(e, 0x8b, DX, offset + (e->frame_base == SP ? 32 : 0));
    if (width == 1) encode(e, 0x0f, 0xb6, 0xd2);
    if (width == 2) encode(e, 0x0f, 0xb7, 0xd2);
    if (width == 4) encode(e, 0x89, 0xd2);
    if (r->inner_bits) encode(e, 0x48, 0xc1, 0xea, r->inner_bits);
    Label *done = allocate(sizeof(Label));
    if (dense && !e->coverage->all->trace_slot) dense_tags(e, probe->first, count, base, done);
    else {
        unsigned index = probe->first;
        for (uint64_t bits = op->variant_mask; bits; bits &= bits - 1) {
            Label *other = allocate(sizeof(Label));
            load_constant(e, CX, r->fields[__builtin_ctzll(bits)].tag & mask);
            encode(e, 0x48, 0x39, 0xca);
            branch(e, 0x85, other);
            increment(e, index++);
            branch(e, 0, done);
            mark(e, other);
        }
        increment(e, 0);
    }
    mark(e, done);
    encode(e, 0x5a, 0x59, 0x58, 0x9d);
}

Instruction *cover_before(Encoder *e, Instruction *op) {
    CoverPlan *plan = e->coverage;
    Probe *probe = cover_probe(plan, op);
    if (!probe) return op;
    if (op->op == CATCH && probe->before) {
        counters(e, probe->line, 0, 0);
        save_state(e);
        Label *done = allocate(sizeof(Label));
        encode(e, 0x83, 0x38, OK);
        branch(e, 0x84, done);
        encode(e, 0x48, 0x8b, 0x40, TARGETS_OFFSET);
        increment(e, probe->before);
        mark(e, done);
        encode(e, 0x58, 0x9d);
        return op;
    }
    if (op->op == COV_MATCH && op->a) {
        variant_counters(e, op, probe);
        return op;
    }
    if (probe->conditional && op->op == LABEL) {
        counters(e, probe->line, probe->relation == EQ ? probe->after : probe->before, 0);
        return op;
    }
    counters(e, probe->line, probe->conditional ? 0 : probe->before, probe->entering);
    if ((!probe->reasons && !probe->types.count && !probe->conditional) || op->op == LABEL) return op;
    CoverExit *exit = allocate(sizeof(CoverExit));
    exit->destination = op->target;
    exit->probe = probe;
    if (probe->conditional) exit->taken = reversed(probe, op) ? probe->after : probe->before;
    exit->next = plan->exits;
    plan->exits = exit;
    Instruction *redirect = allocate(sizeof(Instruction));
    *redirect = *op;
    redirect->target = &exit->label;
    return redirect;
}

void cover_after(Encoder *e, Instruction *op) {
    if (op->op == LABEL || cover_taken_only(e->coverage, op)) return;
    Probe *probe = cover_probe(e->coverage, op);
    if (probe && probe->after) counters(e, reversed(probe, op) ? probe->before : probe->after, 0, 0);
}

static void typed_counters(Encoder *e, Probe *probe, Label *done) {
    unsigned index = probe->first + (unsigned)__builtin_popcount(probe->reasons);
    for (size_t j = 0; j < probe->types.count; ++j) {
        uint16_t tag;
        if (!outcome_row_tag(e->function->outcome_active, probe->types.items[j], &tag))
            fatal("covered failure type absent from its frame");
        Label *other = allocate(sizeof(Label));
        encode(e, 0x66, 0x81);
        frame_bytes(e, 7, e->function->outcome_tag_offset + (e->frame_base == SP ? 16 : 0));
        byte(e, (unsigned char)tag);
        byte(e, (unsigned char)(tag >> 8));
        branch(e, 0x85, other);
        encode(e, 0x48, 0x8b, 0x40, TARGETS_OFFSET);
        increment(e, index++);
        branch(e, 0, done);
        mark(e, other);
    }
}

void cover_exits(Encoder *e) {
    for (CoverExit *exit = e->coverage->exits; exit; exit = exit->next) {
        mark(e, &exit->label);
        if (exit->taken) {
            counters(e, exit->taken, 0, 0);
            branch(e, 0, exit->destination);
            continue;
        }
        save_state(e);
        Label *done = allocate(sizeof(Label));
        unsigned index = exit->probe->first;
        typed_counters(e, exit->probe, done);
        for (unsigned mask = exit->probe->reasons; mask; mask &= mask - 1) {
            Label *other = allocate(sizeof(Label));
            encode(e, 0x83, 0x78, 8, __builtin_ctz(mask));
            branch(e, 0x85, other);
            encode(e, 0x48, 0x8b, 0x40, TARGETS_OFFSET);
            increment(e, index++);
            branch(e, 0, done);
            mark(e, other);
        }
        encode(e, 0x48, 0x8b, 0x40, TARGETS_OFFSET);
        increment(e, 0);
        mark(e, done);
        encode(e, 0x58, 0x9d);
        branch(e, 0, exit->destination);
    }
}

static unsigned sample_offset(Coverage *coverage) {
    return coverage->count + (coverage->count + 511) / 512;
}

void cover_sample(Encoder *e, Instruction *op) {
    Coverage *all = e->coverage->all;
    Projection *p = op->projection;
    load_constant(e, DX, sample_schema(p));
    load_constant(e, CX, sample_layout(all->offset + sample_offset(all), all->sample_count));
    load_constant(e, 8, p->shifts);
}

void cover_record(Encoder *e, Program *p, Instance *instance) {
    Coverage *coverage = p->coverage;
    if (coverage->launched >= (unsigned)p->instance_count) fatal("too many coverage test launches");
    coverage->tests[coverage->launched++] = instance;
    encode(e, 0x48, 0x8d, 0xbc, 0x24);
    word(e, coverage->offset * 8);
    byte(e, 0xbe);
    word(e, coverage->count);
    byte(e, 0xba);
    word(e, (uint32_t)coverage->descriptor);
    load_constant(e, CX, sample_layout(sample_offset(coverage), coverage->sample_count));
}
