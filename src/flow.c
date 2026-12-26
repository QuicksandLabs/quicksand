#include "compiler.h"
#include "members.h"
#include "native_ops.h"
#include "native_pins.h"
#include "proof.h"
#include "parallel_loop.h"
#include "rows.h"
#include "instruction_slots.h"
#include "list_loan.h"
#include "text_call_loan.h"
#include "table_origin_mask.h"
#include "value_owner_pair.h"
#include "sample_layout.h"
#include "trial.h"
#include "context.h"
#include "unit.h"
#include <string.h>

typedef struct {
    int begin, end;
    int next[2];
    uint64_t *in, *arrivals;
} Block;

typedef struct {
    int *queue, count, length;
    unsigned *pending, *seen;
    int *identities, identity;
} Paths;

typedef struct {
    Paths paths;
    uint64_t *late_reads;
    uint64_t safe, slots[];
} Outputs;

typedef struct Incoming Incoming;
typedef struct TextAnchor { int owner; struct TextAnchor *next; } TextAnchor;
typedef struct ListKeep {
    int owner;
    struct ListKeep *next;
} ListKeep;

struct Graph {
    Instruction **code;
    Block *blocks;
    int count, words, *index, *slots, *text_anchors, *array_anchors, *list_indices;
    TextAnchor **extra_text_anchors;
    Outputs *outputs;
    Incoming **table_inputs;
    ListKeep **list_keeps;
    bool addresses, row_addresses;
};

typedef struct Fact {
    int pc, first, second, key;
    struct Fact *chain, *next;
} Fact;

typedef struct {
    Fact *queue, **buckets;
    size_t count;
} Work;

static bool terminator(Instruction *op) {
    return (op->target && op->op != LABEL) || op->op == FINISH ||
           op->op == FAIL || op->op == PROPAGATE;
}

static bool falls_through(Opcode op) {
    return op != JUMP && op != PROPAGATE && op != FINISH && op != FAIL;
}

static void validate(Instance *fn, Instruction *i) {
    int args = 1, results = 1, other = 1, third = 1;
    if (i->op == IF_TAG || i->op == IF_REASON) return;
    if (i->op == PAR_FOR || i->op == PAR_STORE) validate_parallel(fn, i);
    if (!valid_failure_output(i, fn->arguments)) fatal("invalid failure output");
    if (!valid_list_path(i, fn->slots)) fatal("invalid list assignment path");
    if (path_indices(i)) third = (int)path_indices(i);
    else if (row_operation(i)) {
        if (!i->contract || ((i->op == ROW_GET || i->op == ROW_SET) && row_column(i) >= i->contract->count))
            fatal("invalid row operand");
        args = row_slots(i, 1);
        results = row_slots(i, 0);
    } else if (vector_op(i)) {
        if (!vector_type(i->imm & 255)) fatal("invalid vector type");
        results = vector_slots(i, 0);
        args = vector_slots(i, 1);
        if (i->b) other = vector_slots(i, 2);
        if (i->c) third = vector_slots(i, 3);
    } else if (i->op == INVOKE || thread_edge(i)) {
        args = call_inputs(i);
        results = call_outputs(i);
        if (i->op == THREAD_START && i->b) other = 3;
    } else if (i->op == ARRAY_STORAGE) {
        unsigned mode = array_mode(i->imm);
        Type type = stack_type(i);
        if (!i->dst || !sequence(type) || !(i->imm >> 32) || (i->imm >> 32) > MAX_LENGTH ||
            mode > ARRAY_VALUES || (mode == ARRAY_TEXT) != string(type) ||
            (!!i->a != (mode >= ARRAY_COPY)) || (!!i->contract != !!i->pack_layout) ||
            (i->contract && (i->contract->slots != ((RowLayout *)i->pack_layout)->slots ||
                             (mode != ARRAY_ELEMENTS && mode != ARRAY_COPY))))
            fatal("invalid fixed storage");
        if (mode == ARRAY_VALUES) {
            if ((i->imm >> 32) > MAX_ARGS || sequence(element(type)) || i->a <= fn->arguments)
                fatal("invalid fixed literal");
            args = (int)(i->imm >> 32);
        }
    } else if (i->op == STACK_ARGS) {
        args = (int)stack_count(i->imm);
        Type type = instruction_type(i->imm);
        if (!i->dst || !i->a || !args || args > MAX_ARGS || !(type & LIST) ||
            (args < 64 && i->spreads >> args) || (!i->spreads && i->imm >> 32 != (unsigned)args))
            fatal("invalid argument pack");
        if (i->contract && (!i->pack_layout || i->contract->slots != ((RowLayout *)i->pack_layout)->slots))
            fatal("invalid argument layout");
        args = stack_slots(i);
    } else if (i->op == TRIAL) {
        if (!i->trial || (!fn->function->test && !trial_generator(fn->function) && !sim_threads(fn)))
            fatal("invalid test operation");
        if (i->dst) results = 2;
    } else if (i->op == OPEN_NODES || i->op == CLOSE_NODES) {
        if (!i->dst || i->a || i->b || i->imm > 1) fatal("invalid linked node owner");
        results = 1;
    } else if (i->op == NODE_NEW || i->op == POOL_NEW) {
        if (!i->dst || !i->a || !i->imm || i->imm > MAX_HEAP) fatal("invalid linked node allocation");
        args = 1;
    } else if (i->op == ARENA_RESET) {
        if (i->dst || !i->a || i->b) fatal("invalid arena reset");
    } else if (i->op == NODE_READ_VALUE || i->op == NODE_WRITE_VALUE) {
        if (!i->a || (i->op == NODE_READ_VALUE) != !!i->dst || (i->op == NODE_WRITE_VALUE) != !!i->b ||
            i->imm > UINT16_MAX) fatal("invalid managed node field");
    } else if (i->op == NODE_LOAD || i->op == NODE_STORE || i->op == NODE_LINK || i->op == NODE_FREE) {
        if (!i->a || (i->op == NODE_LOAD) != !!i->dst || (i->op == NODE_STORE && !i->b))
            fatal("invalid linked node access");
    } else if (i->op == POINTER_VIEW) {
        if (!i->dst || !i->a || !i->b || i->imm > UINT32_MAX) fatal("invalid projected address");
        results = projected_slots(i->imm);
    } else if (i->op == POINTER_GET || i->op == POINTER_SET) {
        if (!i->dst || !i->a || i->b || i->imm >= MAX_SLOTS) fatal("invalid projected access");
    } else if (i->op == POINTER_EQUAL) {
        if (!i->dst || !i->a || !i->b || i->imm > UINT32_MAX) fatal("invalid pointer comparison");
    } else if (i->op == POINTER_ADDRESS) {
        if (!i->a || !i->dst) fatal("invalid pointer address");
        args = value_slots(i->imm);
    } else if (i->op == POINTER_LOAD || i->op == POINTER_STORE || i->op == POINTER_OFFSET) {
        if (!i->a || i->imm >= MAX_SLOTS || (i->op == POINTER_STORE ? !i->b : !i->dst))
            fatal("invalid pointer access");
    } else if (i->op == COV_SAMPLE) {
        if (!i->projection || !i->a || !i->imm || i->imm > SAMPLE_FIELDS) fatal("invalid observation slots");
        args = (int)i->imm;
    } else if (i->op == VIEW_LIST) {
        args = (int)i->imm;
        if (i->imm > MAX_SLOTS || (args && !i->a)) fatal("invalid view list range");
    } else if (i->op == TEXT_JOIN || i->op == TEXT_FORMAT) {
        args = (int)(i->imm & TEXT_PARTS);
        if (!args || !i->a) fatal("empty text construction");
    } else if (i->op == FAIL && typed_outcome_payload(i)) args = value_slots(typed_outcome_payload(i));
    else if (i->op == CATCH && typed_outcome_payload(i) && i->dst) results = value_slots(typed_outcome_payload(i));
    else if ((i->op == FINISH && i->a) || i->op == KEEP_ALIVE ||
               i->op == BORROW_VIEW || i->op == ACQUIRE) args = value_slots(i->imm);
    else if (i->op == OPEN_VIEW) results = value_slots(i->imm);
    else if (i->op == DB_READ || i->op == DB_OPEN) results = (int)i->imm;
    else if (i->op == DB_WRITE) other = (int)i->imm;
    else if (i->op == VIEW) other = 2;
    if (i->dst < 0 || i->dst > fn->slots - results || i->a < 0 || i->a > fn->slots - args ||
        i->b < 0 || i->b > fn->slots - other || i->c < 0 || i->c > fn->slots - third)
        error(i->token, "internal error, invalid frame range in '%s'", fn->function->name->text);
}

typedef struct {
    Instruction *code[16];
    Block blocks[4];
} GraphScratch;

static Graph graph(Instance *fn, GraphScratch *scratch) {
    Graph g = {0};
    int length = 0;
    for (Instruction *i = fn->first; i; i = i->next) ++length;
    if (scratch && (size_t)length <= sizeof(scratch->code) / sizeof(*scratch->code))
        g.code = scratch->code;
    else g.code = allocate(sizeof(Instruction *) * length);
    int pc = 0;
    for (Instruction *i = fn->first; i; i = i->next) {
        validate(fn, i);
        if (i->op == ATOMIC_ADDRESS && i->c) g.addresses = true;
        if (i->op == POINTER_VIEW && i->contract) g.row_addresses = true;
        if (!pc || i->op == LABEL || terminator(g.code[pc - 1])) ++g.count;
        if (i->op == LABEL) i->target->block = g.count - 1;
        g.code[pc++] = i;
    }
    if (scratch && (size_t)g.count <= sizeof(scratch->blocks) / sizeof(*scratch->blocks)) {
        g.blocks = scratch->blocks;
        memset(g.blocks, 0, sizeof(Block) * g.count);
    } else g.blocks = allocate(sizeof(Block) * g.count);
    pc = 0;
    for (int j = 0; j < g.count; ++j) {
        Block *b = &g.blocks[j];
        b->begin = pc;
        do ++pc; while (pc < length && g.code[pc]->op != LABEL && !terminator(g.code[pc - 1]));
        b->end = pc;
        Instruction *last = g.code[pc - 1];
        b->next[0] = falls_through(last->op) && j + 1 < g.count ? j + 1 : -1;
        b->next[1] = last->target && last->op != LABEL ? last->target->block : -1;
    }
    for (int j = 0; j < g.count; ++j) {
        Instruction *last = g.code[g.blocks[j].end - 1];
        if (!last->target) continue;
        if (last->target->block < 0 || last->target->block >= g.count) fatal("invalid control flow target");
        Instruction *at = g.code[g.blocks[last->target->block].begin];
        if (at->op != LABEL || at->target != last->target) fatal("unbound control flow target");
    }
    return g;
}

typedef struct {
    int active[PIN_COUNT];
    bool seen;
} Pins;

static int *pin_extents(Graph *g, Instance *body) {
    int count = g->blocks[g->count - 1].end;
    int *end = allocate((size_t)(count + 1) * sizeof(int));
    int *open = allocate((size_t)body->slots * sizeof(int));
    body->pin_slots = allocate(PIN_COUNT * sizeof(uint16_t));
    for (int pc = 0; pc < count; ++pc) {
        Instruction *op = g->code[pc];
        if (op->op != PIN && op->op != UNPIN) continue;
        unsigned reg = pin_index(op);
        if (reg >= PIN_COUNT || !pin_type(op->imm & 255) || op->a <= body->arguments)
            error(op->token, "invalid register binding");
        if (op->op == PIN) {
            if (open[op->a]) error(op->token, "overlapping register binding");
            open[op->a] = pc + 1;
            if (body->pin_slots[reg]) continue;
            if (body->slots == MAX_SLOTS) error(op->token, "register binding exceeds the frame limit");
            body->pin_slots[reg] = (uint16_t)body->slots++;
        } else if (!(op->imm & EXPLICIT_RELEASE)) {
            int first = open[op->a];
            if (!first || g->code[first - 1]->imm != op->imm) error(op->token, "unmatched register binding");
            end[first] = pc;
            open[op->a] = 0;
        }
    }
    return end;
}

static void pin_transfer(Graph *g, Instance *body, int pc, Pins *state) {
    Instruction *op = g->code[pc];
    if (op->op == PIN || op->op == UNPIN) {
        unsigned reg = pin_index(op);
        int first = state->active[reg];
        Instruction *active = first ? g->code[first - 1] : NULL;
        if (op->op == PIN) {
            if (active)
                error(op->token, "register %s already pinned at %s:%u", pin_name(op),
                      active->token->source->path, active->token->line);
            state->active[reg] = pc + 1;
        } else {
            if (active && active->a == op->a) state->active[reg] = 0;
            else if (op->imm & EXPLICIT_RELEASE)
                error(op->token, "'%s' has no active register binding", op->token->text);
            if (op->imm & EXPLICIT_RELEASE) {
                op->op = COPY;
                op->imm &= 255;
                op->dst = op->a;
                op->a = body->pin_slots[reg];
            }
        }
        return;
    }
    for (unsigned k = 0; k < PIN_COUNT; ++k) {
        int first = state->active[k];
        if (!first) continue;
        op->pins |= 1u << k;
        if (op->op == IF_TAG || op->op == IF_REASON) continue;
        int old = g->code[first - 1]->a, slot = body->pin_slots[k];
        if (op->dst == old) op->dst = slot;
        if (op->a == old) op->a = slot;
        if (op->b == old) op->b = slot;
        if (op->c == old) op->c = slot;
    }
}

unsigned lower_pins(Instance *body) {
    GraphScratch scratch;
    Graph g = graph(body, &scratch);
    int *end = pin_extents(&g, body);
    Pins *states = allocate((size_t)g.count * sizeof(Pins));
    int *queue = allocate((size_t)g.count * sizeof(int));
    states[0].seen = true;
    queue[0] = 0;
    int count = 1;
    for (int j = 0; j < count; ++j) {
        Block *block = g.blocks + queue[j];
        Pins out = states[queue[j]];
        for (int pc = block->begin; pc < block->end; ++pc)
            pin_transfer(&g, body, pc, &out);
        for (unsigned edge = 0; edge < 2; ++edge) {
            int next = block->next[edge];
            if (next < 0) continue;
            int pc = g.blocks[next].begin;
            Pins incoming = out;
            for (unsigned k = 0; k < PIN_COUNT; ++k) {
                int first = incoming.active[k];
                if (first && (pc < first || pc >= end[first])) incoming.active[k] = 0;
            }
            if (!states[next].seen) {
                states[next] = incoming;
                queue[count++] = next;
            } else if (memcmp(states[next].active, incoming.active, sizeof(incoming.active)))
                error(g.code[pc]->token, "register binding must be released consistently across all incoming paths");
        }
    }
    Instruction **tail = &body->first;
    body->last = NULL;
    unsigned kept = 0;
    while (*tail) {
        Instruction *op = *tail;
        if (op->op == PIN || op->op == UNPIN) *tail = op->next;
        else {
            ++kept;
            body->last = op;
            tail = &op->next;
        }
    }
    return kept;
}

static void mark_paths(Graph *g, bool decisions) {
    bool *visited = allocate((size_t)g->count * sizeof(bool));
    int *queue = allocate((size_t)g->count * sizeof(int));
    int end = 1;
    visited[0] = true;
    queue[0] = 0;
    for (int head = 0; head < end; ++head) {
        Block *b = g->blocks + queue[head];
        Instruction *last = g->code[b->end - 1];
        for (int edge = 0; edge < 2; ++edge) {
            if (decisions && last->direction == (edge ? ONLY_NEXT : ONLY_JUMP)) continue;
            int next = b->next[edge];
            if (next < 0 || visited[next]) continue;
            visited[next] = true;
            queue[end++] = next;
        }
    }
    for (int j = 0; j < g->count; ++j) {
        if (visited[j]) continue;
        Block *b = g->blocks + j;
        Instruction *first = g->code[b->begin];
        if (!decisions && first->op == LABEL && first->imm == GOTO_DIRECT)
            error(first->token, "unreachable label '%s'", first->token->text);
        for (int pc = b->begin; pc < b->end; ++pc) g->code[pc]->inactive = true;
    }
}

void restore_paths(Instance *fn) {
    GraphScratch scratch;
    Graph g = graph(fn, &scratch);
    mark_paths(&g, true);
}

