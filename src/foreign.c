#include "compiler.h"
#include "foreign.h"
#include "outcome_layout.h"
#include "unit.h"
#include <string.h>

typedef struct {
    ForeignExport *code;
    ForeignPlan *plan;
    ForeignField *inputs, *outputs;
    unsigned stack, pointer;
} Signature;

static bool uses_reals(Instance *i) {
    if (i->resources) unsupported(i->function->name, "linear resources in a C export");
    bool real = floating(unit_storage(i->result));
    for (int j = 0; j < i->function->count; ++j) real |= floating(unit_storage(i->args[j]));
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->inactive) continue;
        switch (op->op) {
        case PRINT: case DISPLAY: case INPUT: case INPUT_INT:
            unsupported(op->token, "I/O in a C export");
        case RANDOM_VALUE:
            unsupported(op->token, "the system random provider in a C export");
        case MATH: case COMPARE: case IF_COMPARE: case INTRINSIC: case CONVERT: case UNIT_SCALE:
            if (floating(op->imm & 255) || (op->op == CONVERT && floating(op->imm >> 8)) ||
                (op->op == MATH && (op->imm >> 8) == DIV)) real = true;
            break;
        case VECTOR_BUILD: case VECTOR_SPLAT: case VECTOR_MATH: case VECTOR_COMPARE: case VECTOR_SELECT:
        case VECTOR_REDUCE: case VECTOR_SQRT: case VECTOR_FMA:
        case NEW_LIST: case STACK_ARGS: case ARRAY_STORAGE: case GET: case SET: case APPEND:
        case PAR_FOR: case REDUCE: case TABLE_GET: case TABLE_PUT: case TEXT_FORMAT: case FORMAT:
            real = true;
            break;
        default: break;
        }
    }
    return real;
}

static void require_frame(Program *p, Instance **work, unsigned *count, Instance *i) {
    if (!i || !p->exports[i->ordinal].scalar) return;
    p->exports[i->ordinal].scalar = false;
    work[(*count)++] = i;
}

static void inspect_calls(Program *p) {
    Instance **work = allocate((size_t)p->instance_count * sizeof(*work));
    unsigned count = 0;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->reachable || !uses_reals(i)) continue;
        p->exports[i->ordinal].floating = true;
        work[count++] = i;
    }
    for (unsigned j = 0; j < count; ++j) {
        Instance *i = work[j];
        for (unsigned k = 0; k < i->caller_count; ++k) {
            Caller edge = i->callers[k];
            if (!edge.instance->reachable || (edge.op && edge.op->inactive)) continue;
            ForeignExport *caller = p->exports + edge.instance->ordinal;
            if (caller->floating) continue;
            caller->floating = true;
            work[count++] = edge.instance;
        }
    }
    count = 0;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->retained) continue;
        if (!p->coverage && scalar_export(i)) p->exports[i->ordinal].scalar = true;
        else work[count++] = i;
    }
    for (unsigned j = 0; j < count; ++j) {
        Instance *i = work[j];
        for (unsigned k = 0; k < i->caller_count; ++k)
            require_frame(p, work, &count, i->callers[k].instance);
        for (Resource *r = i->resources; r; r = r->next)
            require_frame(p, work, &count, r->cleanup);
        for (Instruction *op = i->first; op; op = op->next)
            for (size_t k = 0; k < target_count(op); ++k)
                require_frame(p, work, &count, target_at(op, k));
    }
}

static void check_type(Token *site, Type t) {
    t = unit_storage(t);
    if (unqualified(t) == BOOL || integer(t) || floating(t)) return;
    Record *r = record(t);
    if (!r || vector_type(t)) error(site, "unsupported C boundary type '%s'", type_string(t));
    foreign_record(r);
}

void foreign_record(Record *r) {
    if ((!r->module && !r->tuple) || r->tag_type || r->application || r->open_tuple || r->interface ||
        r->dynamic || r->inherited || r->base || r->has_subclass || r->capability || r->destroyers ||
        r->constrained || r->invariants || r->task || r->worker || r->view || r->view_of || r->reorder || r->packed)
        unsupported(r->name, "non-plain record in a C export");
    if (!r->tuple && private_name(r->name)) error(r->name, "private type in a C export");
    if (!r->count) unsupported(r->name, "empty record in a C export");
    value_slots(r->type);
    for (int j = 0; j < r->count; ++j) {
        Field field = r->fields[j];
        Token *site = field.name ? field.name : r->name;
        if (field.shape) unsupported(site, "fixed arrays in a C export");
        if (field.name && private_name(field.name)) error(site, "private field in a C export");
        check_type(site, field.type);
    }
}

