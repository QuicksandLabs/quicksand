#include "check.h"
#include "context.h"

Type checked_table(Token *site, Type key, Type item, bool flat) {
    _Static_assert(MAX_ARGS <= 64, "table parameters must fit in six bits");
    if (text_view_type(key) || text_view_type(list_leaf(item)))
        error(site, "string view cannot be stored as a whole string %s; use copy(view)", text_view_type(key) ? "key" : "value");
    if (pointer_type(key) || pointer_type(item)) unsupported(site, "storing a borrowed pointer in a table");
    Type flags = 0;
    if ((key & TYPE_VARIABLE) && !(key & LIST)) {
        flags |= TABLE_KEY_VARIABLE;
        key = variable_index(key);
    } else if (!table_scalar(key)) error(site, "a table key must be a number, bool or string");
    if (item & TYPE_VARIABLE) {
        flags |= TABLE_ITEM_VARIABLE;
        item = variable_index(item) | (item & (LIST | LIST_LEVELS));
    } else if (item && !table_scalar(list_leaf(item)))
        error(site, "expected a number, bool, string or list as a dictionary value");
    return table_layout(key, item, flat) | flags;
}

static bool dictionary(int mode) {
    return mode == BUILD_DICT || mode == BUILD_FLAT_DICT;
}

static void whole_text(Token *site, Type stored, Ref v, const char *part) {
    if (string(stored) && !text_view_type(stored) && (v.text_view || text_view_type(v.type)))
        error(site, "string view cannot be stored as a whole string %s; use copy(view)", part);
}

static void whole_key(Token *site, Ref table, Ref key) {
    whole_text(site, table_key(table.type), key, "key");
}

static void whole_item(Token *site, Ref table, Ref item) {
    whole_text(site, table_item(table.type), item, "value");
}

static void insert(Check *s, Token *site, Ref table, Ref key, Ref item, bool seeded) {
    whole_item(site, table, item);
    Instruction *op = emit(s, site, TABLE_PUT, table.slot, key.slot, item.slot, table.type);
    op->reasons = 1u << E_MEMORY;
    if (!seeded) op->reasons |= 1u << E_RANDOM;
    fallible(s, op, ERROR);
}

typedef struct {
    Ref key, value;
} Entry;

static Ref capture(Check *s, Node *n, Type expected) {
    Ref input = value(s, n, expected);
    if (!input.known && owned_type(input.type) && (n->kind == IDENT || n->kind == FIELD))
        return snapshot(s, n->token, input, false);
    return input;
}

static Entry table_pair(Check *s, Node *entry, Type expected) {
    Entry result = {0};
    result.key = capture(s, entry->a, expected ? table_key(expected) : UNKNOWN);
    if (entry->b) result.value = capture(s, entry->b, expected ? table_item(expected) : UNKNOWN);
    return result;
}

static Type table_context(Check *s, Node *n, Type expected) {
    Type type = n->type ? concrete_type(s, n->token, n->type) : table_type(expected) ? expected : UNKNOWN;
    if (type && (table_item(type) != UNKNOWN) != dictionary(n->mode))
        error(n->token, "dictionary and set literals have different types");
    if (type && n->mode >= BUILD_FLAT_DICT && !(type & FLAT_TABLE))
        error(n->token, "expected a flat table type");
    return type;
}

