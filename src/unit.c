#include "unit.h"
#include "check.h"
#include <string.h>

enum {
    TIME_AXIS = 1, SIZE_AXIS, LENGTH_AXIS, MASS_AXIS, CURRENT_AXIS, HEAT_AXIS, AMOUNT_AXIS, LIGHT_AXIS,
    STANDARD_AXES = LIGHT_AXIS, MAX_AXES = 16, MAX_EXPONENT = 127, MAX_UNIT_NAME = 1024, UNIT_BUCKETS = 256
};

typedef struct {
    unsigned axis;
    int power;
} Term;

typedef struct {
    UnitRatio scale;
    unsigned count;
    Term terms[MAX_AXES];
} Dimension;

struct Unit {
    struct UnitSet *set;
    Unit *next, *displacement;
    Quantity *types;
    const char *name;
    Dimension shape;
};

typedef struct UnitSet {
    Unit *buckets[UNIT_BUCKETS];
    unsigned declared, depth;
} UnitSet;

typedef struct {
    Token *name, *after;
    Unit *unit;
    bool resolving;
} UnitDeclaration;

typedef struct UnitDeclarations {
    size_t count, capacity;
    UnitDeclaration *entries;
} UnitDeclarations;

typedef struct {
    const char *name;
    unsigned axis;
    UnitRatio scale;
} StandardUnit;

static const StandardUnit standard[] = {
    {"ns", TIME_AXIS, {1, 1000000000}}, {"us", TIME_AXIS, {1, 1000000}}, {"ms", TIME_AXIS, {1, 1000}},
    {"s", TIME_AXIS, {1, 1}}, {"min", TIME_AXIS, {60, 1}}, {"h", TIME_AXIS, {3600, 1}}, {"d", TIME_AXIS, {86400, 1}},
    {"b", SIZE_AXIS, {1, 1}}, {"B", SIZE_AXIS, {8, 1}},
    {"Kb", SIZE_AXIS, {1000, 1}}, {"Mb", SIZE_AXIS, {1000000, 1}}, {"Gb", SIZE_AXIS, {1000000000, 1}},
    {"KB", SIZE_AXIS, {8000, 1}}, {"MB", SIZE_AXIS, {8000000, 1}}, {"GB", SIZE_AXIS, {8000000000, 1}},
    {"Kib", SIZE_AXIS, {1u << 10, 1}}, {"Mib", SIZE_AXIS, {1u << 20, 1}}, {"Gib", SIZE_AXIS, {1u << 30, 1}},
    {"KiB", SIZE_AXIS, {8u << 10, 1}}, {"MiB", SIZE_AXIS, {8u << 20, 1}}, {"GiB", SIZE_AXIS, {UINT64_C(8) << 30, 1}},
    {"m", LENGTH_AXIS, {1, 1}}, {"km", LENGTH_AXIS, {1000, 1}}, {"cm", LENGTH_AXIS, {1, 100}},
    {"mm", LENGTH_AXIS, {1, 1000}}, {"um", LENGTH_AXIS, {1, 1000000}}, {"nm", LENGTH_AXIS, {1, 1000000000}},
    {"kg", MASS_AXIS, {1, 1}}, {"g", MASS_AXIS, {1, 1000}}, {"mg", MASS_AXIS, {1, 1000000}},
    {"A", CURRENT_AXIS, {1, 1}}, {"K", HEAT_AXIS, {1, 1}}, {"mol", AMOUNT_AXIS, {1, 1}}, {"cd", LIGHT_AXIS, {1, 1}}
};

static uint64_t gcd(uint64_t a, uint64_t b) {
    while (b) {
        uint64_t r = a % b;
        a = b;
        b = r;
    }
    return a;
}

static UnitRatio ratio(Token *site, UnitRatio a, UnitRatio b, bool divide) {
    if (divide) b = (UnitRatio){b.denominator, b.numerator};
    uint64_t x = gcd(a.numerator, b.denominator), y = gcd(a.denominator, b.numerator);
    UnitRatio result;
    if (__builtin_mul_overflow(a.numerator / x, b.numerator / y, &result.numerator) ||
        __builtin_mul_overflow(a.denominator / y, b.denominator / x, &result.denominator))
        error(site, "unit scale exceeds 64 bits");
    return result;
}