static void initialized_fields(Graph *g, Instance *fn, Record *r) {
    if (!r->count) return;
    int self = fn->arguments + 1;
    uint64_t *outputs = NULL, *written = NULL;
    if (r->tuple) {
        g->outputs = allocate(sizeof(Outputs) + (size_t)r->slots * sizeof(*outputs));
        outputs = g->outputs->slots;
        for (int j = 0; j < r->count; ++j)
            outputs[r->fields[j].offset] = UINT64_C(1) << j;
        for (int j = 0; j < fn->function->count; ++j) {
            if (fn->function->params[j].copy || !large_value(fn->args[j])) continue;
            written = allocate((size_t)g->count * sizeof(uint64_t));
            g->outputs->late_reads = allocate((size_t)self * sizeof(uint64_t));
            break;
        }
    }
    uint64_t inherited = r->base ? field_mask(r->base->count) : 0;
    uint64_t *pending = allocate((size_t)g->count * sizeof(*pending));
    bool *queued = allocate((size_t)g->count * sizeof(*queued));
    int *work = allocate((size_t)g->count * sizeof(*work));
    int size = 1;
    work[0] = 0;
    queued[0] = true;
    pending[0] = field_mask(r->count);
    while (size) {
        int index = work[--size];
        queued[index] = false;
        Block *b = &g->blocks[index];
        uint64_t missing = pending[index];
        uint64_t assigned = written ? written[index] : 0;
        for (int pc = b->begin; (missing || written) && pc < b->end; ++pc) {
            Instruction *op = g->code[pc];
            uint64_t required = 0;
            if (op->op == FINISH && op->a == self) required = missing;
            else if (outputs) {
                if (op->op == WRITE_BINDING && op->dst >= self && op->dst < self + r->slots) {
                    if (written) assigned |= outputs[op->dst - self];
                    missing &= ~outputs[op->dst - self];
                }
                if (op->op == READ_BINDING && op->a >= self && op->a < self + r->slots)
                    required = outputs[op->a - self] & missing;
                if (assigned && op->op == READ_BINDING && op->a && op->a < self) {
                    int slot = op->imm ? (int)(op->imm >> 32) : op->a;
                    int width = op->imm ? (int)(uint32_t)op->imm : 1;
                    if (!op->imm && op->a == 1 && instance_method(fn->function)) width = value_slots(fn->args[0]);
                    if (slot <= 0 || width <= 0 || width > self - slot) fatal("invalid parameter read");
                    for (int k = 0; k < width; ++k) g->outputs->late_reads[slot + k] |= assigned;
                }
            } else if (op->op == MUTATE_BINDING && op->dst == self) {
                if ((op->imm & ~inherited) && (missing & inherited))
                    error(op->token, "initialize base fields before derived fields");
                missing &= ~op->imm;
            } else if (op->op == READ_BINDING && op->a == self) {
                required = op->imm ? op->imm & missing : missing;
            }
            if (required) {
                Token *name = r->fields[__builtin_ctzll(required)].name;
                if (outputs) error(op->token, "named result '%s' may be uninitialized", name->text);
                error(op->token, "field '%s' of %s may be uninitialized", name->text, r->name->text);
            }
        }
        if (!missing && !assigned) continue;
        Instruction *last = g->code[b->end - 1];
        for (int edge = 0; edge < 2; ++edge) {
            int next = b->next[edge];
            if (next < 0 || last->direction == (edge ? ONLY_NEXT : ONLY_JUMP)) continue;
            if (!(missing & ~pending[next]) && !(written && (assigned & ~written[next]))) continue;
            pending[next] |= missing;
            if (written) written[next] |= assigned;
            if (!queued[next]) {
                queued[next] = true;
                work[size++] = next;
            }
        }
    }
}

enum { BUCKETS = 4096, MAX_FACTS = 500000 };

static void pending_key_fact(Work *w, int pc, int first, int second, int element, Token *t) {
    if (!w->buckets) w->buckets = allocate(BUCKETS * sizeof(Fact *));
    unsigned key = ((unsigned)pc * 31 + (unsigned)first * 131 + second + (unsigned)element * 53) % BUCKETS;
    for (Fact *f = w->buckets[key]; f; f = f->chain) {
        if (f->pc == pc && f->first == first && f->second == second && f->key == element) return;
    }
    if (++w->count > MAX_FACTS) error(t, "ownership analysis limit reached, simplify the aliases");
    Fact *f = allocate(sizeof(Fact));
    *f = (Fact){pc, first, second, element, w->buckets[key], w->queue};
    w->queue = w->buckets[key] = f;
}

static void pending_fact(Work *w, int pc, int first, int second, Token *t) {
    pending_key_fact(w, pc, first, second, 0, t);
}

struct Incoming {
    int predecessor;
    Incoming *next;
};

static bool row_result(Instruction *op, int slot) {
    if (!op->dst || slot < op->dst || op->op >= KEEP_ALIVE || row_mutation(op->op) ||
        op->op == DROP || op->op == IF_REASON || op->op == IF_TAG) return false;
    if (op->dst == slot) return true;
    int offset = slot - op->dst;
    if (op->op == INVOKE || thread_edge(op)) return offset < call_outputs(op);
    if (row_operation(op)) return offset < row_slots(op, 0);
    if (op->op == OPEN_VIEW) return offset < value_slots(op->imm);
    if (op->op == DB_READ || op->op == DB_OPEN) return offset < (int)op->imm;
    return false;
}

static void check_row_addresses(Graph *g) {
    Incoming **inputs = allocate((size_t)g->count * sizeof(*inputs));
    Work work = {0};
    for (int j = 0; j < g->count; ++j) {
        Block *block = g->blocks + j;
        for (int k = 0; k < 2; ++k) {
            int target = block->next[k];
            if (target < 0) continue;
            Incoming *link = allocate(sizeof(*link));
            *link = (Incoming){j, inputs[target]};
            inputs[target] = link;
        }
        for (int pc = block->begin; pc < block->end; ++pc) {
            Instruction *op = g->code[pc];
            if (op->op == POINTER_VIEW && op->contract)
                pending_fact(&work, ~j, op->a, pc, op->token);
        }
    }
    unsigned steps = 0;
    while (work.queue) {
        Fact *fact = work.queue;
        work.queue = fact->next;
        bool prefix = fact->pc < 0;
        int index = prefix ? ~fact->pc : fact->pc;
        Block *block = g->blocks + index;
        int slot = fact->first, site = fact->second;
        Token *t = g->code[site]->token;
        int end = prefix ? site : block->end;
        for (int pc = end; pc > block->begin && slot; ) {
            if (++steps > 50000000) error(t, "row layout analysis limit reached, simplify the aliases");
            Instruction *op = g->code[--pc];
            if (!row_result(op, slot)) continue;
            if (op->op == ROW_NEW || ((op->op == ARRAY_STORAGE || op->op == STACK_ARGS) && op->contract)) {
                if (((RowLayout *)row_bytes(op))->block != 1)
                    error(t, "cannot borrow a whole split row, take a pointer to a column or gather a copy");
                slot = 0;
            } else if (op->op == ROW_CLONE || op->op == VIEW || (op->op == COPY && row_record(op->imm))) {
                slot = op->a;
            } else error(t, "cannot prove a contiguous row layout, use an explicit aos binding");
        }
        if (!slot) continue;
        if (!index) error(t, "cannot prove a contiguous row layout, use an explicit aos binding");
        for (Incoming *link = inputs[index]; link; link = link->next)
            pending_fact(&work, link->predecessor, slot, site, t);
    }
}

static void enqueue(Work *w, int pc, int a, int b, Token *t) {
    pending_fact(w, pc, a < b ? a : b, a < b ? b : a, t);
}

enum {
    LIST_OTHER_ALIAS = 1, LIST_REMOVED_OWNER = 2, LIST_REMAINING_OWNER = 4,
    LIST_TEMP_OWNER = 8, LIST_ORIGIN_SCALE = 16
};

static bool list_owned_element_read(Instruction *i) {
    return i->op == GET && i->owned_element_read && !i->c;
}

/* Constant positions are tracked along straight-line control flow,
 * forgetting all facts at a label or after a new definition. Relative
 * positions are deliberately not assumed distinct without a length. */
static void list_loan_indices(Graph *g, Instance *fn) {
    if (g->list_indices) return;
    int length = g->blocks[g->count - 1].end;
    g->list_indices = allocate((size_t)length * sizeof(int));
    int *known = allocate((size_t)fn->slots * sizeof(int));
    unsigned *epoch = allocate((size_t)fn->slots * sizeof(unsigned));
    unsigned generation = 1;
    for (int pc = 0; pc < length; ++pc) {
        Instruction *i = g->code[pc];
        if (i->op == LABEL) ++generation;
        g->list_indices[pc] = -1;
        if (i->inactive) continue;
        if ((list_owned_element_read(i) || i->op == SET || i->op == REMOVE || i->op == INSERT) &&
            !(i->imm & RELATIVE) && !path_indices(i)) {
            int slot = i->op == INSERT ? i->a : i->b;
            if (slot && epoch[slot] == generation) g->list_indices[pc] = known[slot];
        }
        bool constant = i->op == CONSTANT && i->imm <= MAX_LENGTH;
        bool copy = i->op == COPY && integer((Type)i->imm) && i->a && epoch[i->a] == generation;
        int value = constant ? (int)i->imm : copy ? known[i->a] : -1;
        if (i->dst && i->op < KEEP_ALIVE && !row_mutation(i->op) && i->op != DROP &&
            i->op != IF_REASON && i->op != IF_TAG) {
            int outputs = instruction_output_slots(i);
            for (int j = 0; j < outputs && i->dst + j < fn->slots; ++j)
                epoch[i->dst + j] = 0;
        }
        if (i->dst && (constant || copy)) {
            known[i->dst] = value;
            epoch[i->dst] = generation;
        }
    }
}

static bool table_key_read(Instruction *i) {
    Type type = i->imm >> 32;
    return i->op == TABLE_READ && !(i->imm & 1) && string(type) && !text_view_type(type);
}

static bool table_value_read(Instruction *i) {
    Type type = i->imm >> 32;
    return ((i->op == TABLE_READ && (i->imm & 1)) ||
            (i->op == TABLE_GET && !(uint32_t)i->imm)) &&
           owned_type(type) && !text_view_type(type);
}

/* Result-loan summaries are compiler facts, recomputed from the
 * complete IR (including restored bodies) before parallel checking.
 * Each bit names a table argument, not a run-time ownership word. */
static int table_parameter(Instance *fn, int slot) {
    int at = 1;
    for (int j = 0; j < fn->function->count; ++j) {
        if (at == slot && table_type(fn->args[j]) && !fn->function->params[j].copy) return j;
        at += value_slots(fn->args[j]);
    }
    return -1;
}

static int table_parameter_slot(Instance *fn, unsigned parameter) {
    int slot = 1;
    for (unsigned j = 0; j < parameter; ++j) slot += value_slots(fn->args[j]);
    return slot;
}

static void prepare_origin_inputs(Graph *g) {
    if (!g->table_inputs) {
        g->table_inputs = allocate((size_t)g->count * sizeof(*g->table_inputs));
        bool *reached = allocate((size_t)g->count);
        int *queue = allocate((size_t)g->count * sizeof(*queue));
        int count = 1;
        queue[0] = 0;
        reached[0] = true;
        for (int k = 0; k < count; ++k) {
            int j = queue[k];
            Block *b = g->blocks + j;
            Instruction *last = g->code[b->end - 1];
            for (int edge = 0; edge < 2; ++edge) {
                int target = b->next[edge];
                if (target < 0 || reached[target] || last->direction == (edge ? ONLY_NEXT : ONLY_JUMP)) continue;
                reached[target] = true;
                queue[count++] = target;
            }
        }
        for (int j = 0; j < g->count; ++j) {
            if (!reached[j]) continue;
            Block *b = g->blocks + j;
            Instruction *last = g->code[b->end - 1];
            for (int edge = 0; edge < 2; ++edge) {
                int target = b->next[edge];
                if (target < 0 || last->direction == (edge ? ONLY_NEXT : ONLY_JUMP)) continue;
                Incoming *link = allocate(sizeof(*link));
                *link = (Incoming){j, g->table_inputs[target]};
                g->table_inputs[target] = link;
            }
        }
    }
}

/* Prove that every reaching definition of a table alias is a caller
 * parameter. Follow actual typed COPYs, not assignment syntax. An
 * allocation, clone, mutation or unresolved definition prevents this
 * proof. Several possible caller parameters are represented by a union
 * of lifetime requirements, never a run-time origin tag. */
static uint64_t table_parameter_origins(Graph *g, Instance *fn, int pc, int slot) {
    int parameter = table_parameter(fn, slot);
    if (parameter >= 0) return table_origin_bit((unsigned)parameter);
    bool possible = false;
    for (int j = 0; j < fn->function->count; ++j)
        possible |= table_type(fn->args[j]) && !fn->function->params[j].copy;
    if (!possible || slot <= fn->arguments) return 0;
    prepare_origin_inputs(g);
    int low = 0, high = g->count;
    while (low + 1 < high) {
        int middle = low + (high - low) / 2;
        if (g->blocks[middle].begin <= pc) low = middle;
        else high = middle;
    }
    Work work = {0};
    Token *site = g->code[pc]->token;
    pending_fact(&work, low, slot, pc, site);
    uint64_t result = 0;
    size_t steps = 0;
    while (work.queue) {
        Fact *fact = work.queue;
        work.queue = fact->next;
        int block = fact->pc, source = fact->first;
        bool resolved = false;
        for (int before = fact->second; before > g->blocks[block].begin; ) {
            Instruction *i = g->code[--before];
            if (++steps > 200000) return 0;
            if (i->inactive || i->op >= KEEP_ALIVE) continue;
            if ((i->op == TABLE_REMOVE && i->a == source) ||
                (i->op == COPY && i->dst == source && !table_type(i->imm))) return 0;
            if (!row_result(i, source)) continue;
            if (i->op != COPY || !table_type(i->imm) || i->dst != source) return 0;
            source = i->a;
            parameter = table_parameter(fn, source);
            if (parameter >= 0) {
                result = table_origin_join(result, table_origin_bit((unsigned)parameter));
                resolved = true;
                break;
            }
        }
        if (resolved) continue;
        if (!block || !g->table_inputs[block]) return 0;
        for (Incoming *link = g->table_inputs[block]; link; link = link->next)
            pending_fact(&work, link->predecessor, source, g->blocks[link->predecessor].end, site);
    }
    return result;
}

static void seed_table_origin_loan(Graph *g, Instance *fn, int pc, int source, int loan, Work *w) {
    uint64_t origins = table_parameter_origins(g, fn, pc, source);
    // If a local table binding is only an alias of a caller owner,
    // ending/rebinding that alias does not end the caller's lifetime.
    bool alternate = source > fn->arguments && origins;
    pending_fact(w, pc + 1, source * 2 + alternate, loan, g->code[pc]->token);
    if (alternate) while (origins) {
        unsigned parameter = (unsigned)__builtin_ctzll(origins);
        origins &= origins - 1;
        pending_fact(w, pc + 1, table_parameter_slot(fn, parameter) * 2, loan, g->code[pc]->token);
    }
}

static bool copied_table_parameter(Instance *fn, int slot) {
    int at = 1;
    for (int j = 0; j < fn->function->count; ++j) {
        int width = value_slots(fn->args[j]);
        if (slot >= at && slot - at < width) return fn->function->params[j].copy;
        at += width;
    }
    return false;
}

static uint64_t table_call_mask(Instruction *i, bool keys) {
    if (i->op != INVOKE || !i->dst || !i->callee || i->callee->receiver_result ||
        !owned_type(i->callee->result) || i->callee->results != 1) return 0;
    uint64_t mask = 0;
    for (size_t j = 0; j < target_count(i); ++j) {
        Instance *target = target_at(i, j);
        if (target) mask |= keys ? target->table_key_result_loans : target->table_value_result_loans;
    }
    return mask;
}

/* The argument packet is built by typed COPYs immediately before INVOKE.
 * Follow that binding, not the short-lived outgoing packet slot. */
static int table_call_source(Graph *g, int pc, int arg) {
    for (int before = pc - 1; before >= 0; --before) {
        Instruction *i = g->code[before];
        if (i->op == LABEL || terminator(i)) break;
        if (i->dst == arg && i->op == WRITE_BINDING) break;
        if (i->dst == arg && i->op == COPY && table_type(i->imm)) {
            arg = i->a;
            continue;
        }
        if (i->dst == arg && i->op < KEEP_ALIVE) break;
    }
    return arg;
}

static void seed_table_call_loans(Graph *g, Instance *fn, int pc, Work *keys, Work *values,
                                  int first, int second) {
    Instruction *i = g->code[pc];
    uint64_t key_mask = table_call_mask(i, true), value_mask = table_call_mask(i, false);
    if (!(key_mask | value_mask) || i->inactive) return;
    int arg = i->a;
    for (int j = 0; j < i->callee->function->count; ++j) {
        uint64_t bit = table_origin_bit((unsigned)j);
        if ((key_mask | value_mask) & bit) {
            int source = table_call_source(g, pc, arg);
            if (!first) {
                if (key_mask & bit) seed_table_origin_loan(g, fn, pc, source, i->dst, keys);
                if (value_mask & bit) seed_table_origin_loan(g, fn, pc, source, i->dst, values);
            } else {
                if (source != first && source != second) goto next;
                int origin = (source == first ? second : first) * 2 + 1;
                if (key_mask & bit) pending_fact(keys, pc + 1, origin, i->dst, i->token);
                if (value_mask & bit) pending_fact(values, pc + 1, origin, i->dst, i->token);
            }
        }
    next:
        arg += value_slots(i->callee->args[j]);
    }
}

