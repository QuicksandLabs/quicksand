#include "check.h"
#include "arguments.h"
#include "links.h"
#include "unit.h"
#include "coverage_requirements.h"
#include "trial_check.h"
#include "context.h"
#include "native_ops.h"
#include "native_target.h"
#include "query.h"
#include "usage.h"
#include <ctype.h>
#include <string.h>

int slots(Check *s, Token *t, int count) {
    int slot = s->instance->slots;
    if (count > MAX_SLOTS - slot) error(t, "function is too large, split it into smaller functions");
    s->instance->slots += count;
    return slot;
}

static uint64_t physical_operation_type(Opcode op, uint64_t imm) {
    switch (op) {
    case CLONE:
        if ((imm & ~(uint64_t)(255 | LIST_LEVELS)) == 0) return physical_text_leaf((Type)imm);
        return imm;
    case PRINT: case DISPLAY: case TRANSCODE: case GET: case CHECK_INDEX: case SET:
    case VIEW: case NEW_LIST: case APPEND: case EXTEND: case INSERT: case REMOVE:
    case POP: case SORT: case REVERSE: case FIND: case COUNT: case REDUCE:
    case COMPARE: case IF_COMPARE: case SUBSTRING: case PREFETCH: case ARRAY_STORAGE:
    case ITER_BEGIN: case ITER_END: case ITER_LOAD: case ITER_NEXT:
        return (imm & ~UINT64_C(255)) | (physical_text_leaf((Type)imm & 255) & 255);
    case STRING_OP:
        return (imm & ~UINT64_C(0xff00)) | ((uint64_t)(physical_text_leaf((Type)(imm >> 8) & 255) & 255) << 8);
    default:
        return imm;
    }
}

Instruction *emit(Check *s, Token *t, Opcode op, int dst, int a, int b, uint64_t imm) {
    if (op == COPY && dst && a && imm >= 256 && s->instance->pointers)
        copy_pointers(s, t, dst, a, (Type)imm);
    if (s->receiver && !s->instance->function->member) {
        Ref receiver = s->receiver->ref;
        if ((op == MUTATE_BINDING || op == WRITE_BINDING) && dst >= receiver.slot &&
            dst - receiver.slot < value_slots(receiver.type)) {
            if (s->receiver->immutable) error(t, "cannot change immutable binding 'this'");
            s->receiver->changed = true;
        }
        if (op == FINISH) {
            observe_receiver(s, t);
            if (s->guards && s->receiver->changed) check_escape(s, t, receiver.type, receiver.slot);
        }
    }
    if (op == FINISH && s->guards) leave_context(s, t, false);
    Instruction *i = allocate(sizeof(Instruction));
    i->op = op;
    i->profile = s->profile;
    i->encoding = s->encoding;
    i->token = t;
    i->dst = dst;
    i->a = a;
    i->b = b;
    i->imm = physical_operation_type(op, imm);
    if (s->paused_region && s->resumable && s->paused_region <= s->instance->paused_region_count)
        i->paused_region = s->paused_region;
    if (op == GET) {
        Type collection_type = instruction_type(imm), item = element(collection_type);
        i->owned_element_read = (collection_type & LIST) && owned_type(item) && !text_view_type(item);
    }
    if (op == NEW_LIST || op == APPEND) {
        Type collection_type = instruction_type(imm);
        i->owned_text_elements = (collection_type & LIST) && string(element(collection_type)) && !text_view_type(element(collection_type));
    }
    if (s->exclusive && op < KEEP_ALIVE && !row_operation(i)) observe_access(s, i);
    if (s->encoding) check_encoding(s, i);
    if (s->guards && (op == INVOKE || op == DB_WRITE || op == DB_BEGIN))
        i->region_boundary = region_boundary(s);
    Instance *f = s->instance;
    if (s->program->has_tasks && op == INVOKE) task_call_site(f, task_owner(s), i);
    if (f->last) f->last->next = i;
    else f->first = i;
    f->last = i;
    if (s->program->querying) query_flow(s->program, f, i);
    if (s->loans && dst < s->loans->view->ref.slot &&
        (op == WRITE_BINDING || op == MUTATE_BINDING || op == MOVE_BINDING)) {
        for (Loan *loan = s->loans; loan; loan = loan->next) {
            for (int j = 0; j < loan->owners->count; ++j) {
                if (loan->owners->items[j].slot != dst || loan->owners->items[j].pointer) continue;
                emit(s, t, MOVE_BINDING, loan->view->ref.slot, 0, 0, 0);
                break;
            }
        }
    }
    return i;
}

static void add_outcome_alternative(OutcomeRow *row, OutcomeAlternative item) {
    uint16_t tag;
    if (outcome_row_tag(*row, item, &tag)) return;
    if (outcome_row_family_count(*row, item.family) >= OUTCOME_LIMIT)
        fatal("typed outcome row exceeds its tag range");
    OutcomeAlternative *items = allocate((row->count + 1) * sizeof(*items));
    if (row->count) memcpy(items, row->items, row->count * sizeof(*items));
    items[row->count] = item;
    *row = (OutcomeRow){items, row->count + 1};
}

static bool matches_outcome_pattern(OutcomeRow patterns, OutcomeAlternative item) {
    for (size_t j = 0; j < patterns.count; ++j)
        if (patterns.items[j].family == item.family &&
            outcome_matches(patterns.items[j].payload, item.payload)) return true;
    return false;
}

static bool note_instance_outcome(Program *program, Instance *instance, Token *site, OutcomeAlternative item,
                                  unsigned base_handled, OutcomeRow typed_handled) {
    if (item.payload < 256 || !native_outcome_payload_supported(item.payload) ||
        (program->arch != ARCH_AMD64 && !risc_outcome_payload_supported(item.payload)))
        unsupported(site, "native outcome payload outside supported records on this target");
    add_outcome_alternative(&instance->outcome_active, item);
    uint16_t tag;
    unsigned mask = family_mask(item.family);
    bool handled = (base_handled & mask) == mask || matches_outcome_pattern(typed_handled, item);
    if (handled) return true;
    Function *f = instance->function;
    if (outcome_row_family_count(f->outcome_row, item.family) &&
        !outcome_row_tag(f->outcome_row, item, &tag))
        error(site, "undeclared %s type %s", item.family == PANIC ? "panic" : "error", type_string(item.payload));
    add_outcome_alternative(&instance->outcome_result, item);
    instance->typed_return_mask |= typed_outcome_marker(item.family);
    return false;
}


static bool note_typed_outcome(Check *s, Token *site, OutcomeAlternative item) {
    return note_instance_outcome(s->program, s->instance, site, item, s->handled, s->typed_handled);
}

static bool deferred_outcome_edge(const Instruction *op) {
    return op->op == INVOKE || op->op == TASK_AWAIT || op->op == THREAD_JOIN || op->op == GROUP_EXIT || op->op == SCHED_CLOSE || op->op == SCHED_OPEN;
}

static bool deferred_outcome_use(Check *s, Instruction *op) {
    return deferred_outcome_edge(op) &&
           (s->program->has_tasks || s->program->has_native_task_outcomes || s->program->has_failure_destroyers || op->dispatch || (op->callee && op->callee->active));
}

static OutcomeUse *outcome_use(Check *s, Instruction *op) {
    for (OutcomeUse *use = s->instance->outcome_uses; use; use = use->next)
        if (use->op == op) return use;
    OutcomeUse *use = allocate(sizeof(*use));
    *use = (OutcomeUse){.op = op, .handled = s->typed_handled, .base_handled = s->handled,
                        .next = s->instance->outcome_uses};
    s->instance->outcome_uses = use;
    return use;
}