static Dimension combine(Token *site, const Dimension *a, const Dimension *b, bool divide) {
    Dimension result = {.scale = ratio(site, a->scale, b->scale, divide)};
    unsigned i = 0, j = 0;
    while (i < a->count || j < b->count) {
        unsigned x = i == a->count ? UINT32_MAX : a->terms[i].axis;
        unsigned y = j == b->count ? UINT32_MAX : b->terms[j].axis;
        unsigned axis = x < y ? x : y;
        int power = 0;
        if (x == axis) power = a->terms[i++].power;
        if (y == axis) power += (divide ? -1 : 1) * b->terms[j++].power;
        if (!power) continue;
        if (power < -MAX_EXPONENT || power > MAX_EXPONENT) error(site, "unit exponent outside -127 to 127");
        if (result.count == MAX_AXES) error(site, "unit combines too many base dimensions");
        result.terms[result.count++] = (Term){axis, power};
    }
    return result;
}

static bool same_terms(const Dimension *a, const Dimension *b) {
    if (a->count != b->count) return false;
    for (unsigned j = 0; j < a->count; ++j) {
        if (a->terms[j].axis != b->terms[j].axis || a->terms[j].power != b->terms[j].power) return false;
    }
    return true;
}

static UnitSet *unit_set(Program *p) {
    if (!p->units) p->units = allocate(sizeof(UnitSet));
    return p->units;
}

static Unit *intern(UnitSet *set, Token *site, const char *name, const Dimension *d, Unit *displacement) {
    uint64_t h = d->scale.numerator * 31 + d->scale.denominator;
    for (unsigned j = 0; j < d->count; ++j)
        h = (h * 65599 + d->terms[j].axis) * 131 + (unsigned)d->terms[j].power;
    Unit **bucket = &set->buckets[h % UNIT_BUCKETS];
    for (Unit *u = *bucket; u; u = u->next) {
        UnitRatio r = u->shape.scale;
        if (r.numerator != d->scale.numerator || r.denominator != d->scale.denominator ||
            u->displacement != displacement || !same_terms(&u->shape, d)) continue;
        if (displacement && strcmp(u->name, name)) continue;
        return u;
    }
    if (strlen(name) > MAX_UNIT_NAME) error(site, "unit name is too long");
    if (!displacement && d->count == 1 && d->terms[0].power == 1 && d->terms[0].axis <= STANDARD_AXES)
        for (size_t j = 0; j < sizeof(standard) / sizeof(*standard); ++j) {
            const StandardUnit *s = &standard[j];
            if (s->axis == d->terms[0].axis && s->scale.numerator == d->scale.numerator &&
                s->scale.denominator == d->scale.denominator) {
                name = s->name;
                break;
            }
        }
    Unit *u = allocate(sizeof(Unit));
    *u = (Unit){.set = set, .next = *bucket, .name = name, .shape = *d, .displacement = displacement};
    return *bucket = u;
}

static Unit *builtin(Program *p, Token *site, const char *name) {
    for (unsigned j = 0; j < sizeof(standard) / sizeof(*standard); ++j) {
        const StandardUnit *u = &standard[j];
        if (strcmp(u->name, name)) continue;
        Dimension d = {.scale = u->scale, .count = 1, .terms = {{u->axis, 1}}};
        return intern(unit_set(p), site, u->name, &d, NULL);
    }
    return NULL;
}

const char *unit_name(Unit *unit) {
    return unit->name;
}

bool unit_point(Unit *unit) {
    return unit->displacement != NULL;
}

bool unit_dimensionless(Unit *unit, UnitRatio *scale) {
    if (!unit || unit->shape.count) return false;
    *scale = unit->shape.scale;
    return true;
}

Unit *unit_displacement(Unit *unit) {
    return unit->displacement ? unit->displacement : unit;
}

bool unit_compatible(Unit *left, Unit *right) {
    return same_terms(&left->shape, &right->shape);
}

UnitRatio unit_ratio(Token *site, Unit *from, Unit *to) {
    if (!unit_compatible(from, to)) error(site, "incompatible units '%s' and '%s'", from->name, to->name);
    return ratio(site, from->shape.scale, to->shape.scale, true);
}

