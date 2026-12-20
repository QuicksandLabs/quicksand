#include "check.h"
#include "context.h"
#include "native_target.h"

typedef struct {
    const char *name;
    unsigned filter, features;
} CpuProfile;

enum {
    BASE_V2 = CPU_HAS_V2 | CPU_HAS_SSE42 | CPU_HAS_POPCNT,
    BASE_V3 = BASE_V2 | CPU_HAS_V3 | CPU_HAS_AVX | CPU_HAS_AVX2 | CPU_HAS_TZCNT | CPU_HAS_BMI2 |
              CPU_HAS_FMA | CPU_HAS_MOVBE | CPU_HAS_LZCNT | CPU_HAS_F16C,
    BASE_V4 = BASE_V3 | CPU_HAS_V4 | CPU_HAS_AVX512F | CPU_HAS_AVX512BW |
              CPU_HAS_AVX512CD | CPU_HAS_AVX512DQ | CPU_HAS_AVX512VL
};

static const CpuProfile profiles[PROFILE_COUNT] = {
    [PROFILE_DEFAULT] = {"default", 0, 0},
    [PROFILE_V2] = {"v2", CPU_HAS_V2, BASE_V2},
    [PROFILE_V3] = {"v3", CPU_HAS_V3, BASE_V3},
    [PROFILE_V4] = {"v4", CPU_HAS_V4, BASE_V4},
    [PROFILE_POPCNT] = {"popcnt", CPU_HAS_POPCNT, 0},
    [PROFILE_LZCNT] = {"lzcnt", CPU_HAS_LZCNT, 0},
    [PROFILE_TZCNT] = {"bmi1", CPU_HAS_TZCNT, 0},
    [PROFILE_FMA] = {"fma", CPU_HAS_FMA, CPU_HAS_AVX},
    [PROFILE_AVX] = {"avx", CPU_HAS_AVX, 0},
    [PROFILE_AVX2] = {"avx2", CPU_HAS_AVX2, CPU_HAS_AVX},
    [PROFILE_AVX512F] = {"avx512f", CPU_HAS_AVX512F, CPU_HAS_AVX},
    [PROFILE_AVX512VBMI2] = {"avx512vbmi2", CPU_HAS_AVX512VBMI2, CPU_HAS_AVX | CPU_HAS_AVX512F},
    [PROFILE_BMI2] = {"bmi2", CPU_HAS_BMI2, 0},
    [PROFILE_SSE42] = {"sse42", CPU_HAS_SSE42, 0},
    [PROFILE_MOVBE] = {"movbe", CPU_HAS_MOVBE, 0},
    [PROFILE_F16C] = {"f16c", CPU_HAS_F16C, CPU_HAS_AVX},
    [PROFILE_AVX512BW] = {"avx512bw", CPU_HAS_AVX512BW, CPU_HAS_AVX | CPU_HAS_AVX512F},
    [PROFILE_AVX512DQ] = {"avx512dq", CPU_HAS_AVX512DQ, CPU_HAS_AVX | CPU_HAS_AVX512F},
    [PROFILE_AVX512CD] = {"avx512cd", CPU_HAS_AVX512CD, CPU_HAS_AVX | CPU_HAS_AVX512F},
    [PROFILE_AVX512VL] = {"avx512vl", CPU_HAS_AVX512VL, CPU_HAS_AVX | CPU_HAS_AVX512F}
};

unsigned profile_name(Token *token) {
    if (is(token, "tzcnt")) return PROFILE_TZCNT;
    for (unsigned j = 1; j < PROFILE_COUNT; ++j)
        if (is(token, profiles[j].name)) return j;
    error(token, "unknown CPU level or feature '%s'", token->text);
}

static const CpuProfile *profile_data(unsigned profile) {
    unsigned id = profile_id(profile);
    if (!id || id >= PROFILE_COUNT) fatal("invalid CPU profile");
    return profiles + id;
}

const char *profile_text(unsigned profile) {
    return profile_data(profile)->name;
}

