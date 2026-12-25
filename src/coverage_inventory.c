#include "coverage_data.h"
#include "coverage_requirements.h"
#include "trial.h"
#include "effects.h"
#include "samples.h"
#include "type_labels.h"
#include "native_ops.h"

static ProbeSlot *slot(ProbeMap *map, Instruction *key) {
    unsigned at = (unsigned)(((uintptr_t)key >> 4) * 2654435761u) & (map->capacity - 1);
    while (map->slots[at].key && map->slots[at].key != key) at = (at + 1) & (map->capacity - 1);
    return map->slots + at;
}

static void put(ProbeMap *map, Instruction *key, void *value) {
    if (map->capacity <= 2 * map->count) {
        ProbeSlot *old = map->slots;
        unsigned previous = map->capacity;
        map->capacity = previous ? previous * 2 : 32;
        map->slots = allocate(map->capacity * sizeof(ProbeSlot));
        for (unsigned j = 0; j < previous; ++j)
            if (old[j].key) *slot(map, old[j].key) = old[j];
    }
    ProbeSlot *entry = slot(map, key);
    if (entry->key) fatal("duplicate coverage site");
    *entry = (ProbeSlot){.key = key, .value = value};
    ++map->count;
}

static Instruction *origin(CoverPlan *plan, Instruction *op) {
    if (!plan->copies.count) return op;
    Instruction *source = slot(&plan->copies, op)->value;
    return source ? source : op;
}

void cover_copy(CoverPlan *plan, Instruction *copy, Instruction *original) {
    put(&plan->copies, copy, origin(plan, original));
    if (cover_taken_only(plan, original)) slot(&plan->copies, copy)->taken_only = true;
}

void cover_taken(CoverPlan *plan, Instruction *copy, Instruction *original) {
    cover_copy(plan, copy, original);
    slot(&plan->copies, copy)->taken_only = true;
}

bool cover_taken_only(CoverPlan *plan, Instruction *op) {
    return plan->copies.count && slot(&plan->copies, op)->taken_only;
}

Probe *cover_probe(CoverPlan *plan, Instruction *op) {
    ProbeMap *map = &plan->all->originals;
    return map->count ? slot(map, origin(plan, op))->value : NULL;
}

CoverPlan *cover_plan(Coverage *coverage, Instance *instance) {
    return coverage->plans + instance->ordinal;
}

void cover_inventory(Program *p) {
    group_requirements(p);
    Coverage *all = p->coverage;
    if (!all) return;
    size_t count = (size_t)p->instance_count;
    all->plans = allocate(count * sizeof(CoverPlan));
    all->tests = allocate(count * sizeof(Instance *));
    for (size_t j = 0; j < count; ++j) all->plans[j].all = all;
    for (Instance *i = p->instances; i; i = i->next) {
        for (Instruction *op = i->first; op; op = op->next)
            if (op->test_copy) cover_copy(cover_plan(all, i), op, op->test_origin);
    }
}

static unsigned observe(Coverage *all, Instance *owner, Token *site, const char *kind, const char *outcome) {
    if (all->count == COVER_COUNTERS) error(site, "too many coverage observations");
    if (all->count >= all->capacity) {
        size_t size = sizeof(Observation);
        unsigned next = all->capacity ? all->capacity * 2 : 256;
        all->cases = resize_array(all->cases, all->capacity * size, all->capacity * size, next * size);
        all->capacity = next;
    }
    unsigned index = all->count++;
    all->cases[index] = (Observation){.owner = owner, .site = site, .kind = kind, .outcome = outcome};
    return index;
}

static const char *failure(Reason reason) {
    if (reason == R_ABSENT) return "none";
    return format("%s.%s", reason < P_COUNT ? "panic" : "err", reason_name(reason));
}

static const char *typed_failure(OutcomeAlternative item) {
    return format("%s.%s", item.family == PANIC ? "panic" : "err", type_string(item.payload));
}

static void append_typed_probe(Coverage *all, Instance *i, Instruction *op, Probe *probe,
                               const char *kind, OutcomeAlternative item, unsigned legacy) {
    if (!item.payload) return;
    uint16_t tag;
    if (!outcome_row_tag(i->outcome_active, item, &tag))
        fatal("typed coverage alternative has no active tag");
    for (unsigned j = 0; j < probe->typed_count; ++j)
        if (probe->typed[j].tag == tag) return;
    probe->typed[probe->typed_count++] = (TypedProbe){tag, observe(all, i, op->token, kind, typed_failure(item))};
    probe->reasons &= ~(typed_outcome_marker(item.family) & ~legacy);
}

static OutcomeRow call_probe_row(Instance *target) {
    if (!typed_outcome_return(target)) return (OutcomeRow){0};
    return target->outcome_result.count ? target->outcome_result : target->function->outcome_row;
}

