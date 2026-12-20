#include "trial_check.h"
#include "sim_actions.h"
#include "context.h"

bool property_test(Function *f) {
    return f->trial && f->trial->draws;
}

static bool named(Node *n, Token *name) {
    return n && n->kind == IDENT && is(n->token, name->text);
}

static void leave_case(Check *s, Node *n) {
    if (trial_generator(s->instance->function)) {
        Instruction *exit = emit(s, n->token, FAIL, 0, 0, 0, NONE);
        exit->trial_guard = true;
        fallible(s, exit, NONE);
        exit->handled = 0;
        exit->target = NULL;
        s->instance->reason_mask |= ABSENT_MASK;
    } else {
        Node finish = {.kind = RETURN, .token = n->token};
        statement(s, &finish);
        s->instance->last->trial_guard = true;
    }
}

TrialSite *trial_site(Check *s, Node *n, TrialAction action, Type type, int dst, int a, int b) {
    TrialSite *site = allocate(sizeof(*site));
    site->node = n;
    site->owner = s->instance;
    site->name = n->name;
    site->type = type;
    site->action = action;
    Instruction *op = emit(s, n->token, TRIAL, dst, a, b, type);
    op->trial = site;
    if (dst) {
        Label *valid = label();
        jump(s, n->token, IF_TRUE, dst + 1, valid);
        s->instance->last->trial_guard = true;
        leave_case(s, n);
        bind_label(s, valid);
    }
    return site;
}

static void assume(Check *s, Node *n, Node *condition) {
    Ref test = predicate(s, condition);
    Label *pass = label();
    jump_predicate(s, condition->token, IF_TRUE, condition, test, pass, 0);
    trial_site(s, n, TRIAL_REJECT, VOID, 0, 0, 0);
    leave_case(s, n);
    bind_label(s, pass);
}

static void infer_from(Type *result, Type type, Token *where) {
    if (!type || (type & TYPE_VARIABLE)) return;
    if (*result && *result != type) error(where, "conflicting uses of property '%s', specify its type", where->text);
    *result = type;
}

static void infer_type(Module *module, Node *list, Token *name, Type *result, unsigned depth) {
    if (depth > 4 * MAX_DEPTH) error(name, "test expression too deeply nested");
    for (Node *n = list; n; n = n->next) {
        if (n->token && n->token->start > name->start) {
            if (n->kind == CALL && n->a->kind == IDENT) {
                int index = 0;
                for (Node *a = n->b; a; a = a->next, ++index) {
                    if (!named(a->a, name)) continue;
                    Function *f = resolve(module, n->a->token);
                    if (!f) continue;
                    int j = index;
                    if (a->name) {
                        for (j = 0; j < f->count; ++j)
                            if (is(a->name, f->params[j].name->text)) break;
                    }
                    if (j < f->count) infer_from(result, f->params[j].type, name);
                }
            }
            if (n->kind == ASSIGN && n->type && named(n->b, name)) infer_from(result, n->type, name);
            if ((n->kind == ASSUME || n->kind == ASSERT || n->kind == IF || n->kind == WHILE) &&
                named(n->a, name)) infer_from(result, BOOL, name);
        }
        Node *parts[] = {n->a, n->b, n->c, n->d};
        for (unsigned i = 0; i < sizeof(parts) / sizeof(*parts); ++i)
            if (parts[i]) infer_type(module, parts[i], name, result, depth + 1);
    }
}

static bool endpoint(Node *n, Token *name) {
    if (literal(n)) return true;
    if (n->kind == IDENT) return !named(n, name);
    return n->kind == METHOD && is(n->name, "len") && !n->b && n->a->kind == IDENT && !named(n->a, name);
}

static bool constrained_value(Node *n, Token *name, bool length) {
    if (!length) return named(n, name);
    return n->kind == METHOD && is(n->name, "len") && !n->b && named(n->a, name);
}

bool trial_bounds(Node *condition, Token *name, Node **lower, Node **upper, unsigned *flags, bool length) {
    if (!condition || condition->kind != CHAIN) return false;
    Node *left = condition->a;
    for (Node *part = condition->b; part; part = part->next) {
        Node *right = part->a;
        bool first = constrained_value(left, name, length);
        if (first == constrained_value(right, name, length)) return false;
        Node *edge = first ? right : left;
        if (!endpoint(edge, name)) return false;
        Operator op = part->mode;
        if (op == EQ && !part->next && !*flags) {
            *lower = *upper = edge;
            *flags = DRAW_LOW | DRAW_HIGH;
            return true;
        }
        if (op != LT && op != LE && op != GT && op != GE) return false;
        bool low = first == (op == GT || op == GE);
        bool strict = op == GT || op == LT;
        Node **selected = low ? lower : upper;
        if (*selected) return false;
        *selected = edge;
        *flags |= low ? DRAW_LOW : DRAW_HIGH;
        if (strict) *flags |= low ? DRAW_EXCLUSIVE_LOW : DRAW_EXCLUSIVE_HIGH;
        left = right;
    }
    return *flags != 0;
}