static uint64_t table_return_summary(Graph *g, Instance *fn, bool keys) {
    Work loans = {0};
    int length = g->blocks[g->count - 1].end;
    for (int pc = 0; pc < length; ++pc) {
        Instruction *i = g->code[pc];
        if (i->inactive) continue;
        if (keys ? table_key_read(i) : table_value_read(i)) {
            uint64_t origins = table_parameter_origins(g, fn, pc, i->a);
            while (origins) {
                int parameter = __builtin_ctzll(origins);
                origins &= origins - 1;
                pending_fact(&loans, pc + 1, parameter + 1, i->dst, i->token);
            }
        }
        uint64_t mask = table_call_mask(i, keys);
        if (!mask) continue;
        int arg = i->a;
        for (int j = 0; j < i->callee->function->count; ++j) {
            if (table_origin_has(mask, (unsigned)j)) {
                uint64_t origins = table_parameter_origins(g, fn, pc, table_call_source(g, pc, arg));
                while (origins) {
                    int parameter = __builtin_ctzll(origins);
                    origins &= origins - 1;
                    pending_fact(&loans, pc + 1, parameter + 1, i->dst, i->token);
                }
            }
            arg += value_slots(i->callee->args[j]);
        }
    }
    uint64_t result = 0;
    size_t steps = 0;
    while (loans.queue) {
        Fact *f = loans.queue;
        loans.queue = f->next;
        int parameter = f->first, loan = f->second;
        for (int pc = f->pc; pc < length; ++pc) {
            Instruction *i = g->code[pc];
            if (++steps > 50000000) error(i->token, "table result lifetime analysis limit reached");
            if (i->inactive) continue;
            if (i->op == FINISH && i->a == loan)
                result = table_origin_join(result, table_origin_bit((unsigned)(parameter - 1)));
            if (i->op == COPY && i->a == loan && i->dst != loan && owned_type(i->imm))
                pending_fact(&loans, pc + 1, parameter, i->dst, i->token);
            if (i->dst == loan &&
                ((i->op == COPY && i->a != loan) || i->op == END_BINDING ||
                 i->op == TABLE_READ || i->op == TABLE_GET || i->op == TEXT || i->op == TEXT16 ||
                 i->op == CLONE || i->op == NEW_LIST || i->op == TABLE_NEW || i->op == INVOKE)) break;
            if (i->target && i->op != LABEL && i->direction != ONLY_NEXT)
                pending_fact(&loans, g->blocks[i->target->block].begin, parameter, loan, i->token);
            if (!falls_through(i->op) || i->direction == ONLY_JUMP) break;
        }
    }
    return result;
}

void infer_table_result_loans(Program *program) {
    typedef struct SummaryBody {
        Instance *fn;
        Graph graph;
        struct SummaryBody *next;
    } SummaryBody;
    SummaryBody *bodies = NULL;
    for (Instance *fn = program->instances; fn; fn = fn->next) {
        fn->table_key_result_loans = fn->table_value_result_loans = 0;
        if (!fn->first || fn->results != 1 || !owned_type(fn->result) || fn->receiver_result) continue;
        bool tables = false;
        for (int j = 0; j < fn->function->count; ++j)
            tables |= table_type(fn->args[j]) && !fn->function->params[j].copy;
        if (!tables) continue;
        SummaryBody *body = allocate(sizeof(*body));
        *body = (SummaryBody){fn, graph(fn, NULL), bodies};
        bodies = body;
    }
    bool changed;
    unsigned rounds = 0;
    do {
        changed = false;
        for (SummaryBody *body = bodies; body; body = body->next) {
            Instance *fn = body->fn;
            uint64_t keys = table_origin_join(fn->table_key_result_loans, table_return_summary(&body->graph, fn, true));
            uint64_t values = table_origin_join(fn->table_value_result_loans, table_return_summary(&body->graph, fn, false));
            changed |= keys != fn->table_key_result_loans || values != fn->table_value_result_loans;
            fn->table_key_result_loans = keys;
            fn->table_value_result_loans = values;
        }
        if (++rounds > MAX_DEPTH && changed)
            error(bodies->fn->function->name, "table result lifetime inference limit reached");
    } while (changed);
}

/* A call with an independent scalar, plain product or void result that edits an owning
 * dynamic list needs an owner, not a shared read-only borrow. Unlike
 * x=f(x), it cannot write the
 * changed value into a caller result. A live original must be copied
 * explicitly (either in the argument or in the parameter declaration).
 * These summaries are derived from checked instructions, including
 * restored bodies, and carry no run-time ownership metadata. */
typedef struct {
    Instance *fn;
    Graph graph;
    uint64_t writes;
} ValueOwnerBody;

typedef struct {
    ValueOwnerBody **entries;
    size_t mask;
} ValueOwnerSummaries;

typedef struct ValueOwnerLabel {
    Label *label;
    int block;
    struct ValueOwnerLabel *next;
} ValueOwnerLabel;

/* A transient post-flow graph has different block numbers after the
 * earlier flow pass inserted drops and removed binding markers. Do
 * not overwrite the labels required by saved resource/result graphs. */
static Graph value_owner_graph(Instance *fn, ValueOwnerLabel **saved) {
    for (Instruction *op = fn->first; op; op = op->next)
        if (op->op == LABEL) {
            ValueOwnerLabel *entry = allocate(sizeof(*entry));
            *entry = (ValueOwnerLabel){op->target, op->target->block, *saved};
            *saved = entry;
        }
    return graph(fn, NULL);
}

/* Ordinals need not be assigned yet, and can change during outcome
 * layout. Use the actual instance identity for this transient pass. */
static ValueOwnerBody **value_owner_entry(ValueOwnerSummaries *summaries, Instance *fn) {
    size_t at = ((uintptr_t)fn >> 4) & summaries->mask;
    while (summaries->entries[at] && summaries->entries[at]->fn != fn)
        at = (at + 1) & summaries->mask;
    return summaries->entries + at;
}

static ValueOwnerBody *value_owner_summary(ValueOwnerSummaries *summaries, Instance *fn) {
    return fn ? *value_owner_entry(summaries, fn) : NULL;
}

/* A closed product of independent scalars cannot carry the mutated
 * collection owner back in a result slot either. Do not classify borrowed
 * views, closures, resources, or products containing an owner this way. */
static bool independent_owner_result_type(Type type) {
    Type result = unit_storage(type);
    if (result == VOID || integer(result) || floating(result) || unqualified(result) == BOOL)
        return true;
    Record *r = record(type);
    if (!r || !r->count || !(r->tuple || r->plain || r->dataclass) || r->tag_type ||
        r->view_of || r->worker || r->task || r->capability || r->callable || r->pool ||
        r->destroyers || r->constrained || r->invariants || r->dynamic) return false;
    for (int j = 0; j < r->count; ++j)
        if (r->fields[j].shape || !independent_owner_result_type(r->fields[j].type)) return false;
    return true;
}

static bool independent_owner_call_result(Instance *fn) {
    return independent_owner_result_type(fn->result);
}

static bool dynamic_owner_parameter(Instance *fn, unsigned j) {
    Type type = fn->args[j];
    Param param = fn->function->params[j];
    return j < 64 && (type & LIST) && !pointer_type(type) && !table_type(type) &&
           !param.shape && !param.copy && !param.reference && !param.captured &&
           !param.rest && !(fn->function->receiver && j == 0);
}

static int dynamic_owner_parameter_at(Instance *fn, int slot) {
    int base = 1;
    for (int j = 0; j < fn->function->count; ++j) {
        if (base == slot && dynamic_owner_parameter(fn, (unsigned)j)) return j;
        base += value_slots(fn->args[j]);
    }
    return -1;
}

static int list_owner_mutation(Instruction *op) {
    if (!(instruction_type(op->imm) & LIST)) return 0;
    switch (op->op) {
    case APPEND: case SET: case EXTEND: case INSERT: case REVERSE: case SORT: case PAR_UNIQUE:
        return op->dst;
    case POP: case REMOVE: return op->a;
    case PAR_FOR: case PAR_STORE: return op->dst;
    default: return 0;
    }
}

static bool value_defines(Instruction *op, int slot) {
    if (op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE ||
        op->op == DROP || list_owner_mutation(op) == slot || !op->dst) return false;
    return slot >= op->dst && slot - op->dst < instruction_output_slots(op);
}

static bool list_owner_copy(Instruction *op, int slot) {
    return op->op == COPY && op->dst == slot && op->a && !op->b && !op->c &&
           ((Type)op->imm & LIST) && !pointer_type((Type)op->imm) && !table_type((Type)op->imm);
}

static int value_block(Graph *g, int pc) {
    int low = 0, high = g->count;
    while (low + 1 < high) {
        int middle = low + (high - low) / 2;
        if (g->blocks[middle].begin <= pc) low = middle;
        else high = middle;
    }
    return low;
}

/* Resolve possible reaching formal owners, stopping at new values,
 * explicit copies and replaced bindings. Content mutations preserve
 * the logical owner even if the allocation has to grow. */
static uint64_t value_owner_origins(Graph *g, Instance *fn, int pc, int slot) {
    prepare_origin_inputs(g);
    Work work = {0};
    Token *site = g->code[pc]->token;
    pending_fact(&work, value_block(g, pc), slot, pc, site);
    uint64_t origins = 0;
    size_t steps = 0;
    while (work.queue) {
        Fact *f = work.queue;
        work.queue = f->next;
        int block = f->pc, source = f->first;
        bool killed = false;
        for (int before = f->second; before > g->blocks[block].begin;) {
            Instruction *op = g->code[--before];
            if (++steps > 200000) error(site, "value owner write analysis limit reached, simplify the aliases");
            if (op->inactive) continue;
            if (op->op == DROP && op->dst == source) { killed = true; break; }
            if (!value_defines(op, source)) continue;
            if (!list_owner_copy(op, source)) { killed = true; break; }
            source = op->a;
        }
        if (killed) continue;
        if (!block) {
            int parameter = dynamic_owner_parameter_at(fn, source);
            if (parameter >= 0) origins |= table_origin_bit((unsigned)parameter);
        }
        for (Incoming *link = g->table_inputs[block]; link; link = link->next)
            pending_fact(&work, link->predecessor, source, g->blocks[link->predecessor].end, site);
    }
    return origins;
}

static bool owner_launch(Instruction *op) {
    return op->op == THREAD_START || op->op == TASK_SPAWN;
}

static bool owner_call(Instruction *op) {
    return !op->dispatch && (op->op == INVOKE || owner_launch(op));
}

static uint64_t value_owner_writes(ValueOwnerBody *body, ValueOwnerSummaries *summaries) {
    Instance *fn = body->fn;
    Graph *g = &body->graph;
    int length = g->blocks[g->count-1].end;
    uint64_t result = body->writes;
    for (int pc = 0; pc < length; ++pc) {
        Instruction *op = g->code[pc];
        if (op->inactive) continue;
        int mutated = list_owner_mutation(op);
        if (mutated) result |= value_owner_origins(g, fn, pc, mutated);
        ValueOwnerBody *callee = owner_call(op) ?
                                 value_owner_summary(summaries, op->callee) : NULL;
        if (!callee) continue;
        uint64_t writes = callee->writes;
        while (writes) {
            unsigned j = (unsigned)__builtin_ctzll(writes);
            writes &= writes - 1;
            int source = op->a + table_parameter_slot(op->callee, j) - 1;
            result |= value_owner_origins(g, fn, pc, source);
        }
    }
    return result;
}

static bool value_owner_used(Instruction *op, int slot) {
    if (op->op == DROP || op->op == IF_TAG || op->op == IF_REASON || op->op >= KEEP_ALIVE) return false;
    int bn = op->op == VIEW ? 2 : op->op == DB_WRITE ? (int)op->imm :
             op->op == THREAD_START ? 3 : op->b && vector_op(op) ? vector_slots(op, 2) : 1;
    int cn = path_indices(op) ? (int)path_indices(op) : op->c && vector_op(op) ? vector_slots(op, 3) : 1;
    return list_owner_mutation(op) == slot ||
           (op->a && slot >= op->a && slot - op->a < instruction_input_slots(op)) ||
           (op->b && slot >= op->b && slot - op->b < bn) ||
           (op->c && slot >= op->c && slot - op->c < cn);
}

static void owner_enqueue(int pc, int length, bool *seen, int *queue, int *end) {
    if (pc < 0 || pc >= length || seen[pc]) return;
    seen[pc] = true;
    queue[(*end)++] = pc;
}

static void owner_successors(Graph *g, int pc, int length, bool *seen, int *queue, int *end) {
    Instruction *op = g->code[pc];
    if (op->inactive || (falls_through(op->op) && op->direction != ONLY_JUMP))
        owner_enqueue(pc + 1, length, seen, queue, end);
    if (!op->inactive && op->target && op->op != LABEL && op->direction != ONLY_NEXT)
        owner_enqueue(g->blocks[op->target->block].begin, length, seen, queue, end);
}

/* Check use of the exact binding, not a later reinitialization of the
 * same slot. Include every continuation, including handled failures. */
static bool owner_used_after(Graph *g, int call, int slot, bool *seen, int *queue, bool success_only) {
    int length = g->blocks[g->count-1].end;
    memset(seen, 0, (size_t)length);
    int end = 0;
    if (success_only) {
        Instruction *op = g->code[call];
        if (falls_through(op->op) && op->direction != ONLY_JUMP)
            owner_enqueue(call + 1, length, seen, queue, &end);
    } else owner_successors(g, call, length, seen, queue, &end);
    for (int j = 0; j < end; ++j) {
        int pc = queue[j];
        Instruction *op = g->code[pc];
        if (!op->inactive) {
            if (value_owner_used(op, slot)) return true;
            if ((op->op == DROP && op->dst == slot) || value_defines(op, slot)) continue;
        }
        owner_successors(g, pc, length, seen, queue, &end);
    }
    return false;
}

static Paths new_paths(Graph *g);
static void follow(Paths *paths, int pc, unsigned outcomes);
static unsigned advance(Graph *g, Paths *paths, int pc, unsigned state, bool pending);

static bool owner_used_after_launch(Graph *g, int launch, int slot, Paths *paths) {
    memset(paths->seen, 0, (size_t)paths->length * sizeof(*paths->seen));
    memset(paths->pending, 0, (size_t)paths->length * sizeof(*paths->pending));
    paths->count = 0;
    Instruction *start = g->code[launch];
    if (start->direction != ONLY_JUMP) follow(paths, launch + 1, 1);
    while (paths->count) {
        int pc = paths->queue[--paths->count];
        unsigned state = paths->pending[pc];
        paths->pending[pc] = 0;
        Instruction *op = g->code[pc];
        if (!op->inactive) {
            if (value_owner_used(op, slot)) return true;
            if ((op->op == DROP && op->dst == slot) || value_defines(op, slot)) continue;
            advance(g, paths, pc, state, false);
        } else follow(paths, pc + 1, state);
    }
    return false;
}

/* At joins, walk the two aliases backwards along the same predecessor
 * edges. Following independent sets of origins could conflate two
 * mutually exclusive aliases. A clone, snapshot, redefinition or
 * drop ends that pair's provenance on the particular path. */
static bool owner_pairs_overlap(Graph *g, Work *work, Token *site) {
    if (!work->queue) return false;
    prepare_origin_inputs(g);
    size_t steps = 0;
    while (work->queue) {
        Fact *f = work->queue;
        work->queue = f->next;
        int block = f->pc, a = f->first, b = f->second;
        bool killed = false;
        if (a == b) return true;
        for (int before = f->key; before > g->blocks[block].begin;) {
            Instruction *op = g->code[--before];
            if (++steps > 200000) error(site, "value owner alias analysis limit reached, use copy(argument)");
            if (op->inactive) continue;
            bool drop = op->op == DROP;
            bool left = value_defines(op, a) || (drop && op->dst == a);
            bool right = value_defines(op, b) || (drop && op->dst == b);
            OwnerPairStep step = value_owner_pair_step(&a, &b, left, right,
                list_owner_copy(op, a), list_owner_copy(op, b), op->a);
            if (step == OWNER_PAIR_KILLED) { killed = true; break; }
            if (step == OWNER_PAIR_SAME) return true;
        }
        if (!killed)
            for (Incoming *link = g->table_inputs[block]; link; link = link->next)
                pending_key_fact(work, link->predecessor, a, b, g->blocks[link->predecessor].end, site);
    }
    return false;
}