static void classify(Type t, unsigned offset, uint8_t classes[2]) {
    Record *r = record(t);
    if (r) {
        for (int j = 0; j < r->count; ++j) {
            Field f = r->fields[j];
            classify(f.type, offset + f.byte_offset, classes);
        }
        return;
    }
    if (offset >= 16) fatal("oversized argument register class");
    uint8_t next = floating(t) ? FOREIGN_REAL : FOREIGN_INTEGER;
    if (classes[offset / 8] < next) classes[offset / 8] = next;
}

static unsigned place(Signature *s, unsigned index, Type t, unsigned access) {
    ForeignExport *code = s->code;
    unsigned slot = code->gp < FOREIGN_GP ? code->gp++ : s->stack++;
    if (index >= s->plan->pointers) fatal("invalid exported pointer count");
    s->plan->buffers[index] = (ForeignBuffer){slot, layout_size(t, false), layout_size(t, true), access};
    return slot;
}

static void assign_words(Signature *s, Type type, uint16_t words[2]) {
    uint8_t classes[2] = {0};
    classify(type, 0, classes);
    ForeignExport *code = s->code;
    unsigned gp = code->gp, fp = code->fp;
    unsigned count = classes[1] ? 2 : 1;
    for (unsigned j = 0; j < count; ++j)
        words[j] = classes[j] == FOREIGN_REAL ? FOREIGN_GP + fp++ : gp++;
    if (gp > FOREIGN_GP || fp > FOREIGN_FP) {
        for (unsigned j = 0; j < count; ++j) words[j] = s->stack++;
    } else {
        code->gp = gp;
        code->fp = fp;
    }
}

static void fields(Signature *s, ForeignField *out, Type type, unsigned offset,
                   const uint16_t *words, bool indirect) {
    Record *r = record(type);
    if (r) {
        for (int j = 0; j < r->count; ++j) {
            Field f = r->fields[j];
            fields(s, out + f.offset, f.type, offset + f.byte_offset, words, indirect);
        }
        return;
    }
    if (floating(type)) s->code->floating = true;
    if (words && !indirect) {
        words += offset / 8;
        offset %= 8;
    }
    *out = (ForeignField){words ? *words : 0, offset, unqualified(type) & ~WRAP, indirect};
}

static void split_result(Signature *s, Type t) {
    Record *r = record(t);
    unsigned count = r->tuple ? (unsigned)r->count : 1;
    for (unsigned j = 0; j < count; ++j) {
        Type type = r->tuple ? r->fields[j].type : t;
        unsigned access = s->code->inplace ? FOREIGN_UPDATE : FOREIGN_WRITE;
        uint16_t slot = place(s, ++s->pointer, type, access);
        fields(s, s->outputs + (r->tuple ? r->fields[j].offset : 0), type, 0, &slot, true);
    }
    place(s, 0, U32, FOREIGN_WRITE);
    ++s->pointer;
    s->code->result[0] = FOREIGN_INTEGER;
}

static void direct_result(Signature *s, Type t) {
    ForeignPlan *plan = s->plan;
    unsigned align = t == VOID ? 1 : (unsigned)layout_size(t, true);
    unsigned bytes = t == VOID ? 1 : (unsigned)layout_size(t, false);
    uint8_t *classes = s->code->result;
    if (plan->outcomes) {
        // The established C boundary exposes a source line for builtin
        // failures. It is a concrete four-byte ABI member, not a generic
        // runtime Value. Typed rows will add their actual payload layouts.
        OutcomeLayout layout;
        if (!outcome_layout((OutcomePayload){bytes, align}, (OutcomePayload){4, 4},
                            plan->outcomes, false, &layout)) fatal("invalid native outcome layout");
        plan->payload = layout.payload_offset;
        bytes = layout.bytes;
        if (plan->outcomes != NONE) classes[layout.payload_offset / 8] = FOREIGN_INTEGER;
        classes[0] = FOREIGN_INTEGER;
    }
    if (bytes > 16) {
        plan->memory = true;
        ++s->code->gp;
    } else if (t != VOID) classify(t, plan->payload, classes);
    fields(s, s->outputs, t, plan->payload, NULL, false);
}

