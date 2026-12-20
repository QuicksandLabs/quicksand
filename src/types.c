#include "check.h"
#include "unicode.h"
#include "quantity.h"
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const char *const names[] = {
    "unknown", "void", "bool", "int8", "uint8", "int16", "uint16", "int",
    "uint32", "int64", "uint64", "float", "double", "ascii", "utf8", "str", "never"
};

Type type_name(const char *name) {
    switch (*name) {
    case 'a': return !strcmp(name, "ascii") ? ASCII : UNKNOWN;
    case 'b': return !strcmp(name, "bool") ? BOOL : UNKNOWN;
    case 'c': return !strcmp(name, "char") ? U8 : UNKNOWN;
    case 'd': return !strcmp(name, "double") ? F64 : vector_name(name);
    case 'f': return !strcmp(name, "float") ? F32 : vector_name(name);
    case 'l': return !strcmp(name, "long") ? I64 : UNKNOWN;
    case 'm': return vector_name(name);
    case 'v': return !strcmp(name, "void") ? VOID : UNKNOWN;
    case 's':
        if (!strcmp(name, "str")) return STR;
        if (!strcmp(name, "short")) return I16;
        if (!strcmp(name, "size_t")) return U64;
        break;
    case 'u':
        if (!strcmp(name, "utf8")) return UTF8;
        if (!strcmp(name, "utf16")) return UTF16;
        if (!strcmp(name, "uint8")) return U8;
        if (!strcmp(name, "uint16")) return U16;
        if (!strcmp(name, "uint32")) return U32;
        if (!strcmp(name, "uint64")) return U64;
        break;
    case 'i':
        if (!strcmp(name, "int") || !strcmp(name, "int32")) return I32;
        if (!strcmp(name, "int8")) return I8;
        if (!strcmp(name, "int16")) return I16;
        if (!strcmp(name, "int64")) return I64;
        return vector_name(name);
    }
    return UNKNOWN;
}

Type checked_pointer(Token *site, Type target, unsigned flags) {
    if ((target & ~TYPE_VARIABLE) >= POINTER_TYPE || !target || target == VOID || target == NEVER ||
        owned_type(target) || vector_type(target))
        error(site, "expected a pointer to a scalar or plain record");
    return POINTER_TYPE | (flags & (CONST_POINTER | RESTRICT_POINTER | OPTIONAL_POINTER)) | target;
}

Type list_type(Token *site, Type item) {
    if (pointer_type(item)) unsupported(site, "storing a borrowed pointer in a list");
    if (table_type(item)) unsupported(site, "lists of hash tables");
    if (list_depth(item) == MAX_LIST_DEPTH) error(site, "list nesting exceeds %u levels", MAX_LIST_DEPTH);
    if (item & LIST) {
        if (row_record(item) || view_list(item)) unsupported(site, "nested lists of records");
        return item + LIST_LEVEL;
    }
    if (!(item & TYPE_VARIABLE) && record(item)) {
        Record *r = record(item);
        if (r->view_of || r->capability || r->destroyers || r->tag_type || r->borrows || r->links || r->pool ||
            r->view_capture || vector_type(item))
            unsupported(site, "lists of borrowed, linear, vector or union values");
    }
    if (item == VOID || item == NEVER) error(site, "a list needs a value type");
    return item | LIST;
}

const char *type_string(Type t) {
    if (pointer_type(t))
        return format("%s%s%s *%s", t & RESTRICT_POINTER ? "restrict " : "",
                      t & CONST_POINTER ? "const " : "", type_string(pointee(t)), t & OPTIONAL_POINTER ? "?" : "");
    if (t & SIZE_ARGUMENT) return format("%u", t & ~SIZE_ARGUMENT);
    if ((t & TYPE_VARIABLE) || open_table(t)) return pattern_name(NULL, t);
    if (t & TAINT) return format("tainted %s", type_string(unqualified(t)));
    if (table_type(t)) {
        const char *key = type_string(table_key(t));
        if (table_item(t)) return format("%s(%s, %s)", t & FLAT_TABLE ? "FlatDict" : "dict", key,
                                         type_string(table_item(t)));
        return format("%s(%s)", t & FLAT_TABLE ? "FlatSet" : "set", key);
    }
    if (t & LIST) return format("list(%s)", type_string(element(t)));
    if (t == UTF16) return "utf16";
    if (t == ATOMIC_REF) return "atomic pointer";
    if (vector_type(t)) return record_name(vector_record(t));
    if (t & WRAP) return format("wrap %s", type_string(t & ~WRAP));
    if (record(t)) return record_name(record(t));
    return names[t];
}