static Function *default_generator(Module *source, Type type, bool local) {
    for (Function *f = source->functions; f; f = f->next) {
        if (!trial_generator(f) || !f->trial->automatic || f->result != type) continue;
        if (local || !private_name(f->name)) return f;
    }
    return NULL;
}

static Ref property_number(Check *s, Node *n, bool *constrained) {
    Type t = n->type;
    if (!t) infer_type(s->module, s->instance->function->body, n->name, &t, 0);
    if (!t) error(n->name, "cannot infer type of property '%s', specify its type", n->name->text);
    if (t & TAINT) error(n->name, "generate an ordinary value before applying a label");
    Function *provider = default_generator(s->module, t, true);
    Record *r = record(t);
    if (!provider && r && r->module && r->module != s->module)
        provider = default_generator(r->module, t, false);
    if (provider) {
        Node *call = allocate(sizeof(Node));
        Node *name = allocate(sizeof(Node));
        *name = (Node){.kind = IDENT, .token = n->name};
        *call = (Node){.kind = CALL, .token = n->name, .a = name};
        return invoke_bound(s, call, provider, (Ref){0}, NULL, NULL);
    }
    if (sequence(t)) return trial_sequence(s, n, t, constrained);
    if (r) return trial_record(s, n, r);
    if (t != BOOL && !integer(t) && !floating(t))
        error(n->name, "no generator for property type %s", type_string(t));
    Ref low = {0}, high = {0};
    Node *lower = NULL, *upper = NULL;
    unsigned flags = 0;
    if (integer(t) && trial_bounds(n->b, n->name, &lower, &upper, &flags, false)) {
        if (lower) low = convert(s, lower->token, value(s, lower, t), t, false);
        if (upper) high = lower == upper ? low : convert(s, upper->token, value(s, upper, t), t, false);
        *constrained = true;
    } else flags = 0;
    int dst = slots(s, n->name, 2);
    TrialSite *site = trial_site(s, n, DRAW_VALUE, t, dst, low.slot, high.slot);
    site->flags = flags;
    if (integer(t)) {
        uint64_t first = trial_order(t, -negative_limit(t)), last = trial_order(t, maximum(t));
        site->low = low.known ? trial_order(t, low.bits) : first;
        site->high = high.known ? trial_order(t, high.bits) : last;
        site->dynamic = (low.slot && !low.known) || (high.slot && !high.known);
        bool invalid = false;
        if ((flags & DRAW_EXCLUSIVE_LOW) && low.known) invalid = site->low++ == last;
        if ((flags & DRAW_EXCLUSIVE_HIGH) && high.known) invalid |= site->high-- == first;
        if (invalid || site->low > site->high) error(n->name, "impossible property range for '%s'", n->name->text);
    } else site->high = t == BOOL ? 1 : UINT64_MAX;
    return reference(dst, t);
}

Ref trial_default(Check *s, Node *n) {
    if (!s->instance->function->trial || !n->type || n->a || n->b)
        fatal("invalid generated property expression");
    bool constrained = false;
    return property_number(s, n, &constrained);
}

void trial_preconditions(Check *s, Node *n, Function *f) {
    Reason previous = s->contract;
    s->contract = P_PRE;
    for (Node *clause = f->contracts; clause; clause = clause->next)
        if (!clause->mode && is(clause->token, "requires")) assume(s, n, clause->a);
    s->contract = previous;
}