Ref table_literal(Check *s, Node *n, Type expected) {
    Type type = table_context(s, n, expected);
    Type key = UNKNOWN, item = UNKNOWN;
    int count = 0;
    for (Node *entry = n->a; entry; entry = entry->next)
        if (++count > MAX_SLOTS) error(n->token, "too many table entries");
    if (!count && !type) error(n->token, "empty table needs a key type, use dict(K, V) or set(K)");
    Entry *entries = allocate((size_t)count * sizeof(Entry));
    int index = 0;
    for (Node *entry = n->a; entry; entry = entry->next) {
        Entry pair = table_pair(s, entry, type);
        key = type_concrete_join(key, pair.key.type, entry->token);
        item = type_concrete_join(item, pair.value.type, entry->token);
        entries[index++] = pair;
    }
    if (!type) type = checked_table(n->token, key, item, n->mode >= BUILD_FLAT_DICT);
    Ref result = reference(slots(s, n->token, 1), type);
    if (!count) emit(s, n->token, TABLE_CLEAR, result.slot, 0, 0, type);
    index = 0;
    for (Node *entry = n->a; entry; entry = entry->next, ++index) {
        Entry pair = entries[index];
        Ref k = convert(s, entry->token, pair.key, table_key(type), false);
        Ref v = pair.value;
        if (v.type) v = convert(s, entry->token, v, table_item(type), false);
        whole_key(entry->token, result, k);
        whole_item(entry->token, result, v);
        if (index) insert(s, entry->token, result, k, v, true);
        else {
            uint64_t info = type | ((uint64_t)count << 32);
            Instruction *make = emit(s, n->token, TABLE_NEW, result.slot, k.slot, v.slot, info);
            make->reasons = (1u << E_MEMORY) | (1u << E_RANDOM);
            fallible(s, make, ERROR);
        }
    }
    return result;
}

void collect_table(Check *s, Node *n, Type expected, Ref *result) {
    Type type = table_context(s, n, expected);
    Entry pair = table_pair(s, n->a, type);
    result->type = type ? type : checked_table(n->token, pair.key.type, pair.value.type, false);
    whole_key(n->a->token, *result, pair.key);
    insert(s, n->token, *result, pair.key, pair.value, false);
}

Ref table_lookup(Check *s, Token *site, Ref table, Ref key, unsigned mode) {
    Type item = table_item(table.type);
    if (!item && !mode) error(site, "sets have no indexed values, use 'in' to test membership");
    key = convert(s, site, key, table_key(table.type) | (key.type & TAINT), false);
    Type type = (mode ? BOOL : item) | (key.type & TAINT) | table_taint(table.type);
    int slot = slots(s, site, 1);
    Instruction *op = emit(s, site, TABLE_GET, slot, table.slot, key.slot, mode | ((uint64_t)type << 32));
    if (!mode) fallible(s, op, NONE);
    return reference(slot, type);
}

Ref table_comparison(Check *s, Token *site, Operator op, Ref a, Ref b) {
    if (op == CONTAINS && table_type(b.type))
        return table_lookup(s, site, b, a, is(site, "not") ? LOOKUP_ABSENT : LOOKUP_MEMBER);
    if (!table_type(a.type) || !table_type(b.type) || (op != EQ && op != NE) ||
        (unqualified(a.type) & ~FLAT_TABLE) != (unqualified(b.type) & ~FLAT_TABLE))
        error(site, "incompatible comparison of %s and %s", type_string(a.type), type_string(b.type));
    int dst = slots(s, site, 1);
    emit(s, site, TABLE_EQUAL, dst, a.slot, b.slot, op == NE);
    return reference(dst, BOOL | table_taint(a.type) | table_taint(b.type));
}

Ref table_column_list(Check *s, Token *site, Ref table, bool values) {
    Type type = values ? table_item(table.type) : table_key(table.type);
    if (!type) error(site, "sets have no values");
    type = list_type(site, type) | table_taint(table.type);
    int dst = slots(s, site, 1);
    Instruction *collect = emit(s, site, TABLE_COLLECT, dst, table.slot, 0, type | (values ? TABLE_VALUES : 0));
    fallible(s, collect, ERROR);
    return reference(dst, type);
}

Ref table_projection(Check *s, Token *site, Ref table, int cursor, bool value) {
    Type type = (value ? table_item(table.type) : table_key(table.type)) | table_taint(table.type);
    Ref result = reference(slots(s, site, 1), type);
    emit(s, site, TABLE_READ, result.slot, table.slot, cursor, value | ((uint64_t)type << 32));
    return result;
}