const char *access_type(Type t, unsigned access) {
    if (!string(t) || access == TEXT_READ) return type_string(t);
    return format("%s%s(%s)", t & TAINT ? "tainted " : "",
                  access == TEXT_GROW ? "growable" : "mutable", type_string(unqualified(t)));
}

bool implicit(Type from, Type to) {
    if (pointer_type(from) && pointer_type(to))
        return pointee(from) == pointee(to) && !(from & ~to & (CONST_POINTER | OPTIONAL_POINTER));
    if ((from & TAINT) && !(to & TAINT)) return false;
    from = unqualified(from);
    to = unqualified(to);
    if (from == to || from == NEVER) return true;
    if (record(from) && record(to))
        return derives(record(from), record(to)) || unnamed_tuple_target(record(from), record(to));
    if (byte_string(from) && byte_string(to)) return from < to;
    if (from == F32 && to == F64) return true;
    if (!integer(from)) return false;
    if (floating(to)) return !(from & WRAP) && width(from) <= (to == F32 ? 24u : 53u);
    if (!integer(to) || ((from ^ to) & WRAP)) return false;
    if (!unsigned_type(from) && unsigned_type(to)) return false;
    return width(from) < width(to);
}

Type common(Type a, Type b, Token *where) {
    if (pointer_type(a) && pointer_type(b) && ((a ^ b) & INDEX_POINTER))
        error(where, "cannot combine indexed and direct pointer results");
    if (!a || a == NEVER) return b;
    if (!b || b == NEVER) return a;
    if ((a | b) & TAINT) return common(unqualified(a), unqualified(b), where) | TAINT;
    if (implicit(a, b)) return b;
    if (implicit(b, a)) return a;
    if (integer(a) && integer(b)) {
        for (Type t = I8; t <= U64; ++t) {
            Type candidate = t | (a & WRAP);
            if (implicit(a, candidate) && implicit(b, candidate)) return candidate;
        }
    }
    if ((floating(a) || floating(b)) && implicit(a, F64) && implicit(b, F64)) return F64;
    if (record(a) && record(b) && record(a)->callable && record(b)->callable)
        error(where, "choosing between function values at run time needs a declared function type, "
                     "such as fn(int) -> int f = a if c else b");
    error(where, "incompatible types %s and %s, use an explicit cast", type_string(a), type_string(b));
}

bool literal(Node *n) {
    return n->kind == LITERAL || (n->kind == UNARY && n->mode == NEG &&
        n->a->kind == LITERAL && (n->a->token->kind == NUMBER || n->a->token->kind == REAL));
}

Ref constant(Check *s, Token *t, Type type, uint64_t bits) {
    int dst = slots(s, t, 1);
    emit(s, t, CONSTANT, dst, 0, 0, bits);
    return (Ref){dst, type, true, .bits = bits};
}

_Noreturn void constant_failure(Check *s, Token *t, Reason reason) {
    error(t, "%s failed with %s", s->comptime_budget ? "comptime evaluation" : "constant expression",
          reason == R_ABSENT ? "none" : reason_name(reason));
}

Ref text_value(Check *s, Token *t, Type type, char *data, size_t size) {
    int dst = slots(s, t, 1);
    Instruction *op = emit(s, t, wide_string(type) ? TEXT16 : TEXT, dst, 0, 0, size);
    op->text = data;
    return (Ref){dst, type, true, .text = op};
}

static char *numeric_text(Token *t) {
    if (!memchr(t->text, '_', t->length)) return t->text;
    char *text = allocate(t->length + 1);
    size_t length = 0;
    for (size_t i = 0; i < t->length; ++i) {
        if (t->text[i] != '_') text[length++] = t->text[i];
    }
    return text;
}

