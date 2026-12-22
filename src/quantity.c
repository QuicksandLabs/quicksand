#include "quantity.h"
#include "unit_scale.h"
#include "unit_point_rules.h"
#include <string.h>

Ref quantity_scalar(Ref value) {
    value.type = unit_storage(value.type);
    return value;
}

static Ref tagged(Token *site, Ref value, Unit *unit) {
    value.type = unit_type(site, unit, value.type);
    value.zero_literal = false;
    return value;
}

static Ref scaled(Check *s, Token *site, Ref value, UnitRatio ratio, unsigned mode) {
    Type scalar = unqualified(value.type);
    uint64_t n = ratio.numerator, d = ratio.denominator;
    if (n == d && (!mode || integer(scalar))) return value;
    if (integer(scalar) && d != 1 && mode == UNIT_EXACT)
        error(site, "lossy unit conversion requires .to(unit, floor) or .to(unit, round)");
    if (integer(scalar) && d == 1 && n <= maximum(scalar))
        return math_op(s, site, MUL, value, constant(s, site, scalar, n));
    if (floating(scalar) && !mode) {
        double factor = (double)n / (double)d;
        if (scalar == F32) factor = (double)(float)factor;
        return math_op(s, site, MUL, value, constant(s, site, scalar, bits_real(factor)));
    }
    if (value.known) {
        uint64_t result;
        if (unit_scale_bits(scalar, value.bits, n, d, mode, &result)) return constant(s, site, value.type, result);
        if (!s->unevaluated) constant_failure(s, site, P_OVERFLOW);
    }
    Ref numerator = constant(s, site, U64, n), denominator = constant(s, site, U64, d);
    int dst = slots(s, site, 1);
    Instruction *op = emit(s, site, UNIT_SCALE, dst, value.slot, numerator.slot, scalar | (mode << 8));
    op->c = denominator.slot;
    if (integer(scalar)) {
        op->reasons = 1u << P_OVERFLOW;
        fallible(s, op, PANIC);
    }
    return reference(dst, value.type);
}

static Ref rescale(Check *s, Token *site, Ref value, Type scalar, Unit *unit, unsigned mode, bool cast) {
    Quantity *from = quantity(value.type);
    UnitRatio ratio = unit_ratio(site, from->unit, unit);
    if (integer(scalar) && ratio.denominator != 1 && !mode)
        error(site, "conversion from %s to %s requires .to(%s, floor) or .to(%s, round)",
              unit_name(from->unit), unit_name(unit), unit_name(unit), unit_name(unit));
    Ref raw = quantity_scalar(value);
    if (cast && integer(scalar) && (floating(raw.type) || width(raw.type) > width(scalar))) {
        raw = scaled(s, site, raw, ratio, mode);
        return convert(s, site, raw, scalar, true);
    }
    raw = convert(s, site, raw, scalar, cast);
    return scaled(s, site, raw, ratio, mode);
}

Ref quantity_convert(Check *s, Token *site, Ref value, Type target, bool cast) {
    Quantity *from = quantity(value.type), *to = quantity(target);
    if (to && !from && value.zero_literal) return constant(s, site, target, 0);
    if (from && !to && cast && (integer(target) || floating(target)))
        return convert(s, site, quantity_scalar(value), target, true);
    if (!from || !to)
        error(site, "cannot convert %s to %s, a quantity requires a unit", type_string(value.type), type_string(target));
    if ((unit_point(from->unit) || unit_point(to->unit)) && from->unit != to->unit)
        error(site, "cannot convert between point and displacement types %s and %s",
              type_string(value.type), type_string(target));
    Ref result = rescale(s, site, value, to->scalar | (target & TAINT), to->unit, UNIT_EXACT, cast);
    result.type = target;
    return result;
}

static Type literal_width(Token *site, Ref value, Type scalar, Unit *unit, unsigned mode) {
    if (!value.unit_literal || !value.known || !integer(scalar) || width(scalar) == 64) return scalar;
    UnitRatio ratio = unit_ratio(site, quantity(value.type)->unit, unit);
    uint64_t result;
    if (unit_scale_bits(scalar, value.bits, ratio.numerator, ratio.denominator, mode, &result)) return scalar;
    return (unsigned_type(scalar) ? U64 : I64) | (scalar & TAINT);
}

