#include "query_trace.h"
#include "heap_layout.h"

static QueryFact *add_fact(Instance *instance, Token *site, QueryEvent kind, Type type) {
    QueryFact *fact = allocate(sizeof(QueryFact));
    fact->site = site;
    fact->kind = kind;
    fact->type = type;
    fact->next = instance->query_facts;
    instance->query_facts = fact;
    return fact;
}

void query_expression(Program *program, Instance *instance, Node *node, Type type, int slot) {
    if (!program->querying) return;
    QueryFact *fact = add_fact(instance, node->token, Q_EXPRESSION, type);
    fact->expression = node;
    fact->slot = slot;
}

void query_reference(Program *program, Instance *instance, Token *use, Token *declaration, Type type) {
    if (!program->querying) return;
    query_local(instance, use, declaration, type, 0);
}

void query_local(Instance *instance, Token *use, Token *declaration, Type type, uint32_t shape) {
    QueryFact *fact = add_fact(instance, use, Q_REFERENCE, type);
    fact->declaration = declaration;
    fact->shape = shape;
}

void query_database(Instance *instance, Node *expression, Type receiver, Instruction *operation) {
    QueryEvent kind = operation->op == DB_WRITE ? Q_DB_WRITE : Q_DB_READ;
    QueryFact *fact = add_fact(instance, expression->name, kind, receiver);
    fact->expression = expression;
    fact->operation = operation;
}

void query_flow(Program *program, Instance *instance, Instruction *instruction) {
    if (!program->querying) return;
    QueryEvent kind;
    switch (instruction->op) {
    case READ_BINDING: kind = Q_READ; break;
    case WRITE_BINDING: kind = Q_WRITE; break;
    case MUTATE_BINDING: kind = Q_MUTATE; break;
    case MOVE_BINDING: kind = Q_MOVE; break;
    case END_BINDING: kind = Q_END; break;
    default: return;
    }
    QueryFact *fact = add_fact(instance, instruction->token, kind, UNKNOWN);
    fact->flow.from = instruction->a;
    fact->flow.to = instruction->dst;
}

typedef struct {
    Node **nodes;
    unsigned count, capacity, mask, *ids;
} NodeIndex;

static bool collect_nodes(NodeIndex *index, Node *node, unsigned depth) {
    if (depth > MAX_DEPTH * 4) return false;
    for (Node *n = node; n; n = n->next) {
        if (index->count == MAX_TOKENS || !n->token) return false;
        if (index->capacity == index->count) {
            size_t bytes = index->capacity * sizeof(Node *);
            index->capacity = index->capacity ? index->capacity * 2 : 32;
            index->nodes = resize_array(index->nodes, bytes, bytes, index->capacity * sizeof(Node *));
        }
        index->nodes[index->count++] = n;
        Node *fields[] = {n->a, n->b, n->c, n->d, n->bound, n->invariants};
        for (unsigned j = 0; j < sizeof(fields) / sizeof(*fields); ++j)
            if (fields[j] && !collect_nodes(index, fields[j], depth + 1)) return false;
    }
    return true;
}

static unsigned *node_slot(NodeIndex *index, const Node *node) {
    unsigned pos = (unsigned)(((uintptr_t)node >> 4) * 2654435761u) & index->mask;
    while (index->ids[pos] && index->nodes[index->ids[pos] - 1] != node)
        pos = (pos + 1) & index->mask;
    return index->ids + pos;
}

static bool write_site(Buffer *out, const Function *f, const Token *site) {
    uintptr_t begin = (uintptr_t)f->start, at = (uintptr_t)site;
    if (at < begin || at >= (uintptr_t)f->end || (at - begin) % sizeof(Token)) return false;
    put_number(out, (at - begin) / sizeof(Token));
    return true;
}

static Token *read_site(Reader *input, Function *f) {
    return f->start + read_number(input, (size_t)(f->end - f->start - 1));
}