static bool fits(Type type, uint64_t x, bool minus) {
    return x <= (minus ? negative_limit(type) : maximum(type));
}

static Type integer_literal_type(Type adjacent, uint64_t x, bool minus) {
    if (!integer(adjacent)) return UNKNOWN;
    if (fits(adjacent, x, minus)) return adjacent;
    if (adjacent & WRAP) return UNKNOWN;
    if (minus && unsigned_type(adjacent)) --adjacent;
    while (width(adjacent) < 64) {
        adjacent += 2;
        if (fits(adjacent, x, minus)) return adjacent;
    }
    return UNKNOWN;
}

static Literal number(Token *t, bool minus, Type expected, Type adjacent) {
    char *text = numeric_text(t);
    if (t->kind == REAL) {
        Type ty = expected == F32 || adjacent == F32 ? F32 : F64;
        errno = 0;
        double x = ty == F32 ? (double)strtof(text, NULL) : strtod(text, NULL);
        if (adjacent == F32 && (!isfinite(x) || (!x && errno == ERANGE))) {
            ty = F64;
            x = strtod(text, NULL);
        }
        if (!isfinite(x)) error(t, "floating literal out of range for %s", type_string(ty));
        return (Literal){ty, bits_real(minus ? -x : x)};
    }
    int base = 10;
    if (*text == '0') {
        if (text[1] == 'x') base = 16;
        if (text[1] == 'b') base = 2;
        if (text[1] == 'o') base = 8;
    }
    errno = 0;
    uint64_t x = strtoull(text + (base != 10 ? 2 : 0), NULL, base);
    if (errno == ERANGE) error(t, "integer literal outside the 64-bit range");
    if (floating(expected) || floating(adjacent)) {
        Type ty = expected ? expected : adjacent;
        double real = ty == F32 ? (double)(float)x : (double)x;
        if (adjacent == F32 && (real >= 0x1p64 || (uint64_t)real != x)) {
            ty = F64;
            real = (double)x;
        }
        if (real < 0x1p64 && (uint64_t)real == x)
            return (Literal){ty, bits_real(minus ? -real : real)};
        if (expected)
            error(t, "literal cannot be represented exactly as %s", type_string(expected));
    }
    Type ty = expected ? expected : integer_literal_type(adjacent, x, minus);
    if (!integer(ty)) ty = fits(I32, x, minus) ? I32 : I64;
    if (!fits(ty, x, minus)) error(t, "literal does not fit %s", type_string(ty));
    return (Literal){ty, minus ? -x : x};
}

Literal parse_literal(Node *n, Type expected, Type adjacent) {
    expected = unqualified(expected);
    adjacent = expected ? UNKNOWN : unqualified(adjacent);
    bool minus = n->kind == UNARY;
    Token *t = minus ? n->a->token : n->token;
    if (t->kind == NUMBER || t->kind == REAL) {
        Node *value = minus ? n->a : n;
        Quantity *unit = value->name ? quantity(value->type) : NULL;
        Quantity *target = quantity(expected), *peer = quantity(adjacent);
        Type scalar = target ? target->scalar : unit ? UNKNOWN : expected;
        Literal result = number(t, minus, scalar, peer ? peer->scalar : adjacent);
        if (unit) result.type = unit_type(t, unit->unit, result.type);
        else if (target && t->kind == NUMBER && !result.bits) result.type = expected;
        else if (target) error(t, "expected a quantity with unit %s", unit_name(target->unit));
        return result;
    }
    if (t->kind == CHARACTER) {
        Type context = expected ? expected : adjacent;
        Type type = integer(context) ? U8 | (context & WRAP) : U8;
        return (Literal){type, (unsigned char)t->text[0]};
    }
    if (is(t, "true") || is(t, "false")) return (Literal){BOOL, is(t, "true")};
    if (is(t, "none")) return (Literal){NEVER, 0};
    if (t->kind == PART || t->kind == TAIL) adjacent = ASCII;
    Type ty = string(expected) ? expected : string(adjacent) ? adjacent : STR;
    if (ty != STR) {
        for (size_t i = 0; i < t->length;) {
            size_t bytes = scalar_width((unsigned char *)t->text + i, t->length - i);
            if (!bytes || (ty == ASCII && bytes != 1)) {
                if (expected || wide_string(ty)) error(t, "literal is not valid %s", type_string(ty));
                ty = bytes ? UTF8 : STR;
                if (!bytes) break;
            }
            i += bytes;
        }
    }
    return (Literal){ty, t->length};
}

