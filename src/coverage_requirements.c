#include "coverage_requirements.h"
#include "coverage_data.h"
#include "effects.h"
#include "samples.h"
#include <stdlib.h>

static bool same_binding(Node *n, Token *name) {
    return n->kind == IDENT && is(n->token, name->text);
}

Ref coverage_comparison(Check *s, Node *n) {
    CoverageMember *member = s->coverage_member;
    Node *part = n->b;
    bool left = same_binding(n->a, member->name);
    bool right = same_binding(part->a, member->name);
    if (!left && !right) return (Ref){0};
    if (left == right || part->next || (part->mode != EQ && part->mode != NE))
        error(part->token, "compare a variant member to one tagged union value with == or !=");
    Ref v = value(s, left ? part->a : n->a, member->domain->type);
    if (unqualified(v.type) != member->domain->type)
        error(part->token, "expected a '%s' value for this variant", member->domain->name->text);
    Ref test = variant_test(s, part->token, v, member->index);
    member->matched = true;
    return part->mode == EQ ? test : math_op(s, part->token, NOT, test, (Ref){0});
}

static bool named(Node *n, const char *name) {
    return n && n->kind == CALL && n->a->kind == IDENT && is(n->a->token, name);
}

static bool declared(Check *s, Token *name) {
    if (resolve(s->module, name)) return true;
    for (Import *i = s->module->imports; i; i = i->next)
        if (!i->qualified && is(i->alias, name->text)) return true;
    return false;
}

static Node *argument(Node *call) {
    Node *arg = call->b;
    if (!arg || arg->next || arg->name || arg->a->kind == SPREAD)
        error(call->a->token, "'%s' expects one positional argument", call->a->token->text);
    return arg->a;
}

static void sometimes(Check *s, Node *call, CoverageMember *member) {
    Node *condition = argument(call);
    Token *site = call->a->token;
    CoverageRequirement *needed = allocate(sizeof(CoverageRequirement));
    needed->site = site;
    if (member) needed->member = member->domain->fields[member->index].name;
    bind_label(s, label());
    needed->begin = s->instance->last;
    Check inner = *s;
    inner.coverage_member = member;
    inner.contract = P_ASSERT;
    Ref test = predicate(&inner, condition);
    if (member && !member->matched)
        error(site, "sometimes must compare the variant member '%s'", member->name->text);
    Label *done = label();
    jump(s, site, IF_FALSE, test.slot, done);
    Instruction *branch = s->instance->last;
    branch->requirement = needed;
    if (test.known) branch->direction = test.bits ? ONLY_NEXT : ONLY_JUMP;
    bind_label(s, done);
}

static Record *finite_domain(Check *s, Node *call) {
    if (!named(call, "variants") || declared(s, call->a->token))
        error(call->token, "coverage expansion needs a bounded variants(T) domain");
    Node *type = argument(call);
    Record *r = NULL;
    if (type->kind == IDENT) r = find_record(s->module, type->token);
    if (type->kind == FIELD && type->a->kind == IDENT) {
        for (Import *i = s->module->imports; i; i = i->next) {
            if (!i->qualified || !i->module || !is(type->a->token, i->alias->text)) continue;
            for (Record *item = i->module->records; item; item = item->next)
                if (is(type->name, item->name->text)) r = item;
            if (r) i->used = true;
            break;
        }
    }
    if (!r || !r->tag_type || (r->module != s->module && private_name(r->name)))
        error(type->token, "variants requires a visible tagged union type");
    if (!r->count) error(type->token, "coverage domain is empty");
    for (int j = 0; j < r->count; ++j)
        if (r->module != s->module && private_name(r->fields[j].name))
            error(type->token, "cannot expand private variants");
    return r;
}