static void prepare_typed_export(Instance *i, ForeignExport *code) {
    Function *f = i->function;
    if ((i->entry_dispatch && !i->cpu_outcome_packet) || i->diagnostic_result_stride ||
        f->single_thread || f->rest || f->keywords || !i->typed_arguments ||
        (i->dispatch_outcomes && !outcome_row_same(*i->dispatch_outcomes, f->outcome_row)))
        unsupported(f->name, "typed outcome with this C export calling convention");
    Type result = unit_storage(i->result);
    if (result != VOID && !integer(result) && !floating(result) && unqualified(result) != BOOL)
        unsupported(f->name, "a nonscalar success in a typed C export");
    if ((f->outcomes & ERROR) && !outcome_row_family_count(f->outcome_row, ERROR))
        error(f->name, "C exports must name each error type");
    if ((f->outcomes & PANIC) && !outcome_row_family_count(f->outcome_row, PANIC))
        error(f->name, "C exports must name each panic type");
    if (f->reason_mask & ((1u << E_CUSTOM) | (1u << P_CUSTOM)))
        unsupported(f->name, "string failures across C");
    OutcomePayload failure = {0, 1};
    for (size_t j = 0; j < f->outcome_row.count; ++j) {
        OutcomeAlternative item = f->outcome_row.items[j];
        OutcomePayload storage = {4, 4}; // builtin diagnostics expose the line
        if (item.payload) {
            if (record(item.payload)->count) check_type(f->name, item.payload);
            else if (private_name(record(item.payload)->name)) error(f->name, "private type in a C export");
            storage = native_outcome_payload_layout(item.payload);
        }
        if (!outcome_payload_union(&failure, storage)) fatal("invalid typed C outcome alternative");
    }
    OutcomePayload success = result == VOID ? (OutcomePayload){1, 1} : native_outcome_payload_layout(result);
    OutcomeLayout layout;
    if (!outcome_layout(success, failure, f->outcomes, false, &layout)) fatal("invalid typed C outcome layout");
    size_t errors = outcome_row_family_count(f->outcome_row, ERROR);
    size_t panics = outcome_row_family_count(f->outcome_row, PANIC);
    size_t bytes = sizeof(NativeOutcomePlan) + (size_t)i->arguments * sizeof(NativeOutcomeArg) +
                   (errors + panics) * sizeof(uint32_t);
    NativeOutcomePlan *plan = code->typed_plan = allocate(bytes);
    code->bytes = (unsigned)bytes;
    code->reserve = (unsigned)native_outcome_export_reserve((unsigned)i->arguments);
    plan->line = f->name->line;
    plan->payload_offset = layout.payload_offset;
    plan->arguments = (uint16_t)i->arguments;
    plan->errors = (uint16_t)errors;
    plan->panics = (uint16_t)panics;
    plan->result_type = unqualified(result) & ~WRAP;
    plan->register_result = i->outcome_register;
    plan->memory = layout.bytes > 16;
    plan->checked = (f->reason_mask & (1u << E_BAD_VALUE)) != 0;
    if (plan->memory) ++code->gp;
    else {
        code->result[0] = FOREIGN_INTEGER;
        if (result != VOID) classify(result, layout.payload_offset, code->result);
    }
    uint32_t *sizes = (uint32_t *)(void *)(plan->inputs + plan->arguments);
    for (size_t j = 0; j < f->outcome_row.count; ++j) {
        OutcomeAlternative item = f->outcome_row.items[j];
        uint16_t tag;
        if (!outcome_row_tag(f->outcome_row, item, &tag)) fatal("invalid exported outcome tag");
        size_t index = (tag & OUTCOME_INDEX_MASK) + (item.family == PANIC ? errors : 0);
        if (item.payload) {
            sizes[index] = native_outcome_payload_layout(item.payload).bytes;
            if (!plan->memory && sizes[index]) classify(item.payload, layout.payload_offset, code->result);
        } else {
            plan->builtin_tags[item.builtin] = tag;
            sizes[index] = 4;
            if (!plan->memory) classify(U32, layout.payload_offset, code->result);
        }
    }
    unsigned stack = FOREIGN_STACK;
    for (int j = 0; j < f->count; ++j) {
        Type t = unit_storage(i->args[j]);
        Type raw = unqualified(t) & ~WRAP;
        if (f->params[j].shape || (!integer(t) && !floating(t) && raw != BOOL))
            unsupported(f->params[j].name, "a nonscalar argument in a typed C export");
        unsigned word;
        if (floating(t)) {
            code->floating = true;
            word = code->fp < FOREIGN_FP ? (unsigned)FOREIGN_GP + code->fp++ : stack++;
        } else word = code->gp < FOREIGN_GP ? code->gp++ : stack++;
        plan->inputs[j] = (NativeOutcomeArg){(uint16_t)word, (uint8_t)raw, 0};
    }
    if (floating(result)) code->floating = true;
}

