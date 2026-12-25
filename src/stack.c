#include "compiler.h"
#include "task_layout.h"

typedef struct {
    size_t children, extra;
    unsigned pending;
    bool recursive;
} StackNode;

static bool separate_call(Instruction *op) {
    return worker_boundary(op) || (op && (op->inactive || op->tail == TAIL_LOOP));
}

static bool task_edge(Instruction *op) {
    return op && (op->op == TASK_SPAWN || op->op == TASK_AWAIT || op->op == SCHED_CLOSE);
}

static size_t task_edge_reserve(Instruction *op) {
    return task_stack_reserve(op->op == TASK_SPAWN || op->op == SCHED_CLOSE);
}

static size_t child_cost(Instance *child, Caller via) {
    size_t cost = child->stack_bound;
    if (cost == SIZE_MAX) return cost;
    if (via.op && inline_call(via.op)) cost -= frame_size(child);
    size_t reserve = via.resource ? CLEANUP_RESERVE : 0;
    if (task_edge(via.op)) reserve = task_edge_reserve(via.op);
    return cost > SIZE_MAX - reserve ? SIZE_MAX : cost + reserve;
}

static void mark_cleanup(Program *program, Instance **queue) {
    size_t end = 0;
    for (Instance *i = program->instances; i; i = i->next)
        if (i->needs_cleanup) queue[end++] = i;
    for (size_t j = 0; j < end; ++j) {
        Instance *i = queue[j];
        for (unsigned k = 0; k < i->caller_count; ++k) {
            if (separate_call(i->callers[k].op)) continue;
            Instance *parent = i->callers[k].instance;
            if (parent->needs_cleanup) continue;
            parent->needs_cleanup = true;
            queue[end++] = parent;
        }
    }
}

typedef struct {
    Instance *head, *next;
    size_t peak;
    bool seen;
} Chain;

typedef struct {
    Instance *from;
    unsigned edge;
} Walk;

static bool sibling(Instruction *op) {
    return op && op->tail == TAIL_CALL && !op->inactive;
}

static Chain *tail_chains(Program *program, Instance **order) {
    size_t count = (size_t)program->instance_count;
    Chain *chains = allocate(count * sizeof(Chain));
    Walk *work = allocate(count * sizeof(Walk));
    size_t done = 0;
    for (Instance *i = program->instances; i; i = i->next) {
        if (chains[i->ordinal].seen) continue;
        chains[i->ordinal].seen = true;
        work[0] = (Walk){i, 0};
        unsigned depth = 1;
        while (depth) {
            Walk *step = work + depth - 1;
            Instance *node = step->from;
            if (step->edge == node->caller_count) {
                order[done++] = node;
                --depth;
                continue;
            }
            Caller via = node->callers[step->edge++];
            if (!sibling(via.op) || chains[via.instance->ordinal].seen) continue;
            chains[via.instance->ordinal].seen = true;
            work[depth++] = (Walk){via.instance, 0};
        }
    }
    while (done) {
        Instance *root = order[--done];
        Chain *group = chains + root->ordinal;
        if (group->head) continue;
        group->head = root;
        uint16_t slots = root->tail_slots;
        work[0].from = root;
        unsigned depth = 1;
        while (depth) {
            Instance *node = work[--depth].from;
            for (Instruction *op = node->first; op; op = op->next) {
                if (!sibling(op)) continue;
                Instance *child = op->callee;
                if (slots < child->tail_slots) slots = child->tail_slots;
                Chain *member = chains + child->ordinal;
                if (member->head) continue;
                member->head = root;
                member->next = group->next;
                group->next = child;
                work[depth++].from = child;
            }
        }
        for (Instance *i = root; i; i = chains[i->ordinal].next) {
            i->tail_slots = slots;
            if (i->lowered) i->lowered->body.tail_slots = slots;
        }
    }
    return chains;
}

static Instance *leader(Chain *chains, Instance *i) {
    return chains ? chains[i->ordinal].head : i;
}

static Instance *following(Chain *chains, Instance *i) {
    return chains ? chains[i->ordinal].next : NULL;
}

static size_t combine(size_t frames, size_t children) {
    return frames > SIZE_MAX - children ? SIZE_MAX : frames + children;
}

typedef struct {
    Instance *restriction, *open;
} DatabaseStack;

static Instance *larger_frame(Instance *a, Instance *b) {
    if (!a || (b && frame_size(b) > frame_size(a))) return b;
    return a;
}

static DatabaseStack database_stack(Program *program) {
    DatabaseStack result = {0};
    if (!program->catalogs) return result;
    for (Instance *i = program->instances; i; i = i->next) {
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->inactive) continue;
            if (op->op == DB_RESTRICT) result.restriction = larger_frame(result.restriction, op->callee);
            else if (op->op == DB_PROTECT) result.open = larger_frame(result.open, op->callee);
        }
    }
    result.open = larger_frame(result.open, result.restriction);
    return result;
}

