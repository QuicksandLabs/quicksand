#include "parallel_loop.h"
#include "check.h"
#include "context.h"
#include "effects.h"

typedef struct {
    Check *check;
    ParallelLoop *loop;
    Variable *output;
    Variable *inputs[PAR_ARGUMENTS];
    int count;
} Captures;

static bool scalar(Type type) {
    return integer(type) || floating(type) || unqualified(type) == BOOL;
}

static bool packed(Type type) {
    return type < 256 && (type & LIST) && scalar(element(type));
}

void validate_parallel(Instance *caller, Instruction *op) {
    bool store = op->op == PAR_STORE;
    Instance *worker = store ? caller : op->callee;
    if (!worker || !worker->function->parallel || worker->arguments < 2 ||
        worker->arguments > PAR_ARGUMENTS || worker->function->count != worker->arguments)
        fatal("invalid parallel kernel");
    Type output = worker->function->parallel->output ? worker->args[worker->arguments - 1] : UNKNOWN;
    if (store) {
        if (!packed(output) || op->imm != output || op->dst != worker->arguments ||
            !op->a || !op->b || op->c || op->reasons)
            fatal("invalid parallel store");
    } else {
        if (!op->a || op->b || !!op->dst != !!output || (op->imm & 255) != output ||
            !integer(worker->args[0]) || worker->args[0] != worker->args[1] ||
            worker->args[0] != ((op->imm >> 8) & 255) || parallel_flags(op->imm) != worker->function->parallel->flags ||
            worker->result != (parallel_flags(op->imm) & PAR_REDUCE ? output : VOID))
            fatal("invalid parallel invocation");
        for (int i = 2; i < worker->arguments; ++i)
            if (!scalar(worker->args[i]) && !packed(worker->args[i])) fatal("invalid parallel argument");
    }
}

void prepare_first_touch(Instance *fn) {
    Instruction *first = fn->first;
    for (; first; first = first->next)
        if (first->op == PAR_FOR && !first->inactive && (parallel_flags(first->imm) & PAR_FIRST_TOUCH)) break;
    if (!first) return;
    Instruction **origin = allocate(sizeof(*origin) * (size_t)fn->slots);
    for (Instruction *op = fn->first; op; op = op->next) {
        if (op->inactive || !op->dst) continue;
        if (op->op == ARRAY_STORAGE) {
            uint64_t count = op->imm >> 32;
            Type type = instruction_type(op->imm);
            origin[op->dst] = array_mode(op->imm) == ARRAY_ZERO && packed(type) &&
                              count * element_bytes(element(type)) >= 2 * STACK_GRANULE ? op : NULL;
        } else if (op->op == COPY) origin[op->dst] = origin[op->a];
        else if (op->op == PAR_FOR && (parallel_flags(op->imm) & PAR_FIRST_TOUCH) && origin[op->dst])
            origin[op->dst]->imm |= PACK_LAZY;
    }
}

static bool named(Node *n, Token *name) {
    return n && name && n->kind == IDENT && is(n->token, name->text);
}

static void write_target(Captures *c, Node *n) {
    Node *place = n->a;
    Node *base = place->kind == INDEX ? place->a : place;
    if (base->kind != IDENT) error(place->token, "parallel writes require a named variable or a disjoint element");
    if (named(base, c->loop->index)) error(base->token, "cannot change the parallel loop index");
    Variable *v = lookup(c->check, base->token, false);
    if (!v) return;
    if (v->collection || v->owner || v->pin || v->output)
        error(base->token, "cannot write this borrowed or pinned variable in a parallel loop");
    Type type = v->ref.type;
    if (place->kind == INDEX) {
        if (c->loop->flags & PAR_REDUCE)
            error(base->token, "parallel reduction cannot write a shared element");
        if (!packed(type)) error(base->token, "parallel writes require a packed numeric or bool array");
        if (!named(place->b, c->loop->index))
            error(place->token, "parallel write is not disjoint, index '%s' with '%s'",
                  base->token->text, c->loop->index->text);
    } else {
        if (!(c->loop->flags & PAR_REDUCE))
            error(base->token, "loop-carried dependency on '%s' requires a reduction", base->token->text);
        if (n->kind != UPDATE || n->mode != ADD || !(integer(type) || floating(type)))
            error(base->token, "reduce(+) requires a numeric += or ++ update");
    }
    if (c->output && c->output != v) error(base->token, "parallel loop has more than one writable capture");
    c->output = v;
    c->loop->output = base->token;
}

