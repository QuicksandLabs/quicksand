#include "check.h"
#include "unicode.h"
#include "slice_bound.h"

Ref index_value(Check *s, Node *n, bool *relative) {
    if (n->next) error(n->next->token, "built-in indexing requires exactly one index");
    Ref index = value(s, n, UNKNOWN);
    if (!integer(index.type) || (index.type & WRAP)) error(n->token, "expected a checked integer index");
    if (unqualified(index.type) == U64) index = convert(s, n->token, index, I64, true);
    *relative = n->kind == UNARY && literal(n) && n->a->token->kind == NUMBER;
    if (*relative && !index.bits) error(n->token, "negative zero is not a valid index");
    if (s->exclusive) observe_index(s, n, index, *relative);
    return index;
}

Ref prefetch(Check *s, Node *n) {
    Token *name = n->a->token;
    Node *arg = n->b;
    if (!arg || arg->name || (arg->next && (arg->next->next ||
        (arg->next->name && !is(arg->next->name, "locality")))))
        error(name, "prefetch takes a list or string and an optional locality");
    Node *address = arg->a;
    bool indexed = address->kind == INDEX;
    Ref base = value(s, indexed ? address->a : address, UNKNOWN);
    if (!sequence(base.type)) error(address->token, "prefetch requires a list or string");
    if (row_record(base.type)) unsupported(address->token, "prefetch of a row list");
    bool relative = false;
    Ref index = indexed ? index_value(s, address->b, &relative) : (Ref){0};
    unsigned locality = 3;
    if (arg->next) {
        Ref level = value(s, arg->next->a, UNKNOWN);
        if (!integer(level.type) || !level.known || level.bits > 3)
            error(arg->next->token, "prefetch locality must be a constant integer from 0 to 3");
        locality = (unsigned)level.bits;
    }
    unsigned flags = base.type | (relative ? RELATIVE : 0) | (locality << 24);
    Instruction *op = emit(s, address->token, PREFETCH, 0, base.slot, index.slot, flags);
    if (indexed) fallible(s, op, PANIC);
    return reference(0, VOID);
}

static int scalar_items(Check *s, Token *site, Type type, Ref *items, int count) {
    if (count > MAX_ARGS || (!integer(type) && !floating(type) && unqualified(type) != BOOL)) return 0;
    int first = items[0].slot;
    bool dense = first > s->instance->arguments;
    for (int j = 0; j < count; ++j) {
        if (items[j].type != type) return 0;
        if (items[j].slot != first + j) dense = false;
    }
    if (dense) return first;
    if (count + 1 > MAX_SLOTS - s->instance->slots) return 0;
    first = slots(s, site, count);
    for (int j = 0; j < count; ++j) emit(s, site, COPY, first + j, items[j].slot, 0, type);
    return first;
}

Ref literal_list(Check *s, Node *n, Type expected, uint32_t shape, uint8_t policy) {
    _Static_assert(MAX_SLOTS < (LIST_LEVEL >> 8), "literal length must fit below the list depth");
    Type ty = expected & LIST ? element(expected) : UNKNOWN;
    int count = 0;
    for (Node *item = n->a; item; item = item->next) ++count;
    if (shape && (unsigned)count != shape)
        error(n->token, "fixed array requires %u elements, got %d", shape, count);
    if (!count && !ty) error(n->token, "empty list needs an element type, use list(int) or another annotation");
    Ref *items = allocate((size_t)count * sizeof(Ref));
    int index = 0;
    for (Node *item = n->a; item; item = item->next) {
        if (!(expected & LIST) && item->kind == ARRAY && !item->a) {
            ++index;
            continue;
        }
        Ref v = row_record(expected) ? row_value(s, item, ty) : value(s, item, expected & LIST ? ty : UNKNOWN);
        if (item->next && ((v.type & LIST) || record(v.type)) && (item->kind == IDENT || item->kind == FIELD))
            v = snapshot(s, item->token, v, false);
        if (ty && record(ty) && !record(ty)->tuple && record(v.type) != record(ty))
            error(item->token, "collection elements need the same concrete type, use a dynamic view for subclasses");
        ty = type_concrete_join(ty, v.type, item->token);
        items[index++] = v;
    }
    index = 0;
    for (Node *item = n->a; item; item = item->next, ++index)
        if (!items[index].type) items[index] = value(s, item, ty);
    Type list = list_type(n->token, ty);
    Record *row = row_record(list);
    if (shape && !row) {
        int first = scalar_items(s, n->token, ty, items, count);
        if (first) return fixed_storage(s, n->token, reference(first, ty), list, shape, policy, ARRAY_VALUES);
    }
    Ref result;
    if (shape) result = fixed_storage(s, n->token, (Ref){0}, list, shape, policy, ARRAY_ELEMENTS);
    else {
        result = reference(slots(s, n->token, 1), list);
        Instruction *make = emit(s, n->token, NEW_LIST, result.slot, 0, 0, ((unsigned)count << 8) | list_info(list));
        if (row) row_creation(s, make, row, policy, (unsigned)count);
        if (count) fallible(s, make, ERROR);
    }
    for (int i = 0; i < count; ++i) {
        Ref item = convert(s, n->token, items[i], ty, false);
        inherit_text_view_origins(&result, item);
        if (row) row_instruction(s, n->token, row, ROW_APPEND, result.slot, item.slot, 0, 0);
        else {
            Instruction *add = emit(s, n->token, APPEND, result.slot, item.slot, 0, list_info(list));
            if (!shape) fallible(s, add, ERROR);
        }
    }
    return result;
}