Ref convert(Check *s, Token *t, Ref v, Type target, bool cast) {
    if (cast && (pointer_type(target) || pointer_type(v.type))) error(t, "pointer casts require unsafe");
    if (!target || v.type == target || v.type == NEVER) return v;
    if (pointer_type(target) || pointer_type(v.type)) {
        if (!pointer_type(target) || !pointer_type(v.type) || !implicit(v.type, target))
            error(t, "cannot convert %s to %s", type_string(v.type), type_string(target));
        v.type = (target & ~INDEX_POINTER) | (v.type & INDEX_POINTER);
        return v;
    }
    if (cast) target |= v.type & TAINT;
    if ((v.type & TAINT) && !(target & TAINT))
        error(t, "tainted input cannot be used as %s, parse it or accept a tainted value", type_string(target));
    if (quantity(v.type) || quantity(target)) return quantity_convert(s, t, v, target, cast);
    if (unqualified(v.type) == unqualified(target) ||
        (record(v.type) && record(target) && implicit(v.type, target)) ||
        (string(v.type) && string(target) && implicit(v.type, target))) {
        if (record(target) && !record(target)->count && !record(target)->view_of &&
            unqualified(v.type) != unqualified(target)) return constant(s, t, target, 0);
        if (string(target) && unqualified(v.type) != unqualified(target)) v.access = TEXT_READ;
        v.type = target;
        return v;
    }
    Record *from = record(v.type), *to = record(target);
    if (from && from->callable && callable_view_rule(target)) return owned_function_view(s, t, v, target);
    if (from && to && from->callable && from->callable == to->callable)
        error(t, "a function value cannot leave the apply block that created it");
    if (from && to && from->callable && to->callable)
        unsupported(t, "rebinding a function value to a different function");
    bool numeric = (integer(v.type) || floating(v.type)) && (integer(target) || floating(target));
    if (!numeric || (!cast && !implicit(v.type, target))) {
        if (!cast && floating(v.type) && integer(target))
            error(t, "cannot convert %s to %s implicitly, use floordiv(a, b) or a checked cast",
                  type_string(v.type), type_string(target));
        error(t, "cannot convert %s to %s%s", type_string(v.type), type_string(target),
              numeric ? " implicitly, use a cast" : "");
    }
    uint64_t bits = 0;
    if (v.known) {
        if (convert_bits(v.type, target, v.bits, &bits) == VALID) return constant(s, t, target, bits);
        if (!s->unevaluated) constant_failure(s, t, P_CAST);
    }
    int dst = slots(s, t, 1);
    Instruction *i = emit(s, t, CONVERT, dst, v.slot, 0, v.type | (target << 8));
    if (integer(target) && !implicit(v.type, target) && (!(target & WRAP) || floating(v.type)))
        fallible(s, i, PANIC);
    return reference(dst, target);
}

static void exact_division(Token *t, Ref operand) {
    if (width(operand.type) < 64) return;
    if (!operand.known || (negative(operand.type, operand.bits) ? -operand.bits : operand.bits) >
        (UINT64_C(1) << 53))
        error(t, "cannot prove exact 64-bit division, cast to double or use floordiv(a, b)");
}