static void capture(Captures *c, Token *name) {
    if (is(name, c->loop->index->text)) return;
    Variable *v = lookup(c->check, name, false);
    if (!v) return;
    if (v == c->output) {
        if (c->loop->flags & PAR_REDUCE)
            error(name, "parallel reduction cannot read the partial result");
        error(name, "parallel access to '%s' must use its own iteration index '%s'",
              name->text, c->loop->index->text);
    }
    for (int i = 0; i < c->count; ++i)
        if (c->inputs[i] == v) return;
    if (c->count >= PAR_ARGUMENTS - 2 - (c->output != NULL)) error(name, "too many parallel captures");
    if (v->owner || v->collection || v->fuel || v->pin || (!scalar(v->ref.type) && !packed(v->ref.type)))
        error(name, "parallel input '%s' must be a scalar or a packed numeric or bool array", name->text);
    c->inputs[c->count++] = lookup(c->check, name, true);
}

static void scan(Captures *c, Node *list, bool reads, unsigned depth) {
    for (Node *n = list; n; n = n->next) {
        if (depth > 4 * MAX_DEPTH) error(n->token, "parallel loop body too deep");
        bool skip = false;
        switch (n->kind) {
        case ASSIGN: case UPDATE:
            if (!reads) write_target(c, n);
            else if (named(n->a, c->loop->output)) skip = true;
            break;
        case METHOD:
            if (reads && named(n->a, c->loop->output) && is(n->name, "len")) skip = true;
            break;
        case INDEX:
            if (reads && named(n->a, c->loop->output) && named(n->b, c->loop->index)) skip = true;
            break;
        case IDENT:
            if (reads) capture(c, n->token);
            break;
        case GOTO: case GOTO_LABEL:
            error(n->token, "goto and labels are not allowed in a parallel kernel");
        case RETURN: case BREAK: case BECOME:
            error(n->token, "cannot exit a parallel loop early");
        case ATOMIC_DECL: case SPAWN: case AWAIT: case PERFORM: case THREAD_SCOPE: case APPLY: case TRANSACTION_BODY: case PARALLEL_LOOP:
        case WHILE: case FOR: case EACH: case COMPREHENSION: case QUANTIFIER: case GENERATOR:
            unsupported(n->token, "nested loop or scope in a parallel kernel");
        default: break;
        }
        if (!skip) scan(c, n->a, reads, depth + 1);
        scan(c, n->b, reads, depth + 1);
        scan(c, n->c, reads, depth + 1);
        scan(c, n->d, reads, depth + 1);
    }
}

static bool invariant_limit(Node *n, unsigned depth) {
    if (depth > 4 * MAX_DEPTH) error(n->token, "parallel limit too deep");
    if (n->kind == IDENT || n->kind == LITERAL) return true;
    if (n->kind == METHOD) return n->a->kind == IDENT && is(n->name, "len") && !n->b;
    if (n->kind == CAST || n->kind == UNARY) return invariant_limit(n->a, depth + 1);
    return n->kind == BINARY && invariant_limit(n->a, depth + 1) && invariant_limit(n->b, depth + 1);
}

static void endpoints(Check *s, ParallelLoop *loop, Ref *args) {
    Node *n = loop->node.a;
    Node *first, *last;
    Type declared = UNKNOWN;
    if (n->kind == EACH) {
        if (n->a || n->b->kind != RANGE) error(n->token, "parallel loop requires a counted index range");
        loop->index = n->name;
        first = n->b->a;
        last = n->b->b;
    } else {
        Node *init = n->a, *test = n->b, *step = n->c;
        if (!init || init->kind != ASSIGN || init->a->kind != IDENT || init->name ||
            init->bound || init->mode == 1 || init->mode == 3)
            error(n->token, "parallel loop requires a local counter initializer");
        loop->index = init->a->token;
        if (!test || test->kind != CHAIN || test->b->next || !named(test->a, loop->index) ||
            (test->b->mode != LT && test->b->mode != LE))
            error(n->token, "parallel condition must test the counter against an upper limit");
        if (!step || step->kind != UPDATE || !named(step->a, loop->index) || step->mode != ADD ||
            (step->b && (step->b->kind != LITERAL || step->b->token->kind != NUMBER ||
                        strcmp(step->b->token->text, "1"))))
            error(n->token, "parallel counter must increase by one");
        if (test->b->mode == LT) loop->flags |= PAR_EXCLUSIVE;
        first = init->b;
        last = test->b->a;
        declared = concrete_type(s, loop->index, init->type);
        if (!invariant_limit(last, 0)) error(last->token, "parallel limit must be loop invariant");
    }
    if (lookup(s, loop->index, false)) error(loop->index, "parallel counter must be local to the loop");
    Ref lo = snapshot(s, first->token, value(s, first, declared), false);
    Ref hi = value(s, last, UNKNOWN);
    Type type = n->kind == EACH ? type_concrete_join(lo.type, hi.type, n->token) : lo.type;
    if (!integer(type) || (type & TAINT)) error(n->token, "parallel range requires untainted integer endpoints");
    args[0] = convert(s, first->token, lo, type, false);
    args[1] = convert(s, last->token, hi, type, false);
}