static Instance *database_callback(Instance *i, DatabaseStack callbacks, Token **site) {
    Instance *peak = NULL;
    if (!callbacks.open) return NULL;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->inactive) continue;
        Instance *target = op->op == DB_OPEN ? callbacks.open :
                           op->op == DB_READ || op->op == DB_CAP ? callbacks.restriction : NULL;
        if (target && larger_frame(peak, target) != peak) {
            peak = target;
            if (site) *site = op->token;
        }
    }
    return peak;
}

static void measure(Program *program, Instance **queue) {
    Chain *chains = NULL;
    for (Instance *i = program->instances; i; i = i->next) {
        if (!i->tail_slots) continue;
        chains = tail_chains(program, queue);
        break;
    }
    StackNode *nodes = allocate((size_t)program->instance_count * sizeof(*nodes));
    DatabaseStack callbacks = database_stack(program);
    for (Instance *i = program->instances; i; i = i->next) {
        Instance *callback = database_callback(i, callbacks, NULL);
        if (callback) nodes[i->ordinal].children = frame_size(callback);
        for (unsigned j = 0; j < i->caller_count; ++j) {
            Caller via = i->callers[j];
            if (separate_call(via.op)) continue;
            Instance *parent = leader(chains, via.instance);
            if (sibling(via.op) && parent == leader(chains, i)) continue;
            if (via.instance == i && via.op && i->function->recursion) {
                nodes[i->ordinal].recursive = true;
                if (task_edge(via.op) && nodes[i->ordinal].extra < task_edge_reserve(via.op))
                    nodes[i->ordinal].extra = task_edge_reserve(via.op);
            } else ++nodes[parent->ordinal].pending;
        }
    }
    size_t end = 0;
    for (Instance *i = program->instances; i; i = i->next)
        if (leader(chains, i) == i && !nodes[i->ordinal].pending) queue[end++] = i;
    for (size_t j = 0; j < end; ++j) {
        Instance *head = queue[j];
        size_t peak = chains ? chains[head->ordinal].peak : 0;
        for (Instance *i = head; i; i = following(chains, i)) {
            StackNode node = nodes[i->ordinal];
            unsigned limit = i->function->depth_limit;
            size_t count = node.recursive && limit ? limit : 1;
            size_t frames = (size_t)frame_size(i) * count + node.extra * (count - 1);
            size_t cost = combine(frames, node.children > node.extra ? node.children : node.extra);
            if (peak < cost) peak = cost;
        }
        size_t bound = head->tail_slots ? combine(head->typed_plain_packet ? (head->tail_outcomes ? native_owned_text_tail_bytes(head->tail_slots, (unsigned)__builtin_popcountll(head->tail_text_cells)+2u*(unsigned)__builtin_popcountll(head->tail_list_cells)) : word_tail_bytes(head->tail_slots)) :
                                                   tail_bytes(head->tail_slots), peak) : peak;
        for (Instance *i = head; i; i = following(chains, i)) {
            if (head->tail_slots && i->typed_plain_packet != head->typed_plain_packet)
                fatal("mixed native tail packet component");
            i->stack_bound = bound;
            for (unsigned k = 0; k < i->caller_count; ++k) {
                Caller via = i->callers[k];
                if (via.instance == i || separate_call(via.op)) continue;
                Instance *parent = leader(chains, via.instance);
                if (parent == head) continue;
                if (sibling(via.op)) {
                    Chain *chain = chains + parent->ordinal;
                    if (chain->peak < peak) chain->peak = peak;
                } else {
                    size_t cost = child_cost(i, via);
                    StackNode *caller = nodes + via.instance->ordinal;
                    if (caller->children < cost) caller->children = cost;
                }
                if (!--nodes[parent->ordinal].pending) queue[end++] = parent;
            }
        }
    }
}

static void provision_tasks(Instance *i, size_t limit) {
    for (Instruction *op = i->first; op; op = op->next)
        if (op->op == SCHED_OPEN && op->imm) op->imm = limit;
}