void set_table_value(Check *s, Token *site, Ref table, int cursor, Ref item) {
    whole_item(site, table, item);
    if (s->guards) check_region_write(s, site, table.type, table.slot);
    emit(s, site, MUTATE_BINDING, table.slot, 0, 0, 0);
    fallible(s, emit(s, site, TABLE_REPLACE, table.slot, item.slot, cursor, table.type), ERROR);
    if (s->program->has_invariants) {
        for (Loop *loop = s->loop; loop; loop = loop->outer) {
            if (loop->table == table.slot && loop->cursor == cursor && loop->object)
                check_mutation(s, site, loop->object, loop->field);
        }
    }
}

int existing_entry(Check *s, Ref table, Node *key) {
    if (key->kind != IDENT) return 0;
    Variable *v = lookup(s, key->token, false);
    if (!v) return 0;
    for (Loop *loop = s->loop; loop; loop = loop->outer)
        if (loop->table == table.slot && loop->key == v) return loop->cursor;
    return 0;
}

static void protect_row(Check *s, Token *site, Ref table) {
    for (Loop *loop = s->loop; loop; loop = loop->outer) {
        ListPlace *path = loop->path;
        if (path && path->entry && path->entry->table.slot == table.slot)
            error(site, "cannot replace a table entry borrowed for iteration");
    }
}

TableEntry *table_entry(Check *s, Token *t, Ref table, Node *index, int cursor) {
    if (!(table_item(table.type) & LIST)) error(t, "expected a dictionary of lists");
    if (index && index->next) error(t, "a dictionary takes one key");
    protect_row(s, t, table);
    TableEntry *entry = allocate(sizeof(*entry));
    entry->table = table;
    entry->cursor = cursor ? cursor : existing_entry(s, table, index);
    if (index) entry->key = value(s, index, table_key(table.type));
    entry->original = entry->cursor ? table_projection(s, t, table, entry->cursor, true) :
                      table_lookup(s, t, table, entry->key, LOOKUP_VALUE);
    return entry;
}

void store_entry(Check *s, Token *t, TableEntry *entry) {
    if (entry->cursor) set_table_value(s, t, entry->table, entry->cursor, entry->original);
    else {
        if (s->guards) check_region_write(s, t, entry->table.type, entry->table.slot);
        emit(s, t, MUTATE_BINDING, entry->table.slot, 0, 0, 0);
        insert(s, t, entry->table, entry->key, entry->original, true);
    }
}

void set_table_entry(Check *s, Node *n, Variable *var, Ref table) {
    Node *target = n->a;
    Token *site = target->token;
    if (!var) error(site, "indexed assignment requires a named table");
    protect_row(s, site, table);
    Type item = table_item(table.type);
    if (!item) error(site, "sets require add() instead of indexed assignment");
    if (target->b->next) error(site, "a dictionary takes one key");
    int cursor = existing_entry(s, table, target->b);
    writable(s, var, site, !cursor);
    bool previous = var->borrowed;
    var->borrowed = true;
    Ref key = value(s, target->b, table_key(table.type));
    Ref old = reference(0, item);
    if (n->kind == UPDATE)
        old = cursor ? table_projection(s, site, table, cursor, true) : table_lookup(s, site, table, key, LOOKUP_VALUE);
    Ref value_ref = assign_operand(s, n, old);
    var->borrowed = previous;
    Variable *owner = var->owner ? var->owner : var;
    if (owner->ref.slot != table.slot) emit(s, site, MUTATE_BINDING, owner->ref.slot, 0, 0, 0);
    if (cursor) set_table_value(s, site, table, cursor, value_ref);
    else {
        emit(s, site, MUTATE_BINDING, table.slot, 0, 0, 0);
        if (n->kind != UPDATE) whole_key(site, table, key);
        insert(s, site, table, key, value_ref, n->kind == UPDATE);
        if (s->program->has_invariants && target->a->kind == FIELD) check_mutation(s, site, var, target->a);
    }
}

static Ref argument(Check *s, Node *call, Type expected) {
    if (!call->b || call->b->name || call->b->next || call->b->mode)
        error(call->name, "expected one positional argument");
    return value(s, call->b->a, expected);
}