void fallible(Check *s, Instruction *i, unsigned outcomes) {
    if (outcomes & NONE) i->reasons |= ABSENT_MASK;
    if ((outcomes & PANIC) && !(i->reasons & PANIC_MASK)) {
        switch (i->op) {
        case CONVERT: i->reasons |= 1u << P_CAST; break;
        case VIEW: i->reasons |= 1u << P_INDEX; break;
        case SET: case GET: case CHECK_INDEX: case VIEW_AT: case PREFETCH: case POP: case INSERT: case REMOVE:
        case ROW_SET: case ROW_GET: case ROW_INSERT: case ROW_REMOVE: case POINTER_VIEW:
            i->reasons |= 1u << P_INDEX;
            break;
        case FAIL: i->reasons |= 1u << P_CUSTOM; break;
        default: fatal("missing panic type for instruction");
        }
    }
    if ((outcomes & ERROR) && !(i->reasons & ERROR_MASK)) {
        switch (i->op) {
        case FAIL: i->reasons |= 1u << E_CUSTOM; break;
        case PRINT: case DISPLAY: i->reasons |= 1u << E_WRITE; break;
        case VIEW: i->reasons |= 1u << E_ENCODING; break;
        case STRING_OP: {
            unsigned op = i->imm & 255;
            if (op == VALIDATE) i->reasons |= 1u << E_ENCODING;
            else {
                if (op == SPLIT || op == REPLACE) i->reasons |= 1u << E_SEPARATOR;
                if (op != STRIP && op != LSTRIP && op != RSTRIP) i->reasons |= 1u << E_MEMORY;
            }
            break;
        }
        default: i->reasons |= 1u << E_MEMORY; break;
        }
    }
    if (i->op == FAIL) i->imm = (i->imm & ~UINT64_C(0xffffffff)) | (unsigned)__builtin_ctz(i->reasons);
    unsigned typed_bits = 0, unhandled_typed = 0, legacy = 0;
    OutcomeRow arriving = {0};
    if (i->op == FAIL) {
        Type payload = typed_outcome_payload(i);
        if (payload) {
            unsigned family = typed_outcome_family(i);
            typed_bits = typed_outcome_marker(family);
            if (!note_typed_outcome(s, i->token, (OutcomeAlternative){.payload = payload, .family = family}))
                unhandled_typed |= typed_bits;
        } else legacy = i->reasons & ((1u << E_CUSTOM) | (1u << P_CUSTOM));
    }
    if ((i->op == INVOKE || i->op == TASK_AWAIT || i->op == THREAD_JOIN) && i->callee) {
        if (i->dispatch) {
            Function *contract = i->dispatch->contract;
            for (size_t j = 0; j < contract->outcome_row.count; ++j) {
                OutcomeAlternative item = contract->outcome_row.items[j];
                if (!item.payload) continue;
                unsigned marker = typed_outcome_marker(item.family);
                typed_bits |= marker;
                add_outcome_alternative(&arriving, item);
                if (!note_typed_outcome(s, i->token, item)) unhandled_typed |= marker;
            }
            i->reasons |= contract->reason_mask;
            legacy |= contract->reason_mask & ((1u << E_CUSTOM) | (1u << P_CUSTOM));
        }
        size_t edges = i->dispatch ? target_count(i) : 1;
        for (size_t edge = 0; edge < edges; ++edge) {
            Instance *callee = i->dispatch ? target_at(i, edge) : i->callee;
            if (typed_outcome_return(callee)) {
                OutcomeRow row = callee->outcome_result;
                if (!row.count) row = callee->function->outcome_row;
                for (size_t j = 0; j < row.count; ++j) {
                    OutcomeAlternative item = row.items[j];
                    if (!item.payload || (i->op == THREAD_JOIN && item.family == PANIC)) continue;
                    unsigned marker = typed_outcome_marker(item.family);
                    typed_bits |= marker;
                    add_outcome_alternative(&arriving, item);
                    if (!note_typed_outcome(s, i->token, item)) unhandled_typed |= marker;
                }
            }
            legacy |= callee->legacy_custom_mask & (i->op == THREAD_JOIN ? ERROR_MASK : UINT32_MAX);
        }
        if (typed_bits || i->dispatch) outcome_use(s, i)->arrived = arriving;
    }
    if (s->typed_handled.count && deferred_outcome_use(s, i)) outcome_use(s, i);
    i->reasons |= typed_bits;
    s->instance->legacy_custom_mask |= legacy & ~s->handled;
    if (s->program->contexts && i->op != FAIL && i->op != INVOKE && (i->reasons & (1u << E_MEMORY)))
        context_binding(s, ALLOC_SLOT);
    i->target = s->handler;
    i->handled = (s->handled | (typed_bits & ~legacy & ~unhandled_typed)) & ~unhandled_typed;
    s->instance->reason_mask |= i->reasons & ~i->handled;
    for (unsigned r = i->paused_region; r && r <= s->instance->paused_region_count; r = s->instance->paused_regions[r - 1].parent) {
        PausedRegion *region = &s->instance->paused_regions[r - 1];
        region->escaping |= i->reasons & ~(i->handled & ~region->entry_handled);
    }
}

void propagate_native_outcomes(Program *program, const unsigned *cleanup_reasons) {
    size_t budget = 50000000;
    bool changed;
    do {
        changed = false;
        for (Instance *i = program->instances; i; i = i->next) {
            size_t original = i->outcome_result.count;
            unsigned legacy_before = i->legacy_custom_mask;
            if (cleanup_reasons && (cleanup_reasons[i->ordinal] || i->reason_mask))
                for (Resource *r = i->resources; r; r = r->next) {
                    Instance *destroyer = r->cleanup;
                    if (!destroyer) continue;
                    OutcomeRow row = destroyer->outcome_result;
                    if (!row.count && typed_outcome_return(destroyer)) row = destroyer->function->outcome_row;
                    if (row.count >= budget) error(r->name, "typed cleanup outcome analysis limit reached");
                    budget -= row.count + 1;
                    i->legacy_custom_mask |= destroyer->legacy_custom_mask & PANIC_MASK;
                    for (size_t j = 0; j < row.count; ++j) {
                        OutcomeAlternative item = row.items[j];
                        if (item.payload && item.family == PANIC) {
                            note_instance_outcome(program, i, r->name, item, 0, (OutcomeRow){0});
                            i->reason_mask |= typed_outcome_marker(PANIC);
                        }
                    }
                }
            for (Instruction *op = i->first; op; op = op->next) {
                if (!deferred_outcome_edge(op) || (op->inactive && op->op != SCHED_CLOSE && op->op != SCHED_OPEN)) continue;
                OutcomeUse *use = i->outcome_uses;
                while (use && use->op != op) use = use->next;
                unsigned base = use ? use->base_handled : op->handled;
                OutcomeRow exact = use ? use->handled : (OutcomeRow){0};
                unsigned typed = 0, unhandled = 0, legacy = 0;
                bool cleanup = op->op == SCHED_OPEN || (op->op == SCHED_CLOSE && op->inactive);
                size_t targets = op->op == SCHED_OPEN ? op->group->count : target_count(op);
                for (size_t j = 0; j < targets; ++j) {
                    Instance *callee = op->op == SCHED_OPEN ? op->group->entries[j] : target_at(op, j);
                    OutcomeRow row = callee->outcome_result;
                    if (!row.count && typed_outcome_return(callee)) row = callee->function->outcome_row;
                    legacy |= callee->legacy_custom_mask & (cleanup ? PANIC_MASK : (op->op == THREAD_JOIN || op->op == GROUP_EXIT) ? ERROR_MASK : UINT32_MAX);
                    size_t cost = 1 + row.count;
                    if (cost > budget) error(op->token, "typed outcome analysis limit reached");
                    budget -= cost;
                    for (size_t k = 0; k < row.count; ++k) {
                        OutcomeAlternative item = row.items[k];
                        if (!item.payload || (cleanup && item.family != PANIC) || ((op->op == THREAD_JOIN || op->op == GROUP_EXIT) && item.family == PANIC)) continue;
                        uint16_t prior_tag;
                        if (use && matches_outcome_pattern(use->parent_patterns, item) &&
                            !outcome_row_tag(use->parent_cases, item, &prior_tag))
                            unsupported(use->binding, "a new subtype reaches a previously specialized outcome match");
                        if (use && (use->untyped & item.family) &&
                            !outcome_row_tag(use->before_untyped, item, &prior_tag))
                            unsupported(use->binding, "an untyped family binding over typed outcome alternatives; name the payload type");
                        unsigned marker = typed_outcome_marker(item.family);
                        typed |= marker;
                        if (!note_instance_outcome(program, i, op->token, item, base, exact)) unhandled |= marker;
                    }
                }
                unsigned effective = (base | (typed & ~legacy & ~unhandled)) & ~unhandled;
                if (op->op != SCHED_OPEN) {
                    op->reasons |= typed;
                    op->handled = effective;
                }
                i->reason_mask |= typed & ~effective;
                i->legacy_custom_mask |= legacy & ~base;
            }
            changed |= i->outcome_result.count != original || i->legacy_custom_mask != legacy_before;
        }
    } while (changed);
}

Label *label(void) {
    return allocate(sizeof(Label));
}

void bind_label(Check *s, Label *l) {
    emit(s, s->instance->function->name, LABEL, 0, 0, 0, 0)->target = l;
}

void jump(Check *s, Token *t, Opcode op, int value, Label *target) {
    emit(s, t, op, 0, value, 0, 0)->target = target;
}

bool constant_name(Token *name) {
    bool upper = false;
    for (const char *p = name->text; *p; ++p) {
        if (islower((unsigned char)*p)) return false;
        if (isupper((unsigned char)*p)) upper = true;
    }
    return upper;
}

bool captured_name(Check *s, Token *name) {
    Function *f = s->instance ? s->instance->function : NULL;
    if (!f || !f->owner) return false;
    for (Function *owner = f->owner; owner; f = owner, owner = owner->owner) {
        Token *first = owner->start ? owner->start : s->module->tokens.data;
        for (Token *t = f->start; t-- > first;)
            if (t->kind == NAME && is(t, name->text)) return true;
    }
    return false;
}

static void observe_text_origin(Check *s, Variable *view, Token *site, uint16_t source, unsigned epoch) {
    if (!source) return;
    for (Variable *owner = s->vars; owner; owner = owner->next) {
        if (owner == view || owner->ref.slot != source) continue;
        if (owner->written_at > epoch)
            error(site, "string view '%s' cannot be used after its source '%s' changed; copy(view) first",
                  view->name->text, owner->name->text);
        for (Loop *loop = s->loop; loop; loop = loop->outer) {
            if (epoch > loop->entry_clock) continue;
            bool outside = false;
            for (Variable *at = loop->scope; at; at = at->next)
                if (at == view) { outside = true; break; }
            if (!outside) continue;
            bool found = false;
            for (TextViewRead *read = loop->text_reads; read; read = read->next)
                if (read->owner == owner) { found = true; break; }
            if (found) continue;
            TextViewRead *read = allocate(sizeof(*read));
            *read = (TextViewRead){loop->text_reads, site, owner, epoch};
            loop->text_reads = read;
        }
        return;
    }
    for (TextViewOrigin *owner = s->expired_text_owners; owner; owner = owner->next)
        if (owner->owner == source)
            error(site, "string view '%s' cannot outlive its local source; copy(view) before the source ends",
                  view->name->text);
}

void observe_text_view(Check *s, Variable *view, Token *site) {
    if (!view->ref.text_view && !view->ref.contains_views) return;
    observe_text_origin(s, view, site, view->ref.text_owner, view->ref.text_epoch);
    for (TextViewOrigin *origin = view->ref.text_origins; origin; origin = origin->next)
        observe_text_origin(s, view, site, origin->owner, origin->epoch);
}