Ref math_op(Check *s, Token *t, Operator op, Ref a, Ref b) {
    if (quantity(a.type) || quantity(b.type)) return quantity_operation(s, t, op, a, b);
    if (table_type(a.type) || table_type(b.type)) error(t, "invalid arithmetic on a dictionary or set");
    if ((a.type >= 256 && !(a.type & LIST)) || (b.type >= 256 && !(b.type & LIST))) {
        if (op == ADD && string(a.type)) a = materialize_text(s, t, a);
        return user_operation(s, t, op, a, b);
    }
    if (vector_type(a.type) || vector_type(b.type)) return vector_binary(s, t, op, a, b);
    if (op == MUL && (string(a.type) || string(b.type))) return text_product(s, t, a, b, false);
    bool unary = op >= NEG && op <= POS;
    Type ty = unary ? a.type : common(a.type, b.type, t);
    if (op == ADD && string(ty)) return text_sum(s, t, a, b, ty);
    if (op == NOT) {
        if (unqualified(ty) != BOOL) error(t, "'!' requires bool");
    } else if (!integer(ty) && (!floating(ty) || (op >= LEFT && op <= BIT_XOR) || op == INVERT)) {
        error(t, "operator '%s' is not defined for %s", t->text, type_string(ty));
    }
    if (op == DIV && integer(ty)) {
        exact_division(t, a);
        exact_division(t, b);
    }
    a = convert(s, t, a, ty, false);
    if (!unary) b = convert(s, t, b, ty, false);
    Type result = op == DIV && integer(ty) ? (width(ty) <= 16 ? F32 : F64) : ty;
    result |= ty & TAINT;
    uint64_t bits;
    if (a.known && (unary || b.known)) {
        Fault fault = calculate(ty, op, a.bits, b.bits, &bits);
        if (fault == VALID) return constant(s, t, result, bits);
        if (!s->unevaluated) {
            Reason problem = fault == ZERO_DIVISOR ? P_ZERO : fault == SHIFT_RANGE ? P_SHIFT : P_OVERFLOW;
            constant_failure(s, t, problem);
        }
    }
    int dst = slots(s, t, 1);
    Instruction *i = emit(s, t, MATH, dst, a.slot, b.slot, ty | (op << 8));
    if (s->rules) select_math(s, i, a, b);
    bool checked = integer(ty) && !(ty & WRAP);
    bool divides = op == FLOOR_DIV || op == MOD || (op == DIV && integer(ty));
    bool nonzero = b.known && (floating(ty) ? real_bits(b.bits) != 0 : b.bits != 0);
    bool quotient = op == FLOOR_DIV && !unsigned_type(ty) && (!b.known || b.bits == UINT64_MAX);
    if (divides && !nonzero) i->reasons |= 1u << P_ZERO;
    if (checked && (op <= MUL || op == NEG || op == LEFT || quotient)) i->reasons |= 1u << P_OVERFLOW;
    if (checked && (op == LEFT || op == RIGHT)) i->reasons |= 1u << P_SHIFT;
    if (i->reasons) fallible(s, i, PANIC);
    return reference(dst, result);
}