/* Argument lowering preserves evaluation order with intermediate COPYs.
 * Reconstruct single-block owner generations, including sibling aliases,
 * neither following explicit CLONEs nor conflating a reinitialized slot
 * with the old value. Across joins, check paired reaching definitions.
 * A later read of any surviving alias prohibits moving the original. */
static bool persistent_owner_binding(Graph *g, Instance *fn, int pc, int slot);

static bool live_owner_alias_after(Graph *g, Instance *fn, int call, int packet,
                                   bool success_only, bool persistent_only) {
    size_t *origin = allocate((size_t)fn->slots * sizeof(*origin));
    size_t next = (size_t)fn->slots;
    for (int j = 1; j < fn->slots; ++j) origin[j] = (size_t)j;
    int begin = g->blocks[value_block(g, call)].begin;
    for (int pc = begin; pc < call; ++pc) {
        Instruction *op = g->code[pc];
        if (op->inactive || !op->dst || op->dst >= fn->slots) continue;
        if (op->op == DROP) {
            origin[op->dst] = 0;
            continue;
        }
        if (list_owner_copy(op, op->dst)) {
            origin[op->dst] = origin[op->a];
            continue;
        }
        for (int j = op->dst; j < fn->slots && j - op->dst < instruction_output_slots(op); ++j)
            if (value_defines(op, j)) origin[j] = next++;
    }
    size_t owner = origin[packet];
    if (!owner) return false;
    int length = g->blocks[g->count-1].end;
    bool *seen = allocate((size_t)length);
    int *queue = allocate((size_t)length * sizeof(*queue));
    bool *copies = allocate((size_t)fn->slots);
    Paths launch_paths = {0};
    if (owner_launch(g->code[call])) launch_paths = new_paths(g);
    for (int pc = 0; pc < length; ++pc) {
        Instruction *op = g->code[pc];
        if (op->inactive || !list_owner_copy(op, op->dst)) continue;
        copies[op->a] = copies[op->dst] = true;
    }
    Work pairs = {0};
    int block = value_block(g, call);
    for (int j = 1; j < fn->slots; ++j) {
        bool immediate = origin[j] == owner;
        if ((!immediate && (!block || !copies[j])) || j == packet) continue;
        bool used = launch_paths.length ? owner_used_after_launch(g, call, j, &launch_paths) :
                    owner_used_after(g, call, j, seen, queue, success_only);
        if (!used) continue;
        if (persistent_only && !persistent_owner_binding(g, fn, call, j)) continue;
        if (immediate) return true;
        pending_key_fact(&pairs, block, packet, j, call, g->code[call]->token);
    }
    return owner_pairs_overlap(g, &pairs, g->code[call]->token);
}

/* Fixed arrays have value-copy semantics even when the legacy backend
 * temporarily represents them with an owner descriptor. Prove that a
 * mutated binding is a dynamic collection on every reaching path
 * before applying the owning-collection assignment rule. */
static bool dynamic_list_formal(Instance *fn, int slot) {
    int base = 1;
    for (int j = 0; j < fn->function->count; ++j) {
        Param parameter = fn->function->params[j];
        Type type = fn->args[j];
        if (base == slot && (type & LIST) && !pointer_type(type) && !table_type(type) &&
            !parameter.shape && !parameter.rest && !parameter.reference) return true;
        base += value_slots(type);
    }
    return false;
}

/* A compiler-created evaluation snapshot may retain the earlier
 * value for the remainder of an expression, an old() contract, or a
 * stored iterator. Those are independent semantic values, not a
 * source-level owning assignment. Only persistent named/field COPY
 * bindings (and ordinary formals) participate in this alias error. */
static bool persistent_owner_binding(Graph *g, Instance *fn, int pc, int slot) {
    prepare_origin_inputs(g);
    Work work = {0};
    Token *site = g->code[pc]->token;
    pending_fact(&work, value_block(g, pc), slot, pc, site);
    bool known = false;
    size_t steps = 0;
    while (work.queue) {
        Fact *f = work.queue;
        work.queue = f->next;
        int block = f->pc, source = f->first;
        bool resolved = false;
        for (int before = f->second; before > g->blocks[block].begin;) {
            Instruction *op = g->code[--before];
            if (++steps > 200000) return false;
            if (op->inactive) continue;
            if (op->op == DROP && op->dst == source) return false;
            if (!value_defines(op, source)) continue;
            if (list_owner_copy(op, source) && op->persistent_owner_copy) {
                known = resolved = true;
                break;
            }
            return false;
        }
        if (resolved) continue;
        if (!block) {
            if (!dynamic_list_formal(fn, source)) return false;
            known = true;
        } else if (!g->table_inputs[block]) return false;
        for (Incoming *link = g->table_inputs[block]; link; link = link->next)
            pending_fact(&work, link->predecessor, source, g->blocks[link->predecessor].end, site);
    }
    return known;
}

static bool dynamic_owner_generation(Graph *g, Instance *fn, int pc, int slot) {
    prepare_origin_inputs(g);
    Work work = {0};
    Token *site = g->code[pc]->token;
    pending_fact(&work, value_block(g, pc), slot, pc, site);
    bool known = false;
    size_t steps = 0;
    while (work.queue) {
        Fact *f = work.queue;
        work.queue = f->next;
        int block = f->pc, source = f->first;
        bool resolved = false;
        for (int before = f->second; before > g->blocks[block].begin;) {
            Instruction *op = g->code[--before];
            if (++steps > 200000) return false;
            if (op->inactive) continue;
            if (op->op == DROP && op->dst == source) return false;
            if (!value_defines(op, source)) continue;
            if (op->dst == source && (op->op == NEW_LIST || op->op == VIEW) &&
                (instruction_type(op->imm) & LIST) && !table_type(instruction_type(op->imm))) {
                known = resolved = true;
                break;
            }
            if (list_owner_copy(op, source) || (op->op == CLONE && op->dst == source &&
                ((Type)op->imm & LIST) && !table_type((Type)op->imm))) {
                source = op->a;
                continue;
            }
            return false;
        }
        if (resolved) continue;
        if (!block) {
            if (!dynamic_list_formal(fn, source)) return false;
            known = true;
        } else if (!g->table_inputs[block]) return false;
        for (Incoming *link = g->table_inputs[block]; link; link = link->next)
            pending_fact(&work, link->predecessor, source, g->blocks[link->predecessor].end, site);
    }
    return known;
}

static int explicit_collection_mutation(Instruction *op) {
    if (op->op == PAR_FOR || op->op == PAR_STORE || op->op == PAR_UNIQUE) return 0;
    return list_owner_mutation(op);
}

/* Flattened record fields can have owning handles even though no
 * source-level binding event was emitted for the implicit field COPY.
 * Apply the same assignment rule to the actual owner generations,
 * before selecting any physical layout. No implicit copy-on-write
 * is introduced for these fields. */
static void check_dynamic_owner_alias_mutations(Program *program) {
    for (Instance *fn = program->instances; fn; fn = fn->next) {
        if (!fn->first || fn->function->parallel || fn->function->captures) continue;
        bool copies = false, writes = false;
        for (Instruction *op = fn->first; op; op = op->next) {
            if (op->inactive) continue;
            copies |= op->persistent_owner_copy && list_owner_copy(op, op->dst) && op->dst != op->a;
            writes |= explicit_collection_mutation(op) != 0;
        }
        if (!copies || !writes) continue;
        bool *copy_slots = allocate((size_t)fn->slots);
        for (Instruction *op = fn->first; op; op = op->next)
            if (!op->inactive && list_owner_copy(op, op->dst) && op->dst != op->a)
                copy_slots[op->a] = copy_slots[op->dst] = true;
        ValueOwnerLabel *saved = NULL;
        Graph body = value_owner_graph(fn, &saved);
        int length = body.blocks[body.count-1].end;
        bool prior_copy = false;
        for (int pc = 0; pc < length; ++pc) {
            Instruction *op = body.code[pc];
            if (op->inactive) continue;
            prior_copy |= list_owner_copy(op, op->dst) && op->dst != op->a;
            int slot = explicit_collection_mutation(op);
            if (!slot || !copy_slots[slot] || (!prior_copy && body.count == 1)) continue;
            if (persistent_owner_binding(&body, fn, pc, slot) &&
                live_owner_alias_after(&body, fn, pc, slot, true, true) &&
                dynamic_owner_generation(&body, fn, pc, slot))
                error(op->token, "cannot mutate a dynamic collection while an owning alias is still used; use copy(...) before modifying an alias");
        }
        for (ValueOwnerLabel *entry = saved; entry; entry = entry->next)
            entry->label->block = entry->block;
    }
}

void check_mutating_value_calls(Program *program) {
    check_dynamic_owner_alias_mutations(program);
    /* First compute the mutation summary for closed ordinary independent-result
     * functions, including direct forwarding and recursion. Other
     * result/call shapes retain their existing checker until their
     * result-slot and alias proofs are complete. */
    size_t count = 0, capacity = 16;
    for (Instance *fn = program->instances; fn; fn = fn->next) ++count;
    while (capacity < 2 * (count + 1)) capacity *= 2;
    ValueOwnerSummaries summaries = {allocate(capacity * sizeof(ValueOwnerBody *)), capacity - 1};
    ValueOwnerLabel *saved = NULL;
    bool any = false;
    for (Instance *fn = program->instances; fn; fn = fn->next) {
        if (!fn->first || !independent_owner_call_result(fn) || fn->receiver_result ||
            fn->function->receiver || fn->function->captures || fn->function->parallel) continue;
        bool candidates = false;
        for (int j = 0; j < fn->function->count; ++j)
            candidates |= dynamic_owner_parameter(fn, (unsigned)j);
        if (!candidates) continue;
        bool mutating = false;
        for (Instruction *op = fn->first; op; op = op->next)
            if (list_owner_mutation(op) || (owner_call(op) && op->callee && independent_owner_call_result(op->callee))) { mutating = true; break; }
        if (!mutating) continue;
        ValueOwnerBody *body = allocate(sizeof(*body));
        *body = (ValueOwnerBody){fn, value_owner_graph(fn, &saved), 0};
        *value_owner_entry(&summaries, fn) = body;
        any = true;
    }
    if (!any) return;
    bool changed;
    do {
        changed = false;
        for (Instance *fn = program->instances; fn; fn = fn->next) {
            ValueOwnerBody *body = value_owner_summary(&summaries, fn);
            if (!body) continue;
            uint64_t writes = value_owner_writes(body, &summaries);
            changed |= writes != body->writes;
            body->writes = writes;
        }
    } while (changed);
    for (Instance *fn = program->instances; fn; fn = fn->next) {
        bool calls = false;
        for (Instruction *op = fn->first; op; op = op->next) {
            ValueOwnerBody *callee = owner_call(op) ?
                                     value_owner_summary(&summaries, op->callee) : NULL;
            if (callee && callee->writes) { calls = true; break; }
        }
        if (!calls) continue;
        Graph graph_body = value_owner_graph(fn, &saved);
        Graph *g = &graph_body;
        int length = g->blocks[g->count-1].end;
        for (int pc = 0; pc < length; ++pc) {
            Instruction *op = g->code[pc];
            ValueOwnerBody *callee = !op->inactive && owner_call(op) ?
                                     value_owner_summary(&summaries, op->callee) : NULL;
            if (!callee) continue;
            uint64_t writes = callee->writes;
            while (writes) {
                unsigned j = (unsigned)__builtin_ctzll(writes);
                writes &= writes - 1;
                int packet = op->a + table_parameter_slot(op->callee, j) - 1;
                if (live_owner_alias_after(g, fn, pc, packet, owner_launch(op), false))
                    error(op->token, "mutating value parameter '%s' of '%s' requires copy(argument) when the original owner is still used",
                          op->callee->function->params[j].name->text, op->callee->function->name->text);
            }
        }
    }
    for (ValueOwnerLabel *entry = saved; entry; entry = entry->next)
        entry->label->block = entry->block;
}

static void ownership(Graph *g, Instance *fn, Work *key_loans, Work *value_loans, Work *list_loans) {
    Work w = {0};
    int length = g->blocks[g->count - 1].end;
    for (int pc = 0; pc < length; ++pc) {
        Instruction *i = g->code[pc];
        if (i->op == WRITE_BINDING && i->a && i->a != i->dst)
            enqueue(&w, pc + 1, i->dst, i->a, i->token);
        if (i->op == MOVE_BINDING && i->imm != LINK_HEAD)
            enqueue(&w, pc + 1, i->dst, i->dst, i->token);
        if (!i->inactive) {
            Work *loans = table_key_read(i) ? key_loans : table_value_read(i) ? value_loans : NULL;
            if (loans) seed_table_origin_loan(g, fn, pc, i->a, i->dst, loans);
            if (list_owned_element_read(i)) {
                list_loan_indices(g, fn);
                pending_key_fact(list_loans, pc + 1, i->a * LIST_ORIGIN_SCALE, i->dst, g->list_indices[pc], i->token);
            }
            if (i->op == INVOKE) seed_table_call_loans(g, fn, pc, key_loans, value_loans, 0, 0);
        }
    }
    size_t steps = 0;
    while (w.queue) {
        Fact *f = w.queue;
        w.queue = f->next;
        int a = f->first, b = f->second;
        for (int pc = f->pc; pc < length; ++pc) {
            Instruction *i = g->code[pc];
            if (++steps > 50000000) error(i->token, "ownership analysis limit reached, simplify the function");
            // A read through either live table alias also depends on the
            // other alias not removing an entry. Rebinding that other
            // name alone does not destroy the actual source of the loan.
            if (a != b && i->op == INVOKE) seed_table_call_loans(g, fn, pc, key_loans, value_loans, a, b);
            if (a != b && !i->inactive && (a == i->a || b == i->a)) {
                Work *loans = table_key_read(i) ? key_loans : table_value_read(i) ? value_loans : NULL;
                if (loans) pending_fact(loans, pc + 1, (i->a == a ? b : a) * 2 + 1, i->dst, i->token);
                if (list_owned_element_read(i)) {
                    list_loan_indices(g, fn);
                    pending_key_fact(list_loans, pc + 1, (i->a == a ? b : a) * LIST_ORIGIN_SCALE + LIST_OTHER_ALIAS, i->dst,
                        g->list_indices[pc], i->token);
                }
            }
            if (i->op == READ_BINDING && a == b && a == i->a && i->imm == RESTRICT_USE)
                error(i->token, "another access overlaps the live restrict pointer, use distinct storage or copy");
            if (i->op == READ_BINDING && a == b && a == i->a && i->imm == INDEXED_USE)
                error(i->token, "a borrowed element may have moved, take a fresh pointer after changing the collection");
            if (i->op == READ_BINDING && a == b && a == i->a && i->imm == PAYLOAD_USE)
                error(i->token, "the variant payload may have changed, match the union again before using it");
            if (i->op == READ_BINDING && a == b && a == i->a && i->imm == LINK_USE)
                error(i->token, "this pointer may refer to a freed node, prove the pointers distinct before free");
            if (i->op == READ_BINDING && a == b && a == i->a && i->imm == LINK_GUARD)
                error(i->token, "a node cursor may have changed, repeat the pointer comparison");
            if (i->op == READ_BINDING && a == b && a == i->a && i->imm == LINK_HEAD)
                error(i->token, "a pool owner field may refer to a freed node, write it before reading or returning");
            if (i->op == MOVE_BINDING && i->imm == LINK_HEAD && a == b && a == i->a)
                enqueue(&w, pc + 1, i->dst, i->dst, i->token);
            if (i->op == READ_BINDING && a == b && a == i->a)
                error(i->token, "use of moved value '%s', reinitialize it or use copy before modifying an alias",
                      i->token->text);
            if (i->op == MUTATE_BINDING && (a == i->dst || b == i->dst)) {
                if (a == b) error(i->token, "cannot modify a moved value");
                int lost = a == i->dst ? b : a;
                enqueue(&w, pc + 1, lost, lost, i->token);
                break;
            }
            if (i->op == WRITE_BINDING && i->dst != i->a) {
                if (i->dst == a || i->dst == b) break;
                if (i->a == a || i->a == b)
                    enqueue(&w, pc + 1, i->dst, i->a == a ? b : a, i->token);
            }
            if ((i->op == END_BINDING || i->op == MOVE_BINDING) && (i->dst == a || i->dst == b)) {
                if (i->op == MOVE_BINDING && i->imm && a != b) {
                    int lost = a == i->dst ? b : a;
                    enqueue(&w, pc + 1, lost, lost, i->token);
                }
                break;
            }
            if (i->target && i->op != LABEL)
                enqueue(&w, g->blocks[i->target->block].begin, a, b, i->token);
            if (!falls_through(i->op)) break;
        }
    }
}