void finish_text_view_loop(Loop *loop) {
    for (TextViewRead *read = loop->text_reads; read; read = read->next)
        if (read->epoch <= loop->entry_clock && read->owner->written_at > loop->entry_clock)
            error(read->site, "a string view cannot survive a change to its source across iterations; copy(view) first");
}

Variable *lookup(Check *s, Token *name, bool required) {
    for (Variable *v = s->vars; v; v = v->next) {
        if (is(name, v->name->text)) {
            if (required) {
                if (v->generator) error(name, "a stored generator cannot escape its binding; use .next()");
                observe_text_view(s, v, name);
                if (v->atomic) error(name, "use an atomic operation on '%s'", name->text);
                if (v->fuel) error(name, "a work allowance can only be used with apply (budget = ...)");
                v->used = true;
                if (v->payload) emit(s, name, READ_BINDING, 0, v->payload, 0, PAYLOAD_USE);
                if (s->program->querying) query_local(s->instance, name, v->name, v->ref.type, v->ref.shape);
                if (v == s->receiver) observe_receiver(s, name);
                else if (v->owner && v->owner == s->receiver) read_field(s, name, v->ref);
                else {
                    int root = v->owner ? v->owner->ref.slot : v->ref.slot;
                    if (v->collection) root = v->path ? v->path->base : v->collection;
                    Instruction *read = emit(s, name, READ_BINDING, 0, root, 0, 0);
                    if (v->parameter && !v->output && !v->collection && root <= s->instance->arguments &&
                        named_result(s->instance->function))
                        read->imm = ((uint64_t)root << 32) | value_slots(v->ref.type);
                }
            }
            return v;
        }
    }
    if (required && s->module->atomics && global_atomic(s->module, name))
        error(name, "use an atomic operation on '%s'", name->text);
    if (required && captured_name(s, name)) unsupported(name, "capturing an enclosing variable in a lambda");
    if (required) error(name, "undefined name '%s' in this scope", name->text);
    return NULL;
}

static Variable *bind_variable(Check *s, Token *name, Ref v, bool immutable, Token *pin) {
    if (s->module->atomics && global_atomic(s->module, name))
        error(name, "cannot shadow atomic '%s'", name->text);
    Variable *previous = lookup(s, name, false);
    if (previous && (!pin || !previous->released)) error(name, "cannot shadow '%s'", name->text);
    if (name->text[name->length - 1] == '_' || strstr(name->text, "___") || dimension_index(s->bindings, name) >= 0 ||
        is(name, "err") || is(name, "panic") || type_name(name->text) || find_record(s->module, name) ||
        (s->module->type_rules && find_type_rule(s->module, name)))
        error(name, "reserved binding name '%s'", name->text);
    Variable *var = allocate(sizeof(Variable));
    var->name = name;
    var->ref = v;
    var->immutable = immutable || constant_name(name);
    if (!s->mutable_records && !var->immutable && record(v.type)) s->mutable_records = true;
    if (!var->immutable) var->ref.known = false;
    var->next = s->vars;
    s->vars = var;
    if (pin) bind_pin(s, var, pin);
    return var;
}

Variable *declare_argument(Check *s, Token *name, Ref value) {
    return bind_variable(s, name, value, true, NULL);
}

Variable *declare_local(Check *s, Token *name, Ref v, bool immutable, Token *pin) {
    Variable *var = bind_variable(s, name, v, immutable, pin);
    if (s->program->querying) query_local(s->instance, name, name, v.type, v.shape);
    return var;
}

Variable *declare(Check *s, Token *name, Ref v, bool immutable) {
    return declare_local(s, name, v, immutable, NULL);
}

void writable(Check *s, Variable *v, Token *t, bool resize) {
    if (v->generator) error(t, "a stored generator cannot be replaced");
    if (v->ref.text_view && !resize) error(t, "string views are immutable; use copy(view)");
    if (v->capture) unsupported(t, "assigning to a captured variable inside a lambda");
    if (v->captured) unsupported(t, format("changing '%s' after a lambda captured it", v->name->text));
    if (v->generator_capture) error(t, "cannot change '%s' after a stored generator captured it", v->name->text);
    if (v->payload) emit(s, t, READ_BINDING, 0, v->payload, 0, PAYLOAD_USE);
    if (v->owner) writable(s, v->owner, t, true);
    if (v->immutable && (resize || !string(v->ref.type) || v->ref.access == TEXT_READ))
        error(t, "cannot change immutable binding '%s'", v->name->text);
    if (record(v->ref.type) && record(v->ref.type)->capability)
        error(t, "a scoped capability cannot be replaced");
    if (s->guards) check_region_write(s, t, v->collection ? v->collection_type : v->ref.type,
                                      v->path ? v->path->base : v->collection ? v->collection : v->ref.slot);
    if (resize && v->borrowed) error(t, "cannot resize or replace '%s' while borrowed for iteration", v->name->text);
    v->changed = true;
    if (string(v->ref.type) && !v->ref.text_view) v->ref.text_persistent = false;
    v->written_at = ++s->write_clock;
    if (s->program->querying && is(t, v->name->text))
        query_local(s->instance, t, v->name, v->ref.type, v->ref.shape);
}

static void end_loans(Check *s, Variable *outer) {
    for (Loan *loan = s->loans; loan; loan = loan->next) {
        bool survives = false;
        for (Variable *at = outer; at && !survives; at = at->next) survives = at == loan->view;
        if (!survives) continue;
        for (Variable *at = s->vars; at != outer; at = at->next)
            for (int j = 0; j < loan->owners->count; ++j)
                if (at->ref.slot == loan->owners->items[j].slot && !at->payload)
                    error(at->name, "'%s' ends with its block while '%s' still borrows it", at->name->text,
                          loan->view->name->text);
    }
}

void leave(Check *s, Variable *outer) {
    if (s->loans) end_loans(s, outer);
    while (s->vars != outer) {
        Variable *v = s->vars;
        if (!v->parameter && (!v->used || (v->explicit_mut && !v->changed)))
            local_notice(s->usage, v->name, v->used);
        if (v->pin) release_pin(s, v, v->name, false);
        if (s->instance->pointers && s->instance->pointers->links) drop_pool(s, v->name, v);
        v->expired = true;
        if (!v->parameter && string(v->ref.type) && !v->ref.text_view && !v->ref.text_persistent) {
            TextViewOrigin *owner = allocate(sizeof(*owner));
            *owner = (TextViewOrigin){s->expired_text_owners, (uint16_t)v->ref.slot, s->write_clock};
            s->expired_text_owners = owner;
        }
        if (!v->payload) emit(s, v->name, END_BINDING, v->ref.slot, 0, 0, 0);
        if (s->loans && s->loans->view == v) s->loans = s->loans->next;
        s->vars = v->next;
    }
}

static void check_expression(Check *s, Node *n) {
    if (s->comptime_budget) comptime_step(s, n);
    if (s->proving && !s->proof_remaining--)
        error(n->token, "proof budget exhausted, unresolved proof-only clause");
    if (pure_clause(s)) {
        if (n->kind == CALL && !is(n->a->token, "floordiv") && !is(n->a->token, "old") &&
            !math_member(n->a->token))
            error(n->token, "contract requires a pure expression");
        if (n->kind == METHOD && !is(n->name, "len") && !is(n->name, "count") &&
            !is(n->name, "startswith") && !is(n->name, "endswith") && !math_member(n->name))
            error(n->name, "contract requires a pure method");
        if (n->kind == ARRAY || n->kind == TABLE_LITERAL || n->kind == COMPREHENSION || n->kind == INTERPOLATE ||
            n->kind == MATCH || n->kind == COALESCE || is(n->token, "none"))
            error(n->token, "contract requires a pure predicate");
    }
    if (s->program->analysis_depth >= MAX_DEPTH * 4)
        error(n->token, "combined call and expression nesting too deep");
    if (s->depth >= MAX_DEPTH * 2) error(n->token, "expression nesting too deep");
}

static Ref infer(Check *s, Node *n, Type expected, Type adjacent);

typedef struct JoinArm {
    Instruction *store;
    Node *literal;
    Ref value;
    struct JoinArm *next;
} JoinArm;

static void merge_value(Instruction *i, Type result) {
    if (pointer_type(result)) {
        i->imm = result;
        return;
    }
    if (unqualified(i->imm) == unqualified(result) || string(result)) return;
    if (record(result)) {
        if (!record(result)->count) {
            i->op = CONSTANT;
            i->a = 0;
            i->imm = 0;
        } else i->imm = result;
        return;
    }
    i->op = CONVERT;
    i->imm |= result << 8;
}

void join_arm(Check *s, Join *join, Token *t, Node *n) {
    JoinArm *arm = allocate(sizeof(JoinArm));
    if (!join->expected && literal(n) && !is(n->token, "none")) {
        check_expression(s, n);
        arm->literal = n;
        arm->store = emit(s, n->token, CONSTANT, 0, 0, 0, 0);
    } else {
        Ref value = expression(s, n, join->expected);
        arm->value = value;
        join->type = type_concrete_join(join->type, value.type, t);
        if (value.type == NEVER || value.type == VOID) return;
        move_resource(s, t, value);
        arm->store = emit(s, t, COPY, 0, value.slot, 0, value.type);
    }
    if (join->last) join->last->next = arm;
    else join->first = arm;
    join->last = arm;
}