static bool portable_fact(const QueryFact *fact, int slots) {
    if (fact->kind > Q_END) return false;
    if (vector_type(fact->type)) {
        if (fact->kind == Q_REFERENCE) return !fact->shape;
        return fact->kind == Q_EXPRESSION && fact->slot > 0 &&
               fact->slot <= slots - vector_lanes(fact->type);
    }
    if (fact->kind == Q_EXPRESSION || fact->kind == Q_REFERENCE)
        return (fact->kind == Q_REFERENCE ?
                !fact->shape || (fact->shape <= MAX_LENGTH && sequence(fact->type) && !table_type(fact->type)) :
                fact->slot >= 0 && fact->slot < slots) &&
               (table_type(fact->type) ? valid_table_type(fact->type) :
                (fact->type < 256 || ((fact->type & LIST) && list_leaf(fact->type) < 256)) &&
                (fact->type & 31) < UNION_SLOT);
    return fact->flow.from >= 0 && fact->flow.from < slots && fact->flow.to >= 0 && fact->flow.to < slots;
}

bool query_save_trace(Instance *instance, Buffer *out) {
    Function *f = instance->function;
    if (!f->start || !f->end || f->start >= f->end) return false;
    NodeIndex index = {0};
    if (!collect_nodes(&index, f->body, 0) || !index.count) return false;
    unsigned size = 16;
    while (size < 2 * index.count) size *= 2;
    index.mask = size - 1;
    index.ids = allocate(size * sizeof(unsigned));
    for (unsigned i = 0; i < index.count; ++i) *node_slot(&index, index.nodes[i]) = i + 1;
    unsigned count = 0;
    for (QueryFact *fact = instance->query_facts; fact; fact = fact->next)
        if (++count > MAX_TOKENS) return false;
    put_number(out, count);
    for (QueryFact *fact = instance->query_facts; fact; fact = fact->next) {
        if (!portable_fact(fact, instance->slots) || !write_site(out, f, fact->site)) return false;
        put_number(out, fact->kind);
        if (fact->kind == Q_EXPRESSION) {
            unsigned id = *node_slot(&index, fact->expression);
            if (!id || fact->expression->token != fact->site) return false;
            put_number(out, id - 1);
            put_number(out, fact->expression->kind);
            put_number(out, fact->slot);
            put_number(out, fact->type);
        } else if (fact->kind == Q_REFERENCE) {
            if (!write_site(out, f, fact->declaration)) return false;
            put_number(out, fact->type);
            put_number(out, fact->shape);
        } else {
            put_number(out, fact->flow.from);
            put_number(out, fact->flow.to);
        }
        if (out->size > (16u << 20)) return false;
    }
    return true;
}

bool query_restore_trace(Instance *instance, Reader *input, int slots) {
    Function *f = instance->function;
    if (!f->start || !f->end || f->start >= f->end || slots < 1 || slots > MAX_SLOTS) return false;
    unsigned count = (unsigned)read_number(input, MAX_TOKENS);
    if (input->invalid || count > input->left / 4) return false;
    NodeIndex index = {0};
    if (!collect_nodes(&index, f->body, 0) || !index.count) return false;
    QueryFact *facts = allocate(count * sizeof(QueryFact));
    for (unsigned i = 0; i < count; ++i) {
        QueryFact *fact = &facts[i];
        fact->site = read_site(input, f);
        fact->kind = (QueryEvent)read_number(input, Q_END);
        if (fact->kind == Q_EXPRESSION) {
            fact->expression = index.nodes[read_number(input, index.count - 1)];
            Kind kind = (Kind)read_number(input, APPLY);
            if (fact->expression->kind != kind || fact->expression->token != fact->site) return false;
            fact->slot = (int)read_number(input, slots - 1);
            fact->type = (Type)read_number(input, UINT32_MAX);
        } else if (fact->kind == Q_REFERENCE) {
            fact->declaration = read_site(input, f);
            fact->type = (Type)read_number(input, UINT32_MAX);
            fact->shape = (uint32_t)read_number(input, MAX_LENGTH);
        } else {
            fact->flow.from = (int)read_number(input, slots - 1);
            fact->flow.to = (int)read_number(input, slots - 1);
        }
        if (input->invalid || !portable_fact(fact, slots)) return false;
        if (i + 1 < count) fact->next = &facts[i + 1];
    }
    if (!finished(input)) return false;
    instance->query_facts = count ? facts : NULL;
    return true;
}
