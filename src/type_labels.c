#include "type_labels.h"
#include "generic.h"
#include "members.h"
#include "pointers.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    unsigned parameter;
    const char *name;
} PointerLabel;

static int compare_groups(const void *a, const void *b) {
    const PointerLabel *left = a, *right = b;
    if (left->parameter != right->parameter) return left->parameter < right->parameter ? -1 : 1;
    return strcmp(left->name, right->name);
}

static const char *field_path(Type type, unsigned field) {
    Record *r = borrowed_record(type);
    for (unsigned j = 0; r && j < r->borrow_count; ++j)
        if (r->borrows[j].offset + 1 == field) return r->borrows[j].path;
    fatal("missing borrowed pointer field");
}

const char *projected_parameter(Instance *i, int index) {
    Record *r = borrowed_record(i->args[index]);
    if (!r || !i->borrow_layout) return "";
    unsigned base = 1;
    for (int j = 0; j < index; ++j) base += value_slots(i->args[j]);
    Buffer out = {0};
    for (unsigned j = 0; j < r->borrow_count; ++j) {
        BorrowField field = r->borrows[j];
        if (!projected_field(i->borrow_layout, base + field.offset)) continue;
        if (!out.size) append(&out, " [element ", 10);
        else append(&out, ", ", 2);
        append(&out, field.path, strlen(field.path));
    }
    if (!out.size) return "";
    append(&out, "]", 2);
    return (const char *)out.data;
}

static void append_group(Buffer *groups, unsigned parameter, const char *name) {
    PointerLabel group = {parameter, name};
    append(groups, &group, sizeof(group));
}

static const char *pointed_groups(Buffer *groups) {
    Buffer names = {0};
    size_t count = groups->size / sizeof(PointerLabel);
    PointerLabel *labels = (PointerLabel *)(void *)groups->data;
    qsort(labels, count, sizeof(*labels), compare_groups);
    for (size_t j = 0; j < count; ++j) {
        if (j && !compare_groups(labels + j, labels + j - 1)) continue;
        if (names.size) append(&names, ", ", 2);
        append(&names, labels[j].name, strlen(labels[j].name));
    }
    append(&names, "", 1);
    return (const char *)names.data;
}

const char *pointer_summary(Function *f, Instance *instance) {
    Buffer returns = {0}, writes = {0};
    for (Instance *i = instance ? instance : f->specializations; i; i = instance ? NULL : i->sibling) {
        PointerSummary *info = i->pointers;
        if (!info) continue;
        for (Pointer *p = info->sources; p; p = p->next) {
            unsigned j = p->parameter - 1;
            const char *name = f->params[j].name->text;
            if (p->field) name = format("%s.%s", name, field_path(i->args[j], p->field));
            if (p->output) name = format("%s as .%s", name, field_path(i->result, p->output));
            append_group(&returns, j, name);
        }
        if (!info->writes) continue;
        unsigned past = 1;
        for (int j = 0; j < f->count; ++j) {
            unsigned slot = past;
            past += value_slots(i->args[j]);
            if (!(info->writes & (UINT64_C(1) << j))) continue;
            const char *name = f->params[j].name->text;
            Record *r = borrowed_record(i->args[j]);
            if (!r) append_group(&writes, j, name);
            for (unsigned k = 0; r && k < r->borrow_count; ++k) {
                BorrowField field = r->borrows[k];
                if (info->write_slots[slot + field.offset])
                    append_group(&writes, j, format("%s.%s", name, field.path));
            }
        }
    }
    const char *from = returns.size ? format(" [returns pointer into %s]", pointed_groups(&returns)) : "";
    return writes.size ? format("%s [writes through %s]", from, pointed_groups(&writes)) : from;
}

const char *declared_result_label(Function *f) {
    if (is_constructor(f) && generic_record(f->receiver)) {
        Scheme *scheme = model_scheme(f->receiver);
        Buffer name = {0};
        append(&name, f->receiver->name->text, f->receiver->name->length);
        append(&name, "(", 1);
        for (unsigned j = 0; j < scheme->count; ++j) {
            Token *formal = scheme->formals[j].name;
            if (j) append(&name, ", ", 2);
            append(&name, formal->text, formal->length);
        }
        append(&name, ")", 2);
        return (const char *)name.data;
    }
    return f->scheme && f->scheme->result ? pattern_name(f->scheme, f->scheme->result) : NULL;
}

const char *fixed_label(Type type, unsigned shape) {
    if (type == UNION_SLOT) return "union payload";
    if (!shape) return type_string(type);
    return format("%s[%u]", type_string(type & LIST ? element(type) : type), shape);
}

const char *field_label(Record *owner, Field *field) {
    if (!generic_record(owner)) return fixed_label(field->type, field->shape);
    Scheme *scheme = model_scheme(owner);
    if (!field->shape) return pattern_name(scheme, field->type);
    Type base = string(field->type) ? field->type : element(field->type);
    const char *name = pattern_name(scheme, base);
    if (field->shape & SHAPE_VARIABLE)
        return format("%s[%s]", name, scheme->formals[field->shape & ~SHAPE_VARIABLE].name->text);
    return format("%s[%u]", name, field->shape);
}

static const char *dimension(Function *f, Instance *instance, int index) {
    uint32_t shape = f->params[index].shape;
    if (!(shape & SHAPE_VARIABLE)) return format("%u", shape);
    if (instance) return format("%u", parameter_shape(instance, index));
    return f->scheme->formals[shape & ~SHAPE_VARIABLE].name->text;
}

const char *parameter_label(Function *f, Instance *instance, int index, bool named) {
    Param *p = f->params + index;
    Type type = instance ? instance->args[index] : p->type;
    unsigned access = instance && instance->text_access ? instance->text_access[index] : p->text_access;
    const char *name = p->name ? p->name->text : "_";
    if (p->atomic) return format("atomic %s *%s", type_string(p->atomic), named ? name : "");
    if (pointer_type(type)) return named ? format("%s%s", type_string(type), name) : type_string(type);
    const char *text;
    Type pattern = !type && f->scheme ? f->scheme->parameters[index].application : UNKNOWN;
    if (!type && !p->shape && f->scheme && !pattern) pattern = f->scheme->parameters[index].variable;
    if (p->shape) {
        const char *size = dimension(f, instance, index);
        if (type & LIST) text = type_string(element(type));
        else if (pattern) text = pattern_name(f->scheme, element(pattern));
        else if (!type && f->scheme && f->scheme->parameters[index].variable) {
            pattern = f->scheme->parameters[index].variable;
            text = f->scheme->formals[variable_index(pattern)].name->text;
            for (unsigned depth = list_depth(pattern); depth > 1; --depth) text = format("list(%s)", text);
        } else text = access_type(type, access);
        if (named && !string(type)) return format("%s %s[%s]", text, name, size);
        text = format("%s[%s]", text, size);
    } else if (pattern) text = pattern_name(f->scheme, pattern);
    else text = type == UNION_SLOT ? "union payload" : access_type(type, access);
    return named ? format("%s %s", text, name) : text;
}
