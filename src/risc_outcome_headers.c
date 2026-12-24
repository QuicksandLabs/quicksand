#include "risc_frame.h"
#include "instruction_slots.h"
#include "unit.h"
#include "risc_outcome_header_origin.h"

typedef struct HeaderNode HeaderNode;
typedef struct HeaderEdge {
    HeaderNode *from, *to;
    struct HeaderEdge *forward, *backward;
} HeaderEdge;

struct HeaderNode {
    HeaderEdge *forward, *backward;
    uint8_t origins;
    bool needed, queued;
};

static void edge(HeaderNode *from, HeaderNode *to) {
    if (from == to) return;
    HeaderEdge *link = allocate(sizeof(*link));
    *link = (HeaderEdge){from, to, from->forward, to->backward};
    from->forward = to->backward = link;
}

static HeaderNode *slot(HeaderNode *nodes, RFunction *f, int index) {
    if (index <= 0 || index >= native_body(f->instance)->slots) fatal("invalid RISC text origin slot");
    return nodes + f->header_base + (unsigned)index;
}

static Type leaf(Type type, unsigned index) {
    Record *r = pointer_type(type) ? NULL : record(type);
    if (!r) return unit_storage(type);
    if (index >= (unsigned)r->slots) fatal("invalid RISC text origin leaf");
    return unit_storage(r->flat[index]);
}

static void outputs(HeaderNode *nodes, RFunction *f, Instruction *op, uint8_t origin) {
    if (!op->dst) return;
    int count = instruction_output_slots(op), limit = native_body(f->instance)->slots;
    if (count < 0 || count > limit - op->dst) fatal("invalid RISC text output extent");
    for (int j = 0; j < count; ++j)
        slot(nodes, f, op->dst + j)->origins |= origin;
}

static void record_edges(HeaderNode *nodes, RFunction *f, Instruction *op) {
    if (!op->dst) return;
    Type type = (Type)op->imm;
    unsigned count = op->op == COPY ? (unsigned)value_slots(type) : 1;
    for (unsigned j = 0; j < count; ++j) {
        HeaderNode *target = slot(nodes, f, op->dst + (int)j);
        if (op->a && string(leaf(type, j)) && !op->b && !op->c) edge(slot(nodes, f, op->a + (int)j), target);
        else target->origins |= OTHER_ORIGIN;
    }
}

static void observe(Risc *e, HeaderNode *nodes, RFunction *f, Instruction *op) {
    if (op->inactive || omitted_check(op) || op->op == DROP || op->op == LABEL || op->op >= KEEP_ALIVE) return;
    switch (op->op) {
    case TEXT: case TEXT16:
        slot(nodes, f, op->dst)->origins |= HEADER_ORIGIN;
        return;
    case COPY: case CLONE:
        record_edges(nodes, f, op);
        return;
    case STRING_OP:
        if ((op->imm & 255) == VALIDATE) {
            edge(slot(nodes, f, op->a), slot(nodes, f, op->dst));
            return;
        }
        break;
    case FAIL: {
        Type type = typed_outcome_payload(op);
        if (type && op->a)
            for (int j = 0; j < value_slots(type); ++j)
                if (string(leaf(type, (unsigned)j))) slot(nodes, f, op->a + j)->needed = true;
        break;
    }
    case CATCH: {
        Type type = typed_outcome_payload(op);
        if (!type || !op->dst) break;
        for (int j = 0; j < value_slots(type); ++j)
            slot(nodes, f, op->dst + j)->origins |= string(leaf(type, (unsigned)j)) ? HEADER_ORIGIN : OTHER_ORIGIN;
        return;
    }
    case INVOKE: {
        RFunction *callee = r_callee(e, op->callee);
        for (int j = 0; j < op->callee->arguments; ++j)
            if (callee->slots[j + 1].static_text)
                edge(slot(nodes, f, op->a + j), slot(nodes, callee, j + 1));
        if (op->dst && !op->discarded && op->callee->result != VOID) {
            Type type = op->callee->result;
            for (int j = 0; j < call_outputs(op); ++j) {
                HeaderNode *target = slot(nodes, f, op->dst + j);
                if (string(leaf(type, (unsigned)j))) edge(nodes + callee->header_result + (unsigned)j, target);
                else target->origins |= OTHER_ORIGIN;
            }
        }
        return;
    }
    case FINISH:
        if (op->a && f->instance->result != VOID) {
            Type type = f->instance->result;
            for (int j = 0; j < value_slots(type); ++j)
                if (string(leaf(type, (unsigned)j)))
                    edge(slot(nodes, f, op->a + j), nodes + f->header_result + (unsigned)j);
        }
        return;
    default: break;
    }
    outputs(nodes, f, op, OTHER_ORIGIN);
}

static void propagate(HeaderNode *nodes, size_t count, HeaderNode **work) {
    size_t head = 0, length = 0;
    for (size_t j = 0; j < count; ++j)
        if (nodes[j].origins) {
            work[length++] = nodes + j;
            nodes[j].queued = true;
        }
    while (length) {
        HeaderNode *from = work[head];
        head = (head + 1) % count;
        --length;
        from->queued = false;
        for (HeaderEdge *link = from->forward; link; link = link->forward) {
            HeaderNode *to = link->to;
            uint8_t joined = risc_header_join(to->origins, from->origins);
            if (joined == to->origins) continue;
            to->origins = joined;
            if (to->queued) continue;
            work[(head + length++) % count] = to;
            to->queued = true;
        }
    }
}

void r_prepare_outcome_headers(Risc *e) {
    Program *p = e->program;
    size_t count = 0;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->retained) continue;
        RFunction *f = r_callee(e, i);
        f->header_base = count;
        count += (size_t)native_body(i)->slots;
        f->header_result = count;
        count += (size_t)value_slots(i->result);
    }
    HeaderNode *nodes = allocate(count * sizeof(*nodes));
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->retained) continue;
        RFunction *f = r_callee(e, i);
        for (Instruction *op = f->first; op; op = op->next) observe(e, nodes, f, op);
    }

    HeaderNode **work = allocate(count * sizeof(*work));
    propagate(nodes, count, work);
    bool ungrounded = false;
    for (size_t j = 0; j < count; ++j) {
        HeaderNode *node = nodes + j;
        uint8_t origin = risc_header_ground(node->origins, node->forward || node->needed);
        ungrounded |= origin != node->origins;
        node->origins = origin;
    }
    if (ungrounded) propagate(nodes, count, work);
    size_t length = 0;
    for (size_t j = 0; j < count; ++j)
        if (nodes[j].needed) work[length++] = nodes + j;
    for (size_t j = 0; j < length; ++j)
        for (HeaderEdge *link = work[j]->backward; link; link = link->backward) {
            HeaderNode *from = link->from;
            if (from->needed) continue;
            from->needed = true;
            work[length++] = from;
        }
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->retained) continue;
        RFunction *f = r_callee(e, i);
        int size = native_body(i)->slots;
        f->header_origins = allocate((size_t)size);
        for (int j = 1; j < size; ++j) {
            HeaderNode *node = slot(nodes, f, j);
            f->header_origins[j] = (uint8_t)(node->origins | (node->needed ? HEADER_NEEDED : 0));
        }
    }
}

bool r_outcome_header_proven(RFunction *f, int slot) {
    return f->header_origins && risc_header_proven(f->header_origins[slot]);
}

bool r_outcome_header_needed(RFunction *f, int slot) {
    return f->header_origins && (f->header_origins[slot] & HEADER_NEEDED) != 0;
}