Ref collection(Check *s, Node *n, Type expected) {
    if (n->kind == ARRAY) return literal_list(s, n, expected, 0, n == s->row_source ? s->row_layout : 0);
    Ref base = value(s, n->a, UNKNOWN);
    if (n->b && !literal(n->b) && !row_record(base.type))
        base = preserve_operand(s, n->token, base, n->b);
    if (table_type(base.type)) {
        if (n->kind != INDEX || n->b->next) error(n->token, "a dictionary takes one key");
        int cursor = existing_entry(s, base, n->b);
        if (cursor && table_item(base.type)) {
            lookup(s, n->b->token, true);
            return table_projection(s, n->token, base, cursor, true);
        }
        Ref key = value(s, n->b, literal(n->b) ? table_key(base.type) : UNKNOWN);
        return table_lookup(s, n->token, base, key, LOOKUP_VALUE);
    }
    if (n->kind == INDEX && record(base.type) && !vector_type(base.type))
        return read_indices(s, n, base);
    if (!sequence(base.type)) error(n->token, "indexing requires a list or string");
    bool relative;
    if (n->kind == INDEX) {
        Ref index = index_value(s, n->b, &relative);
        if (row_record(base.type)) return row_get(s, n->token, base, index.slot, relative ? RELATIVE : 0, true);
        if (string(base.type) && base.known && index.known && !s->unevaluated) {
            uint64_t at = index.bits + (relative ? base.text->imm : 0);
            if (at >= base.text->imm) constant_failure(s, n->token, P_INDEX);
            if (wide_string(base.type))
                return constant(s, n->token, element(base.type), read_unit16(base.text->text + at * 2));
            return constant(s, n->token, element(base.type), (unsigned char)base.text->text[at]);
        }
        int dst = slots(s, n->token, 1);
        unsigned flags = list_info(base.type) | (relative ? RELATIVE : 0);
        fallible(s, emit(s, n->token, GET, dst, base.slot, index.slot, flags), PANIC);
        Ref result = reference(dst, element(base.type));
        if (result.text_view || result.contains_views) inherit_text_view_origins(&result, base);
        return result;
    }
    int dst = slots(s, n->token, 1);
    int args = slots(s, n->token, 2);
    Node *bounds[] = {n->b, n->c};
    unsigned flags = row_record(base.type) ? LIST : list_info(base.type);
    unsigned negative[] = {RELATIVE, REL_END};
    int64_t indices[2]={0};
    bool known_bounds[2]={false,false};
    bool known=true;
    for (int i = 0; i < 2; ++i) {
        if (!bounds[i]) {
            flags |= i ? OMIT_END : OMIT_START;
            emit(s, n->token, CONSTANT, args + i, 0, 0, 0);
            continue;
        }
        Ref bound = index_value(s, bounds[i], &relative);
        if (relative) flags |= negative[i];
        known &= bound.known;
        known_bounds[i]=bound.known;
        if (bound.known) indices[i]=signed_bits(bound.bits);
        emit(s, bounds[i]->token, COPY, args + i, bound.slot, 0, bound.type);
    }
    FormatSliceRequest *format=s->format_slice;
    if (format && format->node==n && (base.type&LIST) && list_depth(base.type)==1) {
        Type item=element(base.type);
        if (integer(item) || floating(item) || unqualified(item)==BOOL) {
            uint32_t upper=base.shape?base.shape:MAX_LENGTH;
            bool start=known_bounds[0] && indices[0]>=0;
            bool end=known_bounds[1] && indices[1]>=0 && (uint64_t)indices[1]<=MAX_LENGTH;
            uint32_t lower=start?(indices[0]>MAX_LENGTH?MAX_LENGTH:(uint32_t)indices[0]):0;
            uint32_t stop=end?(uint32_t)indices[1]:0;
            uint32_t bound=scalar_snapshot_upper(upper,lower,start,stop,end,flags);
            if (bound<MAX_LENGTH) format->upper_plus_one=bound+1;
        }
    }
    FixedSliceRequest *fixed=s->fixed_slice;
    SliceWindow window;
    if (fixed && fixed->node==n && base.type==fixed->type && base.shape && known &&
        base.shape<=MAX_LENGTH && fixed->shape<=MAX_ARGS &&
        contiguous_window(base.shape,indices[0],indices[1],flags,&window)==R_OK &&
        window.length==fixed->shape && 2*fixed->shape+1<=(unsigned)(MAX_SLOTS-s->instance->slots)) {
        int first=slots(s,n->token,(int)fixed->shape);
        Type item=element(base.type);
        for (unsigned j=0;j<fixed->shape;++j) {
            Ref index=constant(s,n->token,I64,window.first+j);
            fallible(s,emit(s,n->token,GET,first+(int)j,base.slot,index.slot,list_info(base.type)),PANIC);
        }
        fixed->handled=true;
        return fixed_storage(s,n->token,reference(first,item),fixed->type,fixed->shape,fixed->policy,ARRAY_VALUES);
    }
    bool encoded = unqualified(base.type) == UTF8 || wide_string(base.type);
    if (row_record(base.type)) s->instance->has_row_slices = true;
    if ((base.type & LIST) && list_depth(base.type) == 1 && !row_record(base.type)) {
        Type item = element(base.type);
        s->instance->has_scalar_slices |= integer(item) || floating(item) || unqualified(item) == BOOL;
    }
    fallible(s, emit(s, n->token, VIEW, dst, base.slot, args, flags), PANIC | (encoded ? ERROR : 0));
    Ref result = reference(dst, base.type);
    if (string(base.type)) return immutable_text_view(s, result, base);
    inherit_text_view_origins(&result, base);
    // For small dynamically bounded fixed arrays on AMD64 use the
    // ordinary loan analysis for the intermediate span, then fill the
    // final scalar payload. The extent check precedes every element
    // read; a larger or smaller range is still an OutOfBounds panic.
    // The RISC backends already lower this to a direct span-copy loop.
    if (fixed && fixed->node==n && base.type==fixed->type && base.shape && !known &&
        s->program->arch==ARCH_AMD64 && !s->program->coverage && !s->program->testing &&
        fixed->shape<=MAX_ARGS &&
        2*fixed->shape+5<=(unsigned)(MAX_SLOTS-s->instance->slots)) {
        require_shape(s,n->token,(Param){.shape=fixed->shape},&result,NULL);
        int first=slots(s,n->token,(int)fixed->shape);
        Type item=element(base.type);
        for (unsigned j=0;j<fixed->shape;++j) {
            Ref index=constant(s,n->token,I64,j);
            fallible(s,emit(s,n->token,GET,first+(int)j,result.slot,index.slot,list_info(base.type)),PANIC);
        }
        fixed->handled=true;
        return fixed_storage(s,n->token,reference(first,item),fixed->type,fixed->shape,fixed->policy,ARRAY_VALUES);
    }
    return result;
}