unsigned profile_features(unsigned profile) {
    const CpuProfile *data = profile_data(profile);
    return data->features | data->filter;
}

unsigned profile_filter(unsigned profile) {
    return profile_data(profile)->filter;
}

unsigned profile_level(unsigned profile) {
    unsigned id = profile_id(profile);
    if (id <= PROFILE_V4) return id;
    if (profile_features(profile) & CPU_HAS_AVX) return 3;
    if (id == PROFILE_POPCNT) return 2;
    return 1;
}

unsigned target_profile(Check *s) {
    return s->profile ? s->profile : s->program->cpu;
}

unsigned lowering_profile(Check *s) {
    if (s->program->library && !(s->profile & PROFILE_GUARDED)) return PROFILE_DEFAULT;
    return target_profile(s);
}

void narrow_cpu(Check *s) {
    Binding *binding = context_binding(s, CPU_SLOT);
    if (!binding) return;
    if (s->program->arch != ARCH_AMD64)
        error(binding->slot, "x86 CPU level is unavailable on %s", arch_name(s->program->arch));
    s->program->cpu_regions = true;
    if (!s->ceiling || s->ceiling > binding->cpu) s->ceiling = (uint8_t)binding->cpu;
    unsigned target = target_profile(s);
    if (profile_features(target) & ~profile_features(s->ceiling)) {
        unsigned level = profile_id(target) > PROFILE_V4 ? PROFILE_DEFAULT : s->ceiling;
        s->profile = (uint8_t)(level | (target & PROFILE_GUARDED));
    }
}

typedef struct {
    unsigned count;
    uint8_t modes[PROFILE_COUNT];
} Choices;

static Choices choices(Check *s, Node *list) {
    if (s->program->arch != ARCH_AMD64)
        error(list->token, "x86 CPU profile is unavailable on %s", arch_name(s->program->arch));
    Choices out = {0};
    bool fixed = s->program->explicit_target || (s->profile & PROFILE_GUARDED);
    unsigned available = fixed ? profile_features(target_profile(s)) :
                         s->ceiling ? profile_features(s->ceiling) : UINT32_MAX;
    for (Node *n = list; n; n = n->next) {
        unsigned profile = (unsigned)n->mode;
        if (list->preference && profile == PROFILE_V4) continue;
        unsigned filter = profile_filter(profile);
        if (filter && !(available & filter)) continue;
        if (out.count >= PROFILE_COUNT) fatal("invalid CPU variant list");
        bool guarded = !s->program->explicit_target || (s->profile & PROFILE_GUARDED);
        out.modes[out.count++] = (uint8_t)(profile | (guarded ? PROFILE_GUARDED : 0));
        if (fixed || !filter) return out;
    }
    error(list->token, "missing fallback CPU variant");
}

Ref cpu_region(Check *s, Node *n, Type expected, bool *complete) {
    if (pure_clause(s))
        error(n->token, "contract cannot depend on runtime CPU detection");
    Choices cases = choices(s, n->a);
    uint8_t previous = s->profile;
    Label *done = cases.count > 1 ? label() : NULL;
    Ref output = {0};
    if (complete) *complete = true;
    for (unsigned index = 0; index < cases.count; ++index) {
        uint8_t profile = cases.modes[index];
        Label *next = index + 1 < cases.count ? label() : NULL;
        if (next) emit(s, n->token, IF_CPU, 0, 0, 0, profile_filter(profile))->target = next;
        s->profile = profile;
        bool exits = false;
        if (complete) {
            exits = statement(s, n->b);
            *complete &= exits;
        } else {
            Ref v = value(s, n->b, expected);
            if (!done && !linear(v.type)) output = v;
            else {
                if (!output.type) output = reference(slots(s, n->token, value_slots(v.type)), v.type);
                if (output.type != v.type)
                    error(n->token, "CPU variants return different types: %s and %s",
                          type_string(output.type), type_string(v.type));
                move_resource(s, n->token, v);
                emit(s, n->token, COPY, output.slot, v.slot, 0, v.type);
            }
        }
        if (next && !exits) jump(s, n->token, JUMP, 0, done);
        s->profile = previous;
        if (next) bind_label(s, next);
    }
    if (done) bind_label(s, done);
    return output;
}