Unit *unit_finer(Token *site, Unit *left, Unit *right) {
    UnitRatio r = unit_ratio(site, left, right);
    if (r.numerator == 1) return left;
    if (r.denominator == 1) return right;
    Dimension d = left->shape;
    const char *label;
    if (d.count == 1 && d.terms[0].axis == SIZE_AXIS && d.terms[0].power == 1 &&
        d.scale.denominator == 1 && right->shape.scale.denominator == 1) {
        bool bytes = d.scale.numerator % 8 == 0 && right->shape.scale.numerator % 8 == 0;
        d.scale.numerator = bytes ? 8 : 1;
        label = bytes ? "B" : "b";
    } else {
        d.scale = ratio(site, d.scale, (UnitRatio){r.numerator, 1}, true);
        label = format("(%s)/%llu", left->name, (unsigned long long)r.numerator);
    }
    return intern(left->set, site, label, &d, NULL);
}

static const char *factor_name(Unit *unit) {
    if (!unit) return "1";
    return strpbrk(unit->name, "*/") ? format("(%s)", unit->name) : unit->name;
}

Unit *unit_product(Token *site, Unit *left, Unit *right, bool divide) {
    if (!right) return left;
    if (!left && !divide) return right;
    Dimension identity = {.scale = {1, 1}};
    Dimension d = combine(site, left ? &left->shape : &identity, &right->shape, divide);
    const char *name = format("%s%c%s", factor_name(left), divide ? '/' : '*', factor_name(right));
    return intern(right->set, site, name, &d, NULL);
}

static UnitDeclaration *unit_slot(UnitDeclarations *names, Token *name) {
    uint64_t h = UINT64_C(14695981039346656037);
    for (unsigned j = 0; j < name->length; ++j)
        h = (h ^ (unsigned char)name->text[j]) * UINT64_C(1099511628211);
    size_t mask = names->capacity - 1;
    for (size_t j = (h ^ (h >> 32)) & mask;; j = (j + 1) & mask) {
        UnitDeclaration *entry = &names->entries[j];
        if (!entry->name || is(entry->name, name->text)) return entry;
    }
}

void collect_unit(Module *module, Token *name) {
    if (name->length > MAX_UNIT_NAME) error(name, "unit name is too long");
    if (is(name, "Instant") || is(name, "Duration")) error(name, "reserved time type '%s'", name->text);
    if (!module->units) module->units = allocate(sizeof(UnitDeclarations));
    UnitDeclarations *names = module->units;
    if (names->count * 2 >= names->capacity) {
        size_t n = names->capacity;
        UnitDeclaration *old = names->entries;
        names->capacity = n ? n * 2 : 8;
        names->entries = allocate(names->capacity * sizeof(*names->entries));
        for (size_t j = 0; j < n; ++j) {
            if (old[j].name) *unit_slot(names, old[j].name) = old[j];
        }
    }
    UnitDeclaration *entry = unit_slot(names, name);
    if (entry->name) error(name, "duplicate unit '%s'", name->text);
    entry->name = name;
    ++names->count;
}

static UnitDeclaration *declared(Module *module, Token *name) {
    if (!module->units) return NULL;
    UnitDeclaration *entry = unit_slot(module->units, name);
    return entry->name ? entry : NULL;
}

Token *unit_declaration(Module *module, Token *name) {
    UnitDeclaration *d = declared(module, name);
    return d ? d->name : NULL;
}

static Unit *unit_named(Program *p, Module *module, Token *name) {
    if (name->kind != NAME) error(name, "expected a unit name");
    UnitDeclaration *d = declared(module, name);
    if (d) {
        if (!d->unit) resolve_unit(p, module, d->name);
        return d->unit;
    }
    Unit *u = builtin(p, name, name->text);
    if (u) return u;
    for (Import *i = module->imports; i; i = i->next) {
        if (!i->module || i->qualified || !is(name, i->alias->text)) continue;
        d = declared(i->module, name);
        if (!d || private_name(d->name)) continue;
        i->used = true;
        return d->unit;
    }
    error(name, "unknown unit '%s'", name->text);
}

static const char *quantity_name(Type scalar, Unit *unit) {
    if (scalar == I64 && !strcmp(unit->name, "ns")) return "Duration";
    if (scalar == I64 && !strcmp(unit->name, "Instant")) return "Instant";
    return format("%s(%s)", type_string(scalar), unit->name);
}