/*
 * A table element read is a directed loan, not a second owner.  Unlike
 * assignment aliases, mutating an unrelated scalar value in the table
 * does not invalidate a key's separately allocated string storage.
 * Keep the loan on each CFG path, following ordinary handle assignments
 * and killing it when the binding is replaced.  An invalidated loan is
 * represented only inside this analysis (negative encoded origin).
 * The low origin bit marks another table alias: its mutation invalidates
 * the loan, but replacing that alias alone does not invalidate the source.
 */
static void table_element_loans(Graph *g, Instance *fn, Work *w, bool keys) {
    if (!w->queue) return;
    int length = g->blocks[g->count - 1].end;
    // A named copy of a managed value is not the writable table-entry
    // place used by the frontend to implement d[k].append(...).
    bool *bindings = keys ? NULL : allocate((size_t)fn->slots * sizeof(bool));
    if (bindings) for (int pc = 0; pc < length; ++pc)
        if (g->code[pc]->op == WRITE_BINDING) bindings[g->code[pc]->dst] = true;
    size_t steps = 0;
    while (w->queue) {
        Fact *f = w->queue;
        w->queue = f->next;
        int origin = f->first, loan = f->second;
        int owner = (origin < 0 ? -origin : origin) / 2;
        bool alternate = (origin < 0 ? -origin : origin) & 1;
        for (int pc = f->pc; pc < length; ++pc) {
            Instruction *i = g->code[pc];
            if (++steps > 50000000) error(i->token, "table element lifetime analysis limit reached");
            if (i->inactive) continue;
            if (origin < 0 && ((i->op == READ_BINDING || i->op == COPY) && i->a == loan))
                error(i->token, keys ? "borrowed table key may outlive its source, use copy(key) before changing the table" :
                                       "borrowed table value may outlive its source, use copy(value) before changing the table");
            if (i->op == MUTATE_BINDING && i->dst == loan && (keys || bindings[loan]))
                error(i->token, keys ? "cannot modify a borrowed table key, use copy(key)" :
                                       "cannot modify a borrowed table value binding, use copy(value)");
            if (i->op == FINISH && i->a && i->a <= loan &&
                loan - i->a < value_slots(i->imm) &&
                (!alternate && (owner > fn->arguments || copied_table_parameter(fn, owner))))
                error(i->token, keys ? "cannot return a borrowed table key as an owned value, use copy(key)" :
                                       "cannot return a borrowed local table value as an owned value, use copy(value)");
            if (i->op == COPY && i->a == loan && i->dst != loan && owned_type(i->imm))
                pending_fact(w, pc + 1, origin, i->dst, i->token);
            if (origin > 0 && i->op == COPY && i->a == owner && i->dst != owner && table_type(i->imm))
                pending_fact(w, pc + 1, i->dst * 2 + 1, loan, i->token);
            if (origin > 0 &&
                ((i->dst == owner && (i->op == TABLE_CLEAR ||
                   (!keys && ((i->op == TABLE_PUT && i->b != loan) ||
                              (i->op == TABLE_REPLACE && i->a != loan) || i->op == TABLE_UPDATE)))) ||
                 (i->op == TABLE_REMOVE && i->a == owner)))
                origin = -origin;
            if (origin > 0 && i->dst == owner &&
                (i->op == TABLE_NEW || i->op == END_BINDING || i->op == MOVE_BINDING ||
                 (i->op == COPY && i->a != owner))) {
                if (alternate) break;
                origin = -origin;
            }
            if (i->dst == loan &&
                ((i->op == COPY && i->a != loan) || i->op == END_BINDING ||
                 i->op == TABLE_READ || i->op == TABLE_GET || i->op == TEXT || i->op == TEXT16 ||
                 i->op == CLONE || i->op == NEW_LIST || i->op == TABLE_NEW)) break;
            if (i->target && i->op != LABEL && i->direction != ONLY_NEXT)
                pending_fact(w, g->blocks[i->target->block].begin, origin, loan, i->token);
            if (!falls_through(i->op) || i->direction == ONLY_JUMP) break;
        }
    }
}

static bool dependent_element_projection(Instruction *i) {
    if (i->op == GET && (instruction_type(i->imm) & LIST)) {
        Type element_type = element(instruction_type(i->imm));
        return owned_type(element_type);
    }
    if (i->op == VIEW) return string(instruction_type(i->imm));
    if (i->op == STRING_OP && string(i->imm >> 8)) {
        unsigned method = i->imm & 255;
        return method == SPLIT || method == LINES || (method >= STRIP && method <= RSTRIP);
    }
    return false;
}

/* Track each last direct operand use, not the artificial drop or binding marker.
 * A truly unused removal result has no receiving owner. Reanchoring
 * a used result requires additional ownership transfer analysis. */
static bool list_actual_reads(Instruction *i, int *an, int *bn, int *cn) {
    if (i->inactive || i->op >= KEEP_ALIVE || i->op == DROP || i->op == IF_TAG ||
        i->op == IF_REASON || i->op == LABEL || i->op == JUMP) return 0;
    *an = instruction_input_slots(i);
    *bn = i->op == DB_WRITE ? (int)i->imm : i->op == VIEW ? 2 :
          i->op == THREAD_START ? 3 : i->b && vector_op(i) ? vector_slots(i, 2) : 1;
    *cn = path_indices(i) ? (int)path_indices(i) : i->c && vector_op(i) ? vector_slots(i, 3) : 1;
    return 1;
}

static int *list_read_slots(Graph *g, Instance *fn, int length) {
    int *reads = allocate((size_t)fn->slots * sizeof(*reads));
    for (int pc = 0; pc < length; ++pc) {
        Instruction *i = g->code[pc];
        int an, bn, cn;
        if (!list_actual_reads(i, &an, &bn, &cn)) continue;
        int starts[] = {i->a, i->b, i->c}, counts[] = {an,bn,cn};
        for (unsigned j = 0; j < 3; ++j)
            if (starts[j]) for (int k = 0; k < counts[j] && starts[j] + k < fn->slots; ++k)
                reads[starts[j] + k] = pc + 1;
    }
    return reads;
}

/* A temporary can be kept alive through a read in its statement,
 * never through an operation that might transfer its owner elsewhere.
 * Non-retaining text and scalar observations need no ownership transfer. */
static bool list_temporary_readonly(Instruction *op) {
    switch (op->op) {
    case PRINT: case DISPLAY: case LENGTH: case CHECK_INDEX: case COMPARE: case IF_COMPARE:
    case COUNT: case FIND: case PREFETCH: case PARSE_INT: case SUBSTRING:
    case STRING_OP: case TEXT_JOIN: case TEXT_FORMAT: case CONCAT: case REDUCE:
    case VIEW: case CLONE: case TRANSCODE: case FORMAT: case TEXT_REPEAT:
        return true;
    case GET:
        return !owned_type(element(instruction_type(op->imm)));
    default:
        return false;
    }
}

static bool list_reads_slot(Instruction *i, int slot) {
    int an, bn, cn;
    if (!list_actual_reads(i, &an, &bn, &cn)) return false;
    return (i->a && slot >= i->a && slot - i->a < an) ||
           (i->b && slot >= i->b && slot - i->b < bn) ||
           (i->c && slot >= i->c && slot - i->c < cn);
}

/* Accept an unnamed argument staging copy only when every use is an
 * observation before the source's temporary boundary. Do not mistake a
 * later binding, escaping aggregate store, or call for a loan. */
static bool list_temporary_read_copy(Graph *g, const int *reads, int pc, int end, Instruction *copy) {
    if (copy->dst == copy->a) return true;
    if (copy->op != COPY || !owned_type(copy->imm) || copy->target || copy->reasons) return false;
    int slot = copy->dst;
    int last = reads[slot] - 1;
    if (last <= pc || last >= end) return false;
    bool read = false;
    for (int j = pc + 1; j <= last; ++j) {
        Instruction *op = g->code[j];
        if (op->inactive) continue;
        if (op->op == LABEL || op->op == JUMP || op->op == IF_TRUE || op->op == IF_FALSE ||
            op->op == IF_COMPARE || op->op == IF_TAG || op->op == IF_REASON) return false;
        if (op->dst == slot && (op->op == WRITE_BINDING || op->op == MUTATE_BINDING ||
                                op->op == MOVE_BINDING)) return false;
        if (list_reads_slot(op, slot)) {
            if (!list_temporary_readonly(op)) return false;
            read = true;
        }
        if (op->dst && op->op < KEEP_ALIVE && op->op != DROP &&
            slot >= op->dst && slot - op->dst < instruction_output_slots(op)) return false;
    }
    return read;
}

/* A direct named receiver takes the returned owner. Begin the reanchored
 * loan after its initial binding marker, not before it is defined.
 * Transfer through more general expressions remains a separate case. */
static int list_removal_binding(Graph *g, int pc, int length) {
    if (pc + 2 >= length) return 0;
    Instruction *remove = g->code[pc], *copy = g->code[pc+1], *bind = g->code[pc+2];
    if (copy->op != COPY || copy->inactive || copy->a != remove->dst || copy->dst == copy->a ||
        !owned_type(copy->imm) || text_view_type(copy->imm) || copy->target || copy->reasons ||
        bind->op != WRITE_BINDING || bind->dst != copy->dst || bind->a) return 0;
    return copy->dst;
}

/* The owner may be defined after the loan, so a global slot-to-anchor
 * mapping is not sufficient. Record the dependency only at real reads
 * reached after the transfer. Backward drop analysis sees it as a use. */
static void list_keep_owner(Graph *g, int length, int pc, int owner) {
    if (!g->list_keeps) g->list_keeps = allocate((size_t)length * sizeof(*g->list_keeps));
    for (ListKeep *keep = g->list_keeps[pc]; keep; keep = keep->next)
        if (keep->owner == owner) return;
    ListKeep *keep = allocate(sizeof(*keep));
    *keep = (ListKeep){owner, g->list_keeps[pc]};
    g->list_keeps[pc] = keep;
}

/* Non-copying reads of managed list elements are directed loans.
 * Beginning with replacement and rebinding, track valid ownership on each
 * CFG path. Reordering/growing a list does not destroy an allocated
 * element, but can erase the proof of its old logical position. */
static void list_element_loans(Graph *g, Instance *fn, Work *w) {
    if (!w->queue) return;
    int length = g->blocks[g->count - 1].end;
    const int *indices = g->list_indices;
    int *reads = list_read_slots(g, fn, length);
    int *ends = allocate((size_t)fn->slots * sizeof(*ends));
    for (int pc = 0; pc < length; ++pc) {
        Instruction *i = g->code[pc];
        if (i->op == END_BINDING && !i->inactive && i->dst) ends[i->dst] = pc;
    }
    size_t steps = 0;
    while (w->queue) {
        Fact *f = w->queue;
        w->queue = f->next;
        int origin = f->first, loan = f->second, index = f->key;
        int encoded = origin < 0 ? -origin : origin;
        int owner = encoded / LIST_ORIGIN_SCALE;
        bool alternate = encoded & LIST_OTHER_ALIAS;
        bool removed_owner = encoded & LIST_REMOVED_OWNER;
        bool temporary_owner = encoded & LIST_TEMP_OWNER;
        for (int pc = f->pc; pc < length; ++pc) {
            Instruction *i = g->code[pc];
            if (++steps > 50000000) error(i->token, "list element lifetime analysis limit reached");
            if (i->inactive) continue;
            int prior_origin = origin, prior_index = index;
            int an = 0, bn = 0, cn = 0;
            bool instruction = list_actual_reads(i, &an, &bn, &cn);
            bool loan_in_a = i->a && loan >= i->a && loan - i->a < an;
            bool read = (i->op == READ_BINDING && i->a == loan) ||
                (instruction && (loan_in_a || (i->b && loan >= i->b && loan - i->b < bn) ||
                                  (i->c && loan >= i->c && loan - i->c < cn)));
            if (origin < 0 && read)
                error(i->token, "borrowed list element may outlive its source, use copy(element) before replacing the element");
            if (origin > 0 && temporary_owner && list_reads_slot(i, owner) &&
                !list_temporary_readonly(i) &&
                !(i->op == COPY && i->a == owner && list_temporary_read_copy(g, reads, pc, ends[owner], i))) {
                if (read) error(i->token, "borrowed list element overlaps a temporary owner transfer, use copy(element)");
                origin = -origin;
            }
            if (origin > 0 && (removed_owner || (!alternate && (origin & LIST_REMAINING_OWNER))) && read && instruction) {
                if (i->op == FINISH && loan_in_a && (removed_owner || owner > fn->arguments))
                    error(i->token, "cannot return a borrowed list element as an owned value, use copy(element)");
                list_keep_owner(g, length, pc, owner);
            }
            if (i->a == loan && i->dst && i->dst != loan && dependent_element_projection(i))
                pending_key_fact(w, pc + 1, origin, i->dst, index, i->token);
            if (i->op == COPY && loan_in_a && !i->tuple_stage) {
                int copy = i->dst + loan - i->a;
                if (copy != loan) pending_key_fact(w, pc + 1, origin, copy, index, i->token);
            }
            if (origin > 0 && !removed_owner && i->op == COPY && i->a && owner >= i->a && owner - i->a < an) {
                int copy = i->dst + owner - i->a;
                if (copy != owner) pending_key_fact(w, pc + 1, copy * LIST_ORIGIN_SCALE + LIST_OTHER_ALIAS + (origin & LIST_REMAINING_OWNER), loan, index, i->token);
            }
            if (origin > 0 && i->dst == owner && i->op == SET) {
                if (removed_owner || !list_loan_survives_store(index, indices[pc])) origin = -origin;
                else origin |= LIST_REMAINING_OWNER;
            }
            if (origin > 0 && !removed_owner && i->dst == owner && !path_indices(i) &&
                (i->op == APPEND || i->op == EXTEND || i->op == INSERT ||
                 i->op == REVERSE || i->op == SORT))
                origin |= LIST_REMAINING_OWNER;
            if (origin > 0 && !alternate && (origin & LIST_REMAINING_OWNER) && i->dst == owner &&
                (i->op == END_BINDING || i->op == MOVE_BINDING)) origin = -origin;
            if (origin > 0 && removed_owner && i->dst == owner &&
                (i->op == END_BINDING || i->op == MOVE_BINDING || i->op == MUTATE_BINDING ||
                 i->op == TEXT_EXTEND || (i->op == TEXT_REPEAT && i->a == owner)))
                origin = -origin;
            // A loop can execute the same temporary producer again
            // before the enclosing statement exits. The new generation
            // cannot justify a loan of the previous allocation.
            if (origin > 0 && temporary_owner && instruction && i->dst &&
                owner >= i->dst && owner - i->dst < instruction_output_slots(i) &&
                !(i->op == COPY && i->a == owner && i->dst == owner))
                origin = -origin;
            if (origin > 0 && i->dst == owner && i->op == WRITE_BINDING && i->a != owner) {
                if (alternate) break;
                origin = -origin;
            }
            if (origin > 0 && i->dst == owner && i->op == NEW_LIST && !path_indices(i))
                origin = -origin;
            bool stop_after_success = false;
            if (origin > 0 && !removed_owner && i->a == owner && (i->op == POP || i->op == REMOVE)) {
                int removed = indices[pc];
                if (!path_indices(i) && list_loan_survives_store(index, removed)) {
                    index = list_loan_after_distinct_remove(index, removed);
                    origin |= LIST_REMAINING_OWNER;
                } else {
                    if (!path_indices(i) && i->dst) {
                        int binding = list_removal_binding(g, pc, length);
                        if (binding) {
                            // The successful selected-removal path now
                            // borrows the named owner, not the old list.
                            // Unknown indices also retain the disjoint
                            // possibility on the source-list path.
                            if (binding != loan && i->direction != ONLY_JUMP)
                                pending_key_fact(w, pc + 3, binding * LIST_ORIGIN_SCALE + LIST_REMOVED_OWNER, loan, -1, i->token);
                            stop_after_success = index >= 0 && index == removed;
                            if (!stop_after_success) origin |= LIST_REMAINING_OWNER;
                        } else if (!reads[i->dst]) origin = -origin;
                        else if (ends[i->dst] > pc) {
                            if (i->direction != ONLY_JUMP)
                                pending_key_fact(w, pc + 1, i->dst * LIST_ORIGIN_SCALE + LIST_REMOVED_OWNER + LIST_TEMP_OWNER,
                                                 loan, -1, i->token);
                            stop_after_success = index >= 0 && index == removed;
                            if (!stop_after_success) origin |= LIST_REMAINING_OWNER;
                        }
                    }
                    index = -1;
                }
            }
            if (i->dst == owner && i->op == INSERT)
                index = list_loan_after_insert(index, indices[pc]);
            if (i->dst == owner && (i->op == REVERSE || i->op == SORT)) index = -1;
            bool in_place = i->op == APPEND || i->op == EXTEND || i->op == SET || i->op == INSERT ||
                i->op == SORT || i->op == REVERSE || i->op == TEXT_EXTEND ||
                (i->op == TEXT_REPEAT && i->a == i->dst);
            if (i->target && i->op != LABEL && i->direction != ONLY_NEXT)
                pending_key_fact(w, g->blocks[i->target->block].begin, prior_origin, loan, prior_index, i->token);
            bool overwritten = instruction && !in_place && i->dst && loan >= i->dst &&
                               loan - i->dst < instruction_output_slots(i);
            if ((overwritten && !(i->op == COPY && loan_in_a && i->dst + loan - i->a == loan)) ||
                (i->op == END_BINDING && i->dst == loan)) break;
            if (alternate && i->dst == owner && i->op == END_BINDING) break;
            if (stop_after_success || !falls_through(i->op) || i->direction == ONLY_JUMP) break;
        }
    }
}