static Dispatch *target_table(Program *p, Function *f, Instance **targets, unsigned count) {
    size_t bytes = (size_t)count * sizeof(*targets);
    for (Dispatch *d = p->cpu_dispatches; d; d = d->next) {
        if (d->contract == f && d->count == count && !memcmp(d->targets, targets, bytes)) return d;
    }
    Dispatch *d = allocate(sizeof(Dispatch));
    d->contract = f;
    d->index = UINT32_MAX;
    d->count = count;
    d->targets = allocate(bytes);
    memcpy(d->targets, targets, bytes);
    d->next = p->cpu_dispatches;
    p->cpu_dispatches = d;
    return d;
}

Instance *cpu_callee(Check *s, Function *f, Type *types, Dispatch **table, const Type *bindings,
                     const BorrowLayout *layout) {
    Program *p = s->program;
    int depth = s->call_depth + 1;
    if (!f->targets) return specialize_layout(p, f, types, depth, s->context, s->profile, bindings, layout);
    Choices cases = choices(s, f->targets);
    Instance *targets[PROFILE_COUNT];
    for (unsigned j = 0; j < cases.count; ++j) {
        targets[j] = specialize_layout(p, f, types, depth, s->context, cases.modes[j], bindings, layout);
        if (j && targets[j]->result != targets[0]->result)
            error(f->name, "target variants return different types, declare one result");
    }
    if (cases.count > 1) *table = target_table(p, f, targets, cases.count);
    return targets[cases.count - 1];
}

Instance *cpu_entry(Program *p, Function *f, Type *types, bool external) {
    if (!f->targets) return specialize(p, f, types, 0);
    Check root = {.program = p, .call_depth = -1};
    Dispatch *table = NULL;
    Instance *out = cpu_callee(&root, f, types, &table, NULL, NULL);
    if (table && external && (!p->testing || p->notebook_tests)) {
        out->entry_dispatch = table;
        for (size_t j = 0; j < table->count; ++j) {
            Instance *i = table->targets[j];
            i->used = i->reachable = i->external_variant = true;
        }
    }
    return out;
}

static void number_table(Program *p, Dispatch *d) {
    if (d && !d->base && d->index == UINT32_MAX) d->index = p->cpu_tables++;
}

void prepare_variants(Program *p) {
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->reachable) continue;
        number_table(p, i->entry_dispatch);
        for (Instruction *op = i->first; op; op = op->next)
            if (!op->inactive) number_table(p, op->dispatch);
    }
}

void variant_hints(Program *p, unsigned facilities) {
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->reachable || !i->function->cpu_regions) continue;
        Token *site = NULL;
        unsigned selected = PROFILE_DEFAULT;
        for (Instruction *op = i->first; ; op = op->next) {
            if (op && (op->inactive || op->op != IF_CPU)) continue;
            if (!op || op->token != site) {
                if (site) printf("  %s line %u  Dispatch selects %s.\n",
                                 i->function->name->text, site->line, profile_text(selected));
                if (!op) break;
                site = op->token;
                selected = PROFILE_DEFAULT;
            }
            if (selected == PROFILE_DEFAULT && (op->imm & facilities))
                for (unsigned j = PROFILE_V2; j < PROFILE_COUNT; ++j)
                    if (profile_filter(j) == op->imm) selected = j;
        }
    }
    for (Dispatch *d = p->cpu_dispatches; d; d = d->next) {
        if (d->index == UINT32_MAX) continue;
        for (size_t j = 0; j < d->count; ++j) {
            unsigned profile = d->targets[j]->profile;
            unsigned filter = profile_filter(profile);
            if (!filter || (facilities & filter)) {
                printf("  %s line %u  Startup selects %s.\n",
                       d->contract->name->text, d->contract->name->line, profile_text(profile));
                break;
            }
        }
    }
}