static Type common_scale(Token *site, Ref left, Ref right, Unit *unit) {
    Type scalar = type_concrete_join(unit_storage(left.type), unit_storage(right.type), site);
    if (!left.unit_literal || !right.unit_literal || !left.known || !right.known) return scalar;
    scalar = literal_width(site, left, scalar, unit, UNIT_EXACT);
    return literal_width(site, right, scalar, unit, UNIT_EXACT);
}

static Unit *product_units(Token *site, Operator op, Unit *a, Unit *b, Unit **common) {
    if ((a && unit_point(a)) || (b && unit_point(b))) error(site, "cannot multiply or divide a point");
    *common = NULL;
    if (op != MUL && a && b && unit_compatible(a, b)) {
        *common = unit_finer(site, a, b);
        return NULL;
    }
    return unit_product(site, a, b, op != MUL);
}

static Ref product(Check *s, Token *site, Operator op, Ref left, Ref right, Unit *a, Unit *b) {
    Unit *common;
    Unit *result = product_units(site, op, a, b, &common);
    Ref x, y;
    if (common) {
        Type scalar = common_scale(site, left, right, common);
        x = rescale(s, site, left, scalar, common, UNIT_EXACT, false);
        y = rescale(s, site, right, scalar, common, UNIT_EXACT, false);
    } else {
        x = quantity_scalar(left);
        y = quantity_scalar(right);
    }
    if ((!integer(x.type) && !floating(x.type)) || (!integer(y.type) && !floating(y.type)))
        error(site, "a quantity requires a numeric factor");
    Ref value = math_op(s, site, op, x, y);
    UnitRatio scale;
    if (unit_dimensionless(result, &scale)) return scaled(s, site, value, scale, UNIT_EXACT);
    return tagged(site, value, result);
}

static Unit *operand_unit(Type type) {
    Quantity *q = quantity(type);
    return q ? q->unit : NULL;
}

static Unit *additive_units(Token *site, Operator op, Ref *left, Ref *right, Unit **units, Type *scalar) {
    Unit *a = operand_unit(left->type), *b = operand_unit(right->type);
    bool comparison = op >= EQ && op <= GE;
    if (!comparison && op != ADD && op != SUB && op != MOD)
        error(site, "operator '%s' is undefined for quantities", site->text);
    if (!a && left->zero_literal) {
        a = comparison ? b : unit_displacement(b);
        left->type = unit_type(site, a, quantity(right->type)->scalar);
    }
    if (!b && right->zero_literal) {
        b = comparison ? a : unit_displacement(a);
        right->type = unit_type(site, b, quantity(left->type)->scalar);
    }
    if (!a || !b)
        error(site, "cannot combine %s and %s, a quantity requires a unit", type_string(left->type), type_string(right->type));
    bool x = unit_point(a), y = unit_point(b);
    switch (unit_additive_point_rule(op, x, y, a == b)) {
    case POINT_INCOMPATIBLE: error(site, "incompatible point types %s and %s", unit_name(a), unit_name(b));
    case POINT_ADD_BOTH: error(site, "cannot add two points");
    case POINT_SUBTRACT_RIGHT: error(site, "cannot subtract a point from a displacement");
    case POINT_REMAINDER: error(site, "a point has no remainder");
    case POINT_ALLOWED: break;
    }
    Unit *point = x ? a : y ? b : NULL;
    Unit *result = point && !(x && y) ? point : unit_finer(site, unit_displacement(a), unit_displacement(b));
    *units = comparison ? unit_finer(site, a, b) : result;
    *scalar = common_scale(site, *left, *right, *units);
    return result;
}

Ref quantity_operation(Check *s, Token *site, Operator op, Ref left, Ref right) {
    Unit *a = operand_unit(left.type), *b = operand_unit(right.type);
    if (op == NEG || op == POS) {
        if (unit_point(a)) error(site, "a point cannot be negated");
        return tagged(site, math_op(s, site, op, quantity_scalar(left), (Ref){0}), a);
    }
    if (op == MUL || op == DIV || op == FLOOR_DIV) return product(s, site, op, left, right, a, b);
    Unit *units;
    Type scalar;
    Unit *result = additive_units(site, op, &left, &right, &units, &scalar);
    Ref lhs = rescale(s, site, left, scalar, units, UNIT_EXACT, false);
    Ref rhs = rescale(s, site, right, scalar, units, UNIT_EXACT, false);
    if (op >= EQ && op <= GE) return compare(s, site, op, lhs, rhs);
    Ref combined = tagged(site, math_op(s, site, op, lhs, rhs), result);
    combined.unit_literal = left.unit_literal && right.unit_literal && combined.known;
    return combined;
}