static Paths new_paths(Graph *g) {
    int length = g->blocks[g->count - 1].end;
    size_t bytes = sizeof(unsigned) * (size_t)length;
    return (Paths){.length = length, .queue = allocate(sizeof(int) * (size_t)length),
                   .pending = allocate(bytes), .seen = allocate(bytes)};
}

static void follow(Paths *paths, int pc, unsigned outcomes) {
    if (pc == paths->length || !outcomes) return;
    if (paths->identities) {
        int *prior = &paths->identities[pc];
        if (!paths->seen[pc]) *prior = paths->identity;
        else if (*prior && *prior != paths->identity) {
            *prior = 0;
            outcomes |= paths->seen[pc];
            paths->seen[pc] = 0;
        }
    }
    outcomes &= ~paths->seen[pc];
    if (!outcomes) return;
    paths->seen[pc] |= outcomes;
    if (!paths->pending[pc]) paths->queue[paths->count++] = pc;
    paths->pending[pc] |= outcomes;
}

static unsigned advance(Graph *g, Paths *paths, int pc, unsigned state, bool pending) {
    Instruction *op = g->code[pc];
    if (op->op == CATCH) state = 1;
    unsigned branch = op->reasons;
    if (pending && op->op != TASK_SPAWN && op->op != THREAD_START && target_count(op))
        branch |= ERROR_MASK | PANIC_MASK | ABSENT_MASK;
    if (op->op == IF_REASON || op->op == IF_TAG) {
        unsigned test = op->op == IF_REASON ? 1u << op->a : op->a ? family_mask(op->a) : 1;
        branch = state & test;
        // The flow mask is an accelerator for typed alternatives of one
        // family. A failed exact typed comparison does not remove siblings.
        if (!typed_outcome_payload(op)) state &= ~test;
    } else if (op->op == JUMP || op->op == IF_TRUE || op->op == IF_FALSE ||
               op->op == IF_COMPARE || op->op == IF_CPU || op->op == PROPAGATE) {
        branch = state;
    }
    if (branch && op->direction != ONLY_NEXT && op->target)
        follow(paths, g->blocks[op->target->block].begin, branch);
    if (op->direction != ONLY_JUMP && falls_through(op->op) && !(op->op == INVOKE && op->imm == NEVER))
        follow(paths, pc + 1, state);
    return !op->target && op->direction != ONLY_NEXT ? branch : 0;
}

static void atomic_lifetimes(Graph *g, Instance *fn) {
    int *source = allocate((size_t)fn->slots * sizeof(int));
    int *borrowed = allocate((size_t)fn->slots * sizeof(int));
    Paths paths = new_paths(g);
    size_t bytes = sizeof(unsigned) * (size_t)paths.length;
    paths.identities = allocate(sizeof(int) * (size_t)paths.length);
    size_t steps = 0;
    for (int i = 0; i < paths.length; ++i) {
        Instruction *start = g->code[i];
        if (start->op == ATOMIC_ADDRESS) source[start->dst] = start->c;
        if (start->op == COPY && start->imm == ATOMIC_REF) source[start->dst] = source[start->a];
        if (start->op != THREAD_START && start->op != TASK_SPAWN) continue;
        bool local = false;
        for (int j = 0; j < start->callee->arguments; ++j) {
            int cell = source[start->a + j];
            if (!cell) continue;
            borrowed[cell] = i + 1;
            local = true;
        }
        if (!local) continue;
        if ((steps += paths.length) > 50000000)
            error(start->token, "atomic borrow analysis limit reached, split the function");
        ThreadGroup *scheduler = start->op == TASK_SPAWN ? task_group(start->imm) : NULL;
        memset(paths.seen, 0, bytes);
        paths.identity = start->dst;
        follow(&paths, i + 1, 1);
        while (paths.count) {
            int pc = paths.queue[--paths.count];
            unsigned state = paths.pending[pc];
            paths.pending[pc] = 0;
            Instruction *op = g->code[pc];
            int handle = paths.identities[pc];
            if (op->op == WRITE_BINDING && borrowed[op->dst] == i + 1)
                error(start->token, "a worker may still borrow atomic '%s' when it is reinitialized", op->token->text);
            bool unwinds = op->op == UNWIND_DUTIES;
            if ((op->op == SCHED_CLOSE || unwinds) && scheduler && op->group == scheduler) continue;
            if (handle > 0) {
                if ((op->op == TASK_AWAIT || op->op == THREAD_JOIN) && op->a == handle) continue;
                if (op->op == GROUP_ADD && op->a == handle) handle = -op->dst;
                else if (op->op == COPY && op->a == handle) handle = op->dst;
                else if ((op->op == COPY || op->op == THREAD_START || op->op == TASK_SPAWN) && op->dst == handle)
                    handle = 0;
            } else if (handle < 0 && ((op->op == GROUP_EXIT && op->dst == -handle) ||
                                      (unwinds && op->a == -handle))) continue;
            paths.identity = handle;
            advance(g, &paths, pc, state, true);
        }
    }
}

static void protect_arguments(ResultUse *use, Instance *callee, Outputs *out) {
    Record *r = output_fields(callee);
    for (int slot = 1; slot <= callee->arguments; ++slot) {
        if (!use->inputs[slot]) continue;
        uint64_t overlap = out->late_reads[slot] & use->existing;
        while (overlap) {
            int field = __builtin_ctzll(overlap);
            int offset = use->inputs[slot] - use->targets[field];
            int width = use->indexed & (UINT64_C(1) << field) ? 1 : value_slots(r->fields[field].type);
            if (offset >= 0 && offset < width)
                error(use->call->token, "'%s' may read the argument after writing '%s', use copy(...) on the argument",
                      callee->function->name->text, r->fields[field].name->text);
            overlap &= overlap - 1;
        }
    }
}

static void protect_existing(ResultUse *use, Instance *callee) {
    if (use->call->inactive || !use->existing) return;
    Graph *g = callee->graph;
    if (!g || !g->outputs) return;
    Outputs *out = g->outputs;
    if (out->late_reads && use->inputs) protect_arguments(use, callee, out);
    if (!(callee->reason_mask & (ERROR_MASK | ABSENT_MASK))) return;
    uint64_t protected = use->existing & ~out->safe;
    if (!protected) return;
    int start = callee->arguments + 1;
    int end = start + output_fields(callee)->slots;
    Paths *paths = &out->paths;
    if (!paths->length) *paths = new_paths(g);
    else memset(paths->seen, 0, (size_t)paths->length * sizeof(unsigned));
    for (int pc = 0; pc < paths->length; ++pc) {
        Instruction *op = g->code[pc];
        if (op->inactive || op->op != WRITE_BINDING || op->dst < start || op->dst >= end) continue;
        if (out->slots[op->dst - start] & protected) follow(paths, pc + 1, 1);
    }
    while (paths->count) {
        int pc = paths->queue[--paths->count];
        unsigned state = paths->pending[pc];
        paths->pending[pc] = 0;
        if (advance(g, paths, pc, state, false) & (ERROR_MASK | ABSENT_MASK))
            error(use->call->token, "'%s' may write a named result before err or none, bind to a new name first",
                  callee->function->name->text);
    }
    out->safe |= protected;
}

static void leaving(Resource *r, Token *t, bool failure) {
    if (failure && (r->cleanup || r->record->worker || r->record->task)) return;
    if (r->record->callable && failure)
        error(t, "'%s' holds a captured linear value that this failure path would leave unended, call it before "
                 "anything that can fail", r->name->text);
    if (r->record->callable)
        error(t, "'%s' holds a captured linear value and is not called on this path, call it exactly once",
              r->name->text);
    error(t, "linear value '%s' is not ended on this %s path, call '%s'%s",
          r->name->text, failure ? "failure" : "normal", r->record->destroyers->name->text,
          failure && !r->destroyer_input ? " or provide fail=" : "");
}

static void prune_dead_cleanup(Graph *g, Instance *fn) {
    Resource *first = fn->resources;
    while (first && !first->cleanup) first = first->next;
    if (!first) return;
    Paths paths = new_paths(g);
    size_t bytes = sizeof(unsigned) * (size_t)paths.length;
    size_t steps = 0;
    for (Resource *r = first; r; r = r->next) {
        if (!r->cleanup) continue;
        if ((steps += paths.length) > 50000000)
            error(r->name, "linear cleanup analysis limit reached, split the function");
        memset(paths.seen, 0, bytes);
        for (int j = 0; j < paths.length; ++j) {
            Instruction *op = g->code[j];
            if (op->op == ACQUIRE && op->resource == r && !op->inactive)
                follow(&paths, j + 1, 1);
        }
        bool needed = false;
        while (paths.count) {
            int pc = paths.queue[--paths.count];
            paths.pending[pc] = 0;
            Instruction *op = g->code[pc];
            if (op->op == CONSUME && op->resource == r) continue;
            if (op->reasons || target_count(op) || op->op == PROPAGATE || op->op == FAIL ||
                op->op == SCHED_CLOSE || op->op == GROUP_EXIT || op->op == UNWIND_DUTIES) {
                needed = true;
                while (paths.count) paths.pending[paths.queue[--paths.count]] = 0;
                break;
            }
            if (op->target && op->op != LABEL && op->direction != ONLY_NEXT)
                follow(&paths, g->blocks[op->target->block].begin, 1);
            if (op->direction != ONLY_JUMP && falls_through(op->op))
                follow(&paths, pc + 1, 1);
        }
        if (!needed) {
            r->dead_cleanup = r->cleanup;
            r->cleanup = NULL;
        }
    }
}

static void duties(Graph *g, Instance *fn, bool pending) {
    if (!fn->resources) return;
    Paths paths = new_paths(g);
    int length = paths.length;
    size_t bytes = sizeof(unsigned) * (size_t)length;
    size_t steps = 0;
    for (Resource *r = fn->resources; r; r = r->next) {
        if (pending && !r->record->task) continue;
        if ((steps += length) > 50000000) error(r->name, "linear analysis limit reached, split the function");
        memset(paths.seen, 0, bytes);
        for (int j = 0; j < length; ++j) {
            Instruction *op = g->code[j];
            if (op->op == ACQUIRE && op->resource == r) follow(&paths, j + 1, 1);
        }
        while (paths.count) {
            int pc = paths.queue[--paths.count];
            unsigned state = paths.pending[pc];
            paths.pending[pc] = 0;
            Instruction *op = g->code[pc];
            if (op->op == CONSUME && op->resource == r) continue;
            if (pending) {
                if (!advance(g, &paths, pc, state, true)) continue;
                defer_orphan(r->record);
                while (paths.count) paths.pending[paths.queue[--paths.count]] = 0;
                break;
            }
            if (op->op == ACQUIRE && op->resource == r)
                error(op->token, "cannot overwrite live linear value '%s'", r->name->text);
            if (op->op == FINISH || op->tail || (op->op == END_BINDING && op->dst == r->slot))
                leaving(r, op->token, false);
            unsigned escaping = advance(g, &paths, pc, state, false);
            if (escaping & fn->typed_return_mask) {
                if (((r->record->worker || r->record->task) && !fn->diagnostic_stride) ||
                    (r->cleanup && (r->cleanup->reason_mask || typed_outcome_return(r->cleanup)) &&
                     !fn->diagnostic_stride))
                    unsupported(op->token, "typed outcome across fallible cleanup");
            }
            if (escaping) leaving(r, op->token, true);
        }
    }
}

static bool managed_type(Type type) {
    return owned_type(type) || type == UNION_SLOT;
}

static bool managed(Instruction *op) {
    switch (op->op) {
    case COPY: return managed_type(op->imm);
    case NODE_READ_VALUE: return true;
    case GET: return sequence(element(instruction_type(op->imm)));
    case POP: case REMOVE: case REDUCE: return sequence(element(instruction_type(op->imm)));
    case TASK_AWAIT: case THREAD_JOIN: case INVOKE: return owned_type(transfer_type(op->callee));
    case TABLE_NEW: case TABLE_CLEAR: case TABLE_COLLECT: case TABLE_COMBINE: return true;
    case TABLE_GET: case TABLE_REMOVE: case TABLE_READ: return owned_type((Type)(op->imm >> 32));
    case DB_NEW: case DB_BEGIN: case DB_ONLY: case DB_RESTRICT: case DB_PROTECT: case DB_CAP: return true;
    case TEXT: case TEXT16: case TRANSCODE: case CONCAT: case FORMAT: case TEXT_EXTEND:
    case TEXT_REPEAT: case TEXT_JOIN: case TEXT_FORMAT:
    case NEW_LIST: case VIEW_LIST: case VIEW: case CLONE: case STACK_ARGS: case ARRAY_STORAGE:
    case ROW_NEW: case ROW_CLONE: case ROW_ORDER:
    case INPUT: return true;
    case STRING_OP:
        // Affix predicates produce an ordinary boolean, never an owner.
        // Marking them managed invents cleanup paths and a full Value
        // home for otherwise register-only predicate temporaries.
        return (op->imm & 255) != STARTS && (op->imm & 255) != ENDS;
    case CATCH: return !typed_outcome_payload(op);
    default: return false;
    }
}

static int owners(Graph *g, Instance *fn, bool include_linear) {
    g->index = allocate(sizeof(int) * fn->slots);
    g->slots = allocate(sizeof(int) * fn->slots);
    int count = 0;
    int arg = 1;
    for (int j = 0; j < fn->function->count; ++j) {
        Record *r = record(fn->args[j]);
        int n = value_slots(fn->args[j]);
        for (int k = 0; k < n; ++k) {
            if (managed_type(r ? r->flat[k] : fn->args[j])) g->index[arg + k] = ++count;
        }
        arg += n;
    }
    for (Instruction *i = fn->first; i; i = i->next) {
        if (((i->op == INVOKE || i->op == THREAD_JOIN || i->op == TASK_AWAIT) &&
             record(transfer_type(i->callee))) || i->op == OPEN_VIEW ||
            i->op == ROW_GET || i->op == ROW_REMOVE ||
            (i->op == CATCH && i->dst && typed_outcome_payload(i))) {
            Type type = i->op == CATCH ? typed_outcome_payload(i) : row_operation(i) ? row_operand(i) : (Type)i->imm;
            Record *r = record(type);
            int n = value_slots(type);
            for (int k = 0; k < n; ++k)
                if (managed_type(r ? r->flat[k] : type) && !g->index[i->dst + k])
                    g->index[i->dst + k] = ++count;
        } else if (i->dst && managed(i) && !g->index[i->dst]) g->index[i->dst] = ++count;
    }
    if (!include_linear) {
        for (Resource *r = fn->resources; r; r = r->next)
            for (int j = 0; j < r->record->slots; ++j) g->index[r->slot + j] = 0;
    }
    for (int j = 1; j < fn->slots; ++j) g->slots[g->index[j]] = j;
    g->words = (count + 64) / 64;
    return count;
}

int *managed_slots(Instance *fn) {
    Graph g = {0};
    return owners(&g, fn, true) ? g.index : NULL;
}

static void drop_after(Instruction *after, int slot) {
    Instruction *op = allocate(sizeof(Instruction));
    *op = (Instruction){.op = DROP, .profile = after->profile, .token = after->token,
                        .dst = slot, .next = after->next};
    after->next = op;
}

enum { LOCAL_TEXT_VIEW = 1, LOCAL_TEXT_VIEWS = 2, LOCAL_RESULT_VIEWS = 3 };

static unsigned straight_text_loan(Instruction *op) {
    if (!op->a || !op->dst) return 0;
    if (text_result_loan_sources(op)) return LOCAL_TEXT_VIEW;
    if (text_piece_result_loan_sources(op)) return LOCAL_RESULT_VIEWS;
    if (op->op == VIEW && string(instruction_type(op->imm)) && !op->c) return LOCAL_TEXT_VIEW;
    if (op->op != STRING_OP || !string(op->imm >> 8)) return 0;
    unsigned method = op->imm & 255;
    if (method == SPLIT || method == LINES) return LOCAL_TEXT_VIEWS;
    if (method >= STRIP && method <= RSTRIP) return LOCAL_TEXT_VIEW;
    return 0;
}