Ref join_result(Check *s, Join *join, Token *t, Type taint) {
    Type type = join->type;
    for (JoinArm *arm = join->first; arm; arm = arm->next) {
        if (!arm->literal) continue;
        Literal value = parse_literal(arm->literal, UNKNOWN, join->type);
        type = type_concrete_join(type, value.type, arm->literal->token);
        arm->value.type = value.type;
        arm->store->imm = value.bits;
        if (string(value.type)) {
            arm->store->op = wide_string(value.type) ? TEXT16 : TEXT;
            arm->store->text = encoded_literal(s, arm->literal->token, value.type, &arm->store->imm);
        }
    }
    if (type != NEVER && type != VOID) type |= taint;
    if (join->condition && !integer(type) && !floating(type) && unqualified(type) != BOOL)
        error(t, "isel(cmov) requires two scalar numeric or boolean arms");
    int dst = slots(s, t, value_slots(type));
    Ref result = reference(dst, type);
    for (JoinArm *arm = join->first; arm; arm = arm->next) {
        if (pointer_type(type)) join_pointer(t, &result, arm->value);
        else if (borrowed_record(type)) join_borrowed(s, t, result, arm->value);
        else if (string(type) && arm->value.text_view) {
            if (!result.text_view) result = immutable_text_view(s, result, arm->value);
            else inherit_text_view_origins(&result, arm->value);
        }
        if (arm->value.contains_views) inherit_text_view_origins(&result, arm->value);
        Instruction *store = arm->store;
        store->dst = join->condition ? slots(s, t, 1) : dst;
        if (!arm->literal) merge_value(store, type);
        else {
            if (unqualified(type) != arm->value.type && !string(type) &&
                convert_bits(arm->value.type, type, store->imm, &store->imm) != VALID)
                error(arm->literal->token, "literal does not fit %s", type_string(type));
            if (s->program->querying)
                query_expression(s->program, s->instance, arm->literal, arm->value.type, store->dst);
        }
        if (join->selected == arm && (arm->literal || arm->value.known)) {
            result.known = true;
            if (string(type)) result.text = arm->literal ? store : arm->value.text;
            else if (arm->literal) result.bits = store->imm;
            else if (store->op == CONVERT) {
                if (convert_bits(arm->value.type, type, arm->value.bits, &result.bits) != VALID)
                    constant_failure(s, t, P_CAST);
            } else result.bits = arm->value.bits;
        }
    }
    if (join->condition) {
        JoinArm *a = join->first, *b = join->last;
        if (result.known && (a->literal || a->value.known) && (b->literal || b->value.known))
            emit(s, t, CONSTANT, dst, 0, 0, result.bits);
        else {
            Instruction *op = emit(s, t, INTRINSIC, dst, join->condition, a->store->dst,
                                   type | (SELECT_VALUE << 8));
            op->c = b->store->dst;
        }
    }
    return result;
}

static Ref conditional_move(Check *s, Node *n, Type expected);

static bool scalar_arm(Check *s, Node *n) {
    if (literal(n)) return n->token->kind != STRING && !is(n->token, "none");
    if (n->kind != IDENT) return false;
    Variable *v = lookup(s, n->token, false);
    if (!v || v->owner || v->collection) return false;
    Type type = v->ref.type;
    return integer(type) || floating(type) || unqualified(type) == BOOL;
}

static Ref choice(Check *s, Node *n, Type expected) {
    if (n->kind == COALESCE && n->a->kind == FIELD && n->a->a->kind == IDENT) {
        Token *name = n->a->a->token;
        Variable *base = lookup(s, name, false);
        if (base && base->keywords) {
            if (lookup_field(record(base->ref.type), n->a->name) >= 0) return value(s, n->a, expected);
            lookup(s, name, true);
            Node *other = n->b;
            if (other->kind != RETURN && other->kind != BREAK && other->kind != CONTINUE)
                return value(s, other, expected);
            statement(s, other);
            return reference(0, NEVER);
        }
    }
    if ((s->rules & PREFER_CMOV) && n->kind == CONDITIONAL && scalar_arm(s, n->a) && scalar_arm(s, n->c))
        return conditional_move(s, n, expected);
    Token *t = n->token;
    Label *alternate = label(), *done = label();
    Join join = {.type = NEVER, .expected = expected};
    Type taint = 0;
    bool select_other = false;
    LinkGuard *outer = s->link_guards;
    Node *other;
    if (n->kind == COALESCE) {
        Label *handler = s->handler;
        unsigned handled = s->handled;
        s->handler = alternate;
        s->handled |= ABSENT_MASK;
        join_arm(s, &join, t, n->a);
        jump(s, t, JUMP, 0, done);
        bind_label(s, alternate);
        s->handler = handler;
        s->handled = handled;
        Label *fallback = label();
        jump(s, t, IF_TAG, NONE, fallback);
        jump(s, t, PROPAGATE, 0, handler);
        bind_label(s, fallback);
        emit(s, t, CATCH, 0, 0, 0, 0);
        other = n->b;
    } else {
        Ref condition = branch_condition(s, t, IF_FALSE, n->b, alternate, 0);
        taint = condition.type & TAINT;
        link_refinement(s, n->b, true);
        join_arm(s, &join, t, n->a);
        s->link_guards = outer;
        if (condition.known && condition.bits) join.selected = join.last;
        select_other = condition.known && !condition.bits;
        jump(s, t, JUMP, 0, done);
        bind_label(s, alternate);
        other = n->c;
        link_refinement(s, n->b, false);
    }
    if (other->kind == RETURN || other->kind == BREAK || other->kind == CONTINUE)
        statement(s, other);
    else {
        JoinArm *before = join.last;
        join_arm(s, &join, t, other);
        if (select_other && join.last != before) join.selected = join.last;
    }
    s->link_guards = outer;
    bind_label(s, done);
    return join_result(s, &join, t, taint);
}

static void branch_value(Instruction *branch, Ref condition) {
    if (!condition.known) return;
    bool jump_taken = (branch->op == IF_TRUE) == (condition.bits != 0);
    branch->direction = jump_taken ? ONLY_JUMP : ONLY_NEXT;
}

static Ref binary(Check *s, Node *n, Type expected) {
    Token *t = n->token;
    if (is(t, "+") && (s->chain || (n->a->kind == BINARY && is(n->a->token, "+"))))
        return text_addition(s, n, expected);
    if (is(t, "&&") || is(t, "||")) {
        Label *done = label();
        Ref a = predicate(s, n->a);
        int dst = slots(s, t, 1);
        emit(s, t, COPY, dst, a.slot, 0, BOOL);
        jump(s, t, is(t, "&&") ? IF_FALSE : IF_TRUE, dst, done);
        branch_value(s->instance->last, a);
        LinkGuard *outer = s->link_guards;
        link_refinement(s, n->a, is(t, "&&"));
        Ref b = predicate(s, n->b);
        s->link_guards = outer;
        emit(s, t, COPY, dst, b.slot, 0, BOOL);
        bind_label(s, done);
        bool known = a.known && (b.known || (a.bits != 0) == is(t, "||"));
        bool result = is(t, "&&") ? a.bits && b.bits : a.bits || b.bits;
        return (Ref){dst, BOOL | ((a.type | b.type) & TAINT), known, .bits = result};
    }
    return arithmetic(s, t, n->mode, n->a, n->b, expected);
}

static Ref require_value(Node *n, Ref ref) {
    if (ref.type == VOID) error(n->token, "operation produces no value");
    if (ref.type == NEVER) error(n->token, "outcome has no success value");
    return ref;
}

static Ref operand(Check *s, Node *n, Type adjacent) {
    Type expected = vector_type(adjacent) && literal(n) ? vector_scalar(adjacent) : UNKNOWN;
    return require_value(n, infer(s, n, expected, adjacent));
}

Ref text_operand(Check *s, Node *n, Type expected) {
    if (n->kind == LITERAL && n->token->kind == STRING) return value(s, n, expected);
    return operand(s, n, n->kind == BINARY ? expected : UNKNOWN);
}

Ref arithmetic_operand(Check *s, Operator op, Node *n, Type peer, bool left, Type context) {
    if (peer >= 256 && literal(n)) return operand(s, n, operation_hint(s, op, peer, left));
    if (context) return text_operand(s, n, context);
    return operand(s, n, peer);
}

static bool selected_factor(Token *form, Ref value) {
    if (!value.known) return false;
    if (is(form, "lea")) return lea_factor(value.bits);
    return value.bits > 1 && !negative(value.type, value.bits) && !(value.bits & (value.bits - 1));
}

static Ref arithmetic_form(Check *s, Token *t, Operator op, Node *left, Node *right, Type expected, Token *form) {
    Ref a, b;
    Type context = string(expected) && (op == ADD || op == MUL) ? expected : UNKNOWN;
    if (literal(left) && !literal(right)) {
        b = context ? text_operand(s, right, context) : value(s, right, UNKNOWN);
        a = arithmetic_operand(s, op, left, b.type, true, context);
    } else {
        a = context ? text_operand(s, left, context) : value(s, left, UNKNOWN);
        if ((a.type & LIST) && !literal(right)) a = snapshot(s, t, a, false);
        else if (record(a.type) || table_type(a.type)) a = preserve_operand(s, t, a, right);
        b = arithmetic_operand(s, op, right, literal(left) ? UNKNOWN : a.type, false, context);
    }
    if (!form) return math_op(s, t, op, a, b);
    if (!integer(a.type) || !integer(b.type))
        error(form, "isel(%s) needs integer operands", form->text);
    unsigned selection = LEA_ADD;
    if (op == LEFT || op == RIGHT) {
        if (!(profile_features(lowering_profile(s)) & CPU_HAS_BMI2))
            error(form, "isel(bmi2) requires a BMI2 target or dispatch variant");
        selection = BMI2_SHIFT;
    }
    if (op == MUL) {
        if (!selected_factor(form, b)) {
            if (!selected_factor(form, a)) {
                if (is(form, "lea")) error(form, "isel(lea) needs a constant factor of 2, 3, 4, 5, 8 or 9");
                error(form, "isel(shift) needs a constant power of two greater than one");
            }
            Ref tmp = a;
            a = b;
            b = tmp;
        }
        selection = is(form, "lea") ? (unsigned)b.bits : SHIFT_FORM + (unsigned)__builtin_ctzll(b.bits);
    }
    Ref result = math_op(s, t, op, a, b);
    if (!valid_form(selection, op, result.type))
        error(form, "isel(%s) is unavailable for %s", form->text, type_string(result.type));
    if (!result.known) s->instance->last->form = (uint8_t)selection;
    return result;
}