static Token *internal_name(Token *site, char *name) {
    Token *t = allocate(sizeof(*t));
    *t = *site;
    t->text = name;
    t->length = (uint32_t)strlen(name);
    t->kind = NAME;
    return t;
}

static Node *generated(Kind kind, Token *site, Node *a, Node *b) {
    Node *n = allocate(sizeof(*n));
    *n = (Node){.kind = kind, .token = site, .a = a, .b = b};
    return n;
}

static void build_worker(Captures *c) {
    ParallelLoop *loop = c->loop;
    Function *f = &loop->worker;
    Token *site = loop->node.token;
    Function *parent = c->check->instance->function;
    int count = 2 + c->count + (c->output != NULL);
    if (f->body) {
        if (f->count != count) error(site, "parallel capture list changed between specializations");
        for (int j = 0; j < c->count; ++j)
            if (!is(f->params[j + 2].name, c->inputs[j]->name->text))
                error(site, "inconsistent parallel capture");
        return;
    }
    f->name = internal_name(site, format("%s.par%u", parent->name->text, loop->ordinal));
    f->count = count;
    f->params = allocate(sizeof(*f->params) * (size_t)count);
    f->params[0].name = internal_name(site, "$begin");
    f->params[1].name = internal_name(site, "$end");
    for (int j = 0; j < c->count; ++j) f->params[j + 2].name = c->inputs[j]->name;
    if (c->output) f->params[count - 1].name = loop->output;
    Node *lo = generated(IDENT, f->params[0].name, NULL, NULL);
    Node *hi = generated(IDENT, f->params[1].name, NULL, NULL);
    Node *body = loop->node.a;
    Node *each_loop = generated(EACH, body->token, NULL, generated(RANGE, site, lo, hi));
    each_loop->name = loop->index;
    each_loop->d = body->d;
    each_loop->alignment = body->alignment;
    each_loop->unroll = body->unroll;
    each_loop->peel = body->peel;
    each_loop->interleave = body->interleave;
    if (loop->flags & PAR_REDUCE) {
        Node *result = generated(IDENT, loop->output, NULL, NULL);
        each_loop->next = generated(RETURN, site, result, NULL);
    }
    f->body = generated(BLOCK, site, each_loop, NULL);
}

static bool mentions(Node *n, Token *name) {
    return n && (named(n, name) || mentions(n->a, name) || mentions(n->b, name));
}

typedef enum { NO_CHUNKS, SINGLE_CHUNK, MULTIPLE_CHUNKS } Schedule;

static Schedule schedule(ParallelLoop *loop, Ref *ends, Type type) {
    if (!ends[0].known || !ends[1].known) return MULTIPLE_CHUNKS;
    bool exclusive = loop->flags & PAR_EXCLUSIVE;
    int order = compare_numbers(ends[0].type, ends[0].bits, ends[1].bits);
    if (order > 0 || (!order && exclusive)) return NO_CHUNKS;
    if (loop->flags & (PAR_FIRST_TOUCH | PAR_ADAPTIVE)) return MULTIPLE_CHUNKS;
    uint64_t grain = loop->grain ? loop->grain : PAR_DEFAULT_GRAIN;
    if (type & LIST) {
        uint64_t units = PAR_ALIGNMENT / element_bytes(element(type));
        grain = (grain - 1) / units * units + 1;
    }
    uint64_t distance = ends[1].bits - ends[0].bits;
    return distance < grain || (exclusive && distance == grain) ? SINGLE_CHUNK : MULTIPLE_CHUNKS;
}