void stack_analysis(Program *program) {
    Instance **queue = allocate((size_t)program->instance_count * sizeof(*queue));
    mark_cleanup(program, queue);
    measure(program, queue);
    size_t task_stack = task_stack_reserve(false);
    for (Instance *i = program->instances; i; i = i->next) {
        Function *f = i->function;
        if (!i->stack_bound) i->stack_bound = SIZE_MAX;
        for (unsigned j = 0; j < i->caller_count; ++j) {
            Caller via = i->callers[j];
            if (via.op && via.op->op == TASK_SPAWN && !via.op->inactive) {
                size_t cost = combine(i->stack_bound, task_stack_reserve(false));
                if (task_stack < cost) task_stack = cost;
            }
        }
        if (i->needs_cleanup && (i->stack_bound > MAX_STACK || (f->stack && f->stack_limit < i->stack_bound)))
            error(f->name, "cannot guarantee enough stack for linear transfers and cleanup");
        if ((i->stack_bound == SIZE_MAX && i->recursive) ||
            (i->stack_bound != SIZE_MAX && i->stack_bound > MAX_STACK) ||
            (f->stack && f->stack_limit < i->stack_bound))
            i->reason_mask |= 1u << P_STACK;
        if (f->recursion && (i->recursive || !f->depth_limit))
            i->reason_mask |= 1u << (f->reason_mask & (1u << E_DEEP) ? E_DEEP : P_DEPTH);
    }
    if (!program->has_tasks) return;
    if (task_stack > MAX_STACK) task_stack = MAX_STACK;
    for (Instance *i = program->instances; i; i = i->next) {
        provision_tasks(i, task_stack);
        if (i->lowered) provision_tasks(native_body(i), task_stack);
    }
}

typedef struct {
    Instance *child;
    Token *site;
    size_t cost;
    bool cleanup, tail;
} Peak;

static Peak *limiting_calls(Program *program) {
    Peak *peaks = allocate((size_t)program->instance_count * sizeof(*peaks));
    DatabaseStack callbacks = database_stack(program);
    for (Instance *i = program->instances; i; i = i->next) {
        Token *site = NULL;
        Instance *callback = database_callback(i, callbacks, &site);
        if (callback) peaks[i->ordinal] = (Peak){callback, site, frame_size(callback), false, false};
    }
    for (Instance *i = program->instances; i; i = i->next) {
        for (unsigned k = 0; k < i->caller_count; ++k) {
            Caller via = i->callers[k];
            if (separate_call(via.op) || (via.instance == i && i->function->recursion)) continue;
            Peak *peak = &peaks[via.instance->ordinal];
            size_t cost = child_cost(i, via);
            if (!cost || cost < peak->cost) continue;
            Token *site = via.resource ? via.resource->name : via.op->token;
            if (cost == peak->cost && peak->site && (!site || peak->site->start <= site->start)) continue;
            *peak = (Peak){i, site, cost, via.resource != NULL, sibling(via.op)};
        }
    }
    return peaks;
}

static void risc_stack(Program *program) {
    if (!program->risc && !program->footprint.direct) risc_executable(program);
    if (program->footprint.direct) {
        puts("Direct entry: frame 0 bytes, peak 0 bytes");
        return;
    }
    for (Instance *i = program->instances; i; i = i->next) {
        if (!i->reachable) continue;
        RiscSize part = program->risc[i->ordinal];
        printf("%s: frame %zu bytes, peak ", i->function->name->text, part.frame);
        if (part.peak == SIZE_MAX) printf("unknown");
        else printf("%zu bytes", part.peak);
        if (part.child)
            printf(", %s %s %s at line %u", part.peak == SIZE_MAX ? "unknown" : "limiting",
                   part.tail ? "tail jump" : "call", part.child->function->name->text, part.site->line);
        putchar('\n');
    }
    printf("Native stack ceiling %u bytes, recovery reserve %u bytes\n", MAX_STACK, STACK_RECOVERY);
}

void stack_report(Program *program) {
    if (program->arch != ARCH_AMD64) {
        risc_stack(program);
        return;
    }
    Peak *peaks = limiting_calls(program);
    for (Instance *i = program->instances; i; i = i->next) {
        Function *f = i->function;
        if (f->test) continue;
        printf("%s: frame %u bytes, peak ", f->name->text, frame_size(i));
        if (i->stack_bound == SIZE_MAX) printf("unknown");
        else printf("%zu bytes", i->stack_bound);
        if (i->accounted_calls) printf(", directly accounted native frame");
        if (i->static_stack) printf(", statically bounded stack guard");
        if (f->stack) printf(", runtime ceiling %u bytes", f->stack_limit);
        if (f->recursion) printf(", depth limit %u", f->depth_limit);
        Peak peak = peaks[i->ordinal];
        if (peak.child) {
            printf(", %s %s %s", peak.cost == SIZE_MAX ? "unknown" : "limiting",
                   peak.cleanup ? "cleanup" : peak.tail ? "tail jump" : "call", peak.child->function->name->text);
            if (peak.site) printf(" at line %u", peak.site->line);
        }
        putchar('\n');
    }
    printf("Native stack ceiling %u bytes, recovery reserve %u bytes\n", MAX_STACK, STACK_RECOVERY);
}