Type quantity_principal_operation(Token *site, Operator op, Ref left, Ref right) {
    Unit *a = operand_unit(left.type), *b = operand_unit(right.type);
    if (op == NEG || op == POS) {
        if (unit_point(a)) error(site, "a point cannot be negated");
        return unit_type(site, a, unit_storage(left.type));
    }
    if (op == MUL || op == DIV || op == FLOOR_DIV) {
        Unit *common;
        Unit *result = product_units(site, op, a, b, &common);
        Type scalar = common ? common_scale(site, left, right, common) :
                              type_concrete_join(unit_storage(left.type), unit_storage(right.type), site);
        Type output = type_scalar_result(op, scalar);
        if (!output || (!integer(scalar) && !floating(scalar))) error(site, "a quantity requires a numeric factor");
        UnitRatio scale;
        if (unit_dimensionless(result, &scale)) {
            if (integer(output) && scale.denominator != 1)
                error(site, "lossy unit conversion requires .to(unit, floor) or .to(unit, round)");
            return output;
        }
        return unit_type(site, result, output);
    }
    Unit *units;
    Type scalar;
    Unit *result = additive_units(site, op, &left, &right, &units, &scalar);
    if (integer(scalar) && (unit_ratio(site, operand_unit(left.type), units).denominator != 1 ||
                            unit_ratio(site, operand_unit(right.type), units).denominator != 1))
        error(site, "lossy unit conversion requires .to(unit, floor) or .to(unit, round)");
    return op >= EQ && op <= GE ? BOOL | (scalar & TAINT) : unit_type(site, result, scalar);
}

bool quantity_principal_convertible(Token *site, Type from, Type to, bool cast) {
    Quantity *a = quantity(from), *b = quantity(to);
    if (!a || !b) return a && !b && cast && (integer(to) || floating(to));
    if ((from & TAINT) && !(to & TAINT) && !cast) return false;
    if ((unit_point(a->unit) || unit_point(b->unit)) && a->unit != b->unit) return false;
    if (!unit_compatible(a->unit, b->unit)) return false;
    if (!cast && !type_concrete_subtype(a->scalar, b->scalar)) return false;
    return !integer(b->scalar) || unit_ratio(site, a->unit, b->unit).denominator == 1;
}

Type quantity_principal_to(Token *site, Ref value, Unit *target, unsigned mode) {
    Quantity *q = quantity(value.type);
    if (!q) error(site, "unit conversion requires a quantity");
    if (unit_point(q->unit) || unit_point(target)) error(site, "convert a displacement instead of a point");
    Type scalar = literal_width(site, value, unit_storage(value.type), target, mode);
    UnitRatio ratio = unit_ratio(site, q->unit, target);
    if (integer(scalar) && !mode && ratio.denominator != 1)
        error(site, "lossy unit conversion requires .to(unit, floor) or .to(unit, round)");
    return unit_type(site, target, scalar);
}

Ref quantity_method(Check *s, Node *n, Ref value) {
    Token *site = n->name;
    if (!is(site, "to")) error(site, "unknown method '%s' on %s", site->text, type_string(value.type));
    Node *arg = n->b;
    if (!arg || arg->name) error(site, "expected .to(unit, floor) or .to(unit, round)");
    Unit *target = unit_target(s->program, s->module, arg->a);
    Quantity *q = quantity(value.type);
    if (unit_point(q->unit) || unit_point(target)) error(site, "convert a displacement instead of a point");
    unsigned mode = UNIT_EXACT;
    arg = arg->next;
    if (arg) {
        if (arg->next || arg->name || arg->a->kind != IDENT)
            error(site, "expected a single rounding mode, floor or round");
        if (is(arg->a->token, "floor")) mode = UNIT_FLOOR;
        else if (is(arg->a->token, "round")) mode = UNIT_ROUND;
        else error(arg->a->token, "expected floor or round");
    }
    Type scalar = literal_width(site, value, unit_storage(value.type), target, mode);
    Ref raw = rescale(s, site, value, scalar, target, mode, false);
    return tagged(site, raw, target);
}

Ref quantity_format(Check *s, Token *site, Ref value) {
    Ref number = format_value(s, site, quantity_scalar(value));
    const char *name = unit_name(quantity(value.type)->unit);
    Ref suffix = text_value(s, site, ASCII, (char *)name, strlen(name));
    return text_sum(s, site, number, suffix, number.type);
}