static void prepare(Instance *i, ForeignExport *code) {
    Function *f = i->function;
    if (typed_outcome_return(i)) { prepare_typed_export(i, code); return; }
    Type t = unit_storage(i->result);
    if ((f->outcomes & ERROR) && !(f->reason_mask & ERROR_MASK)) error(f->name, "C exports must name each error type");
    if ((f->outcomes & PANIC) && !(f->reason_mask & PANIC_MASK)) error(f->name, "C exports must name each panic type");
    if (f->reason_mask & ((1u << P_CUSTOM) | (1u << E_CUSTOM))) unsupported(f->name, "string failures across C");
    if (f->rest || f->keywords) unsupported(f->name, "variadic C exports");
    if (t != VOID) check_type(f->name, t);
    if (floating(t)) code->floating = true;
    Record *r = record(t);
    unsigned outcomes = export_outcomes(f);
    bool split = r && r->bytes > 16 && (r->tuple || outcomes != NONE);
    unsigned pointers = split ? (r->tuple ? (unsigned)r->count : 1) + 1 : 0;
    bool simple = t == I32 && f->count <= FOREIGN_GP && !(outcomes & ERROR) && !code->floating;
    bool checked = f->reason_mask & (1u << E_BAD_VALUE);
    for (int j = 0; j < f->count; ++j) {
        Type input = unit_storage(i->args[j]);
        if (f->params[j].shape) unsupported(f->params[j].name, "fixed arrays in a C export");
        check_type(f->params[j].name, input);
        if (floating(input)) code->floating = true;
        if (input != I32) simple = false;
        Record *arg = record(input);
        if (!arg) continue;
        if (arg->bytes > 16) ++pointers;
        if (r && !r->tuple && input == t) code->inplace = true;
        for (int k = 0; k < arg->slots; ++k) {
            if (unqualified(arg->flat[k]) == BOOL && !checked)
                error(f->params[j].name, "C record boolean validation requires err(BadValue)");
        }
    }
    if (pointers && !checked) error(f->name, "C pointer validation requires err(BadValue)");
    code->word_packet = i->typed_plain_packet && i->typed_arguments;
    if (code->scalar || (simple && code->word_packet)) {
        code->reserve = code->scalar ? foreign_reserve(i->args, f->count, unit_storage) : 40;
        return;
    }
    unsigned slots = (unsigned)(i->arguments + i->results);
    code->reserve = code->word_packet ? (unsigned)native_outcome_export_reserve(slots) : (unsigned)sizeof(ForeignFrame) + slots * SLOT_SIZE;
    code->bytes = sizeof(ForeignPlan) + pointers * sizeof(ForeignBuffer) + slots * sizeof(ForeignField);
    ForeignPlan *plan = code->plan = allocate(code->bytes);
    plan->arguments = i->arguments;
    plan->results = i->results;
    plan->pointers = pointers;
    plan->wrong_thread = f->single_thread ? wrong_thread_tag(f) : 0;
    plan->line = f->name->line;
    plan->outcomes = outcomes;
    plan->split = split;
    plan->checked = checked;
    function_reason_order(f, plan->order);
    ForeignField *input = (ForeignField *)(void *)(plan->buffers + pointers);
    Signature s = {.code = code, .plan = plan, .inputs = input, .outputs = input + i->arguments,
                   .stack = FOREIGN_STACK};
    if (split) split_result(&s, t);
    else direct_result(&s, t);
    for (int j = 0; j < f->count; ++j) {
        Type type = i->args[j];
        uint16_t words[2];
        bool indirect = layout_size(type, false) > 16;
        if (indirect) words[0] = place(&s, s.pointer++, type, type == t ? FOREIGN_SOURCE : FOREIGN_READ);
        else assign_words(&s, type, words);
        fields(&s, s.inputs, type, 0, words, indirect);
        s.inputs += value_slots(type);
    }
    if (s.inputs != s.outputs || s.pointer != pointers) fatal("inconsistent exported argument layout");
}

size_t foreign_exports(Program *p) {
    size_t peak = 0;
    p->exports = allocate((size_t)p->instance_count * sizeof(*p->exports));
    inspect_calls(p);
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->exported) continue;
        Function *f = i->function;
        ForeignExport *code = p->exports + i->ordinal;
        Dispatch *entry = i->entry_dispatch;
        size_t variants = entry ? entry->count : 1;
        size_t bound = 0;
        for (size_t j = 0; j < variants; ++j) {
            Instance *target = entry ? entry->targets[j] : i;
            if (target->allocation) unsupported(target->allocation, "heap allocation in a C export");
            if (target->stack_bound == SIZE_MAX) error(f->name, "unbounded recursion in C export");
            if (target->stack_bound > bound) bound = target->stack_bound;
            if (p->exports[target->ordinal].floating) code->floating = true;
        }
        prepare(i, code);
        if (f->host_fp) code->floating = false;
        if (bound > MAX_STACK || code->reserve > MAX_STACK - bound)
            error(f->name, "export exceeds native stack budget");
        if (bound + code->reserve > peak) peak = bound + code->reserve;
    }
    if (!peak) fatal("no public C exports");
    return peak + STACK_RECOVERY;
}