bool coverage_statement(Check *s, Node *n) {
    if (n->kind == OBJECTIVE || (n->kind == METHOD && track_call(s, n))) {
        sample_projection(s, n);
        return true;
    }
    bool expand = n->kind == QUANTIFIER;
    Node *call = expand ? n->a : n;
    if (!named(call, "sometimes") || declared(s, call->a->token)) return false;
    if (!s->instance->function || !s->instance->function->test)
        error(call->a->token, "sometimes requires a test");
    if (!expand) {
        sometimes(s, call, NULL);
        return true;
    }
    if (!is(n->token, "every")) error(n->token, "coverage expansion requires every");
    for (Variable *v = s->vars; v; v = v->next)
        if (is(n->name, v->name->text)) error(n->name, "ambiguous coverage member '%s'", n->name->text);
    Record *domain = finite_domain(s, n->b);
    for (int j = 0; j < domain->count; ++j) {
        CoverageMember member = {.name = n->name, .domain = domain, .index = j};
        sometimes(s, call, &member);
    }
    return true;
}

typedef struct {
    Program *program;
    Instance **pending;
    bool *seen;
    size_t count;
} Validation;

static bool impure(Validation *plan, Instruction *op, bool projection) {
    if (direct_effect(op) || op->reasons) return true;
    for (size_t j = 0; j < target_count(op); ++j) {
        if (!plan) return true;
        Instance *target = target_at(op, j);
        target->used = true;
        if (target->effects || target->reason_mask || target->recursive) return true;
        for (int k = 0; k < target->function->count; ++k)
            if (linear(target->args[k]) ||
                (target->text_access && target->text_access[k] != TEXT_READ)) return true;
        if (!plan->seen) {
            size_t n = (size_t)plan->program->instance_count;
            plan->pending = allocate(n * sizeof(Instance *));
            plan->seen = allocate(n * sizeof(bool));
        }
        if (!plan->seen[target->ordinal]) {
            plan->seen[target->ordinal] = true;
            plan->pending[plan->count++] = target;
        }
    }
    switch (op->op) {
    case MUTATE_BINDING: case WRITE_BINDING: case POP: case REMOVE: case APPEND: case EXTEND:
    case SET: case INSERT: case REVERSE: case SORT: case TABLE_PUT: case TABLE_REMOVE:
    case TABLE_REPLACE: case TABLE_UPDATE: case TABLE_CLEAR: return !projection;
    case ACQUIRE: case CONSUME: case KEEP_ALIVE: case MOVE_BINDING:
    case CPU_HERE: case CPU_VALUE:
    case EXIT_SCOPE: case ENTER_SCOPE: case CHARGE_WORK:
    case DB_BEGIN: case DB_COMMIT: case DB_ONLY: case DB_RESTRICT: case DB_CAP: case DB_PROTECT:
    case OPEN_VIEW: case THREAD_AVAILABLE: case GROUP_ENTER: case GROUP_ADD: case GROUP_EXIT:
    case POINTER_ADDRESS: case POINTER_OFFSET: case POINTER_LOAD: case POINTER_STORE:
    case OPEN_NODES: case CLOSE_NODES: case NODE_NEW: case NODE_FREE:
    case POOL_NEW: case ARENA_RESET:
    case NODE_READ_VALUE: case NODE_WRITE_VALUE:
    case NODE_LOAD: case NODE_STORE: case NODE_LINK:
    case POINTER_VIEW: case POINTER_GET: case POINTER_SET: case POINTER_EQUAL:
    case ATOMIC_ADDRESS: case ATOMIC_OP: case SCHED_OPEN: case SCHED_CLOSE: case TASK_SPAWN: case TASK_AWAIT:
    case THREAD_START: case THREAD_JOIN: case PAR_FOR: case FAIL: case PROPAGATE: case CATCH:
        return true;
    default: return false;
    }
}

void projection_calls(Projection *projection, Instruction *first) {
    for (Instruction *op = first; op; op = op->next) {
        if (op->op == INVOKE) {
            ProjectionCall *call = allocate(sizeof(ProjectionCall));
            call->operation = op;
            call->next = projection->calls;
            projection->calls = call;
        } else if (impure(NULL, op, false))
            error(op->token, "observation requires a pure, total expression");
    }
}

