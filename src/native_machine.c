#include "check.h"
#include "native_machine.h"
#include "native_target.h"
#include "native_ops.h"

enum { GENERIC, ZEN5, ALDERLAKE, ICELAKE };

static const char *const models[] = {
    [GENERIC] = "generic", [ZEN5] = "zen5", [ALDERLAKE] = "alderlake", [ICELAKE] = "icelake"
};

const char *machine_name(unsigned model) {
    return models[model];
}

unsigned machine_model(const char *name) {
    for (unsigned i = 0; i < sizeof(models) / sizeof(*models); ++i)
        if (!strcmp(name, models[i])) return i;
    return UINT32_MAX;
}

static uint64_t target_field(Program *p, MachineField field) {
    static const MachineFacts profiles[] = {
        [GENERIC] = BASELINE_FACTS,
        [ZEN5] = {{49152, 64, 12, 1048576, 64, 16, 0, 64, 1, 96, 4096, 16, 1, 0}},
        [ALDERLAKE] = {{32768, 64, 1, 1310720, 64, 1, 0, 64, 1, 1, 4096, 16, 1, 0}},
        [ICELAKE] = {{49152, 64, 8, 524288, 64, 8, 0, 64, 1, 64, 4096, 16, 1, 0}}
    };
    return profiles[p->model].values[field];
}

size_t target_line(Program *p) {
    return target_field(p, L1_DATA_LINE);
}

const char *machine_hint(Program *p, uint64_t value) {
    if (value == target_field(p, L1_DATA_LINE)) return "target.cache.l1d.line";
    if (value == target_field(p, PAGE_BYTES)) return "target.page.size";
    if (value == target_field(p, L1_DATA_SIZE) || value == 32768) return "target.cache.l1d.size";
    if (value == target_field(p, L2_SIZE)) return "target.cache.l2.size";
    if (value && value == target_field(p, L3_SIZE)) return "target.cache.l3.size";
    return NULL;
}

static MachineField identifier(Token *const *path, unsigned count) {
    if (count == 3 && is(path[2], "cache")) {
        unsigned base = is(path[1], "l1d") ? L1_DATA_SIZE : is(path[1], "l2") ? L2_SIZE :
                        is(path[1], "l3") ? L3_SIZE : MACHINE_FIELDS;
        if (base != MACHINE_FIELDS) {
            if (is(path[0], "size")) return base;
            if (is(path[0], "line")) return base + 1;
            if (is(path[0], "ways")) return base + 2;
        }
    }
    if (count == 3 && is(path[2], "tlb") && is(path[1], "l1d") && is(path[0], "entries"))
        return L1_DATA_TLB_ENTRIES;
    if (count == 2) {
        if (is(path[1], "page") && is(path[0], "size")) return PAGE_BYTES;
        if (is(path[1], "vector") && is(path[0], "bytes")) return VECTOR_BYTES;
        if (is(path[1], "cores") && is(path[0], "p")) return PERFORMANCE_CORES;
        if (is(path[1], "cores") && is(path[0], "e")) return EFFICIENCY_CORES;
    }
    return MACHINE_FIELDS;
}

typedef struct {
    Token *path[4], *root;
    unsigned count;
    bool target, here;
} MachinePath;

static bool parse_machine_path(Node *n, MachinePath *path) {
    while (n->kind == FIELD && path->count < 4) {
        path->path[path->count++] = n->name;
        n = n->a;
    }
    if (n->kind != IDENT || !path->count) return false;
    path->root = n->token;
    path->target = is(n->token, "target");
    if (!path->target && !is(n->token, "cpu")) return false;
    path->here = !path->target && is(path->path[path->count - 1], "here");
    return true;
}

static Type machine_path_type(const MachinePath *path, MachineField *field) {
    if (path->count == 1 && path->target &&
        (is(path->path[0], "arch") || is(path->path[0], "os"))) return STR;
    *field = identifier(path->path, path->count - path->here);
    if (*field == MACHINE_FIELDS)
        error(path->path[0], "unknown %s machine field '%s'", path->root->text, path->path[0]->text);
    return U64;
}

Type machine_field_type(Node *n) {
    MachinePath path = {0};
    MachineField field;
    if (!parse_machine_path(n, &path)) return UNKNOWN;
    return machine_path_type(&path, &field);
}

static uint64_t target_numeric_value(Program *p, unsigned profile, MachineField field) {
    if (field != VECTOR_BYTES) return target_field(p, field);
    if (p->arch != ARCH_AMD64) return target_width(p);
    return profile_features(profile) & CPU_HAS_AVX512F ? 64 : target_bytes(profile_level(profile));
}

bool target_numeric_field(Program *p, unsigned profile, Node *n, uint64_t *result) {
    MachinePath path = {0};
    MachineField field;
    if (!parse_machine_path(n,&path) || !path.target || machine_path_type(&path,&field) != U64) return false;
    *result = target_numeric_value(p,profile,field);
    return true;
}