static bool local_text_step(Instruction *op) {
    if (op->resource || op->tail || op->contract || path_indices(op)) return false;
    if (op->op == LABEL || op->op == JUMP || op->op == IF_COMPARE) return op->target != NULL;
    if (op->target) return false;
    switch (op->op) {
    case TEXT: case TEXT16: case INPUT: case INPUT_INT: case CONSTANT: case COPY:
    case VIEW: case GET: case LENGTH: case PRINT: case DISPLAY: case COUNT:
    case FIND: case SUBSTRING: case COMPARE: case PARSE_INT: case CONVERT:
    case CONCAT: case CLONE: case FORMAT: case TEXT_FORMAT: case TEXT_JOIN: case TRANSCODE:
    case MATH: case CHECK_INDEX: case CHECK_SCOPE: case FINISH:
        return true;
    case SET:
        // A fixed-length edit of an independently owned string does not
        // consume a source view. The definition scan still disqualifies
        // any mutated slot as the stable origin of a local loan.
        return string(instruction_type(op->imm)) && !op->c;
    case INVOKE:
        // A closed direct call producing a fresh whole string may anchor
        // later local subviews just like concatenation or input. Calls that
        // can return aliases, update receivers or carry pointer duties are
        // not part of this local lifetime proof, except the explicit
        // single caller-origin loan handled below.
        if (any_text_result_loan_sources(op)) return true;
        if (!op->callee || op->dispatch || op->writes_receiver || inline_call(op) ||
            op->callee->pointers || op->callee->resources || op->callee->result_text_view ||
            op->callee->text_result_aliases) return false;
        // An unrelated read-only direct call does not terminate a loan.
        // Anchored operands are checked separately below.
        for (int j = 0; j < op->callee->function->count; ++j)
            if (string(op->callee->args[j]) && op->callee->text_access && op->callee->text_access[j] != TEXT_READ)
                return false;
        Type result = op->callee->result;
        return (string(result) && !text_view_type(result)) || result == VOID || result == NEVER ||
            integer(result) || floating(result) || unqualified(result) == BOOL;
    case STRING_OP: {
        unsigned method = op->imm & 255;
        return straight_text_loan(op) || method == JOIN ||
               (string(op->imm >> 8) && (method == STARTS || method == ENDS ||
                method == UPPER || method == LOWER || method == REPLACE || method == TEXT_REVERSED));
    }
    default:
        return op->op >= KEEP_ALIVE;
    }
}

/* An extracted text view may be observed by a direct function without
 * escaping the caller. Keep its backing owner live through that actual
 * read, not merely through packet formation. This is a frontend
 * lifetime fact; native argument selection independently proves the
 * resulting pointer/count ABI. */
static bool local_text_call_read(Instruction *op, int slot) {
    Instance *callee=op->callee;
    if (!callee || op->dispatch || op->tail || op->writes_receiver || inline_call(op) ||
        callee->resources || callee->pointers || callee->external_imports || callee->external_variant ||
        callee->function->receiver || callee->function->captures || callee->receiver_result ||
        callee->text_result_aliases || callee->result_text_view)
        return false;
    Type result=callee->result;
    if (!(result==VOID || result==NEVER || integer(result) || floating(result) || unqualified(result)==BOOL))
        return false;
    int base=0;
    for (int j=0;j<callee->function->count;++j) {
        Param param=callee->function->params[j];
        Type type=callee->args[j];
        if (base==slot && string(type))
            return !param.copy && !param.reference && !param.captured && !param.rest &&
                   (callee->text_access?callee->text_access[j]:param.text_access)==TEXT_READ;
        base+=value_slots(type);
    }
    return false;
}

static void add_text_anchor(int *first, TextAnchor **extra, int owner) {
    if (!*first) { *first = owner; return; }
    if (*first == owner) return;
    for (TextAnchor *at = *extra; at; at = at->next)
        if (at->owner == owner) return;
    TextAnchor *anchor = allocate(sizeof(*anchor));
    *anchor = (TextAnchor){owner, *extra};
    *extra = anchor;
}

/* In a closed local loan, the original source is a liveness operand of
 * every derived piece read. The existing backward CFG pass can schedule
 * its destruction, including at loop exits. For control flow, restrict
 * the source to a single definition in the entry block, which cannot be
 * re-entered. Storage selection still proves actual owner intervals. */
static void local_text_anchors(Graph *g, Instance *fn) {
    if (fn->resources || fn->pointers || fn->tail_loop || fn->tail_slots || fn->has_handlers) return;
    bool cfg = g->count > 1;
    if (cfg)
        for (int j = 0; j < g->count; ++j)
            if (g->blocks[j].next[0] == 0 || g->blocks[j].next[1] == 0) return;
    bool views = false, piece_calls = false;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (!local_text_step(op)) return;
        unsigned kind = straight_text_loan(op);
        views |= kind != 0;
        piece_calls |= kind == LOCAL_RESULT_VIEWS;
    }
    if (!views) return;
    size_t slots = (size_t)fn->slots;
    unsigned char *defs = allocate(slots), *entry = cfg ? allocate(slots) : NULL;
    int *anchors = allocate(slots * sizeof(*anchors));
    TextAnchor **extra = NULL;
    int *array_anchors = allocate(slots * sizeof(*array_anchors));
    int *whole_aliases = piece_calls ? allocate(slots * sizeof(*whole_aliases)) : NULL;
    unsigned char *copy_uses = piece_calls ? allocate(slots) : NULL;
    unsigned char *kinds = allocate(slots);
    for (int j = 1; j <= fn->arguments; ++j) {
        defs[j] = 1;
        if (entry) entry[j] = true;
    }
    Instruction *entry_end = cfg ? g->code[g->blocks[0].end] : NULL;
    bool in_entry = cfg;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op == entry_end) in_entry = false;
        if (op->op >= KEEP_ALIVE || !op->dst) continue;
        if (op->op == COPY && value_slots(op->imm) != 1) return;
        if (copy_uses && op->op == COPY && string(op->imm) && !text_view_type(op->imm) &&
            op->a && copy_uses[op->a] < 2) ++copy_uses[op->a];
        int outputs = instruction_output_slots(op);
        for (int j = op->dst; j < op->dst + outputs; ++j) {
            if (defs[j] < 2) ++defs[j];
            if (in_entry) entry[j] = true;
        }
    }
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op >= KEEP_ALIVE) continue;
        if (op->op == FINISH && op->a)
            for (int j = 0; j < value_slots(op->imm); ++j)
                if (anchors[op->a + j]) return;
        uint64_t call_sources = any_text_result_loan_sources(op);
        if (op->op == INVOKE)
            for (int j = 0; j < call_inputs(op); ++j)
                if (anchors[op->a + j] && !text_result_loan_has_source(op, call_sources, op->a + j) &&
                    !(kinds[op->a+j]==LOCAL_TEXT_VIEW && local_text_call_read(op,j))) return;
        if (op->dst && defs[op->dst] != 1) {
            if (op->a && anchors[op->a]) return;
            for (uint64_t bits = call_sources; bits; bits &= bits - 1)
                if (anchors[op->a + (int)__builtin_ctzll(bits)]) return;
            continue;
        }
        if (whole_aliases && op->op == COPY && string(op->imm) && !text_view_type(op->imm) &&
            op->a && defs[op->a] == 1 && g->index[op->a] &&
            (!entry || entry[op->a]) && !anchors[op->a])
            whole_aliases[op->dst] = copy_uses[op->a] > 1 ? op->a : whole_aliases[op->a];
        unsigned kind = straight_text_loan(op);
        if (kind) {
            if (call_sources) {
                // A call packet may be defined inside a loop. Select a
                // result span only after checking its actual lifetime.
                int root = 0;
                TextAnchor *others = NULL;
                bool valid = true;
                for (uint64_t bits = call_sources; bits; bits &= bits - 1) {
                    int source = op->a + (int)__builtin_ctzll(bits);
                    if (defs[source] != 1 || !g->index[source]) { valid = false; break; }
                    add_text_anchor(&root, &others, anchors[source] ? anchors[source] : source);
                    if (kind == LOCAL_RESULT_VIEWS && whole_aliases[source])
                        add_text_anchor(&root, &others, whole_aliases[source]);
                    for (TextAnchor *at = extra ? extra[source] : NULL; at; at = at->next)
                        add_text_anchor(&root, &others, at->owner);
                }
                if (!valid) continue;
                anchors[op->dst] = root;
                if (others && !extra) extra = allocate(slots * sizeof(*extra));
                if (extra) extra[op->dst] = others;
            } else {
                int source = op->a;
                if (defs[source] != 1 || !g->index[source] ||
                    (entry && !anchors[source] && !entry[source])) continue;
                anchors[op->dst] = anchors[source] ? anchors[source] : source;
                if (extra) extra[op->dst] = extra[source];
            }
            kinds[op->dst] = (unsigned char)kind;
        } else if (op->op == GET && (kinds[op->a] == LOCAL_TEXT_VIEWS || kinds[op->a] == LOCAL_RESULT_VIEWS)) {
            anchors[op->dst] = anchors[op->a];
            if (extra) extra[op->dst] = extra[op->a];
            kinds[op->dst] = LOCAL_TEXT_VIEW;
        } else if (op->op == COPY && sequence(op->imm) && op->a && anchors[op->a]) {
            anchors[op->dst] = anchors[op->a];
            if (extra) extra[op->dst] = extra[op->a];
            kinds[op->dst] = kinds[op->a];
            // On a CFG the list's unique allocation can move to the
            // alias. Keep only the original text alive here; retaining
            // the list slot itself can prevent that static move in loops.
            if (!cfg && kinds[op->a] == LOCAL_TEXT_VIEWS)
                array_anchors[op->dst] = array_anchors[op->a] ? array_anchors[op->a] : op->a;
        }
    }
    g->text_anchors = anchors;
    g->extra_text_anchors = extra;
    g->array_anchors = array_anchors;
}

static bool packed_scalar_loan_type(Type type) {
    Type item = element(type);
    return (type & LIST) && (integer(item) || floating(item) || unqualified(item) == BOOL);
}

/* Keep the sole owning slot alive across read-only scalar aliases. The
 * subsequent native storage pass independently verifies the actual inserted
 * drop/move intervals. Restrict this initial analysis to single definitions,
 * local producers and straight-line operations with known operand shapes. */
static void straight_scalar_anchors(Graph *g, Instance *fn) {
    if (fn->resources || fn->pointers || fn->tail_loop || fn->tail_slots || fn->has_handlers) return;
    bool copies = false;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->target || op->resource || op->tail || op->contract || path_indices(op)) return;
        if (op->op >= KEEP_ALIVE) continue;
        if ((op->op == COPY && packed_scalar_loan_type(op->imm)) ||
            (op->op == VIEW && packed_scalar_loan_type(instruction_type(op->imm)))) copies = true;
        switch (op->op) {
        case CONSTANT: case TEXT: case TEXT16: case COPY: case CONVERT: case MATH:
        case NEW_LIST: case APPEND: case SET: case GET: case LENGTH: case CLONE:
        case PRINT: case DISPLAY: case COMPARE: case FIND: case COUNT: case REDUCE:
        case REVERSE: case SORT: case INSERT: case REMOVE: case POP: case EXTEND:
        case INPUT: case INPUT_INT: case CHECK_INDEX: case CHECK_SCOPE: case FINISH:
            break;
        case VIEW:
            if (!packed_scalar_loan_type(instruction_type(op->imm))) return;
            break;
        case ARRAY_STORAGE:
            if (!packed_scalar_loan_type(instruction_type(op->imm)) ||
                (op->imm & (PACK_OWNED | PACK_LAZY)) ||
                (array_mode(op->imm) != ARRAY_ZERO && array_mode(op->imm) != ARRAY_VALUES)) return;
            break;
        default: return;
        }
    }
    if (!copies) return;
    size_t slots = (size_t)fn->slots;
    int *last = allocate(slots * sizeof(*last));
    int *roots = allocate(slots * sizeof(*roots));
    int *anchors = allocate(slots * sizeof(*anchors));
    int *mutation = allocate(slots * sizeof(*mutation));
    int *first = allocate(slots * sizeof(*first));
    int *end = allocate(slots * sizeof(*end));
    int *last_loan = allocate(slots * sizeof(*last_loan));
    unsigned char *defs = allocate(slots);
    int pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op == END_BINDING && !end[op->dst]) end[op->dst] = pc;
        if (op->op >= KEEP_ALIVE) continue;
        if (op->op == FINISH && op->a && owned_type(op->imm)) return;
        if (op->op == COPY && value_slots(op->imm) != 1) return;
        last[op->a] = last[op->b] = last[op->c] = pc;
        int changed = packed_mutation_list(op);
        if (op->op == APPEND || op->op == SET || op->op == EXTEND) changed = op->dst;
        if (changed) mutation[changed] = last[changed] = pc;
        if (op->dst && changed != op->dst && defs[op->dst] < 2) ++defs[op->dst];
    }
    pc = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        ++pc;
        if (op->op >= KEEP_ALIVE || !op->dst || defs[op->dst] != 1 || !g->index[op->dst]) continue;
        if ((op->op == NEW_LIST || op->op == CLONE || op->op == ARRAY_STORAGE) &&
            packed_scalar_loan_type(instruction_type(op->imm))) {
            roots[op->dst] = op->dst;
        } else if (op->op == VIEW && packed_scalar_loan_type(instruction_type(op->imm)) &&
                   roots[op->a] && defs[op->a] == 1) {
            // A view may keep the existing lexical owner alive, not
            // retain the allocation dynamically or survive its scope.
            int owner = roots[op->a];
            roots[op->dst] = anchors[op->dst] = owner;
            if (!first[owner]) first[owner] = pc;
        } else if (op->op == COPY && packed_scalar_loan_type(op->imm) && roots[op->a] && defs[op->a] == 1) {
            if (anchors[op->a] || last[op->a] > pc) {
                int owner = roots[op->a];
                roots[op->dst] = anchors[op->dst] = owner;
                if (!first[owner]) first[owner] = pc;
            } else roots[op->dst] = op->dst;
        }
    }
    for (int j = 1; j < fn->slots; ++j) {
        int owner = anchors[j];
        if (!owner) continue;
        if (mutation[j] >= first[owner])
            mutation[owner] = mutation[j] > mutation[owner] ? mutation[j] : mutation[owner];
        if (last[j] > last_loan[owner]) last_loan[owner] = last[j];
    }
    for (int j = 1; j < fn->slots; ++j) {
        int owner = anchors[j];
        if (!owner || mutation[owner] >= first[owner] || (end[owner] && end[owner] < last_loan[owner])) continue;
        if (!g->array_anchors) g->array_anchors = allocate(slots * sizeof(*g->array_anchors));
        g->array_anchors[j] = owner;
    }
}

static void visit(int slot, Graph *g, uint64_t *live, bool write, Instruction *after) {
    if (!write && g->text_anchors && g->text_anchors[slot])
        visit(g->text_anchors[slot], g, live, false, after);
    if (!write && g->extra_text_anchors)
        for (TextAnchor *at = g->extra_text_anchors[slot]; at; at = at->next)
            visit(at->owner, g, live, false, after);
    if (!write && g->array_anchors && g->array_anchors[slot])
        visit(g->array_anchors[slot], g, live, false, after);
    int id = g->index[slot];
    if (!id) return;
    uint64_t mask = UINT64_C(1) << (id % 64);
    uint64_t *word = live + id / 64;
    if (after && !(*word & mask)) drop_after(after, slot);
    if (write) *word &= ~mask;
    else *word |= mask;
}