static Ref choose(Check *s, Node *n) {
    Node *args = n->a->b;
    if (is(n->a->a->token, "sampled_from")) {
        if (!args || args->name || args->next || args->a->kind != ARRAY)
            error(n->name, "sampled_from requires one literal list");
        Node *items = args->a->a;
        args = NULL;
        Node **link = &args;
        for (Node *item = items; item; item = item->next) {
            *link = allocate(sizeof(Node));
            **link = (Node){.kind = ARGUMENT, .token = item->token, .a = item};
            link = &(*link)->next;
        }
    }
    if (!args) error(n->name, "one_of requires a nonempty domain");
    unsigned count = 0;
    for (Node *a = args; a; a = a->next) {
        if (a->name || !literal(a->a)) error(a->token, "one_of requires literal alternatives");
        if (++count > MAX_ARGS) error(a->token, "too many one_of alternatives");
    }
    int index = slots(s, n->name, 2);
    TrialSite *site = trial_site(s, n, DRAW_CHOICE, U32, index, 0, 0);
    site->high = count - 1;
    site->alternatives = count;
    site->options = allocate(count * sizeof(*site->options));
    site->texts = allocate(count * sizeof(*site->texts));
    Label *done = label();
    Type t = n->type;
    int dst = slots(s, n->name, 1);
    unsigned j = 0;
    for (Node *a = args; a; a = a->next, ++j) {
        Label *next = NULL;
        if (a->next) {
            next = label();
            Ref wanted = constant(s, a->token, U32, j);
            Instruction *test = emit(s, a->token, IF_COMPARE, 0, index, wanted.slot, U32 | (NE << 8));
            test->target = next;
            test->trial_guard = true;
        }
        Ref item = value(s, a->a, t);
        if (!t) t = item.type;
        if (!integer(t) && !floating(t) && t != BOOL && !string(t))
            error(a->token, "unsupported one_of type %s", type_string(t));
        item = convert(s, a->token, item, t, false);
        if (string(t)) site->texts[j] = a->a->token;
        else {
            if (!item.known) error(a->token, "one_of needs constant alternatives");
            site->options[j] = item.bits;
        }
        emit(s, a->token, COPY, dst, item.slot, 0, t);
        if (next) {
            jump(s, a->token, JUMP, 0, done);
            bind_label(s, next);
        }
    }
    bind_label(s, done);
    site->type = t;
    return reference(dst, t);
}

static void property(Check *s, Node *n) {
    Ref result;
    bool constrained = false;
    Token *strategy = n->a && n->a->kind == CALL && n->a->a->kind == IDENT ? n->a->a->token : NULL;
    if (!n->a) result = property_number(s, n, &constrained);
    else if (strategy && (is(strategy, "one_of") || is(strategy, "sampled_from")))
        result = choose(s, n);
    else if (strategy && (is(strategy, "list") || is(strategy, "text")))
        result = trial_sequence(s, n, n->type, &constrained);
    else if (strategy && is(strategy, "matching")) result = trial_pattern(s, n);
    else if (n->a->kind == CALL || n->a->kind == METHOD) {
        result = value(s, n->a, n->type);
        if (n->type) result = convert(s, n->name, result, n->type, false);
    } else error(n->a->token, "expected a property generator or one_of");
    Variable *var = declare(s, n->name, result, true);
    emit(s, n->name, WRITE_BINDING, var->ref.slot, 0, 0, 0);
    if (n->b && !constrained) assume(s, n, n->b);
}

void trial_statement(Check *s, Node *n) {
    Function *f = s->instance->function;
    if (!f->test && !trial_generator(f)) error(n->token, "test statement outside a test or property generator");
    if (!f->test && n->kind == PIN_CASE) error(n->token, "a pin belongs directly in the test body");
    switch (n->kind) {
    case PROPERTY: property(s, n); break;
    case ASSUME: assume(s, n, n->a); break;
    case EVENT: trial_site(s, n, TRIAL_EVENT, VOID, 0, 0, 0); break;
    case NOTE: {
        Ref text = value(s, n->a, STR);
        if (!string(text.type) || wide_string(text.type)) error(n->token, "note expects a byte string");
        trial_site(s, n, TRIAL_NOTE, VOID, 0, text.slot, 0);
        break;
    }
    case PIN_CASE: trial_site(s, n, TRIAL_PIN, VOID, 0, 0, 0); break;
    default: fatal("invalid test statement");
    }
}

void trial_validate(Program *p) {
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->function->trial && !sim_threads(i)) continue;
        simulation_validate(i);
        if (trial_generator(i->function)) {
            if (!p->testing && i->retained) error(i->function->name, "property generator used in an ordinary build");
            if (i->recursive) error(i->function->name, "a recursive generator requires a finite base case");
            for (unsigned j = 0; j < i->caller_count; ++j) {
                Caller *caller = i->callers + j;
                if (!caller->op || caller->op->op != INVOKE)
                    error(i->function->name, "a property generator cannot execute as a worker or callback");
            }
        }
        TrialSite *draws = NULL;
        unsigned count = 0, pins = 0, choices = 0;
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->op != TRIAL && !(op->op == SCHED_OPEN && sim_threads(i))) continue;
            TrialSite *site = op->trial;
            if (++count > TRIAL_DRAWS) error(op->token, "too many test operations");
            if (trial_choice(site->action)) {
                site->local = choices++;
                if (site->action == DRAW_RANDOM || site->action == DRAW_FAULT || site->action == DRAW_SCHEDULE)
                    continue;
                site->next = draws;
                draws = site;
            }
        }
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->op != TRIAL || op->trial->action != TRIAL_PIN) continue;
            if (++pins > 1024) error(op->token, "too many pinned cases");
            trial_pin(p, i, op->trial, draws);
        }
    }
}