static void single_chunk(Check *s, Token *site, Instance *worker, int first, int count, int dst, Type type) {
    if (type & LIST) {
        fallible(s, emit(s, site, PAR_UNIQUE, dst, 0, 0, type), ERROR);
        emit(s, site, COPY, first + count, dst, 0, type);
    } else if (type) emit(s, site, CONSTANT, first + count, 0, 0, 0);
    int result = slots(s, site, worker->results);
    Instruction *call = emit(s, site, INVOKE, result, first, 0, worker->result);
    call->callee = worker;
    fallible(s, call, 0);
    if (worker->result != VOID) {
        Ref sum = math_op(s, site, ADD, reference(dst, type), reference(result, type));
        emit(s, site, COPY, dst, sum.slot, 0, type);
    }
}

void check_parallel(Check *s, Node *n) {
    ParallelLoop *loop = (ParallelLoop *)n;
    Token *site = n->token;
    if (s->contract || s->unevaluated || s->comptime_budget)
        error(site, "parallel loop requires a runtime context");
    context_binding(s, SCHED_SLOT);
    if (restricted_thread(s)) error(site, "a parallel loop cannot cross a scoped allocator, authority or work budget");
    if (stateful_handler(s)) unsupported(site, "a parallel loop under a stateful handler");
    if (s->program->library) unsupported(site, "parallel loops in C exports");
    Captures c = {.check = s, .loop = loop};
    Ref args[2];
    endpoints(s, loop, args);
    scan(&c, n->a->d, false, 0);
    if ((loop->flags & PAR_REDUCE) && !c.output) error(site, "reduce(+) requires a shared accumulator");
    if ((loop->flags & PAR_FIRST_TOUCH) && !c.output) error(site, "first_touch requires a parallel array write");
    if (n->a->kind == FOR && (loop->flags & PAR_REDUCE) && mentions(n->a->b->b->a, loop->output))
        error(site, "parallel limit depends on the reduction variable");
    scan(&c, n->a->d, true, 0);
    build_worker(&c);
    int count = c.count + 2;
    Type types[PAR_ARGUMENTS];
    Type type = c.output ? c.output->ref.type : UNKNOWN;
    Schedule plan = schedule(loop, args, type);
    if (plan == SINGLE_CHUNK && (loop->flags & PAR_EXCLUSIVE))
        args[1] = constant(s, site, args[1].type, args[1].bits - 1);
    int first = plan == NO_CHUNKS ? 0 : slots(s, site, count + (plan == SINGLE_CHUNK && c.output));
    for (int j = 0; j < count; ++j) {
        Ref v = j < 2 ? args[j] : c.inputs[j - 2]->ref;
        types[j] = v.type;
        if (first) emit(s, site, COPY, first + j, v.slot, 0, v.type);
    }
    int dst = 0;
    if (c.output) {
        lookup(s, loop->output, true);
        writable(s, c.output, loop->output, true);
        dst = c.output->ref.slot;
        types[count] = type;
        if (first) emit(s, site, MUTATE_BINDING, dst, 0, 0, 0);
    }
    Instance *worker = specialize_profile(s->program, &loop->worker, types, s->call_depth + 1,
                                          s->context, s->profile);
    if (worker->active || worker->result != (loop->flags & PAR_REDUCE ? type : VOID))
        error(site, "parallel loop has an invalid result");
    if (plan == NO_CHUNKS) return;
    if (plan == SINGLE_CHUNK) {
        single_chunk(s, site, worker, first, count, dst, type);
        return;
    }
    uint64_t info = parallel_plan(type, types[0], loop->flags, ADD, loop->grain);
    Instruction *op = emit(s, site, PAR_FOR, dst, first, 0, info);
    op->callee = worker;
    op->reasons = (1u << E_MEMORY) | (1u << E_DENIED);
    if ((integer(type) && !(type & WRAP)) || width(types[0]) == 64) op->reasons |= 1u << P_OVERFLOW;
    fallible(s, op, families(op->reasons));
}

void check_parallel_effects(Program *p) {
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->function->parallel) continue;
        unsigned effects = i->effects & ~(1u << EFFECT_PANIC);
        if (effects)
            error(i->function->start, "effect '%s' is not allowed in a parallel loop",
                  effect_name((unsigned)__builtin_ctz(effects)));
        if (i->reason_mask & ((1u << P_CUSTOM) | (1u << E_CUSTOM)))
            error(i->function->start, "parallel loop cannot transfer a custom failure payload");
    }
}