static void branch_if(Check *s, Token *t, Operator op, Ref a, Ref b, Label *target) {
    emit(s, t, IF_COMPARE, 0, a.slot, b.slot, a.type | (op << 8))->target = target;
}

static bool read_only_iteration(Instruction *first, Instruction *entry, Ref base, Ref index) {
    Type item = element(base.type);
    if (!integer(item) && !floating(item) && unqualified(item) != BOOL) return false;
    for (Instruction *op = first; op; op = op->next) {
        if (op == entry || op->op == IF_TAG || op->op == IF_REASON) continue;
        if (op->dst == base.slot) return false;
        if (op->a == base.slot && (op->op == POP || op->op == REMOVE)) return false;
        if ((op->a == index.slot || op->b == index.slot || op->c == index.slot) &&
            !(op->op == GET && op->a == base.slot && op->b == index.slot && !op->reasons)) return false;
    }
    return true;
}

Ref iteration_item(Check *s, Token *t, Variable *v) {
    int base = v->collection;
    if (table_type(v->collection_type))
        return table_projection(s, t, reference(base, v->collection_type), v->index, true);
    if (row_record(v->collection_type))
        return row_get(s, t, reference(base, v->collection_type), v->index, v->column * ROW_COLUMN, false);
    ListPlace *path = v->path;
    if (path) {
        base = path->base;
        Type type = v->collection_type + path->count * LIST_LEVEL;
        for (unsigned j = 0; j < path->count; ++j) {
            int dst = slots(s, t, 1);
            unsigned flags = list_info(type) | (path->relative & (1u << j) ? RELATIVE : 0);
            fallible(s, emit(s, t, GET, dst, base, path->indices + (int)j, flags), PANIC);
            base = dst;
            type = element(type);
        }
    }
    int dst = slots(s, t, 1);
    Instruction *op = emit(s, t, GET, dst, base, v->index, list_info(v->collection_type));
    if (path && path->count) fallible(s, op, PANIC);
    Ref result = reference(dst, v->ref.type);
    inherit_text_view_origins(&result, v->ref);
    return result;
}

static ListPlace *iteration_path(Check *s, Node *receiver) {
    Node *root = receiver;
    unsigned count = 0;
    while (root->kind == INDEX) {
        ++count;
        root = root->a;
    }
    if (!count && root->kind == IDENT) {
        Variable *var = lookup(s, root->token, false);
        if (!var || (!var->collection && !row_record(var->ref.type))) return NULL;
    }
    Type type = stored_type(s, root);
    if (table_type(type) && count) {
        --count;
        type = table_item(type);
    }
    if (list_depth(type) <= count || view_list(type)) return NULL;
    ListPlace *path = allocate(sizeof(*path));
    *path = list_place(s, receiver, LIST_ITERATE);
    return path;
}

static bool stable_path(Instruction *entry, ListPlace *path, Ref base, Ref index) {
    for (Instruction *op = entry->next; op; op = op->next) {
        if (op->dst == path->base || ((op->op == POP || op->op == REMOVE) && op->a == path->base)) return false;
    }
    for (Instruction **link = &entry->next; *link; link = &(*link)->next) {
        Instruction *op = *link;
        int slot = path->base;
        unsigned j = 0;
        for (; j < path->count; ++j) {
            if (!op || op->op != GET || op->a != slot || op->b != path->indices + (int)j) break;
            slot = op->dst;
            op = op->next;
        }
        if (j == path->count && op && op->op == GET && op->a == slot && op->b == index.slot) {
            op->a = base.slot;
            op->target = NULL;
            op->reasons = 0;
            op->handled = 0;
            *link = op;
        }
    }
    return true;
}