Ref machine_field(Check *s, Node *n) {
    MachinePath decoded = {0};
    if (!parse_machine_path(n, &decoded) || lookup(s, decoded.root, false)) return (Ref){0};
    MachineField field;
    Type type = machine_path_type(&decoded, &field);
    Token **path = decoded.path;
    bool target = decoded.target, here = decoded.here;
    if (type == STR) {
        const char *name = is(path[0], "arch") ? arch_name(s->program->arch) : "linux";
        size_t length = strlen(name);
        return text_value(s, path[0], STR, slice(name, length), length);
    }
    if (target) {
        return constant(s,path[0],U64,target_numeric_value(s->program,target_profile(s),field));
    }
    if (s->comptime_budget && !s->unevaluated)
        error(decoded.root, "comptime cannot read the running CPU, use target instead");
    int dst = slots(s, path[0], 1);
    emit(s, path[0], here ? CPU_HERE : CPU_VALUE, dst, 0, 0, field);
    if (field == VECTOR_BYTES && s->ceiling && s->ceiling < PROFILE_V4) {
        Ref cap = constant(s, path[0], U64, target_bytes(s->ceiling));
        Ref h = compare(s, path[0], GT, reference(dst, U64), cap);
        int limited = slots(s, path[0], 1);
        emit(s, path[0], INTRINSIC, limited, h.slot, cap.slot, U64 | (SELECT_VALUE << 8))->c = dst;
        dst = limited;
    }
    return reference(dst, U64);
}

static const char *system_name(Check *s, Node *n) {
    if (n->kind != FIELD || n->a->kind != IDENT || !is(n->a->token, "target") ||
        lookup(s, n->a->token, false)) return NULL;
    return is(n->name, "arch") ? arch_name(s->program->arch) : is(n->name, "os") ? "linux" : NULL;
}

static bool machine_system_label(Token *token) {
    static const char *const choices[] = {
        "linux", "windows", "macos", "ios", "android",
        "x86_64", "riscv64", "aarch64", "x86", "arm", "riscv32"
    };
    for (unsigned j = 0; j < sizeof(choices) / sizeof(*choices); ++j)
        if (is(token, choices[j])) return true;
    return false;
}

Ref system_comparison(Check *s, Node *n) {
    if (n->kind != CHAIN || n->b->next || (n->b->mode != EQ && n->b->mode != NE)) return (Ref){0};
    const char *value = system_name(s, n->a);
    Node *label = n->b->a;
    if (!value) {
        value = system_name(s, label);
        label = n->a;
    }
    if (!value) return (Ref){0};
    Token *token = label->token;
    if (label->kind == IDENT) {
        if (lookup(s, token, false)) return (Ref){0};
        if (!machine_system_label(token)) error(token, "unknown target name '%s'", token->text);
    } else if (label->kind != LITERAL || token->kind != STRING) return (Ref){0};
    bool equal = token->length == strlen(value) && !memcmp(token->text, value, token->length);
    return constant(s, n->token, BOOL, equal == (n->b->mode == EQ));
}

void comptime_step(Check *s, Node *n) {
    if (!*s->comptime_budget) error(n->token, "comptime evaluation budget exhausted");
    --*s->comptime_budget;
    switch (n->kind) {
    case LITERAL: case UNARY: case BINARY: case CHAIN: case FIELD: case ISEL:
    case CAST: case MEASURE: case COMPTIME: case INDEX: case CONDITIONAL: case INTERPOLATE:
        return;
    case IDENT: {
        Variable *v = lookup(s, n->token, false);
        if (!v || v->ref.known || s->unevaluated) return;
        break;
    }
    case CALL: {
        Token *name = n->a->token;
        if (n->a->kind != IDENT || (!is(name, "floordiv") && !math_member(name))) break;
        int variant;
        if (resolve(s->module, name) || find_record(s->module, name) ||
            find_variant(s->module, name, &variant)) break;
        for (Import *i = s->module->imports; i; i = i->next)
            if (!i->qualified && i->module && is(name, i->alias->text))
                error(name, "comptime cannot call an imported function");
        return;
    }
    case METHOD:
        if (is(n->name, "len") || is(n->name, "startswith") || is(n->name, "endswith") ||
            is(n->name, "index") || is(n->name, "count")) return;
        if (n->a->kind != IDENT || !math_member(n->name)) break;
        for (Import *i = s->module->imports; i; i = i->next)
            if (i->qualified && i->standard && is(i->standard, "math") &&
                is(n->a->token, i->alias->text)) return;
        break;
    default: break;
    }
    error(n->token, "comptime requires a deterministic constant expression");
}

Ref comptime_value(Check *s, Node *n, Type expected) {
    if (s->comptime_budget) return value(s, n, expected);
    unsigned budget = 4096;
    Instance scratch = {.function = s->instance->function, .slots = s->instance->slots};
    Check evaluation = *s;
    evaluation.instance = &scratch;
    evaluation.handler = NULL;
    evaluation.handled = 0;
    evaluation.typed_handled = (OutcomeRow){0};
    evaluation.comptime_budget = &budget;
    Ref result = value(&evaluation, n, expected);
    if (s->proving) s->proof_remaining = evaluation.proof_remaining;
    for (Instruction *op = scratch.first; op; op = op->next) {
        if (op->reasons && (op->op == MATH || op->op == CONVERT || op->op == INTRINSIC ||
                            op->op == POWER_MOD || op->op == FAIL)) {
            Reason problem = (Reason)__builtin_ctz(op->reasons);
            error(op->token, "comptime evaluation failed with %s",
                  problem == R_ABSENT ? "none" : reason_name(problem));
        }
        if (op->op != CONSTANT && op->op != TEXT && op->op != TEXT16 && op->op != READ_BINDING &&
            op->op != COPY && op->op != IF_TRUE && op->op != IF_FALSE && op->op != LABEL &&
            op->op != JUMP && op->op != CONVERT)
            error(op->token, "comptime requires a deterministic constant expression");
    }
    if (!result.known) error(n->token, "comptime requires a deterministic constant expression");
    if (string(result.type))
        return text_value(s, n->token, result.type, result.text->text, result.text->imm);
    return constant(s, n->token, result.type, result.bits);
}
