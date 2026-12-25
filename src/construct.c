#include "check.h"

void constructor_declaration(Function *f) {
    Record *r = f->receiver;
    if (r->constructor) error(f->name, "duplicate constructor for %s", r->name->text);
    if (r->destroyers) unsupported(f->name, "custom constructors for linear receivers");
    r->constructor = f;
    f->member = allocate(sizeof(Member));
    f->member->source = f->name;
    f->member->code = CONSTRUCTOR;
}

Record *base_constructor(Record *r, Token *site) {
    Record *base = r->base;
    if (!base) return NULL;
    if (!r->constructor && r->dataclass && !base->dataclass && base->count && !base->constructor)
        error(site, "generated constructor requires a parameterless initializer for %s", base->name->text);
    while (base && !base->constructor) base = base->base;
    if (!base) return NULL;
    Function *f = base->constructor;
    if (private_name(f->name) && f->module != r->module)
        error(site, "private base constructor for %s", base->name->text);
    for (int j = 0; j < f->count; ++j)
        if (!f->params[j].value)
            error(site, "%s requires explicit base initialization of %s", r->name->text, base->name->text);
    return base;
}

uint64_t field_mask(int count) {
    _Static_assert(MAX_ARGS <= 64, "record field masks must fit in a machine word");
    return count == 64 ? UINT64_MAX : (UINT64_C(1) << count) - 1;
}

static uint64_t field_bit(Variable *self, Ref field) {
    Record *r = record(self->ref.type);
    int offset = field.slot - self->ref.slot;
    for (int j = 0; j < r->count; ++j)
        if (r->fields[j].offset == offset) return UINT64_C(1) << j;
    fatal("invalid field in constructor");
}

void begin_constructor(Check *s, Function *f) {
    Record *r = record(s->instance->result);
    Ref self = reference(s->instance->arguments + 1, r->type);
    s->receiver = declare(s, r->self, self, false);
    s->receiver->parameter = true;
    bind_fields(s, f);
    s->parameters = s->vars;
    if (!r->count) emit(s, f->name, CONSTANT, self.slot, 0, 0, 0);
    Record *base = base_constructor(r, f->name);
    if (base) {
        Ref parent = initialize_base(s, f->name, base);
        if (base->count) {
            emit(s, f->name, COPY, self.slot, parent.slot, 0, base->type)->persistent_owner_copy = true;
            emit(s, f->name, MUTATE_BINDING, self.slot, 0, 0, field_mask(base->count));
        }
    }
}

void observe_receiver(Check *s, Token *site) {
    Ref object = s->receiver->ref;
    Token *name = is(site, "this") ? site : s->receiver->name;
    emit(s, name, READ_BINDING, 0, object.slot, 0, 0);
    if (!s->receiver->immutable && (s->receiver->changed || s->instance->receiver_result ||
        updates_receiver(s->instance->function)) && (!s->contract || (s->contract == P_ASSERT && !s->proving)) &&
        record(object.type)->constrained)
        check_object(s, site, object, NULL);
}

void read_field(Check *s, Token *site, Ref field) {
    uint64_t mask = is_constructor(s->instance->function) ? field_bit(s->receiver, field) : 0;
    if (field.slot <= s->instance->arguments && named_result(s->instance->function))
        mask = ((uint64_t)field.slot << 32) | value_slots(field.type);
    emit(s, site, READ_BINDING, 0, s->receiver->ref.slot, 0, mask);
}

void store_field(Check *s, Token *site, Variable *root, Ref base, Ref dest, Ref input) {
    if (string(dest.type) && !text_view_type(dest.type) && text_view_type(input.type))
        error(site, "string view cannot be stored in a whole string field; use copy(view)");
    uint64_t mask = 0;
    if (root == s->receiver && base.slot == root->ref.slot && base.type == root->ref.type &&
        is_constructor(s->instance->function)) mask = field_bit(root, dest);
    while (root->owner) root = root->owner;
    inherit_text_view_origins(&root->ref, input);
    emit(s, site, MUTATE_BINDING, root->ref.slot, 0, 0, mask);
    emit(s, site, COPY, dest.slot, input.slot, 0, input.type)->persistent_owner_copy = true;
}