static void borrow_table_value(Check *s, Token *name, Ref table, Ref cursor, bool readonly) {
    if (is(name, "_")) return;
    Type type = table_item(table.type) | table_taint(table.type);
    Ref ref = reference(slots(s, name, 1), type);
    Variable *var = declare(s, name, ref, readonly);
    var->parameter = true;
    var->collection = table.slot;
    var->index = cursor.slot;
    var->collection_type = table.type;
}

static void table_bindings(Check *s, Loop *loop, Node *n, Node *receiver, Node *second, Ref base, Ref index, Variable *source) {
    bool values = receiver != n->b && is(n->b->name, "values");
    bool pairs = receiver != n->b && is(n->b->name, "items");
    if (pairs != (second != NULL) || (second && second->next))
        error(n->token, "dictionary items() requires a key and a value binding");
    if (receiver != n->b && !table_item(base.type)) error(n->token, "expected a dictionary");
    if (source && receiver->kind == FIELD) {
        loop->object = source;
        loop->field = receiver;
    }
    loop->table = base.slot;
    loop->cursor = index.slot;
    bool readonly = source && source->immutable;
    if (values) borrow_table_value(s, n->name, base, index, readonly);
    else if (!is(n->name, "_")) {
        Ref key = table_projection(s, n->name, base, index.slot, false);
        loop->key = declare(s, n->name, key, true);
        loop->key->parameter = true;
    }
    if (second) borrow_table_value(s, second->token, base, index, readonly);
}

static void tuple_bindings(Check *s, Node *n, Node *second, Ref base, int index, Variable *source) {
    Record *r = row_record(base.type);
    if (!r || !r->tuple) error(second->token, "multiple loop variables require a collection of pairs or tuples");
    int count = 1;
    for (Node *extra = second; extra; extra = extra->next) ++count;
    if (r->count != count) error(second->token, "expected %d loop variables for this tuple", r->count);
    for (int j = 0; j < count; ++j) {
        Token *name = j ? second->token : n->name;
        if (j) second = second->next;
        if (is(name, "_")) continue;
        if (callable_view_rule(r->fields[j].type)) {
            Ref item = row_get(s, name, base, index, (unsigned)(j + 1) * ROW_COLUMN, false);
            declare(s, name, item, true)->parameter = true;
            continue;
        }
        Ref ref = reference(slots(s, name, 1), r->fields[j].type | (base.type & TAINT));
        Variable *var = declare(s, name, ref, source && source->immutable);
        var->parameter = true;
        var->path = s->loop->path;
        var->collection = base.slot;
        var->index = index;
        var->collection_type = base.type;
        var->column = (uint16_t)(j + 1);
    }
}

static Ref copy_yield(Check *s, Token *name, Ref value, Type taint) {
    if (is(name, "_")) return (Ref){0};
    Ref binding = reference(slots(s, name, value_slots(value.type)), value.type | taint);
    emit(s, name, COPY, binding.slot, value.slot, 0, binding.type);
    inherit_text_view_origins(&binding, value);
    if (binding.text_view) binding.access = TEXT_READ;
    return binding;
}

static Type generator_binding(Check *s, Token *name, Node *names, Node *element, Type taint, Variable *scope) {
    Ref yielded = value(s, element, UNKNOWN);
    if (linear(yielded.type)) unsupported(element->token, "a linear value from a generator that a loop consumes");
    if (!names) {
        Ref binding = copy_yield(s, name, yielded, taint);
        leave(s, scope);
        if (binding.slot) declare(s, name, binding, false)->parameter = true;
        return (yielded.type | taint) & TAINT;
    }

    Record *tuple = record(yielded.type);
    if (!tuple || !tuple->tuple) error(element->token, "generator destructuring requires a yielded tuple");
    int count = 1;
    for (Node *p = names; p; p = p->next) ++count;
    if (tuple->count != count) error(names->token, "expected %d loop variables for this tuple", tuple->count);
    Ref *bindings = allocate((size_t)count * sizeof(Ref));
    Type control = (yielded.type | taint) & TAINT;
    Node *next = names;
    for (int j = 0; j < count; ++j) {
        Ref part = field_ref(yielded, tuple->fields[j]);
        Token *target = j ? next->token : name;
        if (j) next = next->next;
        bindings[j] = copy_yield(s, target, part, control);
        taint |= part.type & TAINT;
    }
    leave(s, scope);
    next = names;
    for (int j = 0; j < count; ++j) {
        Token *target = j ? next->token : name;
        if (j) next = next->next;
        if (bindings[j].slot) declare(s, target, bindings[j], false)->parameter = true;
    }
    return (control | taint) & TAINT;
}

static Type generator_chain(Check *s, Node *output, Node *first, Type taint, Variable *scope, Label *step) {
    if (output == first) return taint;
    Node *input = output->b;
    taint = generator_chain(s, input, first, taint, scope, step);
    if (input->c) taint |= branch_condition(s, input->token, IF_FALSE, input->c, step, 0).type & TAINT;
    return generator_binding(s, output->name, output->d, input->a, taint, scope);
}

static Node *innermost_replaced(Node *output, Node *innermost, Node *replacement) {
    if (output == innermost) return replacement;
    Node *copy = allocate(sizeof(Node));
    *copy = *output;
    copy->b = innermost_replaced(output->b, innermost, replacement);
    return copy;
}