static Ref change_table(Check *s, Node *n, Ref table) {
    Token *site = n->name;
    if (s->contract) error(site, "contract requires a pure method");
    Node *base = n->a;
    while (base->kind == FIELD) base = base->a;
    if (base->kind != IDENT || stored_type(s, n->a) != table.type)
        error(site, "mutating method requires a named table");
    Variable *root = lookup(s, base->token, false);
    if (!root) error(site, "mutating method requires a named table");
    writable(s, root, site, true);
    root->borrowed = true;
    bool clear = is(site, "clear");
    bool update = is(site, "update");
    Ref key = {0}, result = reference(0, VOID);
    if (clear) {
        if (n->b) error(site, "clear takes no arguments");
    } else key = argument(s, n, update ? table.type : table_key(table.type));
    root->borrowed = false;
    Variable *owner = root->owner ? root->owner : root;
    if (owner->ref.slot != table.slot) emit(s, site, MUTATE_BINDING, owner->ref.slot, 0, 0, 0);
    emit(s, site, MUTATE_BINDING, table.slot, 0, 0, 0);
    if (clear) emit(s, site, TABLE_CLEAR, table.slot, 0, 0, table.type);
    else if (update) {
        Instruction *op = emit(s, site, TABLE_UPDATE, table.slot, key.slot, 0, table.type);
        op->reasons = (1u << E_MEMORY) | (1u << E_RANDOM);
        fallible(s, op, ERROR);
    } else if (is(site, "add")) {
        whole_key(site, table, key);
        insert(s, site, table, key, (Ref){0}, false);
    }
    else {
        bool discard = is(site, "discard");
        bool pop = is(site, "pop");
        Type type = pop ? table_item(table.type) : table_key(table.type);
        int dst = slots(s, site, 1);
        Instruction *op = emit(s, site, TABLE_REMOVE, dst, table.slot, key.slot, discard | ((uint64_t)type << 32));
        fallible(s, op, ERROR | (discard ? 0 : NONE));
        if (pop) result = reference(dst, type | table_taint(table.type));
    }
    if (s->program->has_invariants && n->a->kind == FIELD) check_mutation(s, site, root, n->a);
    return result;
}

Ref table_method(Check *s, Node *n, Ref table) {
    Token *site = n->name;
    Type item = table_item(table.type);
    if (is(site, "len")) {
        if (n->b) error(site, "len takes no arguments");
        int dst = slots(s, site, 1);
        emit(s, site, LENGTH, dst, table.slot, 0, 0);
        return reference(dst, I32 | table_taint(table.type));
    }
    if (item && is(site, "get")) {
        Type expected = n->b && literal(n->b->a) ? table_key(table.type) : UNKNOWN;
        return table_lookup(s, site, table, argument(s, n, expected), LOOKUP_VALUE);
    }
    if (item && is(site, "items")) {
        if (n->b) error(site, "expected no arguments");
        return table_items(s, n, table);
    }
    if (item && (is(site, "values") || is(site, "keys"))) {
        if (n->b) error(site, "expected no arguments");
        return table_column_list(s, site, table, is(site, "values"));
    }
    if (!item && (is(site, "union") || is(site, "intersection") || is(site, "difference"))) {
        Ref other = argument(s, n, table.type);
        unsigned kind = is(site, "union") ? TABLE_UNION :
                        is(site, "intersection") ? TABLE_INTERSECTION : TABLE_DIFFERENCE;
        int dst = slots(s, site, 1);
        Instruction *op = emit(s, site, TABLE_COMBINE, dst, table.slot, other.slot,
                               kind | ((uint64_t)table.type << 32));
        op->reasons = (1u << E_MEMORY) | (1u << E_RANDOM);
        fallible(s, op, ERROR);
        return reference(dst, table.type);
    }
    if (is(site, "clear") || is(site, "update") || (item && is(site, "pop")) ||
        (!item && (is(site, "remove") || is(site, "discard") || is(site, "add"))))
        return change_table(s, n, table);
    error(site, "unknown method '%s' on %s", site->text, type_string(table.type));
}