Ref arithmetic(Check *s, Token *t, Operator op, Node *left, Node *right, Type expected) {
    return arithmetic_form(s, t, op, left, right, expected, NULL);
}

bool movable(Instruction *op) {
    if (op->target || op->reasons) return false;
    Type type = op->imm & 255;
    bool scalar = integer(type) || floating(type) || unqualified(type) == BOOL;
    switch (op->op) {
    case CONSTANT: case READ_BINDING: case CONVERT: case LENGTH: return true;
    case MATH: return scalar;
    case COPY: return op->imm < 256 && scalar;
    case COMPARE: return (op->imm >> 8) <= GE && scalar;
    case INTRINSIC: return (op->imm >> 8) == SELECT_VALUE;
    default: return false;
    }
}

static Ref conditional_move(Check *s, Node *n, Type expected) {
    Ref test = predicate(s, n->b);
    Join join = {.type = NEVER, .expected = expected, .condition = test.slot};
    Instruction *before = s->instance->last;
    join_arm(s, &join, n->token, n->a);
    join_arm(s, &join, n->token, n->c);
    for (Instruction *op = before ? before->next : s->instance->first; op; op = op->next)
        if (!movable(op)) error(op->token, "isel(cmov) needs arms without effects, branches or possible failures");
    if (test.known) join.selected = test.bits ? join.first : join.last;
    return join_result(s, &join, n->token, test.type & TAINT);
}

static Ref selected_form(Check *s, Node *n, Type expected) {
    Token *form = n->name;
    Node *body = n->a;
    check_expression(s, body);
    Ref result;
    if (is(form, "cmov")) {
        if (body->kind != CONDITIONAL) error(form, "isel(cmov) needs a conditional expression");
        result = conditional_move(s, body, expected);
    } else {
        bool shift = is(body->token, "<<") || is(body->token, ">>");
        bool matches = is(form, "bmi2") ? shift : is(body->token, "*") || (is(form, "lea") && is(body->token, "+"));
        if (body->kind != BINARY || !matches)
            error(form, "isel(%s) is unavailable for this expression", form->text);
        result = arithmetic_form(s, body->token, body->mode, body->a, body->b, expected, form);
    }
    if (s->program->querying) query_expression(s->program, s->instance, body, result.type, result.slot);
    return result;
}

static Ref range_contains(Check *s, Node *n, Label *target, Opcode branch, int preference) {
    Node *range = n->b->a;
    Token *t = n->b->token;
    Ref item = value(s, n->a, UNKNOWN);
    item = preserve_operand(s, t, item, range->a);
    Ref low = operand(s, range->a, item.type);
    item = preserve_operand(s, t, item, range->b);
    Ref high = operand(s, range->b, item.type);
    Ref above = compare(s, t, LE, low, item);
    Ref below = compare(s, t, LE, item, high);
    Ref result = reference(slots(s, t, 1), BOOL | ((above.type | below.type) & TAINT));
    Label *done = label();
    emit(s, t, COPY, result.slot, above.slot, 0, BOOL);
    jump(s, t, IF_FALSE, result.slot, done);
    emit(s, t, COPY, result.slot, below.slot, 0, BOOL);
    bind_label(s, done);
    if (is(t, "not")) result = math_op(s, t, NOT, result, (Ref){0});
    if (target) jump_predicate(s, t, branch, n, result, target, preference);
    return result;
}

static bool continuation_operand(Check *s, Node *n) {
    if (n->kind != IDENT) return false;
    Variable *local = lookup(s, n->token, false);
    return local ? continuation_type(s->program, local->ref.type) : continuation_field(s, n->token) >= 0;
}

static Ref chain(Check *s, Node *n, Label *target, Opcode branch, int preference) {
    if (s->program->continuation && !n->b->next && (is(n->b->token, "==") || is(n->b->token, "!="))) {
        Node *x = n->a, *y = n->b->a;
        Node *other = x->kind == LITERAL && is(x->token, "none") ? y : y->kind == LITERAL && is(y->token, "none") ? x : NULL;
        if (other && continuation_operand(s, other)) {
            Variable *local = lookup(s, other->token, false);
            if (local) local->used = true;
            Ref held = local ? local->ref : continuation_load(s, other->token, continuation_field(s, other->token), false);
            Ref v = continuation_empty(s, n->b->token, held, is(n->b->token, "=="));
            if (target) jump_predicate(s, n->b->token, branch, n, v, target, preference);
            return v;
        }
    }
    if (n->b->mode == CONTAINS && n->b->a->kind == RANGE) {
        if (n->b->next) error(n->b->next->token, "a range membership test cannot be chained");
        return range_contains(s, n, target, branch, preference);
    }
    if (s->coverage_member) {
        Ref observed = coverage_comparison(s, n);
        if (observed.type) {
            if (target) jump_predicate(s, n->b->token, branch, n, observed, target, preference);
            return observed;
        }
    }
    Label *done = target && branch == IF_FALSE ? target : n->b->next ? label() : NULL;
    int dst = done && !target ? slots(s, n->token, 1) : 0;
    Ref a, right = {0};
    if (literal(n->a) && (!literal(n->b->a) || n->b->mode == CONTAINS)) {
        right = value(s, n->b->a, UNKNOWN);
        Type type = right.type;
        if (n->b->mode == CONTAINS && table_type(type)) type = table_key(type);
        else if (n->b->mode == CONTAINS && sequence(type) &&
            !(string(type) && n->a->token->kind == STRING)) type = element(type);
        if (type >= 256 && !pointer_type(type)) type = operation_hint(s, n->b->mode, type, true);
        a = operand(s, n->a, type);
    } else a = value(s, n->a, UNKNOWN);
    bool known = true, truth = true;
    Type qualifier = 0;
    Node *previous = n->a;
    for (Node *part = n->b; part; part = part->next) {
        Type hint = part->mode == CONTAINS ? UNKNOWN : a.type;
        if (hint >= 256 && !pointer_type(hint) && literal(part->a)) hint = operation_hint(s, part->mode, hint, false);
        if (!right.type || part != n->b) a = preserve_operand(s, part->token, a, part->a);
        Ref b = part == n->b && right.type ? right : operand(s, part->a, hint);
        if ((vector_type(a.type) || vector_type(b.type)) && a.type < 256 && b.type < 256) {
            if (part != n->b || part->next) error(part->token, "vector comparisons cannot be chained");
            return vector_binary(s, part->token, part->mode, a, b);
        }
        if (part != n->b && literal(previous) && !literal(part->a) && a.known &&
            integer(a.type) && integer(b.type) &&
            convert_bits(a.type, b.type & ~WRAP, a.bits, &a.bits) == VALID)
            a.type = unqualified(b.type);
        Ref result = compare(s, part->token, part->mode, a, b);
        if (!done) return result;
        if (result.type == NEVER) error(part->token, "comparison has no success value");
        qualifier |= result.type & TAINT;
        if (truth) {
            known &= result.known;
            truth &= result.bits != 0;
        }
        if (target) {
            jump_predicate(s, part->token, part->next ? IF_FALSE : branch, n, result,
                           part->next ? done : target, part->next ? 0 : preference);
        } else {
            emit(s, part->token, COPY, dst, result.slot, 0, BOOL);
            if (part->next) {
                jump(s, part->token, IF_FALSE, dst, done);
                branch_value(s->instance->last, result);
            }
        }
        a = b;
        previous = part->a;
    }
    if (done != target) bind_label(s, done);
    return (Ref){dst, BOOL | qualifier, known, .bits = truth};
}