static void validate_calls(Validation *plan, Token *site) {
    while (plan->count) {
        Instance *callee = plan->pending[--plan->count];
        size_t position = 0;
        for (Instruction *v = callee->first; v; v = v->next) {
            ++position;
            if (v->inactive) continue;
            bool loop = v->op != LABEL && v->target && v->target->position <= position && !v->target->counted;
            if (loop || impure(plan, v, true))
                error(site, "observation requires a pure, total projection in '%s'", callee->function->name->text);
        }
    }
}

void validate_requirements(Program *p) {
    Validation plan = {.program = p};
    for (Instance *i = p->instances; i; i = i->next) {
        for (Projection *projection = i->projections; projection; projection = projection->next) {
            for (ProjectionCall *call = projection->calls; call; call = call->next)
                if (impure(&plan, call->operation, false))
                    error(projection->site, "observation requires a pure, total projection");
            validate_calls(&plan, projection->site);
        }
        if (!i->function->test) continue;
        for (Instruction *op = i->first; op; op = op->next) {
            CoverageRequirement *needed = requirement(op);
            if (!needed) continue;
            for (Instruction *v = needed->begin->next; v != op; v = v->next) {
                if (!v) fatal("invalid coverage observation boundaries");
                if (impure(&plan, v, false)) error(v->token, "sometimes requires a pure, total predicate");
            }
            validate_calls(&plan, needed->site);
        }
    }
}

static int requirement_order(const void *left, const void *right) {
    const CoverageRequirement *a = *(CoverageRequirement *const *)left;
    const CoverageRequirement *b = *(CoverageRequirement *const *)right;
    int compare_path = strcmp(a->site->source->path, b->site->source->path);
    if (compare_path) return compare_path;
    if (a->site->start != b->site->start) return a->site->start < b->site->start ? -1 : 1;
    unsigned x = a->member ? a->member->start + 1 : 0;
    unsigned y = b->member ? b->member->start + 1 : 0;
    return (x > y) - (x < y);
}

void group_requirements(Program *p) {
    CoverageRequirement **required = NULL;
    unsigned count = 0, capacity = 0;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->function->test || !i->reachable) continue;
        for (Instruction *op = i->first; op; op = op->next) {
            CoverageRequirement *needed = requirement(op);
            if (!needed) continue;
            if (count == COVER_COUNTERS) error(needed->site, "too many coverage requirements");
            if (count == capacity) {
                size_t n = capacity * sizeof(*required);
                capacity = capacity ? capacity * 2 : 32;
                required = resize_array(required, n, n, capacity * sizeof(*required));
            }
            needed->excluded = op->inactive || op->direction == ONLY_JUMP;
            required[count++] = needed;
        }
    }
    if (!count) return;
    if (!p->coverage) {
        p->coverage = allocate(sizeof(Coverage));
        p->coverage->required_only = true;
    }
    Coverage *all = p->coverage;
    all->groups = allocate(count * sizeof(RequirementGroup));
    qsort(required, count, sizeof(*required), requirement_order);
    RequirementGroup *group = NULL;
    for (unsigned j = 0; j < count; ++j) {
        if (!j || requirement_order(&required[j - 1], &required[j])) {
            group = all->groups + all->group_count++;
            group->requirement = required[j];
            group->excluded = true;
        }
        required[j]->group = group;
        group->excluded &= required[j]->excluded;
    }
}

const char *required_message(RequirementGroup *group) {
    CoverageRequirement *needed = group->requirement;
    Token *site = needed->site;
    const char *member = needed->member ? format(" for variant %s", needed->member->text) : "";
    return format("%s:%u:%u: error: %s%s\n", site->source->path, site->line, site->column,
                  group->excluded ? "required coverage is proven unreachable" : "missing required coverage witness",
                  member);
}

bool cover_detailed(Program *p) {
    return p->coverage && !p->coverage->required_only;
}

const char *cover_requirement(Program *p, unsigned index, unsigned *offset) {
    Coverage *all = p->coverage;
    if (!all || !all->required_only || index >= all->group_count) return NULL;
    RequirementGroup *group = all->groups + index;
    if (!group->counter) fatal("missing coverage requirement counter");
    *offset = all->offset * 8 + group->counter;
    return required_message(group);
}
