#include "check.h"

void scalar_binding(Check *s, Variable *v) {
    Record *r = record(v->ref.type);
    if (!r || !r->count || r->tag_type || r->view_of || r->capability || r->destroyers || r->worker ||
        vector_type(v->ref.type) || v->ref.shape)
        error(v->name, "scalar requires a nonempty record or tuple local");
    ScalarLocals *locals = s->instance->scalar_locals;
    if (!locals) s->instance->scalar_locals = locals = allocate(sizeof(*locals));
    if (locals->count == locals->capacity) {
        unsigned capacity = locals->capacity ? 2 * locals->capacity : 4;
        size_t bytes = locals->count * sizeof(ScalarLocal);
        locals->items = resize_array(locals->items, bytes, bytes, capacity * sizeof(ScalarLocal));
        locals->capacity = capacity;
    }
    locals->items[locals->count++] = (ScalarLocal){v->name, r, v->ref.slot};
}

const char *scalar_description(ScalarLocal *local) {
    int count = local->type->slots;
    return format("scalar %s, %d independent field%s", local->name->text, count, count == 1 ? "" : "s");
}

static ScalarLocal *scalar_owner(Instance *fn, int slot) {
    ScalarLocals *locals = fn->scalar_locals;
    unsigned lo = 0, hi = locals->count;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        ScalarLocal *local = locals->items + mid;
        if (slot < local->first) hi = mid;
        else if (slot >= local->first + local->type->slots) lo = mid + 1;
        else return local;
    }
    return NULL;
}

void check_scalar_argument(Check *s, Token *site, Ref arg, bool receiver) {
    ScalarLocal *local = scalar_owner(s->instance, arg.slot);
    if (!local || vector_type(arg.type)) return;
    Record *r = record(arg.type);
    if (!r) return;
    if (receiver)
        error(site, "borrowing this takes the address of scalar local '%s'", local->name->text);
    if (r->has_subclass || r->bytes > 16)
        error(site, "passing %s (%zu bytes on %s) by reference takes the address of scalar local '%s', use copy",
              type_string(arg.type), r->bytes, target_label(s->program), local->name->text);
}

static bool primitive_fields(const Type *fields, int count) {
    for (int j = 0; j < count; ++j) {
        Type type = unqualified(fields[j]);
        if (!integer(type) && !floating(type) && type != BOOL) return false;
    }
    return true;
}

bool plain_result(Type type) {
    if (type < 256 || vector_type(type)) return false;
    Record *r = record(type);
    return r && r->count && !r->tag_type && !r->view_of && !r->capability && !r->destroyers &&
           !r->worker && !r->inline_sizes && primitive_fields(r->flat, r->slots);
}

void lower_scalar_fields(Instance *fn) {
    unsigned work = 0;
    for (Instruction **link = &fn->first; *link; link = &(*link)->next) {
        Instruction *op = *link;
        int *source = op->op == DB_WRITE ? &op->b : &op->a;
        int count;
        switch (op->op) {
        case FINISH:
            if (!op->a || !record(op->imm) || vector_type(op->imm)) continue;
            count = value_slots(op->imm);
            break;
        case ROW_APPEND: case ROW_INSERT: case ROW_SET:
            count = row_slots(op, 1);
            break;
        case DB_WRITE: count = (int)op->imm; break;
        case BORROW_VIEW: count = value_slots(op->imm); break;
        default: continue;
        }
        ScalarLocal *local = scalar_owner(fn, *source);
        if (!local) continue;
        if (op->op == BORROW_VIEW)
            error(op->token, "a dynamic borrow takes the address of scalar local '%s'", local->name->text);
        int offset = *source - local->first;
        if (count > local->type->slots - offset) fatal("invalid scalar field range");
        if ((work += (unsigned)count) > MAX_TOKENS)
            error(op->token, "scalar field limit reached, split the function");
        Type *fields = local->type->flat + offset;
        if (op->op == FINISH && primitive_fields(fields, count)) {
            op->split_result = true;
            continue;
        }
        if (count < 2) continue;
        if (count > MAX_SLOTS - fn->slots) error(op->token, "scalar output exceeds the frame slot limit");
        for (int j = 0; j < count; ++j) {
            Instruction *copy = allocate(sizeof(Instruction));
            *copy = (Instruction){.op = COPY, .token = op->token, .profile = op->profile, .encoding = op->encoding,
                                  .dst = fn->slots + j, .a = *source + j, .imm = fields[j], .next = op};
            *link = copy;
            link = &copy->next;
        }
        *source = fn->slots;
        fn->slots += count;
    }
}
