#include "check.h"
#include "number_text.h"
#include "numeric.h"

Ref refined_value(Ref v) {
    Record *r = record(v.type);
    if (r && r->refinement) v.type = r->fields[0].type | (v.type & TAINT);
    return v;
}

static const char *violation(Ref value, Record *r) {
    Type type = unqualified(value.type);
    if (string(type)) {
        Instruction *text = value.text;
        if (!text || text->op != TEXT || !text->text || text->imm > 80)
            return format("this text does not meet the condition of %s", r->name->text);
        return format("\"%.*s\" does not meet the condition of %s", (int)text->imm, text->text, r->name->text);
    }
    char *data = allocate(48);
    size_t n;
    if (floating(type)) n = real_text(data, real_bits(value.bits), type == F32);
    else {
        bool sign = negative(type, value.bits);
        n = decimal(data, sign ? -value.bits : value.bits, sign);
    }
    data[n] = 0;
    return format("%s does not meet the condition of %s", data, r->name->text);
}

Ref refine_value(Check *s, Token *site, Ref v, Type target, bool cast) {
    Record *r = record(target);
    Type base = r->fields[0].type | (target & TAINT);
    if (r->distinct && !cast)
        error(site, "%s becomes %s only by a cast, such as (%s) value", type_string(v.type), r->name->text,
              r->name->text);
    Ref value = refined_value(v);
    uint64_t bits;
    if (value.known && !cast && integer(value.type) && integer(base) &&
        convert_bits(value.type, base, value.bits, &bits) == VALID)
        value = constant(s, site, base, bits);
    else value = convert(s, site, value, base, cast);
    bool proven = !cast && !value.known;
    Check scope = *s;
    scope.module = r->module;
    scope.bindings = (TypeBindings){0};
    scope.chain = NULL;
    scope.growing = scope.temporary = NULL;
    scope.receiver = NULL;
    scope.virtual_self = 0;
    scope.vars = NULL;
    RefinementScope *arguments = r->refinement_scope;
    unsigned count = arguments ? arguments->count : 0;
    Variable *bound = allocate((count + 1) * sizeof(Variable));
    for (unsigned j = 0; j < count; ++j) {
        Ref argument = comptime_value(&scope, arguments->values[j], arguments->types[j]);
        argument = convert(&scope, arguments->values[j]->token, argument, arguments->types[j], false);
        bound[j] = (Variable){.name = arguments->names[j], .ref = argument, .immutable = true, .parameter = true,
                              .next = j ? bound + j - 1 : NULL};
    }
    bound[count] = (Variable){.name = r->self, .ref = value, .immutable = true, .parameter = true,
                              .next = count ? bound + count - 1 : NULL};
    bound[count].ref.type = target;
    scope.vars = scope.parameters = bound + count;
    Node *clause = r->refinement;
    if (proven && clause->a) {
        clause = allocate(sizeof(Node));
        *clause = *r->refinement;
        clause->mode = 1;
    }
    const char *message = value.known ? violation(value, r) :
                          proven ? format("cannot prove that this %s meets the condition of %s here, check it first "
                                          "or use a checked cast such as (%s) value",
                                          type_string(unqualified(base)), r->name->text, r->name->text) : NULL;
    if (clause->a) check_refinement(&scope, clause, site, value.known, message);
    value.type = target;
    return value;
}