static Token *synthetic(Token *site, const char *text) {
    Token *name = allocate(sizeof(Token));
    *name = *site;
    name->kind = NAME;
    name->text = (char *)text;
    name->length = (uint32_t)strlen(text);
    return name;
}

Type unit_type(Token *site, Unit *unit, Type scalar) {
    if (!unit) return scalar;
    Type taint = scalar & TAINT;
    scalar = unqualified(scalar);
    if ((!integer(scalar) && !floating(scalar)) || (scalar & WRAP))
        error(site, "a unit needs a checked integer or floating type");
    for (Quantity *q = unit->types; q; q = q->next)
        if (q->scalar == scalar) return q->type | taint;
    Record *r = new_record(NULL, synthetic(site, quantity_name(scalar, unit)));
    r->defined = true;
    r->constrained = true;
    r->fields = allocate(sizeof(Field));
    r->count = 1;
    r->fields[0] = (Field){.name = synthetic(site, "_measure"), .type = scalar};
    Quantity *q = allocate(sizeof(Quantity));
    *q = (Quantity){.next = unit->types, .unit = unit, .scalar = scalar, .type = r->type};
    r->quantity = unit->types = q;
    value_slots(r->type);
    return r->type | taint;
}

Type duration_type(Program *p, Token *site) {
    return unit_type(site, builtin(p, site, "ns"), I64);
}

Type byte_size_type(Program *p, Token *site) {
    return unit_type(site, builtin(p, site, "B"), I32);
}

Type instant_type(Program *p, Token *site) {
    Unit *ns = builtin(p, site, "ns");
    Unit *instant = intern(ns->set, site, "Instant", &ns->shape, ns);
    return unit_type(site, instant, I64);
}

static Unit *read_name(Program *p, Module *module, Token **at, Token *end) {
    Token *name = *at;
    if (name >= end || name->kind != NAME) error(name, "expected a unit name");
    ++*at;
    if (end - name >= 3 && is(name + 1, ".") && name[2].kind == NAME) {
        for (Import *i = module->imports; i; i = i->next) {
            if (!i->qualified || !i->module || !is(i->alias, name->text)) continue;
            UnitDeclaration *d = declared(i->module, name + 2);
            if (!d || private_name(d->name)) {
                if (is(name + 2, "to")) break;
                error(name + 2, "unknown or private unit '%s'", name[2].text);
            }
            i->used = true;
            *at += 2;
            return d->unit;
        }
    }
    return unit_named(p, module, name);
}

Type quantity_literal(Program *p, Module *module, Token **at, Token *end) {
    Token *site = *at;
    return unit_type(site, read_name(p, module, at, end), I32);
}

typedef struct {
    Program *program;
    Module *module;
    Token *at, *end;
} UnitReader;

static bool consume(UnitReader *r, const char *word) {
    if (r->at >= r->end || !is(r->at, word)) return false;
    ++r->at;
    return true;
}

static void require(UnitReader *r, const char *word) {
    if (!consume(r, word)) error(r->at, "expected '%s' in unit expression", word);
}

static uint64_t natural(UnitReader *r) {
    if (r->at >= r->end || r->at->kind != NUMBER) error(r->at, "expected a positive unit scale");
    Node n = {.kind = LITERAL, .token = r->at++};
    return parse_literal(&n, U64, UNKNOWN).bits;
}

static UnitRatio decimal_scale(Token *token) {
    uint64_t digits = 0;
    int places = 0, zeros = 0, exponent = 0;
    bool fraction = false;
    const char *s = token->text;
    for (; *s && *s != 'e' && *s != 'E'; ++s) {
        if (*s == '_') continue;
        if (*s == '.') {
            fraction = true;
            continue;
        }
        if (fraction) ++places;
        if (*s == '0' && digits) {
            ++zeros;
            continue;
        }
        while (zeros) {
            if (__builtin_mul_overflow(digits, 10, &digits)) error(token, "unit scale exceeds 64 bits");
            --zeros;
        }
        if (__builtin_mul_overflow(digits, 10, &digits) ||
            __builtin_add_overflow(digits, (unsigned)(*s - '0'), &digits)) error(token, "unit scale exceeds 64 bits");
    }
    if (!digits) error(token, "unit scale must be positive");
    if (*s) {
        bool minus = *++s == '-';
        if (*s == '+' || *s == '-') ++s;
        for (; *s; ++s) {
            if (*s == '_') continue;
            if (exponent > MAX_SOURCE) error(token, "unit scale exceeds 64 bits");
            exponent = exponent * 10 + *s - '0';
        }
        if (minus) exponent = -exponent;
    }
    exponent += zeros - places;
    UnitRatio value = {digits, 1};
    for (int j = 0; j < exponent; ++j) value = ratio(token, value, (UnitRatio){10, 1}, false);
    for (int j = 0; j > exponent; --j) value = ratio(token, value, (UnitRatio){10, 1}, true);
    return value;
}

