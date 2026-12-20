#include "check.h"
#include "native_pins.h"
#include "query.h"

static const char *const names[][4] = {
    {"al", "ax", "eax", "rax"}, {"cl", "cx", "ecx", "rcx"},
    {"dl", "dx", "edx", "rdx"}, {"bl", "bx", "ebx", "rbx"},
    {"spl", "sp", "esp", "rsp"}, {"bpl", "bp", "ebp", "rbp"},
    {"sil", "si", "esi", "rsi"}, {"dil", "di", "edi", "rdi"},
    {"r8b", "r8w", "r8d", "r8"}, {"r9b", "r9w", "r9d", "r9"},
    {"r10b", "r10w", "r10d", "r10"}, {"r11b", "r11w", "r11d", "r11"},
    {"r12b", "r12w", "r12d", "r12"}, {"r13b", "r13w", "r13d", "r13"},
    {"r14b", "r14w", "r14d", "r14"}, {"r15b", "r15w", "r15d", "r15"}
};

static const struct {
    const char *name;
    unsigned reg;
} roles[] = {
    {"arg0", 7}, {"arg1", 6}, {"arg2", 2}, {"arg3", 1}, {"arg4", 8}, {"arg5", 9},
    {"ret0", 0}, {"ret1", 2}, {"saved0", 3}, {"saved1", 12}, {"saved2", 13},
    {"saved3", 14}, {"saved4", 15}, {"temp0", 10}, {"temp1", 11}
};

static bool indexed(Token *t, const char *prefix) {
    size_t n = strlen(prefix);
    if (t->length <= n || memcmp(t->text, prefix, n)) return false;
    for (size_t j = n; j < t->length; ++j)
        if (t->text[j] < '0' || t->text[j] > '9') return false;
    return true;
}

static bool role(Token *t) {
    return indexed(t, "arg") || indexed(t, "ret") || indexed(t, "saved") || indexed(t, "temp");
}

static int machine_register(Token *t, unsigned *bits) {
    for (unsigned k = 0; k < sizeof(names) / sizeof(*names); ++k) {
        for (unsigned j = 0; j < 4; ++j) {
            if (is(t, names[k][j])) {
                *bits = 8u << j;
                return (int)k;
            }
        }
    }
    return -1;
}

bool register_token(Token *t) {
    if (t->kind != NAME || t->length < 2) return false;
    if (!strchr("abcderstwx", *t->text)) return false;
    if (role(t) || indexed(t, "x") || indexed(t, "w") || indexed(t, "a") ||
        indexed(t, "s") || indexed(t, "t")) return true;
    if (t->length > 3 && (*t->text != 'r' || t->length > 4)) return false;
    unsigned ignored;
    return machine_register(t, &ignored) >= 0;
}

static unsigned pin_bits(Type type) {
    return integer(type) ? width(type) : 8;
}

const char *pin_name(const Instruction *op) {
    unsigned bits = pin_bits(op->imm & 255);
    return names[physical_register(pin_index(op))][__builtin_ctz(bits) - 3];
}

static unsigned resolve_pin(Token *t, Type type) {
    if (!pin_type(type)) error(t, "integer register binding requires an integer or bool");
    unsigned bits = 0;
    int reg = machine_register(t, &bits);
    if (reg < 0 && role(t)) {
        for (unsigned j = 0; j < sizeof(roles) / sizeof(*roles); ++j)
            if (is(t, roles[j].name)) reg = (int)roles[j].reg;
        if (reg < 0) error(t, "register role '%s' is not available on amd64", t->text);
    }
    if (reg < 0) error(t, "register '%s' is not available on amd64", t->text);
    if (bits && bits != pin_bits(type))
        error(t, "%u-bit register '%s' cannot hold %u-bit %s", bits, t->text, pin_bits(type), type_string(type));
    for (unsigned k = 0; k < PIN_COUNT; ++k)
        if (physical_register(k) == (unsigned)reg) return k;
    error(t, "register %s is reserved by the amd64 backend", names[reg][3]);
}

void bind_pin(Check *s, Variable *v, Token *pin) {
    if (s->program->arch != ARCH_AMD64)
        error(pin, "register binding '%s' is unavailable on %s", pin->text, arch_name(s->program->arch));
    unsigned reg = resolve_pin(pin, v->ref.type);
    v->pin = (uint8_t)(reg + 1);
    emit(s, pin, PIN, 0, v->ref.slot, 0, v->ref.type | (reg << 8));
}

void release_pin(Check *s, Variable *v, Token *site, bool explicit) {
    if (!v || !v->pin) error(site, "'%s' has no register binding", site->text);
    if (explicit) {
        if (s->program->querying) query_reference(s->program, s->instance, site, v->name, v->ref.type);
        v->released = true;
    }
    unsigned reg = v->pin - 1;
    emit(s, site, UNPIN, 0, v->ref.slot, 0, v->ref.type | (reg << 8) | (explicit ? EXPLICIT_RELEASE : 0));
}
