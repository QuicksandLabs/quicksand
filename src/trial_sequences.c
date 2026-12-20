#include "trial_check.h"

static void alphabet(TrialSequence *layout, Node *arg) {
    if (!arg || arg->name || arg->a->kind != LITERAL || arg->a->token->kind != STRING)
        error(arg ? arg->token : NULL, "text requires a literal alphabet");
    Token *t = arg->a->token;
    bool seen[128] = {false};
    for (unsigned j = 0; j < t->length; ++j) {
        unsigned first = (unsigned char)t->text[j], last = first;
        if (j + 2 < t->length && t->text[j + 1] == '-') {
            j += 2;
            last = (unsigned char)t->text[j];
        }
        if (first > last || last >= sizeof(seen)) error(t, "expected an ascending ASCII alphabet");
        for (unsigned c = first; c <= last; ++c) {
            if (seen[c]) continue;
            seen[c] = true;
            layout->alphabet[layout->count++] = (unsigned char)c;
        }
    }
    if (!layout->count) error(t, "empty property alphabet");
}

static Type strategy_type(Check *s, Node *n, unsigned depth) {
    if (depth == MAX_LIST_DEPTH) error(n->token, "list nesting exceeds %u levels", MAX_LIST_DEPTH);
    if (n->kind == IDENT) {
        Type type = type_name(n->token->text);
        if (type) return type;
        Record *r = find_record(s->module, n->token);
        if (r && !generic_record(r)) return r->type;
    } else if (n->kind == CALL && n->a->kind == IDENT && is(n->a->token, "list") &&
               n->b && !n->b->next && !n->b->name) {
        return list_type(n->token, strategy_type(s, n->b->a, depth + 1));
    }
    error(n->token, "expected an element type in list strategy");
}

static Node *first_argument(Check *s, Node *n, Type *type, TrialSequence *layout) {
    if (!n->a) return NULL;
    Node *args = n->a->b;
    if (!args) error(n->name, "missing property strategy argument");
    if (is(n->a->a->token, "text")) {
        if (!*type) *type = STR;
        if (!string(*type)) error(n->name, "text strategy requires a string type");
        alphabet(layout, args);
    } else {
        Token *t = args->a->token;
        if (args->name) error(t, "expected an element type in list strategy");
        Type item = strategy_type(s, args->a, 0);
        Type declared = list_type(t, item);
        if (*type && *type != declared) error(t, "list strategy produces %s, expected %s",
                                              type_string(declared), type_string(*type));
        *type = declared;
    }
    return args->next;
}

static Ref bound(Check *s, Node *n) {
    Ref result = value(s, n, I32);
    if (result.type & TAINT) error(n->token, "a test length cannot depend on a labelled value");
    return convert(s, n->token, result, I32, false);
}

static Ref composite_list(Check *s, Node *n, Type type, TrialSite *outer, int remaining) {
    Token *site = n->name;
    if (n->mode >= MAX_DEPTH / 2) error(site, "property generator nesting too deep");
    Token *label_name = allocate(sizeof(Token));
    *label_name = *site;
    label_name->text = format("%s[]", site->text);
    label_name->length = (uint32_t)strlen(label_name->text);
    Node *child = allocate(sizeof(Node));
    *child = (Node){.kind = PROPERTY, .name = label_name, .token = n->token,
                    .type = element(type), .mode = n->mode + 1};
    Node empty = {.kind = ARRAY, .token = site};
    Ref result = literal_list(s, &empty, type, 0, 0);
    Ref zero = constant(s, site, U32, 0), one = constant(s, site, U32, 1);
    Label *start = label(), *done = label();
    bind_label(s, start);
    start->first_slot = (uint16_t)s->instance->slots;
    Instruction *condition = emit(s, site, IF_COMPARE, 0, remaining, zero.slot, U32 | (EQ << 8));
    condition->target = done;
    condition->trial_guard = true;
    Ref item = trial_default(s, child);
    for (Instruction *op = condition->next; op; op = op->next) {
        if (op->op == TRIAL && op->trial->sequence && !op->trial->parent)
            op->trial->parent = outer;
    }
    Record *row = row_record(type);
    if (row) row_instruction(s, site, row, ROW_APPEND, result.slot, item.slot, 0, 0);
    else fallible(s, emit(s, site, APPEND, result.slot, item.slot, 0, type), ERROR);
    emit(s, site, MATH, remaining, remaining, one.slot, U32 | (SUB << 8));
    jump(s, site, JUMP, 0, start);
    start->past_slot = (uint16_t)s->instance->slots;
    bind_label(s, done);
    return result;
}

Ref trial_sequence(Check *s, Node *n, Type type, bool *constrained) {
    TrialSequence *layout = allocate(sizeof(TrialSequence));
    Node *args = first_argument(s, n, &type, layout);
    if (type & TAINT) error(n->name, "generate an ordinary value before applying a label");
    if (!string(type)) {
        Type item = element(type);
        layout->length_only = sequence(item) || row_record(type);
        if (!(type & LIST) || (!layout->length_only && !integer(item) && !floating(item) && item != BOOL))
            error(n->name, "no default sequence generator for %s", type_string(type));
    }
    Node *lower = NULL, *upper = NULL;
    unsigned flags = 0;
    for (Node *a = args; a; a = a->next) {
        if (!a->name || (!is(a->name, "min_len") && !is(a->name, "max_len") && !is(a->name, "size")))
            error(a->token, "expected min_len, max_len or size");
        bool minimum = is(a->name, "min_len");
        Node **dest = minimum ? &lower : &upper;
        if (*dest) error(a->name, "duplicate property length bound");
        *dest = a->a;
        flags |= minimum ? DRAW_LOW : DRAW_HIGH;
    }
    if (!flags && trial_bounds(n->b, n->name, &lower, &upper, &flags, true)) *constrained = true;
    else if (!args) {
        lower = upper = NULL;
        flags = 0;
    }
    Ref low = lower ? bound(s, lower) : (Ref){0};
    Ref high = upper ? upper == lower ? low : bound(s, upper) : (Ref){0};
    int64_t min = low.known ? signed_bits(low.bits) + !!(flags & DRAW_EXCLUSIVE_LOW) : 0;
    int64_t max = high.known ? signed_bits(high.bits) - !!(flags & DRAW_EXCLUSIVE_HIGH) : TRIAL_DRAWS - 1;
    if (args && min < 0) error(n->name, "negative minimum strategy length");
    if (min < 0) min = 0;
    if (max < min) error(n->name, "impossible property length for '%s'", n->name->text);
    if (max >= TRIAL_DRAWS) error(n->name, "sequence length exceeds the property choice limit");
    int dst = slots(s, n->name, 2);
    TrialSite *site = trial_site(s, n, DRAW_SEQUENCE, layout->length_only ? U32 : type, dst, low.slot, high.slot);
    site->type = type;
    site->sequence = layout;
    site->flags = flags;
    site->low = (uint64_t)min;
    site->high = (uint64_t)max;
    site->dynamic = !high.known || (lower && !low.known);
    layout->type = type;
    layout->flags = flags;
    if (layout->length_only) return composite_list(s, n, type, site, dst);
    return reference(dst, type);
}