typedef struct {
    Node *output, *n, *consumer;
    Ref result;
    Instruction *make;
    Type expected;
    bool list, sum, quantify, universal;
} YieldCollect;

static void collect_yield(Check *s, YieldLoop *y, Ref item) {
    YieldCollect *c = y->data;
    Node *n = c->n, *output = c->output, *second = n->d;
    Token *t = n->token;
    Type taint = item.type & TAINT;
    if (c->quantify) second = NULL;
    if (second) {
        Record *tuple = record(item.type);
        int count = 1;
        for (Node *extra = second; extra; extra = extra->next) ++count;
        if (!tuple || !tuple->tuple || tuple->count != count)
            error(second->token, "generator destructuring requires a matching yielded tuple");
        for (int j = 0; j < count; ++j) {
            Token *name = j ? second->token : n->name;
            if (j) second = second->next;
            Ref binding = copy_yield(s, name, field_ref(item, tuple->fields[j]), taint);
            if (binding.slot) declare(s, name, binding, false)->parameter = true;
        }
    } else {
        Ref binding = copy_yield(s, n->name, item, taint);
        if (binding.slot) declare(s, n->name, binding, false)->parameter = true;
    }
    Label *step = s->loop->step;
    taint = generator_chain(s, output, n, taint, s->loop->scope, step);
    if (c->quantify) {
        Reason previous = s->contract;
        if (!previous || previous == P_ASSERT) s->contract = P_INVARIANT;
        Ref test = predicate(s, output->a);
        s->contract = previous;
        c->result.type |= (test.type | taint) & TAINT;
        emit(s, output->token, COPY, c->result.slot, test.slot, 0, BOOL);
        jump(s, output->token, c->universal ? IF_FALSE : IF_TRUE, c->result.slot, y->end);
        return;
    }
    if (output->c) {
        Ref filter = branch_condition(s, output->token, IF_FALSE, output->c, step, 0);
        if (output->kind == GENERATOR || output != n) taint |= filter.type & TAINT;
    }
    if (c->consumer) {
        generator_binding(s, c->consumer->name, c->consumer->a, output->a, taint, s->loop->scope);
        statement(s, c->consumer->d);
    } else if (c->sum) {
        Ref yielded = refined_value(value(s, output->a, UNKNOWN));
        if (!integer(yielded.type) && !floating(yielded.type))
            error(output->a->token, "sum over a generator requires numeric values");
        c->result.type = yielded.type | taint;
        Ref added = math_op(s, output->token, ADD, c->result, yielded);
        emit(s, output->token, COPY, c->result.slot, added.slot, 0, c->result.type);
    } else {
        Type expected = c->expected;
        Ref v = value(s, output->a, expected & LIST ? element(expected) : UNKNOWN);
        if (linear(v.type)) unsupported(output->a->token, "collecting linear values from a generator function");
        Type type = list_type(output->token, v.type) | taint;
        if (row_record(type)) unsupported(t, "collecting records from a generator function into a row list");
        if (c->result.type && (c->result.type & ~TAINT) != (type & ~TAINT))
            error(output->a->token, "a list collected from a generator function needs one element type");
        c->result.type = type | (c->result.type & TAINT);
        inherit_text_view_origins(&c->result, v);
        c->make->imm = list_info(c->result.type);
        fallible(s, emit(s, output->token, APPEND, c->result.slot, v.slot, 0, list_info(c->result.type)), ERROR);
    }
}

static Ref yielding_iteration(Check *s, Node *output, Node *n, Node *consumer, Function *f, Variable *paused,
                              Type expected, bool materialize) {
    Token *t = n->token;
    if (n->a && n->a->kind == FOR_CLAUSE) unsupported(t, "several for clauses over a generator function");
    if (n->bound || (consumer && (consumer->bound || consumer->invariants)))
        unsupported(t, "bounds or invariants on a loop over a generator function");
    bool collect = output->kind == COMPREHENSION || materialize;
    bool list = collect && (materialize || output->mode == BUILD_LIST);
    if (collect && !list) unsupported(output->token, "a dictionary or set built from a generator function");
    YieldCollect c = {.output = output, .n = n, .consumer = consumer, .expected = expected, .list = list,
                      .quantify = output->kind == QUANTIFIER,
                      .sum = output->kind == GENERATOR && !materialize && !consumer};
    c.universal = c.quantify && is(output->token, "every");
    if (collect) {
        c.result.slot = slots(s, t, 1);
        c.make = emit(s, t, NEW_LIST, c.result.slot, 0, 0, 0);
    } else if (c.quantify || c.sum) {
        c.result = constant(s, t, c.quantify ? BOOL : UNKNOWN, c.quantify && c.universal);
        c.result.known = false;
    }
    YieldLoop y = {.loop = consumer ? consumer : output, .each = collect_yield, .data = &c};
    if (paused) drive_paused(s, paused, &y);
    else drive_generator(s, n->b, f, &y);
    if (collect && !c.result.type) error(t, "a list collected from a generator function that never yields has no element type");
    if (c.sum && !y.typed) error(t, "a sum over a generator function that never yields has no type");
    return c.result;
}

