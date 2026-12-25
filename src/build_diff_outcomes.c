#include "build_diff_data.h"
#include "amd64.h"
#include "context.h"
#include "context_db.h"
#include "effects.h"
#include "failure_names.h"
#include "generic.h"
#include "incremental.h"
#include "members.h"
#include "proof.h"
#include "native_ops.h"
#include "native_placement.h"
#include "native_target.h"
#include "query_trace.h"
#include "type_labels.h"

static const char *join(const char *a, const char *b, const char *c) {
    size_t x = strlen(a), y = strlen(b), z = strlen(c);
    char *out = allocate(x + y + z + 1);
    memcpy(out, a, x);
    memcpy(out + x, b, y);
    memcpy(out + x + y, c, z + 1);
    return out;
}

static const char *type_name_for_report(Type type) {
    if (!type) return "inferred";
    return type == UNION_SLOT ? "union payload" : type_string(type);
}

static const char *access_name(Type type, unsigned access) {
    return access ? access_type(type, access) : type_name_for_report(type);
}

static const char *symbol(BuildWriter *writer, Function *function) {
    const char *path = build_path(writer, function->module->source.path);
    const char *scope = function->receiver ? format("%s.", function->receiver->name->text) :
                        function->example ? "example:" :
                        function->test ? "test:" : function->transaction ? "transaction:" :
                        function->constraint && function->constraint->mock_original ? "mock:" : "";
    const char *name = function->name->text;
    const char *suffix = member_suffix(function);
    return join(path, "::", *scope || *suffix ? join(scope, name, suffix) : name);
}

static const char *signature(Function *function, Instance *instance) {
    Buffer value = {0};
    append(&value, "(", 1);
    for (int i = 0; i < function->count; ++i) {
        if (i) q_write(&value, ", ");
        if (function->params[i].shape || function->params[i].atomic ||
            (!instance && function->scheme && !function->params[i].type)) {
            q_write(&value, parameter_label(function, instance, i, !instance));
            continue;
        }
        Type type = instance ? instance->args[i] : function->params[i].type;
        unsigned access = instance && instance->text_access ? instance->text_access[i] : function->params[i].text_access;
        q_write(&value, access_name(type, access));
        if (pointer_type(type) && (type & INDEX_POINTER)) q_write(&value, " [element]");
        else if (instance && instance->borrow_layout) q_write(&value, projected_parameter(instance, i));
        if (!instance) {
            append(&value, " ", 1);
            q_write(&value, function->params[i].name->text);
        }
    }
    append(&value, ")", 1);
    if (!instance) {
        q_write(&value, " -> ");
        const char *declared = declared_result_label(function);
        q_write(&value, declared ? declared : access_name(function->result, function->result_access));
        if (function->outcomes & NONE) q_write(&value, " none");
        if (function->outcomes & ERROR) q_write(&value, " err");
        if (function->outcomes & PANIC) q_write(&value, " panic");
    } else if (is_constructor(function) && generic_record(function->receiver))
        q_write(&value, format(" -> %s", type_string(instance->result)));
    return q_finish(&value);
}