static void typed_failure_probes(Coverage *all, Instance *i, Instruction *op, Probe *probe,
                                 const char *kind) {
    if (op->op == FAIL && typed_outcome_payload(op)) {
        OutcomeAlternative item = {.payload = typed_outcome_payload(op), .family = typed_outcome_family(op)};
        probe->typed = allocate(sizeof(*probe->typed));
        append_typed_probe(all, i, op, probe, kind, item, 0);
        return;
    }
    if (op->op != INVOKE && op->op != TASK_AWAIT && op->op != THREAD_JOIN && op->op != SCHED_CLOSE) return;
    bool typed = false;
    unsigned legacy = 0;
    for (size_t j = 0; j < target_count(op); ++j) {
        Instance *target = target_at(op, j);
        typed |= call_probe_row(target).count != 0;
        legacy |= target->legacy_custom_mask;
    }
    if (!typed) return;
    probe->typed = allocate(i->outcome_active.count * sizeof(*probe->typed));
    for (size_t j = 0; j < target_count(op); ++j) {
        OutcomeRow row = call_probe_row(target_at(op, j));
        for (size_t k = 0; k < row.count; ++k) {
            // OS-thread panics arrive as the built-in Panicked error.
            // A nominal worker error remains the same nominal error.
            if (op->op == THREAD_JOIN && row.items[k].family != ERROR) continue;
            append_typed_probe(all, i, op, probe, kind, row.items[k], legacy);
        }
    }
}

static void condition(Coverage *all, Instance *i, Instruction *op, Probe *probe) {
    const char *kind = "branch", *taken = "true", *other = "false";
    if (op->op == IF_TRUE || op->op == IF_FALSE || op->op == IF_CPU) {
        if (op->op != IF_TRUE) {
            taken = "false";
            other = "true";
        }
    } else if (op->op == IF_COMPARE) {
        static const char *const relation[] = {[EQ]="==", [NE]="!=", [LT]="<", [LE]="<=", [GT]=">", [GE]=">="};
        unsigned code = (op->imm >> 8) & 255;
        if (code < EQ || code > GE) fatal("invalid coverage comparison");
        probe->relation = code;
        if (op->guard) {
            taken = "false";
            other = "true";
        } else if (is(op->token, "for")) {
            if (code == GT || code == GE || code == EQ) {
                taken = "false";
                other = "true";
            }
        } else if (!is(op->token, relation[code])) {
            unsigned match = EQ;
            while (match <= GE && !is(op->token, relation[match])) ++match;
            if (match > GE) return;
            taken = "false";
            other = "true";
        }
    } else if (op->op == IF_REASON || op->op == IF_TAG) {
        kind = "handler";
        const char *test = typed_outcome_payload(op) ? typed_failure((OutcomeAlternative){
            .payload = typed_outcome_payload(op), .family = typed_outcome_family(op)}) :
            op->op == IF_REASON ? failure((Reason)op->a) :
            op->a == PANIC ? "panic" : op->a == ERROR ? "err" : op->a == NONE ? "none" : "ok";
        taken = format("matched %s", test);
        other = format("skipped %s", test);
    } else return;
    if (op->guard) kind = "guard";
    probe->conditional = true;
    probe->before = observe(all, i, op->token, kind, taken);
    probe->after = observe(all, i, op->token, kind, other);
}

static bool executable_op(Instruction *op) {
    if (op->tail == TAIL_RESULT) return false;
    if (!op->token || !op->token->source || op->inactive || op->op >= READ_BINDING || omitted_check(op)) return false;
    switch (op->op) {
    case JUMP: return op->imm == GOTO_DIRECT || (op->imm & 255) == GOTO_INDEXED;
    case LABEL: case DROP: case PIN: case UNPIN: case CHECK_SCOPE:
    case SAVE_DUTIES: case UNWIND_DUTIES: case KEEP_ALIVE:
        return false;
    default: return true;
    }
}

static void match_site(Coverage *all, Instance *i, Instruction *op) {
    Probe *probe = allocate(sizeof(Probe));
    bool arm = (op->imm & (MATCH_ARM_SITE | MATCH_SUCCESS_SITE)) != 0;
    if (op->imm & MATCH_ARM_SITE) probe->before = observe(all, i, op->token, "arm", "taken");
    if (op->variant_mask) {
        Record *r = record((Type)op->imm);
        probe->first = all->count;
        for (uint64_t mask = op->variant_mask; mask; mask &= mask - 1) {
            Field *field = &r->fields[__builtin_ctzll(mask)];
            observe(all, i, op->token, arm ? "arm_variant" : "variant", field->name->text);
        }
        if (!op->a) probe->entering = probe->first;
    }
    put(&all->originals, op, probe);
}