static Dimension unit_expression(UnitReader *r);

static Dimension factor(UnitReader *r) {
    Token *site = r->at;
    if (site >= r->end) error(site, "expected a unit expression");
    Dimension value;
    if (consume(r, "(")) {
        UnitSet *set = unit_set(r->program);
        if (++set->depth > MAX_DEPTH) error(site, "unit expression is too deeply nested");
        value = unit_expression(r);
        --set->depth;
        require(r, ")");
    } else if (site->kind == REAL) {
        ++r->at;
        value = (Dimension){.scale = decimal_scale(site)};
    } else if (site->kind == NUMBER) {
        uint64_t n = natural(r);
        if (!n) error(site, "unit scale must be positive");
        value = (Dimension){.scale = {n, 1}};
    } else {
        Unit *u = read_name(r->program, r->module, &r->at, r->end);
        if (unit_point(u)) error(site, "a point cannot be part of a compound unit");
        value = u->shape;
    }
    if (!consume(r, "^")) return value;
    bool negative = consume(r, "-");
    uint64_t power = natural(r);
    if (power > MAX_EXPONENT) error(site, "unit exponent outside -127 to 127");
    Dimension result = {.scale = {1, 1}};
    while (power) {
        if (power & 1) result = combine(site, &result, &value, negative);
        if ((power >>= 1) != 0) value = combine(site, &value, &value, false);
    }
    return result;
}

static Dimension unit_expression(UnitReader *r) {
    Token *start = r->at;
    Dimension value = factor(r);
    while (r->at < r->end) {
        Token *site = r->at;
        bool divide = consume(r, "/");
        if (!divide && !consume(r, "*") &&
            (site == start || site->newline || (site[-1].kind != NUMBER && site[-1].kind != REAL) ||
             site->kind != NAME)) break;
        Dimension other = factor(r);
        value = combine(site, &value, &other, divide);
    }
    return value;
}

Token *resolve_unit(Program *p, Module *module, Token *name) {
    UnitDeclaration *entry = declared(module, name);
    if (!entry || entry->name != name) error(name, "expected a top-level unit declaration");
    if (entry->unit) return entry->after;
    if (entry->resolving) error(name, "cyclic unit definition '%s'", name->text);
    entry->resolving = true;
    Unit *existing = builtin(p, name, name->text);
    UnitSet *set = unit_set(p);
    if (++set->depth > MAX_DEPTH) error(name, "unit expression is too deeply nested");
    Token *end = module->tokens.data + module->tokens.count - 1;
    UnitReader reader = {.program = p, .module = module, .at = name + 1, .end = end};
    Unit *unit;
    if (!consume(&reader, "=")) {
        unit = existing;
        if (!unit) {
            Dimension d = {.scale = {1, 1}, .count = 1, .terms = {{STANDARD_AXES + ++set->declared, 1}}};
            unit = intern(set, name, name->text, &d, NULL);
        }
    } else if (consume(&reader, "point")) {
        require(&reader, "(");
        Unit *base = read_name(p, module, &reader.at, end);
        require(&reader, ")");
        if (unit_point(base)) error(name, "a point requires a displacement unit");
        unit = intern(set, name, name->text, &base->shape, base);
    } else {
        Dimension d = unit_expression(&reader);
        if (!d.count) error(name, "unit declaration requires a dimension");
        unit = intern(set, name, name->text, &d, NULL);
    }
    if (existing && unit != existing) error(name, "cannot redefine standard unit '%s'", name->text);
    if (strcmp(unit->name, name->text)) {
        Unit *alias = allocate(sizeof(Unit));
        *alias = (Unit){.set = set, .name = name->text, .shape = unit->shape, .displacement = unit->displacement};
        unit = alias;
    }
    entry->unit = unit;
    entry->after = reader.at;
    entry->resolving = false;
    --set->depth;
    return reader.at;
}

