#include "trial_check.h"
#include "query.h"
#include "unicode.h"
#include <string.h>

static uint64_t pinned_value(TrialSite *source, Node *part) {
    if (record(source->type)) error(part->token, "a pin requires a scalar or literal strategy");
    if (source->pattern) error(part->token, "pattern strategies require an explicit literal alternative to pin");
    if (!literal(part)) error(part->token, "a pin requires a literal value");
    Literal input = parse_literal(part, source->type, UNKNOWN);
    uint64_t value = input.bits;
    if (input.type != source->type) {
        if (!type_concrete_subtype(input.type, source->type) || string(source->type) ||
            convert_bits(input.type, source->type, input.bits, &value) != VALID)
            error(part->token, "pin expects %s", type_string(source->type));
    }
    if (source->action == DRAW_CHOICE) {
        for (unsigned j = 0; j < source->alternatives; ++j) {
            if (!string(source->type)) {
                if (source->options[j] == value) return j;
            } else if (source->texts[j]->length == part->token->length &&
                       !memcmp(source->texts[j]->text, part->token->text, part->token->length)) return j;
        }
        error(part->token, "pinned value is not a one_of alternative");
    }
    uint64_t key = trial_order(source->type, value);
    if (key < source->low || key > source->high) error(part->token, "pin is outside the property range");
    return key;
}

static void pin_text(TrialPin *pin, Node *n) {
    Token *token = n->token;
    Type type = pin->site->type;
    if (n->kind != LITERAL || token->kind != STRING)
        error(token, "pin expects a %s literal", type_string(type));
    parse_literal(n, type, UNKNOWN);
    size_t capacity = token->length < TRIAL_DRAWS ? token->length : TRIAL_DRAWS;
    pin->items = allocate(capacity * sizeof(uint64_t));
    TrialSequence *layout = pin->site->sequence;
    for (size_t at = 0; at < token->length;) {
        const unsigned char *bytes = (const unsigned char *)token->text + at;
        uint32_t code = *bytes;
        size_t width = type == STR || type == ASCII ? 1 : decode_utf8(bytes, token->length - at, &code);
        if (!width) error(token, "invalid encoding for pinned text");
        pin->value += type == UTF16 ? 1 + (code >= 0x10000) : width;
        if (pin->value >= TRIAL_DRAWS) error(token, "pin exceeds the choice limit");
        if (layout->count) {
            unsigned index = 0;
            while (index < layout->count && layout->alphabet[index] != code) ++index;
            if (index == layout->count) error(token, "pinned text is outside the alphabet");
            code = index;
        } else if (code >= 0xe000) code -= 0x800;
        pin->items[pin->count++] = code;
        at += width;
    }
}

static void pin_sequence(TrialPin *pin, Node *n) {
    TrialSite *source = pin->site;
    if (source->sequence->length_only)
        error(n->token, "a composite list requires an explicit generator to pin");
    if (string(source->type)) pin_text(pin, n);
    else {
        if (n->kind != ARRAY) error(n->token, "pin expects a literal list");
        for (Node *a = n->a; a; a = a->next)
            if (++pin->value >= TRIAL_DRAWS) error(n->token, "pin exceeds the choice limit");
        pin->items = allocate(pin->value * sizeof(uint64_t));
        TrialSite item = {.type = element(source->type), .high = UINT64_MAX};
        for (Node *a = n->a; a; a = a->next)
            pin->items[pin->count++] = pinned_value(&item, a);
    }
    if (pin->value < source->low || pin->value > source->high)
        error(n->token, "pin is outside the property length range");
}

void trial_pin(Program *p, Instance *i, TrialSite *pin, TrialSite *draws) {
    TrialRow *row = pin->pin = allocate(sizeof(TrialRow));
    row->site = pin->node->token;
    bool direct = false;
    for (Node *child = i->function->body->a; child; child = child->next)
        if (child == pin->node) direct = true;
    if (!direct) error(row->site, "a pin belongs directly in the test body");
    unsigned total = 0;
    for (Node *part = pin->node->a; part; part = part->next) {
        TrialSite *target = NULL;
        for (TrialSite *site = draws; site; site = site->next) {
            if (!is(part->name, site->name->text)) continue;
            if (target) error(part->name, "ambiguous pinned property '%s'", part->name->text);
            target = site;
        }
        if (!target) error(part->name, "unknown pinned property '%s'", part->name->text);
        for (TrialPin *prior = row->fields; prior; prior = prior->next)
            if (prior->site == target) error(part->name, "duplicate pinned property '%s'", part->name->text);
        TrialPin *field = allocate(sizeof(TrialPin));
        field->name = part->name;
        field->site = target;
        if (target->sequence) pin_sequence(field, part->a);
        else field->value = pinned_value(target, part->a);
        total += 1 + field->count;
        if (total > TRIAL_DRAWS) error(part->token, "pin exceeds the choice limit");
        field->next = row->fields;
        row->fields = field;
        query_reference(p, i, part->name, target->name, target->type);
    }
}