static size_t token_index(Tokens tokens, unsigned start) {
    size_t lo = 0, hi = tokens.count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (tokens.data[mid].start < start) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static const char *provider_label(void *data, Binding *binding, Token *site) {
    BuildWriter *writer = data;
    if (binding && binding->source) return build_path(writer, binding->source->source.path);
    const char *path = build_path(writer, site->source->path);
    if (binding && binding->provider && binding->slot != site) return format("%s@%s", site->text, path);
    for (Module *m = writer->program->modules; m; m = m->next)
        if (&m->source == site->source)
            return format("%s@%s#%zu", site->text, path, token_index(m->tokens, site->start) + 1);
    return format("%s@%s", site->text, path);
}

static const char *bindings(BuildWriter *writer, Instance *instance) {
    const char *label = context_label(instance, provider_label, writer);
    return *label ? format(" [%s]", label) : "";
}

static const char *instance_name(BuildWriter *writer, Instance *instance) {
    const char **slot = writer->instances + instance->ordinal;
    if (*slot) return *slot;
    Function *function = instance->function;
    size_t index = token_index(function->module->tokens, function->name->start);
    const char *name = format("%s#%zu", symbol(writer, function), index + 1);
    *slot = join(name, signature(function, instance), bindings(writer, instance));
    return *slot;
}

static const char *reason_label(Reason reason) {
    if (reason == R_ABSENT) return "none";
    if (reason == P_CUSTOM) return "panic(str)";
    if (reason == E_CUSTOM) return "err(str)";
    return reason_name(reason);
}

static const char *labels(unsigned bits, bool effects) {
    Buffer result = {0};
    for (unsigned i = effects ? 0 : 1; i < (unsigned)(effects ? EFFECT_COUNT : R_COUNT); ++i) {
        if (!(bits & (1u << i))) continue;
        if (result.size) q_write(&result, ", ");
        q_write(&result, effects ? effect_name(i) : reason_label((Reason)i));
    }
    if (!result.size) return effects ? "pure" : "ok";
    return q_finish(&result);
}

static const char *extensions(unsigned mask) {
    static const struct { unsigned bit; const char *name; } names[] = {
        {ISA_POPCNT, "POPCNT"}, {ISA_LZCNT, "LZCNT"}, {ISA_TZCNT, "BMI1"},
        {ISA_BMI2, "BMI2"}, {ISA_FMA, "FMA"}, {ISA_AVX2, "AVX2"}, {ISA_AVX, "AVX"},
        {ISA_AVX512F, "AVX-512F"}, {ISA_AVX512BW, "AVX-512BW"}, {ISA_AVX512VL, "AVX-512VL"}
    };
    Buffer result = {0};
    for (unsigned i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        if (!(mask & names[i].bit)) continue;
        if (result.size) q_write(&result, ", ");
        q_write(&result, names[i].name);
        mask &= ~names[i].bit;
    }
    if (mask) q_write(&result, format("%s0x%x", result.size ? ", " : "", mask));
    return result.size ? q_finish(&result) : "none";
}

static void bytes(BuildWriter *writer, const char *field, size_t count) {
    build_fact(writer, "image", field, format("%zu bytes", count), NULL, true);
}

static void output_facts(BuildWriter *writer, Buffer image, Buffer header) {
    Program *p = writer->program;
    Footprint *size = &p->footprint;
    bytes(writer, "file size", image.size);
    if (header.size) {
        bytes(writer, "C header", header.size);
        build_fact(writer, "image", "C header checksum", digest_hex(digest(header.data, header.size)), NULL, true);
    }
    build_fact(writer, "image", "checksum", digest_hex(digest(image.data, image.size)), NULL, true);
    if (p->library) return;
    build_fact(writer, "image", "execution", size->direct ? "static output" :
               p->scalar_image ? "scalar entry" : "runtime entry", NULL, true);
    build_fact(writer, "image", "CPU guard", extensions(size->features), NULL, true);
    bytes(writer, "headers", size->headers);
    bytes(writer, "instructions", size->instructions);
    bytes(writer, "data", size->data);
    bytes(writer, "startup", size->startup);
    bytes(writer, "runtime helpers", size->helpers);
    bytes(writer, "constants", size->constants);
    bytes(writer, "alignment padding", size->padding);
    bytes(writer, "saved by merging", size->merged);
}

static void layout_facts(BuildWriter *writer, Record *record_type) {
    if (record_type->application && record_type->application->variant) return;
    if (!record_type->name) return;
    Token *site = record_type->name;
    bool model = generic_record(record_type);
    const char *name = model ? site->text : record_name(record_type);
    const char *subject = format("type %s::%s", build_path(writer, site->source->path), name);
    const char *kind = record_type->tag_type ? "union" : record_type->dynamic ? "class" : "record";
    if (private_name(site)) build_fact(writer, subject, "visibility", "private", site, false);
    if (!model) {
        build_fact(writer, subject, "layout", format("%s, %zu bytes, alignment %zu", kind,
                   record_type->bytes, record_type->alignment), site, false);
        build_fact(writer, subject, "copy threshold", record_type->bytes <= 16 ? "<= 16 bytes" : "> 16 bytes", site, false);
    }
    if (record_type->base) build_fact(writer, subject, "base", record_type->base->name->text, site, false);
    if (record_type->tag_type)
        build_fact(writer, subject, "tag", format("%s, %u bits%s", type_string(record_type->tag_type),
                   record_type->tag_bits, record_type->packed ? ", packed" : ""), site, false);
    for (int i = 0; i < record_type->count && !writer->full; ++i) {
        Field *field = record_type->fields + i;
        const char *label = field->name ? field->name->text : "_";
        const char *field_type = model || field->shape ? field_label(record_type, field) :
                                 type_name_for_report(field->type);
        const char *description;
        if (model) description = field_type;
        else if (record_type->tag_type) {
            description = format("%s, tag %ju%s", field_type, (uintmax_t)field->tag, field->merged ? ", merged" : "");
        } else description = format("%s, offset %u", field_type, field->byte_offset);
        if (field->name && private_name(field->name)) description = format("private %s", description);
        build_fact(writer, subject, format("field %u %s", (unsigned)i + 1, label), description,
                   field->name ? field->name : site, false);
    }
    for (Destroyer *d = record_type->destroyers; d && !writer->full; d = d->next)
        build_fact(writer, subject, d->failure ? "linear duty on failure" : "linear duty", d->name->text, d->name, false);
}

static void bounds_of(Node *node, Source *source, unsigned *start, unsigned *end, unsigned depth) {
    if (!node || !node->token || node->token->source != source || depth > MAX_DEPTH * 4) return;
    if (node->token->start < *start) *start = node->token->start;
    if (node->token->end > *end) *end = node->token->end;
    if (node->name && node->name->source == source && node->name->end > *end) *end = node->name->end;
    Node *children[] = {node->a, node->b, node->c, node->d, node->bound, node->invariants};
    for (unsigned i = 0; i < sizeof(children) / sizeof(*children); ++i)
        for (Node *child = children[i]; child; child = child->next)
            bounds_of(child, source, start, end, depth + 1);
}

Tokens clause_tokens(Module *module, Node *node) {
    Tokens tokens = module->tokens;
    Source *source = &module->source;
    unsigned start = node->token->start, end = node->token->end;
    bounds_of(node, source, &start, &end, 0);
    size_t lo = token_index(tokens, start);
    unsigned open = 0;
    size_t i = lo;
    for (; i < tokens.count; ++i) {
        Token *t = tokens.data + i;
        if (t->kind == END || (!open && t->start >= end)) break;
        if (is(t, "(") || is(t, "[")) ++open;
        else if (open && (is(t, ")") || is(t, "]"))) --open;
    }
    if (i == tokens.count) return (Tokens){0};
    return (Tokens){.data = tokens.data + lo, .count = i - lo + 1};
}

const char *clause_text(Module *module, Node *node) {
    Tokens tokens = clause_tokens(module, node);
    Source *source = &module->source;
    Buffer text = {0};
    for (size_t i = 0; i + 1 < tokens.count; ++i) {
        Token *t = tokens.data + i;
        if (text.size + t->end - t->start + 1 > BUILD_FIELD_BYTES) return NULL;
        if (text.size) append(&text, " ", 1);
        append(&text, source->bytes + t->start, t->end - t->start);
    }
    return text.size ? q_finish(&text) : node->token->text;
}

static const char *expression(BuildWriter *writer, Function *function, Node *node) {
    const char *text = clause_text(function->module, node);
    if (!text) writer->full = true;
    return text ? text : "";
}

typedef struct {
    unsigned requires, ensures, invariants, defaults, bounds, prechecks, assertions, regions;
} Clauses;

static const char *profile_list(Node *profiles) {
    Buffer names = {0};
    for (Node *n = profiles; n; n = n->next) {
        if (names.size) q_write(&names, ", ");
        q_write(&names, profile_text((unsigned)n->mode));
    }
    if (profiles->preference) q_write(&names, ", prefer(256)");
    return q_finish(&names);
}

static void clauses(BuildWriter *writer, Function *function, const char *subject, Clauses *ids, Node *node,
                    unsigned depth) {
    if (depth > MAX_DEPTH * 4) {
        writer->full = true;
        return;
    }
    for (; node && !writer->full; node = node->next) {
        Token *t = node->token;
        if (node->kind == CLAUSE && (is(t, "requires") || is(t, "ensures") || is(t, "invariant"))) {
            unsigned *id = is(t, "requires") ? &ids->requires : is(t, "ensures") ? &ids->ensures : &ids->invariants;
            const char *text = expression(writer, function, node);
            build_fact(writer, subject, format("%s #%u", t->text, ++*id),
                       node->mode ? format("prove %s", text) : text, t, false);
        }
        if (node->kind == COALESCE)
            build_fact(writer, subject, format("default ?? #%u", ++ids->defaults),
                       expression(writer, function, node), t, false);
        if (node->kind == ASSERT)
            build_fact(writer, subject, format("assertion #%u", ++ids->assertions),
                       expression(writer, function, node), t, false);
        if (node->kind == CPU_DISPATCH)
            build_fact(writer, subject, format("dispatch #%u", ++ids->regions), profile_list(node->a), t, false);
        if (node->bound)
            build_fact(writer, subject, format("loop bound #%u", ++ids->bounds),
                       expression(writer, function, node->bound), node->bound->token, false);
        if (node->kind == PRECHECK)
            for (Node *part = node->a; part; part = part->next)
                build_fact(writer, subject, format("precheck #%u", ++ids->prechecks),
                           expression(writer, function, part), part->token, false);
        Node *children[] = {node->a, node->b, node->c, node->d, node->bound, node->invariants};
        for (unsigned i = 0; i < sizeof(children) / sizeof(*children); ++i)
            if (children[i]) clauses(writer, function, subject, ids, children[i], depth + 1);
    }
}

static void function_facts(BuildWriter *writer, Function *function) {
    Token *site = function->name;
    const char *name = symbol(writer, function);
    const char *subject = join("function ", name, "");
    unsigned count = 0;
    for (Instance *i = function->specializations; i; i = i->sibling) {
        writer->instances[i->ordinal] = join(name, signature(function, i), bindings(writer, i));
        ++count;
    }
    if (!function->test && !function->implicit && private_name(site))
        build_fact(writer, subject, "visibility", "private", site, false);
    build_fact(writer, subject, "signature", signature(function, NULL), site, false);
    const char *placement = placement_text(function);
    if (placement) build_fact(writer, subject, "code placement", placement, site, false);
    build_fact(writer, subject, "instances", count == 1 ? "1" : count ? format("%u", count) : "0", site, false);
    if (function->reason_mask || typed_outcome_row(function->outcome_row)) {
        Failures declared = {.reasons = function->reason_mask};
        for (size_t j = 0; j < function->outcome_row.count; ++j)
            if (function->outcome_row.items[j].payload)
                add_failure_type(&declared, function->outcome_row.items[j]);
        build_fact(writer, subject, "declared outcomes", listed_failures(declared), site, false);
    }
    if (function->targets)
        build_fact(writer, subject, "targets", profile_list(function->targets), site, false);
    if (function->waitfree) build_fact(writer, subject, "waitfree", "required", site, false);
    if (function->host_fp) build_fact(writer, subject, "floating-point environment", "host", site, false);
    if (function->heap)
        build_fact(writer, subject, "heap ceiling", format("%s %u bytes", function->heap_static ? "static" : "runtime",
                   function->heap_limit), function->heap, false);
    if (function->stack)
        build_fact(writer, subject, "stack ceiling", format("%u bytes", function->stack_limit), function->stack, false);
    if (function->recursion)
        build_fact(writer, subject, "recursion ceiling", format("%u", function->depth_limit), function->recursion, false);
    Constraint *limits = function->constraint;
    if (limits && limits->effects)
        build_fact(writer, subject, "allowed effects", labels(limits->allowed, true), limits->effects, false);
    if (limits && limits->instances)
        build_fact(writer, subject, "instance ceiling", format("%u", limits->limit), limits->instances, false);
    Clauses ids = {0};
    if (function->contracts) clauses(writer, function, subject, &ids, function->contracts, 0);
    if (function->body || (function->syntax && review_clauses(function)))
        clauses(writer, function, subject, &ids, function_body(writer->program, function), 0);
}

static void instructions(BuildWriter *writer, const char *subject, Instance *instance) {
    unsigned reasons[R_COUNT] = {0}, calls = 0, views = 0, reads = 0, writes = 0, grows = 0;
    unsigned branches = 0, choices = 0, cleanups = 0, profiles = 0, proofs = 0, typed = 0;
    ScalarLocals *locals = instance->scalar_locals;
    for (unsigned j = 0; locals && j < locals->count && !writer->full; ++j) {
        ScalarLocal *local = locals->items + j;
        build_fact(writer, subject, format("lowering #%u", ++choices), scalar_description(local), local->name, false);
    }
    for (Obligation *g = instance->proofs; g && !writer->full; g = g->next)
        build_fact(writer, subject, format("proof %s #%u", proof_kind(g->reason), ++proofs),
                   proof_state(g->state), g->site, false);
    for (Instruction *op = instance->first; op && !writer->full; op = op->next) {
        Failures failures = operation_failures(op);
        for (size_t j = 0; j < failures.types.count; ++j) {
            Failures one = {0};
            add_failure_type(&one, failures.types.items[j]);
            build_fact(writer, subject, format("check %s #%u", listed_failures(one), ++typed),
                       op->inactive ? "inactive" : failure_escapes(instance, op, failures.types.items[j]) ?
                       "retained" : "retained, handled", op->token, false);
        }
        for (unsigned mask = failures.reasons | op->discharged; mask; mask &= mask - 1) {
            Reason reason = (Reason)__builtin_ctz(mask);
            unsigned bit = 1u << reason;
            const char *state = op->inactive ? "inactive" : op->discharged & bit ? "proved" :
                                op->handled & bit ? "retained, handled" : "retained";
            const char *key = format("check %s #%u", reason_label(reason), ++reasons[reason]);
            build_fact(writer, subject, key, state, op->token, false);
        }
        if (op->op == IF_FALSE || op->op == IF_TRUE || (op->op == IF_COMPARE && !tag_arm(op))) {
            const char *direction = op->inactive ? "inactive" : op->direction == ONLY_JUMP ? "jump only" :
                                    op->direction == ONLY_NEXT ? "fallthrough only" : "runtime";
            build_fact(writer, subject, format("branch #%u", ++branches), direction, op->token, false);
        }
        if (!op->inactive && op->op == IF_CPU) {
            const char *label = NULL;
            for (unsigned i = PROFILE_DEFAULT; i < PROFILE_COUNT; ++i)
                if (op->imm == profile_filter(i)) label = profile_text(i);
            if (!label) fatal("invalid CPU dispatch profile");
            build_fact(writer, subject, format("CPU test #%u", ++profiles), label, op->token, false);
        }
        if (!op->inactive && (op->op == INTRINSIC || op->op == CPU_VALUE || op->op == CPU_HERE ||
            op->op == ATOMIC_OP || op->op == ATOMIC_ADDRESS ||
            (op->op == LABEL && loop_directive(op->target)) || (op->op == SET && (op->imm & STREAM_STORE)) ||
            op->op == REDUCE || op->op == PREFETCH || op->op == POWER_MOD || tag_arm(op) || op->tail ||
            op->op == FINISH || vector_op(op) || text_kernel(op))) {
            const char *decision = native_decision(writer->program, op);
            if (decision) build_fact(writer, subject, format("lowering #%u", ++choices), decision, op->token, false);
        }
        if (op->op == GET || op->op == SET || op->op == APPEND) {
            const char *name = op->op == GET ? "indexed load" : op->op == SET ? "indexed store" : "append";
            unsigned *count = op->op == GET ? &reads : op->op == SET ? &writes : &grows;
            build_fact(writer, subject, format("%s #%u", name, ++*count), op->native ? "native" : "runtime helper",
                       op->token, false);
        } else if (op->op == VIEW || op->op == CLONE) {
            build_fact(writer, subject, format("sequence #%u", ++views), op->op == VIEW && op->slice_plan != SLICE_COPY && op->row_slice_plan != SLICE_COPY ? "view" : "copy",
                       op->token, false);
        }
        if (!target_count(op)) continue;
        Buffer names = {0};
        if (op->inactive) q_write(&names, "inactive ");
        q_write(&names, inline_call(op) ? "inlined " : !op->dispatch ? "direct " :
                       op->dispatch->base ? "dynamic " : "CPU dispatch ");
        for (size_t j = 0; j < target_count(op); ++j) {
            if (j) q_write(&names, ", ");
            q_write(&names, instance_name(writer, target_at(op, j)));
            if (names.size > BUILD_FIELD_BYTES) {
                writer->full = true;
                return;
            }
        }
        build_fact(writer, subject, format("call #%u", ++calls), q_finish(&names), op->token, false);
    }
    for (Resource *r = instance->resources; r && !writer->full; r = r->next)
        if (r->cleanup)
            build_fact(writer, subject, format("cleanup #%u", ++cleanups), instance_name(writer, r->cleanup),
                       r->name, false);
}

static void instance_facts(BuildWriter *writer, Instance *instance) {
    const char *subject = join("instance ", instance_name(writer, instance), "");
    Token *site = instance->function->name;
    build_instance(writer, subject, instance, access_name(instance->result, instance->function->result_access));
    Failures failures = {.types = instance_failures(instance).types};
    if (failures.types.count)
        build_fact(writer, subject, "typed failures", listed_failures(failures), site, false);
    if (instance->exported) build_fact(writer, subject, "exported", "yes", site, false);
    if (instance->entry_dispatch) {
        Dispatch *dispatch = instance->entry_dispatch;
        for (size_t i = 0; i < dispatch->count; ++i)
            build_fact(writer, subject, format("entry variant #%zu", i + 1),
                       instance_name(writer, dispatch->targets[i]), site, false);
    }
    if (instance->allocation) build_fact(writer, subject, "allocation", "possible", instance->allocation, false);
    if (instance->pointers) {
        const char *summary = pointer_summary(instance->function, instance);
        if (*summary) build_fact(writer, subject, "pointer summary", summary + 1, site, false);
    }
    if (instance->needs_cleanup) build_fact(writer, subject, "linear cleanup", "required", site, false);
    if (instance->folded)
        build_fact(writer, subject, "merged with", instance_name(writer, instance->folded), site, true);
    instructions(writer, subject, instance);
}

bool build_unpack_instance(Reader *r, BuildFact *first, bool fragment) {
    unsigned reasons = (unsigned)read_number(r, (UINT64_C(1) << R_COUNT) - 1);
    unsigned effects = (unsigned)read_number(r, (UINT64_C(1) << EFFECT_COUNT) - 1);
    unsigned direct = (unsigned)read_number(r, (UINT64_C(1) << EFFECT_COUNT) - 1);
    bool reachable = read_number(r, 1) != 0;
    unsigned frame = (unsigned)read_number(r, UINT32_MAX);
    size_t stack = (size_t)read_number(r, SIZE_MAX);
    size_t code = fragment ? (size_t)read_number(r, 128u << 20) : 0;
    unsigned features = fragment ? (unsigned)read_number(r, ISA_ALL) : 0;
    if (r->invalid) return false;
    static const char *const fields[BUILD_FIXED_ROWS + BUILD_NATIVE_ROWS] = {
        "result", "outcomes", "effects", "direct effects", "reachable", "frame", "stack bound",
        "machine code", "CPU features"
    };
    const char *values[BUILD_FIXED_ROWS + BUILD_NATIVE_ROWS] = {
        first->value, labels(reasons, false), labels(effects, true), labels(direct, true), reachable ? "yes" : "no",
        format("%u bytes", frame), stack == SIZE_MAX ? "unknown" : format("%zu bytes", stack),
        fragment ? format("%zu bytes", code) : NULL, fragment ? extensions(features) : NULL
    };
    unsigned count = BUILD_FIXED_ROWS + (fragment ? BUILD_NATIVE_ROWS : 0);
    for (unsigned i = 0; i < count; ++i) {
        first[i] = *first;
        first[i].field = fields[i];
        first[i].value = values[i];
        first[i].native = i >= BUILD_FIXED_ROWS;
    }
    return true;
}

static const char *catalog_name(BuildWriter *writer, Token *origin) {
    if (!origin) return "unknown";
    unsigned ordinal = 0;
    for (Module *module = writer->program->modules; module; module = module->next) {
        if (&module->source != origin->source) continue;
        for (size_t i = 0; i < module->tokens.count; ++i) {
            Token *token = module->tokens.data + i;
            if (is(token, "memory")) ++ordinal;
            if (token->start > origin->start) break;
        }
        break;
    }
    return format("memory:%s#%u", build_path(writer, origin->source->path), ordinal);
}

static void database_routes(BuildWriter *writer, Instance *root, Instance **queue, Instance **parents,
                            Instance **path) {
    unsigned head = 0, tail = 0, count = 0;
    parents[root->ordinal] = root;
    queue[tail++] = root;
    const char *subject = format("instance %s", instance_name(writer, root));
    while (head < tail && !writer->full) {
        Instance *current = queue[head++];
        const char *via = NULL;
        for (QueryFact *event = current->query_facts; event && !writer->full; event = event->next) {
            if (event->kind != Q_DB_READ && event->kind != Q_DB_WRITE) continue;
            if (event->operation->inactive) continue;
            if (!via) {
                unsigned length = 0;
                for (Instance *i = current; i != root; i = parents[i->ordinal]) path[length++] = i;
                Buffer route = {0};
                q_write(&route, root->function->name->text);
                while (length) {
                    q_write(&route, " -> ");
                    q_write(&route, path[--length]->function->name->text);
                    if (route.size > BUILD_FIELD_BYTES) {
                        writer->full = true;
                        return;
                    }
                }
                via = q_finish(&route);
            }
            const char *table;
            Token *origin = database_origin(event->type, &table);
            Token *row = database_row(event->type);
            if (!table) table = row ? row->text : "unknown";
            const char *kind = event->kind == Q_DB_WRITE ? "write" : "read";
            const char *transaction = database_transaction(event->type) ? " in transaction" : "";
            const char *value = format("%s %s%s, owner %s via %s", kind, table, transaction,
                                       catalog_name(writer, origin), via);
            build_fact(writer, subject, format("database route #%u", ++count), value, event->site, false);
        }
        for (Instruction *op = current->first; op; op = op->next) {
            if (op->inactive) continue;
            for (size_t j = 0; j < target_count(op); ++j) {
                Instance *next = target_at(op, j);
                if (parents[next->ordinal]) continue;
                parents[next->ordinal] = current;
                queue[tail++] = next;
            }
        }
        for (Resource *r = current->resources; r; r = r->next) {
            if (!r->cleanup || parents[r->cleanup->ordinal]) continue;
            parents[r->cleanup->ordinal] = current;
            queue[tail++] = r->cleanup;
        }
    }
    for (unsigned i = 0; i < tail; ++i) parents[queue[i]->ordinal] = NULL;
}

void build_outcomes(BuildWriter *writer, bool shared, Buffer image, Buffer header) {
    Program *p = writer->program;
    writer->instances = allocate((size_t)p->instance_count * sizeof(*writer->instances));
    const char *mode = !p->library ? "executable" : shared ? "shared library" : "archive library";
    build_fact(writer, "program", "deployment", mode, NULL, false);
    build_fact(writer, "program", "compiler", compiler_identity(p, false), NULL, false);
    build_fact(writer, "program", "compiler proof", "unverified, missing host and source refinement", NULL, false);
    build_fact(writer, "program", "program proof", "unverified, missing machine proof and independent replay", NULL, false);
    build_fact(writer, "program", "target", format("Linux %s %s", platform_name(p->arch), target_label(p)),
               NULL, false);
    build_fact(writer, "program", "target selection", p->explicit_target ? "explicit" : "default", NULL, false);
    build_fact(writer, "program", "CPU model", machine_name(p->model), NULL, false);
    build_fact(writer, "program", "NUMA target", p->numa_target ? "multiple nodes" : "single node", NULL, false);
    build_fact(writer, "program", "allocator", p->threaded ? "multithreaded" : "single-threaded", NULL, false);
    build_fact(writer, "program", "placement", p->placement ? "explicit" : p->numa ? "local" : "default", NULL, false);
    build_fact(writer, "program", "proof budget", format("%u", p->proof_budget), NULL, false);
    build_fact(writer, "program", "panic policy", "result", NULL, false);
    build_fact(writer, "program", "modules", format("%d", p->module_count), NULL, false);
    build_fact(writer, "program", "instances", format("%d", p->instance_count), NULL, false);
    if (image.size) output_facts(writer, image, header);
    for (Module *m = p->modules; m && !writer->full; m = m->next) {
        for (Record *record_type = m->records; record_type && !writer->full; record_type = record_type->next)
            layout_facts(writer, record_type);
        for (Function *function = m->functions; function && !writer->full; function = function->next)
            function_facts(writer, function);
    }
    unsigned type_count;
    Record *const *types = record_types(&type_count);
    for (unsigned j = 0; j < type_count && !writer->full; ++j) {
        Record *r = types[j];
        if (!r->application || r->application->open || generic_record(r)) continue;
        value_slots(r->type);
        layout_facts(writer, r);
    }
    unsigned reachable = 0, effects = 0;
    for (Instance *i = p->instances; i && !writer->full; i = i->next) {
        if (i->reachable) ++reachable;
        if (i == p->main || i->exported || i->external_variant) effects |= i->effects;
        instance_facts(writer, i);
    }
    build_fact(writer, "program", "reachable instances", format("%u", reachable), NULL, false);
    build_fact(writer, "program", "effects", labels(effects, true), NULL, false);
    if (p->catalogs && !writer->full) {
        size_t bytes = (size_t)p->instance_count * sizeof(Instance *);
        Instance **queue = allocate(bytes), **parents = allocate(bytes), **path = allocate(bytes);
        for (Instance *i = p->instances; i && !writer->full; i = i->next)
            if (i == p->main || i->exported || i->external_variant) database_routes(writer, i, queue, parents, path);
    }
}