Token *quantity_after(Token *start, Token *end) {
    if (start >= end || start->kind != NAME || start + 1 >= end || !is(start + 1, "(")) return NULL;
    Type scalar = type_name(start->text);
    if (!integer(scalar) && !floating(scalar)) return NULL;
    unsigned depth = 1;
    for (Token *t = start + 2; t < end; ++t) {
        if (is(t, "(")) ++depth;
        if (is(t, ")") && !--depth) return t + 1;
        if (is(t, ";") || is(t, "{") || is(t, "}")) break;
    }
    return NULL;
}

Type quantity_annotation(Program *p, Module *module, Token *name, Type scalar, Token **at, Token *end) {
    UnitReader r = {.program = p, .module = module, .at = *at, .end = end};
    if (!consume(&r, "(")) return scalar;
    Token *first = r.at;
    Unit *unit;
    if (end - first >= 2 && first->kind == NAME && (is(first + 1, ")") ||
        (end - first >= 4 && is(first + 1, ".") && is(first + 3, ")")))) {
        unit = read_name(p, module, &r.at, end);
    } else {
        Dimension d = unit_expression(&r);
        if (!d.count) error(name, "dimensionless quantities use a plain numeric type");
        Buffer label = {0};
        for (Token *t = first; t < r.at; ++t) {
            if (label.size + t->length > MAX_UNIT_NAME) error(first, "unit expression is too long");
            append(&label, t->text, t->length);
        }
        append(&label, "", 1);
        unit = intern(unit_set(p), first, (char *)label.data, &d, NULL);
    }
    require(&r, ")");
    *at = r.at;
    return unit_type(name, unit, scalar);
}

static Unit *target_unit(Program *p, Module *module, Node *target, int depth) {
    Token *site = target->token;
    if (depth > MAX_DEPTH) error(site, "unit expression is too deeply nested");
    if (target->kind == IDENT) return unit_named(p, module, site);
    if (target->kind == FIELD && target->a->kind == IDENT) {
        for (Import *i = module->imports; i; i = i->next) {
            if (!i->qualified || !i->module || !is(i->alias, target->a->token->text)) continue;
            UnitDeclaration *d = declared(i->module, target->name);
            if (!d || private_name(d->name)) break;
            i->used = true;
            return d->unit;
        }
        error(site, "unknown or private unit '%s'", target->name->text);
    }
    if (target->kind == BINARY && (target->mode == MUL || target->mode == DIV)) {
        Unit *a = target_unit(p, module, target->a, depth + 1);
        Unit *b = target_unit(p, module, target->b, depth + 1);
        if (unit_point(a) || unit_point(b)) error(site, "a point cannot be part of a compound unit");
        return unit_product(site, a, b, target->mode == DIV);
    }
    error(site, "expected a unit name or product");
}

bool unit_target_candidate(Module *module, Node *target, unsigned depth) {
    if (depth > MAX_DEPTH) return false;
    if (target->kind == IDENT) {
        Token *name = target->token;
        if (declared(module, name)) return true;
        for (unsigned j = 0; j < sizeof(standard) / sizeof(*standard); ++j)
            if (is(name, standard[j].name)) return true;
        for (Import *i = module->imports; i; i = i->next) {
            if (!i->module || i->qualified || !is(name, i->alias->text)) continue;
            UnitDeclaration *d = declared(i->module, name);
            if (d && !private_name(d->name)) return true;
        }
        return false;
    }
    if (target->kind == FIELD && target->a->kind == IDENT) {
        for (Import *i = module->imports; i; i = i->next) {
            if (!i->qualified || !i->module || !is(i->alias, target->a->token->text)) continue;
            UnitDeclaration *d = declared(i->module, target->name);
            return d && !private_name(d->name);
        }
        return false;
    }
    return target->kind == BINARY && (target->mode == MUL || target->mode == DIV) &&
           unit_target_candidate(module, target->a, depth + 1) &&
           unit_target_candidate(module, target->b, depth + 1);
}

Unit *unit_target(Program *p, Module *module, Node *target) {
    return target_unit(p, module, target, 0);
}