static Ref iteration(Check *s, Node *n, Type expected, bool materialize) {
    Node *consumer = n->kind == EACH && n->b->kind == GENERATOR ? n : NULL;
    if (consumer) {
        if (consumer->unroll || consumer->peel ||
            consumer->alignment || consumer->interleave || (s->switching && s->switching->b == consumer))
            unsupported(consumer->token, "loop directives on immediate generator iteration");
        n = consumer->b;
    }
    Node *output = n;
    bool quantify = output->kind == QUANTIFIER;
    if (quantify && output->b->kind == GENERATOR && s->contract)
        unsupported(output->token, "a generator source in a contract quantifier");
    unsigned stages = 0;
    while ((n->kind == GENERATOR || n->kind == COMPREHENSION || n->kind == QUANTIFIER) && n->b->kind == GENERATOR) {
        if (++stages >= MAX_DEPTH) error(n->token, "generator chain too deep");
        n = n->b;
    }
    Function *driver = n->kind != EACH || consumer ? yielding_function(s, n->b) : NULL;
    if (driver) return yielding_iteration(s, output, n, consumer, driver, NULL, expected, materialize);
    Variable *paused = n->kind != EACH || consumer ? paused_variable(s, n->b) : NULL;
    if (paused) return yielding_iteration(s, output, n, consumer, NULL, paused, expected, materialize);
    Token *t = n->token;
    bool range = n->b->kind == RANGE;
    bool collect = output->kind == COMPREHENSION || materialize;
    bool list = collect && (materialize || output->mode == BUILD_LIST);
    bool sum = output->kind == GENERATOR && !materialize && !consumer;
    bool universal = is(output->token, "every");
    bool table = false;
    Node *second = collect || sum || consumer || (quantify && output != n) ? n->d : n->kind == EACH ? n->a : NULL;
    Node *receiver = n->b;
    bool reverse = reverse_iterator_expression(receiver);
    if (reverse) {
        if (receiver->b) error(receiver->name, "reverse_iter expects no arguments");
        if (n->alignment || n->unroll || n->peel || n->interleave || (s->switching && s->switching->b == n))
            unsupported(receiver->name, "optimization directives on reverse iteration");
        receiver = receiver->a;
    }
    if (receiver->kind == METHOD && !receiver->b &&
        (is(receiver->name, "items") || is(receiver->name, "keys") || is(receiver->name, "values")) &&
        (table_type(stored_type(s, receiver->a)) || (second && is(receiver->name, "items"))))
        receiver = receiver->a;
    Variable *scope = s->vars, *source = NULL;
    bool was_borrowed = false;
    ListPlace *path = NULL;
    Ref index, limit, base = {0}, result = {0};
    bool bounded = false;
    Instruction *begin = NULL, *end = NULL;
    Type item;
    if (range) {
        Ref lo = value(s, n->b->a, UNKNOWN);
        Ref hi = value(s, n->b->b, UNKNOWN);
        item = type_concrete_join(lo.type, hi.type, t);
        if (item & TAINT) error(t, "tainted range endpoints must be parsed or bounded");
        if (!integer(item)) error(t, "range endpoints must be integers");
        lo = convert(s, t, lo, item, false);
        hi = convert(s, t, hi, item, false);
        bounded = lo.known && hi.known;
        Type counter = width(item) < 64 ? I64 : item;
        index = reference(slots(s, t, 1), counter);
        limit = reference(slots(s, t, 1), counter);
        emit(s, t, COPY, index.slot, lo.slot, 0, counter);
        emit(s, t, COPY, limit.slot, hi.slot, 0, counter);
    } else {
        Variable *views = named_view_list(s, receiver);
        if (!views) path = iteration_path(s, receiver);
        base = path ? path->target : views ? views->ref : value(s, receiver, UNKNOWN);
        table = table_type(base.type);
        if (reverse && (!sequence(base.type) || view_list(base.type)))
            error(t, "reverse_iter requires a list or string");
        if (!table && !reverse && n->kind == EACH && output == n && !consumer && !n->a && generator_of(base.type)) {
            iterate_generator_value(s, n, base);
            leave(s, scope);
            return result;
        }
        if (!table && !sequence(base.type)) error(t, "expected a range, list or string, dictionary or set");
        if (table && (n->unroll || (n->kind == EACH && (n->peel || n->interleave))))
            error(t, "loop directives require a counted range or a sequential collection");
        item = table ? table_key(base.type) | table_taint(base.type) : element(base.type);
        Node *root = receiver;
        while (root->kind == FIELD) root = root->a;
        if (path) {
            source = path->root;
            was_borrowed = path->borrowed;
        } else if (root->kind == IDENT) {
            source = lookup(s, root->token, true);
            was_borrowed = source->borrowed;
            source->borrowed = true;
        }
        index = reference(slots(s, t, 1), I64);
        begin = emit(s, t, CONSTANT, index.slot, 0, 0, 0);
        limit = reference(slots(s, t, 1), table ? BOOL : I64);
        if (!table) end = emit(s, t, LENGTH, limit.slot, base.slot, 0, 0);
        if (reverse) {
            begin->op = LENGTH;
            begin->a = base.slot;
            end->op = CONSTANT;
            end->a = 0;
        }
    }
    Instruction *make = NULL;
    if (collect && s->clause_result) {
        result = *s->clause_result;
        make = s->clause_make;
        s->clause_result = NULL;
    } else if (collect) {
        result.slot = slots(s, t, 1);
        make = emit(s, t, list ? NEW_LIST : TABLE_CLEAR, result.slot, 0, 0, 0);
    }
    if (sum && s->clause_result) {
        result = *s->clause_result;
        s->clause_result = NULL;
    } else if (quantify || sum) {
        result = constant(s, t, quantify ? BOOL : UNKNOWN, quantify && universal);
        result.known = false;
    }
    bounded |= base.shape != 0;
    bool consumer_bounded = false;
    Ref remaining = s->clause_remaining ? *s->clause_remaining :
                    loop_limit(s, consumer ? consumer->bound : n->bound, consumer ? &consumer_bounded : &bounded);
    s->clause_remaining = NULL;
    Loop loop = {.step = label(), .end = label(), .node = consumer ? consumer : output, .outer = s->loop,
                 .scope = s->vars, .path = path, .clause = s->clause_loop,
                 .entry_clock = s->write_clock, .carried = {table || reverse ? 0 : index.slot, table || reverse ? 0 : limit.slot},
                 .source = range ? -1 : table || reverse ? 0 : base.slot, .remaining = remaining.slot};
    s->clause_loop = false;
    Label *source_step = consumer && consumer->invariants ? label() : loop.step;
    s->loop = &loop;
    if (source) observe_text_view(s, source, t);
    Label *start = label();
    start->alignment = n->alignment;
    invariants(s, consumer ? consumer : n);
    if (table) {
        emit(s, t, TABLE_STEP, limit.slot, base.slot, index.slot, 0);
        jump(s, t, IF_FALSE, limit.slot, loop.end);
    } else branch_if(s, t, reverse ? LE : range ? GT : GE, index, limit, loop.end);
    Instruction *entry = s->instance->last;
    unsigned previous_index = s->instance->reason_mask & (1u << P_INDEX);
    loop_header(s, &loop, start);
    start->unroll = n->unroll;
    if (n->kind == EACH) {
        start->peel = (uint16_t)n->peel;
        start->interleave = n->interleave;
    }
    start->counted = !table;
    start->bounded_loop = bounded;
    start->first_slot = (uint16_t)s->instance->slots;
    if (loop_directive(start)) s->instance->last->token = t;
    charge_iteration(s, consumer ? NULL : n->bound, remaining, true);
    if (reverse) {
        Ref one = constant(s, t, I64, 1);
        emit(s, t, MATH, index.slot, index.slot, one.slot, I64 | (SUB << 8));
    }
    if (table) table_bindings(s, &loop, n, receiver, second, base, index, source);
    else if (reverse) {
        if (linear(item)) error(t, "a reverse iterator cannot yield linear values");
        if (second || !is(n->name, "_")) {
            Variable projection = {.path = path, .collection = (uint16_t)base.slot, .index = (uint16_t)index.slot,
                                   .collection_type = base.type, .ref = reference(0, item)};
            Ref yielded = iteration_item(s, t, &projection);
            if (!second) {
                Ref binding = copy_yield(s, n->name, yielded, item & TAINT);
                declare(s, n->name, binding, false)->parameter = true;
            } else {
                Record *tuple = record(yielded.type);
                int count = 1;
                for (Node *extra = second; extra; extra = extra->next) ++count;
                if (!tuple || !tuple->tuple || tuple->count != count)
                    error(second->token, "reverse iterator destructuring requires a matching tuple");
                for (int j = 0; j < count; ++j) {
                    Token *name = j ? second->token : n->name;
                    if (j) second = second->next;
                    Ref binding = copy_yield(s, name, field_ref(yielded, tuple->fields[j]), item & TAINT);
                    if (binding.slot) declare(s, name, binding, false)->parameter = true;
                }
            }
        }
    }
    else if (second) tuple_bindings(s, n, second, base, index.slot, source);
    else if (!is(n->name, "_")) {
        int dst = slots(s, t, 1);
        bool readonly = string(base.type) ? base.access == TEXT_READ : source && source->immutable;
        readonly = s->instance->function->parallel || (!range && readonly);
        Ref binding = reference(dst, item);
        if (binding.text_view || binding.contains_views || record(binding.type)) inherit_text_view_origins(&binding, base);
        Variable *var = declare(s, n->name, binding, readonly || binding.text_view);
        var->parameter = true;
        if (range) emit(s, t, COPY, dst, index.slot, 0, item);
        else if (view_list(base.type)) {
            emit(s, n->b->token, READ_BINDING, 0, base.slot, 0, 0);
            emit(s, t, VIEW_AT, dst, base.slot, index.slot, 0);
            emit(s, n->name, WRITE_BINDING, dst, 0, 0, 0);
            track_view(s, var, view_owners(s, source));
        } else {
            var->path = path;
            var->collection = base.slot;
            var->index = index.slot;
            var->collection_type = base.type;
            var->collection_access = base.access;
        }
    }
    if (quantify) {
        Type taint = generator_chain(s, output, n, item & TAINT, scope, loop.step);
        Reason previous = s->contract;
        if (!previous || previous == P_ASSERT) s->contract = P_INVARIANT;
        Ref test = predicate(s, output->a);
        s->contract = previous;
        result.type |= (test.type | taint) & TAINT;
        emit(s, output->token, COPY, result.slot, test.slot, 0, BOOL);
        jump(s, output->token, universal ? IF_FALSE : IF_TRUE, result.slot, loop.end);
    } else if (collect || sum || consumer) {
        Node *clauses = n->a && n->a->kind == FOR_CLAUSE ? n->a : NULL;
        bool chained = clauses && n != output;
        Type taint = chained ? item & TAINT : generator_chain(s, output, n, item & TAINT, scope, source_step);
        if (chained) {
            if (n->c) taint |= branch_condition(s, n->token, IF_FALSE, n->c, source_step, 0).type & TAINT;
        } else if (output->c) {
            Ref filter = branch_condition(s, output->token, IF_FALSE, output->c, source_step, 0);
            if (output->kind == GENERATOR || output != n) taint |= filter.type & TAINT;
        }
        if (clauses && consumer) {
            Node clause = *clauses;
            clause.kind = GENERATOR;
            Node inner = *consumer;
            inner.b = innermost_replaced(output, n, &clause);
            s->clause_loop = true;
            if (consumer->bound) s->clause_remaining = &remaining;
            iteration(s, &inner, expected, materialize);
        } else if (clauses) {
            Node clause = *clauses;
            clause.kind = chained ? GENERATOR : output->kind;
            clause.mode = chained ? 0 : output->mode;
            result.type |= taint;
            s->clause_result = &result;
            s->clause_make = make;
            result = iteration(s, innermost_replaced(output, n, &clause), expected, materialize);
        } else if (consumer) {
            generator_binding(s, consumer->name, consumer->a, output->a, taint, scope);
            charge_iteration(s, consumer->bound, remaining, false);
            statement(s, consumer->d);
            leave(s, scope);
        } else if (sum) {
            Ref yielded = refined_value(value(s, output->a, UNKNOWN));
            if (!integer(yielded.type) && !floating(yielded.type))
                error(output->a->token, "sum over a generator requires numeric values");
            result.type = yielded.type | taint;
            Ref added = math_op(s, output->token, ADD, result, yielded);
            emit(s, output->token, COPY, result.slot, added.slot, 0, result.type);
        } else if (list) {
            Ref v = row_record(expected) ? row_value(s, output->a, element(expected)) :
                    value(s, output->a, expected & LIST ? element(expected) : UNKNOWN);
            result.type = list_type(output->token, v.type) | taint;
            inherit_text_view_origins(&result, v);
            Record *row = row_record(result.type);
            if (row) {
                row_creation(s, make, row, output == s->row_source ? s->row_layout : 0, 0);
                fallible(s, row_instruction(s, output->token, row, ROW_APPEND, result.slot, v.slot, 0, 0), ERROR);
            } else {
                make->imm = list_info(result.type);
                fallible(s, emit(s, output->token, APPEND, result.slot, v.slot, 0, list_info(result.type)), ERROR);
            }
        } else {
            collect_table(s, output, expected, &result);
            result.type |= taint;
            make->imm = result.type;
        }
    } else {
        statement(s, n->d);
    }
    bind_label(s, loop.step);
    invariants(s, consumer ? consumer : n);
    if (source_step != loop.step) bind_label(s, source_step);
    bool stable = !path || !path->count || stable_path(entry, path, base, index);
    if (path && path->count && stable && !previous_index) {
        unsigned index_failure = 0;
        for (Instruction *op = entry->next; op; op = op->next)
            index_failure |= op->reasons & ~op->handled;
        if (!(index_failure & (1u << P_INDEX))) s->instance->reason_mask &= ~(1u << P_INDEX);
    }
    if (table) {
        emit(s, t, TABLE_STEP, limit.slot, base.slot, index.slot, 0);
        jump(s, t, IF_TRUE, limit.slot, start);
    } else if (reverse) {
        branch_if(s, t, GT, index, limit, start);
    } else if (!range && stable && !s->resumable && read_only_iteration(end->next, entry, base, index)) {
        begin->op = ITER_BEGIN;
        begin->a = base.slot;
        if (string(base.type)) begin->imm = physical_text_leaf(base.type);
        end->op = ITER_END;
        end->imm = physical_text_leaf(base.type);
        entry->imm = I64 | (EQ << 8);
        for (Instruction *op = entry->next; op; op = op->next)
            if (op->op == GET && op->b == index.slot) op->op = ITER_LOAD;
        emit(s, t, ITER_NEXT, index.slot, base.slot, index.slot, base.type);
        branch_if(s, t, NE, index, limit, start);
    } else {
        bool full = range && width(item) == 64;
        if (full) branch_if(s, t, EQ, index, limit, loop.end);
        Ref one = constant(s, t, index.type, 1);
        emit(s, t, MATH, index.slot, index.slot, one.slot, index.type | (ADD << 8));
        if (full) jump(s, t, JUMP, 0, start);
        else branch_if(s, t, range ? LE : LT, index, limit, start);
    }
    start->past_slot = (uint16_t)s->instance->slots;
    if (loop.motion) check_motion(s, &loop);
    bind_label(s, loop.end);
    finish_text_view_loop(&loop);
    s->loop = loop.outer;
    if (source) source->borrowed = was_borrowed;
    if (path && path->row) leave_row_list(path);
    leave(s, scope);
    return result;
}

Ref each(Check *s, Node *n, Type expected) {
    return iteration(s, n, expected, false);
}

Ref collect_generator(Check *s, Node *n, Type expected) {
    return iteration(s, n, expected, true);
}