static Ref lower(Check *s, Node *n, Type expected) {
    Token *t = n->token;
    switch (n->kind) {
    case PROPERTY: return trial_default(s, n);
    case ADDRESS_OF: return take_address(s, n);
    case NEW_NODE: return allocate_node(s, n);
    case DEREFERENCE: return dereference(s, n);
    case IDENT: {
        if (s->contract == P_POST && is(t, "result")) return s->result;
        int dimension = dimension_index(s->bindings, t);
        if (dimension >= 0) {
            uint32_t units = s->bindings.args[dimension] & ~SIZE_ARGUMENT;
            if (!units) error(t, "generic size is not yet bound");
            return constant(s, t, I32, units);
        }
        Variable *named = lookup(s, t, false);
        if (!named) {
            Function *f = named_function(s, t);
            if (f) return function_value(s, t, f);
        }
        if (s->program->continuation) {
            if (named && continuation_type(s->program, named->ref.type)) return continuation_take(s, t, named);
            int field = named ? -1 : continuation_field(s, t);
            if (field >= 0) return continuation_load(s, t, field, true);
        }
        Variable *v = lookup(s, t, true);
        if (pool_layout(v->ref.type)) error(t, "a pool owner cannot be copied, borrow its address");
        if (v->ref.merged && s->variant_source != n && record(v->ref.type) && record(v->ref.type)->tag_type)
            error(t, "a merged union has no standalone storage, use copy or a separate variant");
        if (callable_view_rule(list_leaf(v->ref.type)))
            error(t, "a function value of type %s borrows its captures, so call it or pass it as an argument",
                  type_string(list_leaf(v->ref.type)));
        if (record(list_leaf(v->ref.type)) && record(list_leaf(v->ref.type))->view_of)
            error(t, "dynamic borrow cannot escape, call a method or forward to a dyn parameter");
        if (v->collection) return iteration_item(s, t, v);
        Ref result = v->ref;
        if (string(result.type) && !result.text_view && !result.text_owner) result.text_owner = (uint16_t)result.slot;
        if ((result.type & OPTIONAL_POINTER) && linked_pointer(result.type) && link_present(s, result))
            result.type &= ~OPTIONAL_POINTER;
        return result;
    }
    case UNARY: {
        Ref a = value(s, n->a, n->mode == NOT && n->a->kind == PERFORM ? BOOL : UNKNOWN);
        return math_op(s, t, n->mode, a, (Ref){0});
    }
    case BINARY: return binary(s, n, expected);
    case CHAIN: {
        if (s->comptime_budget) {
            Ref condition = system_comparison(s, n);
            if (condition.type) return condition;
        }
        return chain(s, n, NULL, IF_FALSE, 0);
    }
    case SPAWN: case AWAIT: return task_expression(s, n);
    case PERFORM: return perform_call(s, n, expected);
    case CALL: return call(s, n, expected);
    case LAMBDA: return function_value(s, t, lambda_function(s->module, t));
    case SPREAD: error(t, "this operation does not accept spread arguments");
    case METHOD:
        if (s->program->continuation_queue && n->a->kind == IDENT && !lookup(s, n->a->token, false)) {
            int queue = continuation_queue_field(s, n->a->token);
            if (queue >= 0) return continuation_queue_method(s, n, queue);
        }
        return method(s, n, expected);
    case DESTRUCT: return destruct(s, n);
    case MEASURE: return measure_value(s, n);
    case COMPTIME: return comptime_value(s, n->a, expected);
    case HOIST: return hoist_expression(s, n, expected);
    case ISEL: return selected_form(s, n, expected);
    case CPU_DISPATCH: return cpu_region(s, n, expected, NULL);
    case FIELD: {
        if (indirect_field(n)) return dereference(s, n);
        if (s->instance->pointers && s->instance->pointers->links && n->a->kind == IDENT) {
            Variable *v = lookup(s, n->a->token, false);
            if (v && pool_layout(v->ref.type)) return pool_read(s, n, lookup(s, n->a->token, true)->ref);
        }
        Ref field = machine_field(s, n);
        if (field.type) return field;
        field = read_member(s, n);
        Instruction *read = s->instance->last;
        if (field.slot && field.slot <= s->instance->arguments && read && read->op == READ_BINDING &&
            named_result(s->instance->function))
            read->imm = ((uint64_t)field.slot << 32) | value_slots(field.type);
        return field;
    }
    case TUPLE: {
        Record *r = record(expected);
        return aggregate(s, n, r && r->tuple ? r : NULL);
    }
    case CONDITIONAL: case COALESCE: return choice(s, n, expected);
    case CAST: return convert(s, t, value(s, n->a, UNKNOWN), concrete_type(s, t, n->type), true);
    case TABLE_LITERAL: return table_literal(s, n, expected);
    case INDEX: case SLICE: case ARRAY:
        if (n->kind == INDEX && s->program->continuation_queue && n->a->kind == IDENT && !lookup(s, n->a->token, false)) {
            int list = continuation_queue_field(s, n->a->token);
            if (list >= 0) return handler_list_index(s, n, list);
        }
        return collection(s, n, expected);
    case COMPREHENSION: case QUANTIFIER: return each(s, n, expected);
    case GENERATOR: unsupported(t, "a generator outside immediate consumption by sum, list or for");
    case INTERPOLATE: return interpolate(s, n);
    case MATCH: return match(s, n, expected, NULL);
    case RANGE: unsupported(t, "range outside iteration");
    default: error(t, "expected a value expression");
    }
}

static Ref read_literal(Check *s, Node *n, Type expected, Type adjacent) {
    Literal value = parse_literal(n, expected, adjacent);
    Token *t = n->kind == UNARY ? n->a->token : n->token;
    if (value.type == NEVER) {
        Type type = expected ? expected : adjacent;
        if (linked_pointer(type)) {
            if (expected && !(expected & OPTIONAL_POINTER))
                error(t, "none requires a nullable node pointer");
            return empty_link(s, t, type);
        }
        fallible(s, emit(s, t, FAIL, 0, 0, 0, NONE), NONE);
        return reference(0, NEVER);
    }
    if (string(value.type)) {
        char *encoded = encoded_literal(s, t, value.type, &value.bits);
        return text_value(s, t, value.type, encoded, value.bits);
    }
    Ref ref = constant(s, t, value.type, value.bits);
    ref.zero_literal = n->kind == LITERAL && !n->name && t->kind == NUMBER && !value.bits;
    ref.unit_literal = !expected && quantity(value.type);
    return ref;
}

static Ref infer(Check *s, Node *n, Type expected, Type adjacent) {
    check_expression(s, n);
    bool outer = !s->receivers.expression;
    if (outer) s->receivers = (ReceiverRange){.expression = n};
    ++s->program->analysis_depth;
    ++s->depth;
    Type context = !expected && string(adjacent) && n->kind == BINARY &&
                   (n->mode == ADD || n->mode == MUL) ? adjacent : expected;
    Ref ref = literal(n) ? read_literal(s, n, expected, adjacent) : lower(s, n, context);
    --s->depth;
    --s->program->analysis_depth;
    if (n->kind == TUPLE && open_type(expected)) expected = UNKNOWN;
    if (n->kind != LITERAL) ref.zero_literal = false;
    if (n->kind != LITERAL && n->kind != UNARY && n->kind != BINARY) ref.unit_literal = false;
    ref = convert(s, n->token, ref, expected, false);
    if (pointer_type(ref.type)) {
        ref = pointer_value(s, ref);
        check_pointer(s, n->token, ref);
    } else if (borrowed_record(ref.type)) check_borrowed(s, n->token, ref);
    if (!outer && (n->kind == FIELD || (n->kind == IDENT && (s->receiver || s->instance->function->addresses))) &&
        (integer(ref.type) || floating(ref.type) || string(ref.type) ||
         unqualified(ref.type) == BOOL || vector_type(ref.type)))
        ref = preserve_operand(s, n->token, ref, NULL);
    if (outer) s->receivers.expression = NULL;
    if (s->program->querying && n->kind != PROPERTY)
        query_expression(s->program, s->instance, n, ref.type, ref.slot);
    if (n->kind != IDENT && n->kind != CAST) acquire_resource(s, n->token, ref, false);
    if (s->program->kept_count && s->resumable) ref = hold_across_pause(s, n, ref);
    return ref;
}

Ref expression(Check *s, Node *n, Type expected) {
    return infer(s, n, expected, UNKNOWN);
}

Ref value(Check *s, Node *n, Type expected) {
    return require_value(n, expression(s, n, expected));
}

Ref predicate(Check *s, Node *n) {
    Ref ref = value(s, n, n->kind == PERFORM ? BOOL : UNKNOWN);
    if (unqualified(ref.type) != BOOL) error(n->token, "condition requires bool");
    return ref;
}

void jump_predicate(Check *s, Token *t, Opcode op, Node *n, Ref cond, Label *target, int preference) {
    Instruction *test = s->instance->last;
    unsigned hint = preference > 0 ? 1 : preference < 0 ? 2 : 0;
    if (n->kind == CHAIN && test && test->op == COMPARE && test->dst == cond.slot) {
        Type type = test->imm & 255;
        unsigned relation = (test->imm >> 8) & 255;
        if ((integer(type) || unqualified(type) == BOOL) && relation >= EQ && relation <= GE) {
            static const unsigned char inverse[] = {NE, EQ, GE, GT, LE, LT};
            if (op == IF_FALSE) relation = inverse[relation - EQ];
            test->op = IF_COMPARE;
            test->dst = 0;
            test->imm = type | (relation << 8) | (hint << 16);
            test->target = target;
            return;
        }
    }
    jump(s, t, op, cond.slot, target);
    branch_value(s->instance->last, cond);
    s->instance->last->imm = hint;
}

bool compound_condition(Node *n) {
    return (n->kind == BINARY && (is(n->token, "&&") || is(n->token, "||"))) ||
           (n->kind == CHAIN && n->b->next);
}

Ref branch_condition(Check *s, Token *site, Opcode op, Node *n, Label *target, int preference) {
    Ref lifted;
    if (s->loop && s->loop->motion && switched_condition(s, n, &lifted)) {
        jump(s, site, op, lifted.slot, target);
        branch_value(s->instance->last, lifted);
        s->instance->last->imm = preference > 0 ? 1 : preference < 0 ? 2 : 0;
        s->instance->last->fixed_condition = true;
        return lifted;
    }
    if (!compound_condition(n)) {
        Ref test = predicate(s, n);
        jump_predicate(s, site, op, n, test, target, preference);
        return test;
    }
    check_expression(s, n);
    ++s->program->analysis_depth;
    ++s->depth;
    Ref result;
    if (n->kind == CHAIN) result = chain(s, n, target, op, preference);
    else {
        bool either = is(n->token, "||");
        Opcode first = either ? IF_TRUE : IF_FALSE;
        Label *skip = first == op ? target : label();
        Ref a = branch_condition(s, n->token, first, n->a, skip, 0);
        LinkGuard *outer = s->link_guards;
        link_refinement(s, n->a, !either);
        Ref b = branch_condition(s, site, op, n->b, target, preference);
        s->link_guards = outer;
        if (skip != target) bind_label(s, skip);
        bool known = a.known && (b.known || (a.bits != 0) == either);
        bool truth = either ? a.bits || b.bits : a.bits && b.bits;
        result = (Ref){0, BOOL | ((a.type | b.type) & TAINT), known, .bits = truth};
    }
    --s->depth;
    --s->program->analysis_depth;
    if (s->program->querying) query_expression(s->program, s->instance, n, result.type, 0);
    return result;
}