Ref compare(Check *s, Token *t, Operator op, Ref a, Ref b) {
    Record *left = record(list_leaf(a.type)), *right = record(list_leaf(b.type));
    if ((left && left->callable) || (right && right->callable)) error(t, "function values cannot be compared");
    if (op != CONTAINS && (quantity(a.type) || quantity(b.type))) return quantity_operation(s, t, op, a, b);
    if (pointer_type(a.type) || pointer_type(b.type)) {
        if (pointer_type(a.type)) a = pointer_value(s, a);
        if (pointer_type(b.type)) b = pointer_value(s, b);
        if ((op != EQ && op != NE) || !pointer_type(a.type) || !pointer_type(b.type) ||
            pointee(a.type) != pointee(b.type))
            error(t, "only equality on pointers to the same type is defined");
        if ((a.type ^ b.type) & INDEX_POINTER) return constant(s, t, BOOL, op == NE);
        if (a.type & INDEX_POINTER) {
            check_pointer(s, t, a);
            check_pointer(s, t, b);
            int result = slots(s, t, 1);
            emit(s, t, POINTER_EQUAL, result, a.slot, b.slot, op == NE);
            return reference(result, BOOL);
        }
        return compare(s, t, op, reference(a.slot, U64), reference(b.slot, U64));
    }
    if (table_type(a.type) || table_type(b.type)) return table_comparison(s, t, op, a, b);
    if (op == CONTAINS && row_record(b.type)) {
        Ref needle = convert(s, t, a, element(b.type) | (a.type & TAINT), false);
        return row_search(s, t, b, needle, COMPARE);
    }
    if ((a.type >= 256 && !(a.type & LIST)) || (b.type >= 256 && !(b.type & LIST))) {
        Ref result = user_operation(s, t, op, a, b);
        if (result.type) return result;
    }
    Type ty;
    Type result = BOOL | ((a.type | b.type) & TAINT);
    if (op == CONTAINS) {
        if (!sequence(b.type)) error(t, "membership needs a list or string");
        if (string(a.type) && string(b.type)) {
            if (wide_string(a.type) != wide_string(b.type))
                error(t, "mixing utf16 and byte strings requires an explicit conversion");
            if (a.known && b.known && !s->unevaluated) return constant_search(s, t, b, a, SUBSTRING);
            int dst = slots(s, t, 1);
            emit(s, t, SUBSTRING, dst, a.slot, b.slot, is(t, "not") | (wide_string(a.type) ? WIDE_TEXT : 0));
            return reference(dst, result);
        }
        ty = b.type;
        a = convert(s, t, a, element(ty) | (a.type & TAINT), false);
    } else {
        ty = common(a.type, b.type, t);
        Record *r = record(ty);
        if (r) {
            if (r->capability) error(t, "cannot compare opaque capabilities");
            if (op != EQ && op != NE) error(t, "record fields support only equality comparisons");
            if (!r->count) return constant(s, t, result, op == EQ);
            int slot = slots(s, t, 1);
            Label *done = label();
            Opcode decided = op == EQ ? IF_FALSE : IF_TRUE;
            if (r->tag_type) {
                Ref tags = compare(s, t, op, reference(a.slot, r->tag_type), reference(b.slot, r->tag_type));
                emit(s, t, COPY, slot, tags.slot, 0, BOOL);
                jump(s, t, decided, slot, done);
            }
            for (int j = 0; j < r->count; ++j) {
                Label *next = NULL;
                if (r->tag_type && j + 1 < r->count) {
                    next = label();
                    jump(s, t, IF_FALSE, variant_test(s, t, a, j).slot, next);
                }
                Ref x = r->tag_type ? variant_payload(s, t, a, j) : field_ref(a, r->fields[j]);
                Ref y = r->tag_type ? variant_payload(s, t, b, j) : field_ref(b, r->fields[j]);
                Ref part = compare(s, t, op, x, y);
                result |= part.type & TAINT;
                emit(s, t, COPY, slot, part.slot, 0, BOOL);
                if (next) {
                    jump(s, t, JUMP, 0, done);
                    bind_label(s, next);
                } else if (j + 1 < r->count) jump(s, t, decided, slot, done);
            }
            bind_label(s, done);
            return reference(slot, result);
        }
        if ((unqualified(ty) == BOOL || (ty & LIST)) && op != EQ && op != NE)
            error(t, "ordering is not defined for %s", type_string(ty));
        a = convert(s, t, a, ty, false);
        b = convert(s, t, b, ty, false);
        if (row_record(ty)) return row_equality(s, t, a, b, op == EQ);
    }
    if (op != CONTAINS && !sequence(ty) && a.known && b.known)
        return constant(s, t, result, relation(op, compare_numbers(ty, a.bits, b.bits)));
    if (op != CONTAINS && string(ty) && a.known && b.known && !s->unevaluated) {
        size_t x = a.text->imm, y = b.text->imm, n = x < y ? x : y;
        constant_work(s, t, n * text_width(ty));
        int order = 0;
        if (wide_string(ty)) {
            for (size_t j = 0; j < n && !order; ++j)
                order = (int)read_unit16(a.text->text + 2 * j) - read_unit16(b.text->text + 2 * j);
        } else if (n) order = memcmp(a.text->text, b.text->text, n);
        int sign = order ? (order > 0) - (order < 0) : (x > y) - (x < y);
        return constant(s, t, result, relation(op, sign));
    }
    int dst = slots(s, t, 1);
    emit(s, t, COMPARE, dst, a.slot, b.slot, ty | (op << 8) | (is(t, "not") << 16));
    return reference(dst, result);
}
