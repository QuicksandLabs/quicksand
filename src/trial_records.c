#include "trial_check.h"

static Node *draw_argument(Node *source, Token *name, Type type, unsigned index, uint32_t shape) {
    if (!type || shape) error(source->name, "this field requires an explicit property generator");
    if (source->mode >= MAX_DEPTH / 2) error(source->token, "property generator nesting too deep");
    Token *label = allocate(sizeof(Token));
    *label = *source->name;
    label->text = name ? format("%s.%s", label->text, name->text) : format("%s.%u", label->text, index);
    label->length = (uint32_t)strlen(label->text);
    Node *expr = allocate(sizeof(Node)), *arg = allocate(sizeof(Node));
    *expr = (Node){.kind = PROPERTY, .name = label, .type = type, .token = source->token, .mode = source->mode + 1};
    *arg = (Node){.kind = ARGUMENT, .token = source->token, .a = expr};
    return arg;
}

static Node *fields(Node *source, Record *r) {
    Node *head = NULL, **tail = &head;
    for (int j = 0; j < r->count; ++j) {
        Field field = r->fields[j];
        *tail = draw_argument(source, field.name, field.type, (unsigned)j, field.shape);
        tail = &(*tail)->next;
    }
    return head;
}

static Ref trial_variant(Check *s, Node *n, Record *r) {
    if (!r->count) error(n->name, "no variants to generate");
    int index = slots(s, n->name, 2);
    TrialSite *selection = trial_site(s, n, DRAW_CHOICE, U32, index, 0, 0);
    selection->alternatives = (unsigned)r->count;
    selection->high = selection->alternatives - 1;
    selection->options = allocate(selection->alternatives * sizeof(uint64_t));
    selection->type = r->type;
    int dst = slots(s, n->name, value_slots(r->type));
    Label *done = label();
    for (int j = 0; j < r->count; ++j) {
        Field field = r->fields[j];
        if (private_name(field.name) && r->module != s->module)
            error(n->name, "private variant requires a generator in its defining module");
        selection->options[j] = field.tag;
        Label *next = NULL;
        if (j + 1 < r->count) {
            next = label();
            Ref choice = constant(s, n->token, U32, (unsigned)j);
            Instruction *test = emit(s, n->token, IF_COMPARE, 0, index, choice.slot, U32 | (NE << 8));
            test->target = next;
            test->trial_guard = true;
        }
        Node value = {.kind = PROPERTY, .token = n->token, .b = fields(n, record(field.type))};
        Ref variant = variant_value(s, &value, r, j, r->type);
        emit(s, n->token, COPY, dst, variant.slot, 0, r->type);
        if (next) {
            jump(s, n->token, JUMP, 0, done);
            bind_label(s, next);
        }
    }
    bind_label(s, done);
    return reference(dst, r->type);
}

Ref trial_record(Check *s, Node *n, Record *r) {
    if ((n->type & TAINT) || r->base || r->view_of || r->capability || r->constrained || linear(r->type))
        error(n->name, "type %s requires an explicit property generator", type_string(r->type));
    if (r->tag_type) return trial_variant(s, n, r);
    Node *call = allocate(sizeof(Node));
    *call = (Node){.kind = PROPERTY, .token = n->token, .type = r->type, .name = n->name};
    Function *f = r->constructor;
    if (f) {
        if (private_name(f->name) && f->module != s->module)
            error(n->name, "private constructor requires a generator in its defining module");
        if (f->rest || f->keywords) error(n->name, "variadic constructor requires an explicit property generator");
        call->a = allocate(sizeof(Node));
        *call->a = (Node){.kind = IDENT, .token = n->name};
        Node **tail = &call->b;
        for (int j = 0; j < f->count; ++j) {
            Param parameter = f->params[j];
            *tail = draw_argument(n, parameter.name, parameter.type, (unsigned)j, parameter.shape);
            tail = &(*tail)->next;
        }
        return invoke_bound(s, call, f, (Ref){0}, NULL, NULL);
    }
    if (!r->tuple && !r->dataclass && !r->plain)
        error(n->name, "type %s requires an explicit property generator", type_string(r->type));
    call->b = fields(n, r);
    return aggregate(s, call, r);
}