/* The general family pattern has one concrete lowering per reachable
 * nominal alternative. No dynamically boxed payload is introduced. */
static unsigned match_worker_codes(Instance *i, Instance **stack, unsigned depth, size_t *budget);

static unsigned match_operation_codes(Instruction *op, Instance **stack, unsigned depth, size_t *budget) {
    unsigned codes = op->reasons;
    if (op->op == FAIL && typed_outcome_payload(op))
        codes &= ~typed_outcome_marker(typed_outcome_family(op));
    if (op->op == THREAD_START || op->op == TASK_SPAWN) return codes;
    unsigned legacy = 0, typed = 0;
    for (size_t j = 0; j < target_count(op); ++j) {
        Instance *callee = target_at(op, j);
        legacy |= callee->legacy_custom_mask;
        typed |= callee->typed_return_mask;
    }
    codes &= ~(typed & ~legacy);
    for (size_t j = 0; j < target_count(op); ++j) {
        unsigned incoming = match_worker_codes(target_at(op, j), stack, depth, budget);
        codes |= joins_workers(op) ? incoming & ~PANIC_MASK : incoming;
    }
    return codes;
}

static unsigned match_worker_codes(Instance *i, Instance **stack, unsigned depth, size_t *budget) {
    unsigned codes = i->reason_mask & ~(i->typed_return_mask & ~i->legacy_custom_mask);
    if (!*budget || depth == MAX_DEPTH) return codes | ERROR_MASK | PANIC_MASK | ABSENT_MASK;
    --*budget;
    for (unsigned j = 0; j < depth; ++j)
        if (stack[j] == i) return codes | (1u << P_STACK);
    stack[depth++] = i;
    for (Instruction *op = i->first; op; op = op->next)
        if (!op->inactive) codes |= match_operation_codes(op, stack, depth, budget) & ~op->handled;
    return codes;
}

/* An abortive operation's intermediate handler consumes only NONE.
 * Errors and panics relay unchanged to the enclosing match. Follow that
 * explicit two-instruction relay, never a general nested catch dispatch. */
static bool match_dispatch_reaches(Label *from, Label *dispatch) {
    for (unsigned depth = 0; from && depth < MAX_DEPTH; ++depth) {
        if (from == dispatch) return true;
        from = from->failure_relay;
    }
    return false;
}

static OutcomeRow match_reaching(Instruction *first, Label *dispatch, unsigned family) {
    OutcomeRow reached = {0};
    for (Instruction *op = first; op; op = op->next) {
        if (op->inactive || !match_dispatch_reaches(op->target, dispatch)) continue;
        if (op->op == FAIL && typed_outcome_payload(op) && typed_outcome_family(op) == family)
            add_outcome_alternative(&reached, (OutcomeAlternative){.payload = typed_outcome_payload(op), .family = family});
        if (!deferred_outcome_edge(op) || (joins_workers(op) && family == PANIC)) continue;
        if (op->dispatch) {
            OutcomeRow row = op->dispatch->contract->outcome_row;
            for (size_t j = 0; j < row.count; ++j)
                if (row.items[j].payload && row.items[j].family == family)
                    add_outcome_alternative(&reached, row.items[j]);
        }
        for (size_t j = 0; j < target_count(op); ++j) {
            Instance *callee = target_at(op, j);
            OutcomeRow row = callee->outcome_result.count ? callee->outcome_result : callee->function->outcome_row;
            for (size_t k = 0; k < row.count; ++k)
                if (row.items[k].payload && row.items[k].family == family)
                    add_outcome_alternative(&reached, row.items[k]);
        }
    }
    return reached;
}