static void instrument(Coverage *all, Instance *i) {
    Token *previous = NULL, *printed = NULL;
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->test_copy) continue;
        CoverageRequirement *needed = requirement(op);
        if (needed && needed->group) {
            Probe *stored = allocate(sizeof(Probe));
            RequirementGroup *group = needed->group;
            if (all->required_only && group->counter) stored->after = group->counter;
            else {
                const char *label = needed->member ? format("true %s", needed->member->text) : "true";
                stored->after = observe(all, i, needed->site, "requirement", label);
                Observation *item = all->cases + stored->after;
                item->required = true;
                item->group = group;
                group->counter = stored->after;
            }
            if (!all->required_only) {
                const char *label = needed->member ? format("false %s", needed->member->text) : "false";
                stored->before = observe(all, i, needed->site, "requirement", label);
                stored->conditional = true;
                if (!previous || previous->line != needed->site->line || previous->source != needed->site->source)
                    stored->line = observe(all, i, needed->site, "line", "");
                previous = needed->site;
            }
            put(&all->originals, op, stored);
            continue;
        }
        if (all->required_only || needed) continue;
        if (op->op == COV_MATCH) {
            match_site(all, i, op);
            continue;
        }
        if (op->op == COV_SAMPLE) {
            Projection *p = op->projection;
            if (all->sample_count == SAMPLE_SITES) error(p->site, "too many typed observations");
            p->ordinal = all->sample_count++;
            Record *r = record(p->source);
            unsigned categories = p->source == BOOL ? 2 : r && r->tag_type ? (unsigned)r->count : 0;
            if (categories && categories <= 64 && categories <= SAMPLE_RECORDS - all->categories) {
                p->categories = categories;
                p->first_category = all->categories;
                all->categories += categories;
            }
            const char *mode = p->mode == SAMPLE_TRACK ? "track" : "target";
            const char *value = p->mode == SAMPLE_TRACK ? fixed_label(p->source, p->shape) :
                                p->mode == SAMPLE_MIN ? "min" : "max";
            p->counter = observe(all, i, p->site, mode, value);
            Probe *stored = allocate(sizeof(Probe));
            stored->before = p->counter;
            put(&all->originals, op, stored);
            continue;
        }
        if (!executable_op(op)) continue;
        if (op->trial_guard) continue;
        if (op->op == TRIAL && op->trial->action == TRIAL_PIN) continue;
        Token *site = op->token;
        Probe probe = {0};
        if (op->op != IF_TAG && op->op != IF_REASON && op->op != PROPAGATE &&
            (op->op != FINISH || site != i->function->name)) {
            if (!previous || site->line != previous->line || site->source != previous->source)
                probe.line = observe(all, i, site, "line", "");
            previous = site;
        }
        if (op->op == TRIAL && op->trial->action == TRIAL_EVENT) {
            probe.before = observe(all, i, site, "event", op->trial->name->text);
        } else if (op->op == JUMP && (op->imm & 255) == GOTO_INDEXED) {
            const char *choice = format("index %u", (unsigned)(op->imm >> 8));
            probe.before = observe(all, i, site, "branch", choice);
        } else if (op->tail == TAIL_CALL || op->tail == TAIL_LOOP) {
            if (op->tail == TAIL_LOOP) probe.entering = cover_plan(all, i)->entry;
            probe.before = observe(all, i, site, "call", "tail");
        } else if (inline_call(op)) {
            probe.entering = cover_plan(all, op->callee)->entry;
            probe.before = observe(all, i, site, "call", "inline");
        } else if (op->op == PROPAGATE) {
            probe.before = observe(all, i, site, "result", "propagated");
        } else if (op->op == CATCH) {
            probe.before = observe(all, i, site, "result", "recovered");
        } else if (op->op == FINISH) {
            probe.before = observe(all, i, site, "result", "ok");
        } else if (op->op == INVOKE || op->reasons) {
            const char *kind = op->op == INVOKE ? "call" : "check";
            bool returns = op->op != FAIL && (op->op != INVOKE || op->callee->result != NEVER);
            if (returns) probe.after = observe(all, i, site, kind, "ok");
            probe.reasons = op->reasons;
            typed_failure_probes(all, i, op, &probe, kind);
            probe.first = all->count;
            for (unsigned mask = probe.reasons; mask; mask &= mask - 1)
                observe(all, i, site, kind, failure((Reason)__builtin_ctz(mask)));
        } else condition(all, i, op, &probe);
        unsigned effect = direct_effect(op) & ~((1u << EFFECT_PANIC) | (1u << EFFECT_ALLOC));
        if (op->op == PRINT) {
            if (printed == site) effect = 0;
            printed = site;
        }
        if (effect) {
            if (probe.entering || (effect & (effect - 1))) fatal("ambiguous coverage effect");
            probe.entering = observe(all, i, site, "effect", effect_name((unsigned)__builtin_ctz(effect)));
        }
        if (probe.line || probe.before || probe.after || probe.entering || probe.reasons || probe.typed_count) {
            Probe *stored = allocate(sizeof(Probe));
            *stored = probe;
            put(&all->originals, op, stored);
        }
    }
}

void cover_cases(Program *p) {
    Coverage *all = p->coverage;
    all->offset = p->cpu_tables;
    all->suite = p->trial_options && p->trial_options->sim ? "sim" :
                 p->trial_options && p->trial_options->fuzz ? "fuzz" : p->examples ? "test-examples" : "test";
    all->count = 1;
    if (!all->required_only)
        for (Instance *i = p->instances; i; i = i->next) {
            CoverPlan *plan = cover_plan(all, i);
            plan->entry = observe(all, i, i->function->name, "instance", "");
        }
    for (Instance *i = p->instances; i; i = i->next) instrument(all, i);
    cover_slots(p);
}