static void transfer(Graph *g, int pc, uint64_t *live, bool drop, bool edge) {
    Instruction *op = g->code[pc];
    if (op->op >= READ_BINDING || op->op == IF_TAG || op->op == IF_REASON) return;
    Instruction *after = drop ? op : NULL;
    bool modifies = op->dst == op->a || op->dst == op->b || op->dst == op->c ||
                    op->op == APPEND || op->op == EXTEND || op->op == SET ||
                    op->op == PAR_STORE || op->op == PAR_FOR || op->op == PAR_UNIQUE ||
                    op->op == TABLE_PUT || op->op == TABLE_REPLACE || op->op == TABLE_UPDATE ||
                    op->op == SORT || op->op == REVERSE || op->op == INSERT ||
                    row_mutation(op->op) || (op->op == NEW_LIST && path_indices(op));
    if (op->dst) visit(op->dst, g, live, !edge && !modifies, after);
    if (op->op == FAIL && typed_outcome_payload(op)) {
        for (int j = 0; j < value_slots(typed_outcome_payload(op)); ++j) visit(op->a + j, g, live, false, after);
    } else if (op->op == CATCH && typed_outcome_payload(op) && op->dst) {
        for (int j = 1; j < value_slots(typed_outcome_payload(op)); ++j) visit(op->dst + j, g, live, !edge, after);
    } else if (row_operation(op)) {
        int results = row_slots(op, 0), args = row_slots(op, 1);
        for (int j = 1; j < results; ++j) visit(op->dst + j, g, live, !edge, after);
        for (int j = 0; j < args; ++j) visit(op->a + j, g, live, false, after);
        visit(op->b, g, live, false, after);
    } else if (vector_op(op)) {
        int groups[] = {op->dst, op->a, op->b, op->c};
        for (unsigned k = 0; k < 4; ++k) {
            if (!groups[k]) continue;
            int count = vector_slots(op, k);
            for (int j = k == 0; j < count; ++j) visit(groups[k] + j, g, live, !k && !edge && !modifies, after);
        }
    } else if (op->op == INVOKE || thread_edge(op)) {
        if (op->op == THREAD_START && op->b) visit(op->b, g, live, false, after);
        for (int j = 1; j < call_outputs(op); ++j)
            visit(op->dst + j, g, live, !edge, after);
        for (int j = 0; j < call_inputs(op); ++j)
            visit(op->a + j, g, live, false, after);
    } else if (op->op == VIEW_LIST || op->op == STACK_ARGS || op->op == COV_SAMPLE) {
        int count = op->op == STACK_ARGS ? stack_slots(op) : (int)op->imm;
        for (int j = 0; j < count; ++j) visit(op->a + j, g, live, false, after);
    } else if (op->op == TEXT_JOIN || op->op == TEXT_FORMAT) {
        for (int j = 0; j < (int)(op->imm & TEXT_PARTS); ++j) visit(op->a + j, g, live, false, after);
        if (op->b && op->b != op->dst) visit(op->b, g, live, false, after);
    } else if (op->op == OPEN_VIEW) {
        for (int j = 1; j < value_slots(op->imm); ++j) visit(op->dst + j, g, live, true, after);
        visit(op->a, g, live, false, after);
    } else if ((op->op == FINISH && op->a) || op->op == KEEP_ALIVE || op->op == BORROW_VIEW) {
        for (int j = 0; j < value_slots(op->imm); ++j) visit(op->a + j, g, live, false, after);
    } else {
        visit(op->a, g, live, false, after);
        visit(op->b, g, live, false, after);
        visit(op->c, g, live, false, after);
        for (unsigned j = 1; j < path_indices(op); ++j) visit(op->c + (int)j, g, live, false, after);
    }
    if (g->list_keeps)
        for (ListKeep *keep = g->list_keeps[pc]; keep; keep = keep->next)
            visit(keep->owner, g, live, false, after);
}

static void merge(uint64_t *dst, uint64_t *src, int words) {
    for (int j = 0; j < words; ++j) dst[j] |= src[j];
}

static void live_out(Graph *g, Block *b, uint64_t *live) {
    memset(live, 0, sizeof(uint64_t) * g->words);
    for (int j = 0; j < 2; ++j) {
        if (b->next[j] >= 0) merge(live, g->blocks[b->next[j]].in, g->words);
    }
}

static void lifetimes(Graph *g, Instance *fn) {
    size_t bytes = sizeof(uint64_t) * g->words;
    uint64_t *live = allocate(bytes);
    for (int j = 0; j < g->count; ++j) {
        g->blocks[j].in = allocate(bytes);
        g->blocks[j].arrivals = allocate(bytes);
    }
    for (int j = 1; j <= fn->arguments; ++j) visit(j, g, g->blocks[0].arrivals, false, NULL);
    bool changed;
    do {
        changed = false;
        for (int j = g->count - 1; j >= 0; --j) {
            Block *b = &g->blocks[j];
            live_out(g, b, live);
            for (int pc = b->end; pc > b->begin;) transfer(g, --pc, live, false, false);
            if (memcmp(b->in, live, bytes)) {
                memcpy(b->in, live, bytes);
                changed = true;
            }
        }
    } while (changed);
    for (int j = 0; j < g->count; ++j) {
        Block *b = &g->blocks[j];
        live_out(g, b, live);
        Instruction *last = g->code[b->end - 1];
        if (terminator(last)) {
            transfer(g, b->end - 1, live, false, true);
            if (tag_arm(last) && !(last->imm & TAG_FIRST)) {
                merge(live, b->arrivals, g->words);
                memset(b->arrivals, 0, bytes);
            }
            for (int k = 0; k < 2; ++k) {
                if (b->next[k] >= 0) merge(g->blocks[b->next[k]].arrivals, live, g->words);
            }
            live_out(g, b, live);
        }
        for (int pc = b->end; pc > b->begin;) {
            Instruction *op = g->code[--pc];
            transfer(g, pc, live, !terminator(op), false);
        }
    }
    Instruction head = {.token = fn->function->name, .profile = fn->profile, .next = fn->first};
    Instruction *prev = &head;
    for (int j = 0; j < g->count; ++j) {
        Block *b = &g->blocks[j];
        Instruction *first = g->code[b->begin];
        while (prev->next != first) prev = prev->next;
        if (first->op == LABEL) prev = first;
        for (int k = 0; k < g->words; ++k) {
            uint64_t dead = b->arrivals[k] & ~b->in[k];
            while (dead) {
                int id = k * 64 + __builtin_ctzll(dead);
                drop_after(prev, g->slots[id]);
                dead &= dead - 1;
            }
        }
    }
    fn->first = head.next;
}

static bool expand_copies(Instance *fn) {
    bool local_text = false;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == TEXT_FORMAT && op->scratch) local_text = true;
        if (op->op != COPY || vector_type(op->imm) || !record(op->imm)) continue;
        Record *r = record(op->imm);
        int n = value_slots(op->imm);
        op->imm = r->flat[0];
        for (int j = 1; j < n; ++j) {
            Instruction *i = allocate(sizeof(Instruction));
            *i = *op;
            ++i->dst;
            ++i->a;
            i->imm = r->flat[j];
            op->next = i;
            op = i;
        }
    }
    return local_text;
}

typedef struct {
    Instruction *source;
    int block;
    bool seen;
    uint32_t upper_plus_one;
} TextUse;

static void escape(TextUse *slot) {
    if (slot->source) slot->source->scratch = 0;
    slot->upper_plus_one=0;
    slot->seen = true;
}

static uint32_t format_stack_upper(unsigned blocks) {
    size_t capacity;
    return format_fixed_capacity(blocks,&capacity)?(uint32_t)capacity+1:0;
}

/* An already bounded local formatting buffer cannot contain more bytes
 * than its payload. Reuse that bound across same-block text copies,
 * without treating it as a fixed string type or moving any lifetimes. */
static uint32_t local_format_upper(TextUse *part,int block) {
    if (part->block!=block || !part->upper_plus_one) return 0;
    if (!part->source) return part->upper_plus_one;
    unsigned blocks=(unsigned)(part->source->imm>>16);
    if (!blocks) blocks=part->source->scratch;
    return format_stack_upper(blocks);
}

static void bound_local_interpolation(Instruction *op,TextUse *input,int block) {
    if (op->op!=TEXT_FORMAT || op->scratch!=UINT32_MAX) return;
    size_t bytes=TEXT_PREFIX+1;
    bool chained=false;
    for (unsigned k=0;k<(op->imm&TEXT_PARTS);++k) {
        Type type=(unsigned char)op->text[k];
        size_t extra;
        if (byte_string(type)) {
            uint32_t upper=local_format_upper(input+k,block);
            if (!upper) return;
            chained |= input[k].source!=NULL;
            extra=upper-1;
        } else {
            if (type&LIST) return;
            extra=formatted_width(type);
            if (!extra) return;
        }
        if (!format_length_step(bytes,MAX_STACK,extra,&bytes)) return;
    }
    // This is composition of an already bounded local format, not a
    // replacement for general range analysis of ordinary text values.
    if (chained) op->scratch=(unsigned)((bytes+15)/16);
}

static void text_storage(Instance *fn, Graph *g) {
    TextUse *slots = allocate(sizeof(TextUse) * ((size_t)fn->slots + 1));
    for (int j = 0; j <= fn->arguments; ++j) slots[j].seen = true;
    for (int j = 0; j < g->count; ++j) {
        Block *block = g->blocks + j;
        for (int pc = block->begin; pc < block->end; ++pc) {
            Instruction *op = g->code[pc];
            if (op->op >= READ_BINDING || op->op == IF_TAG || op->op == IF_REASON) continue;
            TextUse *dst = slots + op->dst, *input = slots + op->a;
            if (dst->seen) escape(dst);
            if (op->dst) {
                int outputs=instruction_output_slots(op);
                for (int k=1;k<outputs && k<fn->slots-op->dst;++k)
                    dst[k].upper_plus_one=0;
            }
            if ((input->source || input->upper_plus_one) && input->block != j) escape(input);
            if ((slots[op->b].source || slots[op->b].upper_plus_one) && slots[op->b].block != j) escape(slots + op->b);
            switch (op->op) {
            case TEXT:
                if (!dst->seen && op->imm<=MAX_LENGTH)
                    *dst=(TextUse){.block=j,.seen=true,.upper_plus_one=(uint32_t)op->imm+1};
                break;
            case COPY:
                if (string(op->imm) && !dst->seen &&
                    (input->source || (input->upper_plus_one && input->block==j)))
                    *dst = *input;
                else escape(input);
                break;
            case TEXT_FORMAT: case TEXT_JOIN:
                if (!dst->seen) bound_local_interpolation(op,input,j);
                if (op->op == TEXT_FORMAT && op->scratch) {
                    if (dst->seen) op->scratch = 0;
                    else *dst = (TextUse){.source=op,.block=j,.seen=true,
                        .upper_plus_one=format_stack_upper(op->scratch)};
                } else if (op->op==TEXT_FORMAT && (op->imm>>16) && !dst->seen) {
                    *dst=(TextUse){.block=j,.seen=true,.upper_plus_one=format_stack_upper((unsigned)(op->imm>>16))};
                }
                for (int k = 0; k < (int)(op->imm & TEXT_PARTS); ++k) {
                    TextUse *part = input + k;
                    if (part->source && part->block != j) escape(part);
                    part->seen = true;
                }
                break;
            case COMPARE: case LENGTH: case PRINT: case DISPLAY: case PARSE_INT: case GET: case ARRAY_STORAGE:
            case CHECK_INDEX: case PREFETCH:
            case COUNT: case FIND: case SUBSTRING: case CONCAT:
                break;
            case STRING_OP:
                if ((op->imm & 255) != STARTS && (op->imm & 255) != ENDS) escape(input);
                escape(slots + op->b);
                break;
            case TASK_SPAWN: case TASK_AWAIT: case THREAD_START: case THREAD_JOIN: case PAR_FOR: case INVOKE:
                for (int k = 0; k < call_inputs(op); ++k) escape(input + k);
                for (int k = 0; k < call_outputs(op); ++k) escape(dst + k);
                if (op->op == THREAD_START && op->b) escape(slots + op->b);
                break;
            case STACK_ARGS:
                for (int k = 0; k < stack_slots(op); ++k) escape(input + k);
                break;
            case ROW_APPEND: case ROW_SET: case ROW_INSERT: case ROW_GET: case ROW_REMOVE:
                for (int k = row_slots(op, 1); k; --k) escape(input + k - 1);
                for (int k = row_slots(op, 0); k; --k) escape(dst + k - 1);
                break;
            case FINISH: case BORROW_VIEW: case KEEP_ALIVE:
                if (op->a) for (int k = 0; k < value_slots(op->imm); ++k) escape(input + k);
                break;
            case FAIL:
                if (typed_outcome_payload(op))
                    for (int k = 0; k < value_slots(typed_outcome_payload(op)); ++k) escape(input + k);
                else escape(input);
                break;
            case CATCH:
                if (op->dst && typed_outcome_payload(op))
                    for (int k = 0; k < value_slots(typed_outcome_payload(op)); ++k) escape(dst + k);
                break;
            case DB_WRITE:
                for (int k = 0; k < (int)op->imm; ++k) escape(slots + op->b + k);
                escape(input);
                break;
            default:
                escape(input);
                escape(slots + op->b);
                break;
            }
            dst->seen = true;
            input->seen = true;
            slots[op->b].seen = true;
            escape(slots + op->c);
        }
    }
    unsigned unhandled = 0;
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->op == TEXT_FORMAT && op->scratch == UINT32_MAX) fn->format_bounds = true;
        else if (op->op == TEXT_FORMAT && op->scratch) {
            op->imm |= (uint64_t)op->scratch << 16;
            op->reasons = 0;
        }
        unhandled |= op->reasons & ~op->handled;
    }
    if (!(unhandled & (1u << E_MEMORY))) fn->reason_mask &= ~(1u << E_MEMORY);
}

/* A managed text copy whose new value is immediately dead need not
 * retain its source at all. Replacing COPY + DROP of that destination
 * by just DROP preserves clearing any previous destination generation
 * and leaves the source's independently scheduled destruction intact.
 * This runs after the ownership/lifetime checks have inserted drops,
 * before storage groups and their native representations are selected. */
static void eliminate_dead_text_copies(Instance *fn) {
    if (fn->resources || fn->graph || fn->pointers) return;
    Instruction **link = &fn->first;
    while (*link) {
        Instruction *op = *link, *drop = op->next;
        if (op->op == COPY && string((Type)op->imm) && !text_view_type((Type)op->imm) &&
            op->dst > fn->arguments && op->a && !op->b && !op->c && !op->reasons &&
            !op->target && !op->contract && !op->resource && drop && drop->op == DROP &&
            drop->dst == op->dst && !drop->a && !drop->b && !drop->c &&
            !drop->target && !drop->reasons && drop->profile == op->profile)
            *link = drop;
        link = &(*link)->next;
    }
}

void check_flow(Instance *fn) {
    if (fn->scalar_locals) lower_scalar_fields(fn);
    bool local_text = expand_copies(fn);
    if (fn->pointers && fn->pointers->child_groups) project_lifetimes(fn);
    Record *tracked = is_constructor(fn->function) ? record(fn->result) : output_fields(fn);
    GraphScratch scratch;
    Graph g = graph(fn, tracked || fn->resources ? NULL : &scratch);
    if (g.row_addresses) check_row_addresses(&g);
    if (tracked) initialized_fields(&g, fn, tracked);
    if (local_text) text_storage(fn, &g);
    bool decisions = false, labels = false;
    for (int j = 0; j < g.count; ++j) {
        Instruction *first = g.code[g.blocks[j].begin];
        labels |= first->op == LABEL && first->imm == GOTO_DIRECT;
        decisions |= g.code[g.blocks[j].end - 1]->direction != 0;
    }
    if (labels) mark_paths(&g, false);
    if (decisions) mark_paths(&g, true);
    Work key_loans = {0}, value_loans = {0}, list_loans = {0};
    ownership(&g, fn, &key_loans, &value_loans, &list_loans);
    table_element_loans(&g, fn, &key_loans, true);
    table_element_loans(&g, fn, &value_loans, false);
    list_element_loans(&g, fn, &list_loans);
    if (g.addresses && fn->resources) atomic_lifetimes(&g, fn);
    if (fn->resources) {
        for (Instruction *op = fn->first; op; op = op->next)
            if (op->op == GROUP_ADD && !op->inactive) op->group->active = true;
    }
    prune_dead_cleanup(&g, fn);
    if (fn->resources || g.outputs) {
        fn->graph = allocate(sizeof(Graph));
        *fn->graph = g;
    }
    if (owners(&g, fn, false)) {
        local_text_anchors(&g, fn);
        straight_scalar_anchors(&g, fn);
        lifetimes(&g, fn);
        eliminate_dead_text_copies(fn);
    }
    Instruction **tail = &fn->first;
    size_t pc = 0;
    fn->last = NULL;
    while (*tail) {
        Instruction *op = *tail;
        if (op->op == PROOF_SITE) op->obligation->pc = pc;
        bool empty = ((op->op >= GROUP_ENTER && op->op <= GROUP_EXIT) ||
                      (duty_checkpoint(op) && op->group && !op->group->needed)) && !op->group->active;
        bool untracked = op->resource && !op->resource->cleanup && !op->resource->record->worker;
        if ((op->op >= KEEP_ALIVE && !duty_checkpoint(op)) || empty || untracked) *tail = op->next;
        else {
            ++pc;
            fn->last = op;
            tail = &op->next;
        }
    }
}

void collect_orphans(Instance *fn) {
    if (fn->resources) duties(fn->graph, fn, true);
}

void check_duties(Instance *fn) {
    if (fn->resources) duties(fn->graph, fn, false);
    for (ResultUse *use = fn->result_uses; use; use = use->next)
        for (size_t j = 0; j < target_count(use->call); ++j)
            protect_existing(use, target_at(use->call, j));
}