Ref match(Check *s, Node *n, Type expected, bool *exits) {
    if (n->type) return match_value(s, n, expected, exits);
    Label *outer = s->handler, *done = label();
    unsigned handled = s->handled;
    OutcomeRow typed_handled = s->typed_handled;
    s->handler = label();
    unsigned covered = 0;
    bool wildcard = false;
    Label *arms[R_COUNT + 8] = {0};
    size_t count = 0;
    for (Node *arm = n->b; arm; arm = arm->next) ++count;
    Label **ordered = allocate(count * sizeof(*ordered));
    size_t index = 0;
    for (Node *arm = n->b; arm; arm = arm->next) {
        Label *target_label = ordered[index++] = label();
        if (arm->mode == OTHERWISE) wildcard = true;
        if (arm->type >= 256) {
            for (Node *before = n->b; before != arm; before = before->next)
                if (before->type >= 256 && before->mode == arm->mode && outcome_matches(before->type, arm->type))
                    error(arm->token, "unreachable outcome pattern, '%s' already matches '%s'",
                          type_string(before->type), type_string(arm->type));
            if (!native_outcome_payload_supported(arm->type) ||
                (s->program->arch != ARCH_AMD64 && !risc_outcome_payload_supported(arm->type)))
                unsupported(arm->token, "native matching of nonplain typed outcome payloads");
            OutcomeAlternative alternative = {.payload = arm->type, .family = (unsigned)arm->mode};
            add_outcome_alternative(&s->typed_handled, alternative);
            add_outcome_alternative(&s->instance->outcome_active, alternative);
        } else {
            covered |= arm->type ? 1u << arm->type : family_mask(arm->mode);
            int key = arm->type ? 8 + (int)arm->type : arm->mode;
            arms[key] = target_label;
        }
    }
    s->handled |= covered | (wildcard ? ERROR_MASK : 0);
    Instruction *previous = s->instance->last;
    StackUse *packs = s->instance->stack_args;
    ReceiverWrite *start = s->writes;
    Ref subject = expression(s, n->a, UNKNOWN);
    Instruction *first = previous ? previous->next : s->instance->first;
    Node *case_arms = n->b;
    Type *binding_types = NULL;
    size_t bind_count = 0;
    for (Node *arm = n->b; arm; arm = arm->next)
        if (arm->type >= 256 || (!arm->type && arm->name && !is(arm->name, "_") &&
            (arm->mode == ERROR || arm->mode == PANIC))) ++bind_count;
    if (bind_count && s->program->has_typed_failures) {
        Node **tail = &case_arms;
        if (bind_count > 512 || count + 64 * bind_count > 32768)
            error(n->token, "typed outcome match is too large");
        size_t capacity = count + 64 * bind_count;
        Label **cases = allocate(capacity * sizeof(*cases));
        binding_types = allocate(capacity * sizeof(*binding_types));
        size_t case_count = 0;
        index = 0;
        unsigned named_reasons = 0;
        for (Node *arm = n->b; arm; arm = arm->next)
            if (arm->type && arm->type < 256) named_reasons |= 1u << arm->type;
        for (Node *arm = n->b; arm; arm = arm->next) {
            Label *entry = ordered[index++];
            bool binding = !arm->type && arm->name && !is(arm->name, "_") &&
                           (arm->mode == ERROR || arm->mode == PANIC);
            bool general = true;
            if (arm->type >= 256) {
                unsigned family = (unsigned)arm->mode;
                OutcomeRow reached = match_reaching(first, s->handler, family);
                OutcomeRow covered_types = {0};
                OutcomeAlternative pattern = {.payload = arm->type, .family = family};
                add_outcome_alternative(&covered_types, pattern);
                size_t added = 0;
                for (size_t j = 0; j < reached.count; ++j) {
                    OutcomeAlternative item = reached.items[j];
                    if (item.payload == arm->type || !outcome_matches(arm->type, item.payload)) continue;
                    bool earlier = false;
                    for (Node *before = n->b; before != arm; before = before->next)
                        if (before->type >= 256 && before->mode == arm->mode &&
                            outcome_matches(before->type, item.payload)) earlier = true;
                    if (earlier) continue;
                    if (++added > 64) error(arm->token, "more than 64 subtypes reach this outcome pattern");
                    Node *copy = allocate(sizeof(*copy));
                    *copy = *arm;
                    copy->type = item.payload;
                    *tail = copy;
                    tail = &copy->next;
                    binding_types[case_count] = arm->type;
                    cases[case_count++] = label();
                    add_outcome_alternative(&covered_types, item);
                    add_outcome_alternative(&s->instance->outcome_active, item);
                }
                // A later worker/effect row may not be mistaken for a
                // physical alternative that this handler never emitted.
                for (Instruction *op = first; op; op = op->next)
                    if (deferred_outcome_use(s, op) && match_dispatch_reaches(op->target, s->handler)) {
                        OutcomeUse *use = outcome_use(s, op);
                        use->binding = arm->token;
                        add_outcome_alternative(&use->parent_patterns, pattern);
                        for (size_t j = 0; j < covered_types.count; ++j)
                            add_outcome_alternative(&use->parent_cases, covered_types.items[j]);
                    }
            }
            if (binding) {
                unsigned family = (unsigned)arm->mode;
                OutcomeRow prior = {0};
                for (Node *before = n->b; before != arm; before = before->next)
                    if (before->type >= 256 && before->mode == arm->mode)
                        add_outcome_alternative(&prior, (OutcomeAlternative){.payload = before->type, .family = family});
                OutcomeRow reached = match_reaching(first, s->handler, family);
                size_t added = 0;
                unsigned released = 0;
                for (size_t j = 0; j < reached.count; ++j) {
                    OutcomeAlternative item = reached.items[j];
                    if (matches_outcome_pattern(prior, item)) {
                        add_outcome_alternative(&prior, item);
                        continue;
                    }
                    if (++added > 64) error(arm->name, "more than 64 typed failures reach this binding; name the alternatives");
                    Node *copy = allocate(sizeof(*copy));
                    *copy = *arm;
                    copy->type = item.payload;
                    *tail = copy;
                    tail = &copy->next;
                    cases[case_count++] = label();
                    add_outcome_alternative(&prior, item);
                    add_outcome_alternative(&s->instance->outcome_active, item);
                }
                if (added) {
                    unsigned builtin = family_mask(family) & ~named_reasons;
                    unsigned reasons = 0;
                    Instance *stack[MAX_DEPTH];
                    size_t budget = 50000;
                    for (Instruction *op = first; op; op = op->next)
                        if (!op->inactive && match_dispatch_reaches(op->target, s->handler))
                            reasons |= match_operation_codes(op, stack, 0, &budget);
                    general = (reasons & builtin) != 0;
                    if (!general && (!wildcard || family == PANIC)) {
                        released = builtin & ~typed_outcome_marker(family);
                        for (Instruction *op = first; op; op = op->next)
                            if (op->target == s->handler) {
                                op->handled &= ~released;
                                s->instance->reason_mask |= op->reasons & ~op->handled;
                            }
                        for (StackUse *pack = s->instance->stack_args; pack != packs; pack = pack->next)
                            if (pack->target == s->handler) pack->handled &= ~released;
                    }
                }
                // Late worker rows must not silently enter a differently typed
                // handler. A later pass may rebuild the match if the row grows.
                for (Instruction *op = first; op; op = op->next)
                    if (deferred_outcome_use(s, op) && match_dispatch_reaches(op->target, s->handler)) {
                        OutcomeUse *use = outcome_use(s, op);
                        use->base_handled &= ~released;
                        use->untyped |= family;
                        use->binding = arm->token;
                        for (size_t j = 0; j < prior.count; ++j)
                            add_outcome_alternative(&use->before_untyped, prior.items[j]);
                    }
            }
            if (general) {
                Node *copy = allocate(sizeof(*copy));
                *copy = *arm;
                *tail = copy;
                tail = &copy->next;
                cases[case_count++] = entry;
            }
        }
        *tail = NULL;
        ordered = cases;
    }
    uint16_t *physical = NULL;
    size_t physical_cases = 0;
    bool specialized = false;
    for (Node *arm = case_arms; arm; arm = arm->next) {
        unsigned variants = arm->type >= 256 && (arm->b || (arm->name && !is(arm->name, "_"))) ?
                            native_outcome_variants(arm->type) : 0;
        physical_cases += variants ? variants : 1;
        specialized |= variants != 0;
    }
    if (specialized) {
        if (physical_cases > 32768) error(n->token, "physical outcome match is too large; name fewer alternatives");
        physical = allocate(physical_cases * sizeof(*physical));
        Label **entries = allocate(physical_cases * sizeof(*entries));
        Type *expanded_bindings = binding_types ? allocate(physical_cases * sizeof(*expanded_bindings)) : NULL;
        Node *expanded = NULL, **tail = &expanded;
        size_t source = 0, dest = 0;
        for (Node *arm = case_arms; arm; arm = arm->next, ++source) {
            unsigned variants = arm->type >= 256 && (arm->b || (arm->name && !is(arm->name, "_"))) ?
                                native_outcome_variants(arm->type) : 0;
            for (unsigned j = 0; j < (variants ? variants : 1); ++j) {
                Node *copy = allocate(sizeof(*copy));
                *copy = *arm;
                *tail = copy;
                tail = &copy->next;
                entries[dest] = variants ? label() : ordered[source];
                if (expanded_bindings) expanded_bindings[dest] = binding_types[source];
                physical[dest++] = variants ? (uint16_t)(j+1) : 0;
            }
        }
        *tail = NULL;
        case_arms = expanded;
        ordered = entries;
        binding_types = expanded_bindings;
    }
    ReceiverWrite *writes = s->writes;
    if (!(handled & PANIC_MASK & ~covered)) s->writes = start;
    Label *dispatch = s->handler;
    if (wildcard) {
        for (Instruction *op = previous ? previous->next : s->instance->first; op; op = op->next) {
            if (op->target == dispatch) op->required = (PANIC_MASK | ABSENT_MASK) & ~covered;
        }
    }
    s->handler = outer;
    s->handled = handled;
    s->typed_handled = typed_handled;
    Variable *target = NULL;
    if (n->name) {
        target = lookup(s, n->name, false);
        if (!target) error(n->name, "undefined assignment target '%s'", n->name->text);
        writable(s, target, n->name, true);
        Ref success = convert(s, n->name, subject, target->ref.type, false);
        if (success.type != NEVER) {
            if (success.type >= 256) protect_results(s, previous, success, target->ref);
            store_value(s, target, n->name, target->row_layout ? NULL : n->a, success);
            if (instrument_match(s)) observe_success(s, n, target->ref);
            Label *accepted = arms[OK] ? arms[OK] : wildcard ? arms[OTHERWISE] : done;
            jump(s, n->token, JUMP, 0, accepted);
        }
    } else if (instrument_match(s)) observe_success(s, n, subject);
    bool separate = target || writes != start;
    if (!target && separate && subject.type != NEVER) {
        Label *accepted = arms[OK] ? arms[OK] : wildcard ? arms[OTHERWISE] : done;
        jump(s, n->token, JUMP, 0, accepted);
    }
    bind_label(s, dispatch);
    int hottest = 0;
    index = 0;
    for (Node *arm = case_arms; arm; arm = arm->next) {
        if (arm->preference > hottest) hottest = arm->preference;
        Label *destination = ordered[index++];
        if (arm->mode == OTHERWISE) {
            if (!separate) jump(s, arm->token, IF_TAG, OK, destination);
            jump(s, arm->token, IF_TAG, ERROR, destination);
        } else if (arm->type >= 256) {
            Instruction *test = emit(s, arm->token, IF_REASON, 0,
                arm->mode == PANIC ? P_CUSTOM : E_CUSTOM, 0,
                ((uint64_t)arm->type << 32) | (unsigned)arm->mode);
            test->target = destination;
            if (physical) test->outcome_variant = physical[index-1];
        } else if (arm->type) jump(s, arm->token, IF_REASON, arm->type, destination);
        else if (!separate || arm->mode != OK) jump(s, arm->token, IF_TAG, arm->mode, destination);
    }
    if (!arms[OK] && !wildcard) {
        if (!n->mode && subject.type != NEVER) error(n->token, "match expression needs an ok arm");
        if (!separate) jump(s, n->token, IF_TAG, OK, done);
    }
    jump(s, n->token, PROPAGATE, 0, outer);
    Join join = {.type = NEVER, .expected = expected};
    bool all_exit = wildcard || arms[OK] || subject.type == NEVER;
    index = 0;
    for (Node *arm = case_arms; arm; arm = arm->next) {
        Label *destination = ordered[index++];
        destination->detached = arm->preference < hottest;
        bind_label(s, destination);
        if (destination->detached) s->instance->last->token = arm->token;
        if (instrument_match(s)) emit(s, arm->token, COV_MATCH, 0, 0, 0, MATCH_ARM_SITE);
        Variable *scope = s->vars;
        Ref payload = subject;
        if (arm->mode) {
            if (arm->mode == PANIC) {
                if (target)
                    emit(s, arm->token, MOVE_BINDING, target->collection ? target->collection : target->ref.slot, 0, 0, 1);
                for (ReceiverWrite *write = writes; write != start; write = write->next)
                    emit(s, arm->token, MOVE_BINDING, write->slot, 0, 0, 1);
            }
            bool binding = arm->b || (arm->name && !is(arm->name, "_"));
            // A reason-specific built-in arm has already compared the exact
            // code. Its public string is a compile-time literal, not a value
            // to reconstruct from the runtime's outcome state. Custom text
            // reasons still transfer their actual payload.
            if (arm->type >= 256) {
                if (!native_outcome_payload_supported(arm->type)) unsupported(arm->token, "a nonplain typed outcome payload");
                int slot = binding ? slots(s, arm->token, value_slots(arm->type)) : 0;
                Instruction *catch = emit(s, arm->token, CATCH, slot, 0, 0, ((uint64_t)arm->type << 32) | (unsigned)arm->mode);
                if (physical) catch->outcome_variant = physical[index-1];
                payload = reference(slot, arm->type);
                if (binding && binding_types && binding_types[index-1])
                    payload = convert(s, arm->token, payload, binding_types[index-1], false);
            } else if (binding && arm->type && arm->type != E_CUSTOM && arm->type != P_CUSTOM) {
                emit(s, arm->token, CATCH, 0, 0, 0, 0);
                const char *name = reason_name((Reason)arm->type);
                size_t length = strlen(name);
                payload = text_value(s, arm->token, STR, slice(name, length), length);
            } else {
                int slot = binding ? slots(s, arm->token, 1) : 0;
                emit(s, arm->token, CATCH, slot, 0, 0, 0);
                payload = reference(slot, STR);
            }
        }
        if (arm->b) unpack(s, arm->b, payload, 1);
        if (arm->name && !is(arm->name, "_")) {
            if (payload.type == NEVER || payload.type == VOID) error(arm->name, "no payload to bind");
            move_resource(s, arm->name, payload);
            int slot = slots(s, arm->name, value_slots(payload.type));
            emit(s, arm->name, COPY, slot, payload.slot, 0, payload.type);
            Ref binding = reference(slot, payload.type);
            if (pointer_type(payload.type)) binding.pointer = payload.pointer;
            declare(s, arm->name, binding, true);
            acquire_resource(s, arm->name, reference(slot, payload.type), false);
        }
        if (n->mode) {
            if (!statement(s, arm->a)) all_exit = false;
        } else join_arm(s, &join, arm->token, arm->a);
        leave(s, scope);
        jump(s, arm->token, JUMP, 0, done);
        if (destination->detached) {
            Label *resume = label();
            resume->resume = true;
            bind_label(s, resume);
        }
    }
    bind_label(s, done);
    if (exits) *exits = all_exit;
    return n->mode ? reference(0, NEVER) : join_result(s, &join, n->token, 0);
}
