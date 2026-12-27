#include "risc_frame.h"
#include "listing.h"
#include "native_ops.h"
#include "unit.h"
#include "text_loan.h"
#include "row_layout.h"

enum {
    HEAP_BASE = 0, HEAP_END = 8, HEAP_NEXT = 16, HEAP_FREE = 24,
    LINUX_MMAP_CALL = 222, MAP_FLAGS = 0x4022
};

static const uint64_t HEAP_BYTES = UINT64_C(1) << 30, HEAP_LARGEST = UINT64_C(1) << 29;

enum { TABLE_CAP = 0, TABLE_USED = 8, TABLE_INDEX = 16 };
static const uint64_t TABLE_TOMB = 0xFFFFFFFF;

typedef struct {
    unsigned key, value;
} TableShape;

static bool table_text(Type type) {
    return unqualified(type & ~(Type)TAINT) == STR;
}

static bool table_word(Type type) {
    Type t = unqualified(type & ~(Type)TAINT);
    return (integer(t) && element_bytes(t) <= 8) || t == BOOL;
}

static bool table_layout_shape(Type type, TableShape *shape) {
    if (!table_type(type) || (type & (FLAT_TABLE | TYPE_VARIABLE))) return false;
    Type key = table_key(type), value = table_item(type);
    if (!table_word(key) && !table_text(key)) return false;
    shape->key = table_text(key) ? 2 : 1;
    if (value == UNKNOWN) shape->value = 0;
    else if (value & (LIST | LIST_LEVELS)) return false;
    else if (table_text(value)) shape->value = 2;
    else if (table_word(value) || floating(unqualified(value & ~(Type)TAINT))) shape->value = 1;
    else return false;
    return true;
}

static unsigned shape_index(TableShape s) {
    return (s.key - 1) * 3 + s.value;
}

static unsigned shape_bytes(TableShape s) {
    return 8 * (1 + s.key + s.value);
}

static int value_offset(TableShape s) {
    return (int)(8 + 8 * s.key);
}

unsigned r_table_bytes(Type type) {
    TableShape s;
    return table_layout_shape(type, &s) ? shape_bytes(s) : 0;
}

bool r_table_text(Type type) {
    TableShape s;
    return table_layout_shape(type, &s) && (s.key == 2 || s.value == 2);
}

static TableShape shape_of(Type type) {
    TableShape s = {0, 0};
    if (!table_layout_shape(type, &s)) fatal("invalid native table layout");
    return s;
}

static unsigned record_words(Record *r) {
    if (!r || !r->flat || r->slots <= 0 || r->slots > 16 || r->base || r->has_subclass || r->dynamic || r->view_of ||
        r->view || r->borrows || r->links || r->destroyers || r->callable || r->inline_sizes || r->pool ||
        r->capability || r->worker || r->task) return 0;
    unsigned words = 0;
    for (int k = 0; k < r->slots; ++k) {
        Type leaf = unqualified(unit_storage(r->flat[k]));
        if (string(leaf) && !text_view_type(leaf)) {
            words += 2;
            continue;
        }
        if (!integer(leaf) && leaf != BOOL) return 0;
        ++words;
    }
    return words;
}

static bool row_text(Record *r, int slot) {
    Type leaf = unqualified(unit_storage(r->flat[slot]));
    return string(leaf);
}

static unsigned row_word(Record *r, int slot) {
    unsigned word = 0;
    for (int k = 0; k < slot; ++k) word += row_text(r, k) ? 2 : 1;
    return word;
}

static uint64_t row_texts(Record *r) {
    uint64_t mask = 0;
    for (int k = 0; k < r->slots; ++k)
        if (row_text(r, k)) mask |= UINT64_C(1) << row_word(r, k);
    return mask;
}

static Record *row_record(RSlot slot) {
    return slot.row_words ? record(element(slot.list_type)) : NULL;
}

unsigned r_heap_row_words(Type type) {
    if (!(type & LIST) || list_depth(type) != 1 || type >= TYPE_VARIABLE) return 0;
    return record_words(record(element(type)));
}

static bool items(RSlot slot) {
    return r_text_list_type(slot.list_type) && !slot.row_words && !slot.table_type;
}

static void empty_text(Risc *e, RRegister dst);

static bool text_slice(Instruction *op) {
    return op->op == VIEW && string(instruction_type(op->imm));
}
static bool table_view(RFunction *f, Instruction *op);
static void row_part(Instruction *op, unsigned *offset, unsigned *count);

static bool row_list(Instruction *op) {
    return op->contract && record_words(op->contract) && !(op->contract->type & LIST);
}

static bool scalar_format(Instruction *op) {
    Type type = unqualified(op->imm);
    return op->op == FORMAT && op->dst && op->a && !op->b && !op->c && (integer(type) || type == BOOL || floating(type));
}

bool r_heap_scan(Program *p) {
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->retained) continue;
        for (Instruction *op = native_order(native_body(i)); op; op = op->next)
            if (!omitted_check(op) && (op->op == CONCAT || op->op == TRANSCODE ||
                                       ((op->op == TABLE_CLEAR || op->op == TABLE_NEW) && r_table_bytes((Type)op->imm)) || op->op == TEXT_EXTEND || op->op == TEXT_JOIN || op->op == TEXT_FORMAT ||
                                       scalar_format(op) || (op->op == ROW_NEW && row_list(op)) ||
                                       (op->op == STRING_OP && ((op->imm & 255) == SPLIT || r_heap_owned_method(op))) ||
                                       op->op == TEXT_REPEAT || (op->op == NEW_LIST && r_heap_list_type(instruction_type(op->imm)))))
                return true;
    }
    return false;
}

static Record *text_record_result(Instruction *op) {
    if (op->op != INVOKE || !op->dst || op->discarded || !op->callee || typed_outcome_payload(op)) return NULL;
    Type result = unit_storage(op->callee->result);
    if (string(result) || (result & LIST) || r_table_bytes(result)) return NULL;
    Record *r = record(result);
    if (!r || !r->flat) return NULL;
    for (int k = 0; k < r->slots; ++k)
        if (string(unit_storage(r->flat[k]))) return r;
    return NULL;
}

static bool text_result(Instruction *op) {
    return op->op == INVOKE && op->dst && !op->discarded && op->callee &&
           (string(op->callee->result) || (r_heap_list_type(unit_storage(op->callee->result)) || r_heap_row_words(unit_storage(op->callee->result))) ||
            r_table_bytes(unit_storage(op->callee->result))) && !typed_outcome_payload(op);
}

static bool heap_text(RFunction *f, int slot) {
    return slot > 0 && (f->slots[slot].heap_owned || f->slots[slot].heap_borrowed);
}

static bool heap_type(Type type) {
    return string(type) || r_heap_list_type(type) || r_heap_row_words(type) || r_table_bytes(type);
}

static bool reads_heap_text(Instruction *op, int slot) {
    switch (op->op) {
    case COPY: case CLONE: return heap_type(op->imm) && slot == op->a;
    case ITER_BEGIN: case ITER_END: case ITER_LOAD: case ITER_NEXT: case REDUCE: case ROW_GET: case ROW_CLONE:
        return slot == op->a;
    case CONCAT: case TEXT_EXTEND: return slot == op->a || slot == op->b;
    case TEXT_JOIN: case TEXT_FORMAT: return slot == op->a || slot == op->b;
    case PRINT: case LENGTH: case PARSE_INT: case REMOVE: case POP: case EXTEND: case TRANSCODE: return slot == op->a;
    case TABLE_GET: case TABLE_REMOVE: return slot == op->a || slot == op->b;
    case TABLE_STEP: case TABLE_READ: return slot == op->a;
    case TABLE_PUT: case TABLE_NEW: return slot == op->a || slot == op->b;
    case TABLE_EQUAL: return slot == op->a || slot == op->b;
    case COMPARE: case IF_COMPARE: case COUNT: case FIND: case SUBSTRING: return slot == op->a || slot == op->b;
    case GET: case CHECK_INDEX: return slot == op->a;
    case APPEND: case SET: case ROW_APPEND: case ROW_SET: return slot == op->a;
    case INSERT: return slot == op->b;
    case TABLE_COLLECT: case TEXT_REPEAT: return slot == op->a;
    case STRING_OP: {
        unsigned method = op->imm & 255;
        if (method >= STRIP && method <= RSTRIP) return slot == op->b;
        return (method == STARTS || method == ENDS || method == JOIN || method == SPLIT) ? slot == op->a || slot == op->b :
               r_heap_owned_method(op) && slot == op->a;
    }
    default: return false;
    }
}

static bool list_change(Opcode op) {
    return op == INSERT || op == REVERSE || op == SORT || op == EXTEND || op == APPEND || op == SET;
}

static bool changed_list(Instruction *first, int slot) {
    for (Instruction *op = first; op; op = op->next)
        if (!omitted_check(op) && ((list_change(op->op) && op->dst == slot) ||
                                   ((op->op == REMOVE || op->op == POP) && op->a == slot)))
            return true;
    return false;
}

static bool table_view(RFunction *f, Instruction *op) {
    if ((op->op != TABLE_GET && op->op != TABLE_READ) || !f->slots[op->a].table_type) return false;
    TableShape s;
    if (!table_layout_shape(f->slots[op->a].table_type, &s)) return false;
    if (op->op == TABLE_GET) return (op->imm & 255) == LOOKUP_VALUE && s.value == 2;
    return (op->imm & 1) ? s.value == 2 : s.key == 2;
}

bool r_heap_table_text_result(RFunction *f, Instruction *op) {
    TableShape s;
    if (op->op == TABLE_REMOVE)
        return f->slots[op->a].table_type && table_layout_shape(f->slots[op->a].table_type, &s) && s.value == 2 &&
               !(op->imm & 255);
    return table_view(f, op);
}

static bool snapshot_copy(RFunction *f, Instruction *op, int n) {
    return op->op == COPY && op->dst > 0 && op->dst < n && op->a > 0 && op->a < n && !f->slots[op->dst].heap_owned &&
           f->slots[op->a].heap_borrowed && f->slots[op->a].list_type && !f->slots[op->a].row_words &&
           heap_type(op->imm) && (f->slots[op->dst].snapshot || changed_list(f->first, op->dst));
}

static bool row_clone(Instruction *op) {
    return op->op == COPY && op->dst > 0 && op->next && op->next->op == ROW_CLONE && op->next->dst == op->dst &&
           op->next->a == op->dst && r_heap_row_words(op->imm);
}

static bool writes_owned_text(Instruction *op) {
    switch (op->op) {
    case CONCAT: case TEXT: case TEXT16: case DROP: return true;
    case TEXT_EXTEND: return op->dst == op->a;
    case TEXT_JOIN: return op->imm & GROW_TEXT ? op->b == op->dst : !op->b;
    case TEXT_FORMAT: return !op->b;
    case FORMAT: return scalar_format(op);
    case COPY: case CLONE: return heap_type(op->imm);
    case NEW_LIST: case APPEND: case SET: case ROW_NEW: case ROW_APPEND: case ROW_SET: case ROW_CLONE: return true;
    case INSERT: case REVERSE: case SORT: case EXTEND: case TRANSCODE: return true;
    case TABLE_CLEAR: case TABLE_NEW: case TABLE_PUT: case TABLE_REMOVE: case TABLE_COLLECT: return true;
    case REMOVE: case POP: return r_text_list_type(instruction_type(op->imm));
    case TEXT_REPEAT: case GET: case ROW_GET: case TABLE_GET: case TABLE_READ: return true;
    case VIEW: return text_slice(op);
    case STRING_OP: return (op->imm & 255) == JOIN || (op->imm & 255) == SPLIT || r_heap_owned_method(op);
    case INVOKE: return text_result(op) || text_record_result(op);
    default: return false;
    }
}

static bool item_view(RFunction *f, Instruction *op) {
    return op->op == GET && op->a > 0 && r_text_list_type(f->slots[op->a].list_type) && !f->slots[op->a].row_words;
}

static bool text_view(Instruction *op) {
    if (op->op == VIEW)
        return string(instruction_type(op->imm)) || r_heap_list_type(instruction_type(op->imm)) ||
               instruction_type(op->imm) == LIST;
    if (op->op != STRING_OP) return false;
    unsigned method = op->imm & 255;
    return (method >= STRIP && method <= RSTRIP) || method == VALIDATE;
}

static void check_operand(Risc *e, RFunction *f, Instruction *op, int slot) {
    if (slot == op->a && text_view(op) && heap_text(f, slot)) return;
    if (heap_text(f, slot) && !reads_heap_text(op, slot))
        r_unsupported(e, op->token, "built or borrowed text in this operation");
}

typedef struct {
    int first, last, write, end, events, drop;
    bool blocked;
} HeapLoan;

static void loan_use(RFunction *f, HeapLoan *loans, int slot, int pc, int n) {
    if (slot <= 0 || slot >= n || !f->slots[slot].loan_root) return;
    HeapLoan *loan = loans + f->slots[slot].loan_root;
    if (!loan->first) loan->first = pc;
    loan->last = pc;
}

static bool straight(Instruction **code, int from, int to) {
    for (int pc = from; pc <= to; ++pc) {
        Instruction *op = code[pc];
        if (op->op == LABEL || op->op == JUMP || op->op == FINISH || op->op == PROPAGATE || op->tail ||
            (op->target && op->op != LABEL)) return false;
    }
    return true;
}

static bool jumps(Instruction *op) {
    return op->target && op->op != LABEL;
}

static int closed_region(Instruction **code, int operations, int from, int last) {
    int to = last;
    for (bool grown = true; grown;) {
        grown = false;
        for (int pc = to + 1; pc <= operations; ++pc) {
            int target = jumps(code[pc]) ? (int)code[pc]->target->position : 0;
            if (target > from && target <= to) {
                to = pc;
                grown = true;
            }
        }
    }
    int at = to + 1 <= operations && code[to + 1]->op == LABEL ? to + 1 : to;
    for (int pc = 2; pc <= operations; ++pc) {
        Instruction *op = code[pc];
        bool inside = pc >= from && pc <= to;
        if (inside && (op->op == FINISH || op->op == PROPAGATE || op->tail)) return 0;
        if (!jumps(op)) continue;
        int target = (int)op->target->position;
        if (inside && (target <= from || target > at)) return 0;
        if (!inside && target > from && target <= at) return 0;
    }
    return at;
}

static bool loan_read(RFunction *f, int slot, int root, int n, const bool *defined) {
    return slot > 0 && slot < n && f->slots[slot].loan_root == (uint32_t)root && !defined[slot];
}

static bool loan_iteration(RFunction *f, HeapLoan loan, int root, const int *rewind, int n) {
    if (!text_loan_iteration_interval(loan.first, loan.last, loan.write, loan.end,
                                      rewind[loan.write], rewind[loan.last])) return false;
    bool *defined = allocate((size_t)n * sizeof(*defined));
    int pc = 1, owners = 0;
    for (Instruction *op = f->first; op; op = op->next) {
        ++pc;
        if (op->target && op->op != LABEL && !text_loan_iteration_edge(loan.write, loan.last, pc, (int)op->target->position))
            return false;
        if (pc < loan.write || pc > loan.last || omitted_check(op) || op->op == DROP || op->op == LABEL ||
            op->op == JUMP || op->op == IF_TAG || op->op == IF_REASON) continue;
        if (op->op == FINISH || op->op == PROPAGATE || op->tail) return false;
        int extra = op->op == INVOKE ? op->callee->arguments :
                    op->op == TEXT_JOIN || op->op == TEXT_FORMAT ? (int)(op->imm & TEXT_PARTS) : 1;
        for (int k = 0; k < extra; ++k)
            if (loan_read(f, op->a + k, root, n, defined)) return false;
        if (loan_read(f, op->b, root, n, defined) || loan_read(f, op->c, root, n, defined)) return false;
        if (op->dst == root) ++owners;
        if (op->dst > 0 && op->dst < n && f->slots[op->dst].loan_root == (uint32_t)root) defined[op->dst] = true;
    }
    return owners == 1;
}

static bool element_snapshot(RFunction *f, int root, int n) {
    bool marked = false;
    for (Instruction *op = f->first; op; op = op->next) {
        if (omitted_check(op) || (op->op != GET && op->op != ROW_GET && !table_view(f, op) && !text_slice(op)) ||
            op->a <= 0 || op->a >= n)
            continue;
        int count = 1;
        if (op->op == ROW_GET) {
            if (!op->contract) continue;
            unsigned offset, fields;
            row_part(op, &offset, &fields);
            count = (int)fields;
        }
        for (int k = 0; k < count && op->dst + k < n; ++k) {
            RSlot *view = f->slots + op->dst + k;
            if (view->snapshot || !view->heap_borrowed || view->loan_root != (uint32_t)root) continue;
            view->snapshot = marked = true;
        }
    }
    return marked;
}

static bool snapshot_loan(RFunction *f, int root, int n) {
    bool marked = false;
    if (element_snapshot(f, root, n)) return true;
    if (!f->slots[root].list_type) return false;
    for (Instruction *op = f->first; op; op = op->next) {
        if (omitted_check(op) || op->op != COPY || op->dst <= f->instance->arguments || op->dst >= n || op->a <= 0 ||
            op->a >= n || f->slots[op->dst].snapshot || !f->slots[op->a].heap_borrowed ||
            f->slots[op->a].loan_root != (uint32_t)root || !op->next || op->next->op != DROP || op->next->dst != op->a)
            continue;
        f->slots[op->dst].snapshot = marked = true;
    }
    return marked;
}

static int result_fields(RFunction *f, Instruction *op) {
    if (op->op != FINISH || !op->a) return 0;
    return f->result_words ? record(unit_storage(f->instance->result))->slots : 1;
}

static bool leaving_drop(RFunction *f, Instruction *op, int n) {
    int owner = op->dst;
    if (owner <= 0 || owner >= n) return false;
    for (Instruction *next = op->next; next; next = next->next) {
        if (omitted_check(next) || next->op == DROP) continue;
        if (next->op == PROPAGATE) return true;
        if (next->op != FINISH) return false;
        for (int k = 0; k < result_fields(f, next); ++k) {
            int slot = next->a + k;
            if (slot == owner || (slot > 0 && slot < n && f->slots[slot].loan_root == (uint32_t)owner)) return false;
        }
        return true;
    }
    return false;
}

static bool prove_loans(Risc *e, RFunction *f) {
    int n = native_body(f->instance)->slots;
    bool any = false;
    for (int j = 1; j < n; ++j) any |= f->slots[j].loan_root != 0;
    if (!any) return true;
    HeapLoan *loans = allocate((size_t)n * sizeof(*loans));
    int operations = 1;
    for (Instruction *op = f->first; op; op = op->next) {
        ++operations;
        if (op->op == LABEL) op->target->position = (size_t)operations;
        if (omitted_check(op) || op->op == DROP || op->op == LABEL || op->op == JUMP ||
            op->op == IF_TAG || op->op == IF_REASON) continue;
        loan_use(f, loans, op->dst, operations, n);
        loan_use(f, loans, op->a, operations, n);
        loan_use(f, loans, op->b, operations, n);
        loan_use(f, loans, op->c, operations, n);
        int extra = op->op == INVOKE ? op->callee->arguments :
                    op->op == TEXT_JOIN || op->op == TEXT_FORMAT ? (int)(op->imm & TEXT_PARTS) : result_fields(f, op);
        for (int j = 1; j < extra; ++j) loan_use(f, loans, op->a + j, operations, n);
        if ((op->op == ROW_GET || op->op == ROW_APPEND || op->op == ROW_SET) && op->contract) {
            unsigned offset, count;
            row_part(op, &offset, &count);
            for (unsigned k = 1; k < count; ++k)
                loan_use(f, loans, (op->op == ROW_GET ? op->dst : op->a) + (int)k, operations, n);
        }
    }
    int *rewind = allocate(((size_t)operations + 1) * sizeof(*rewind));
    Instruction **code = allocate(((size_t)operations + 1) * sizeof(*code));
    int pc = 1;
    for (Instruction *op = f->first; op; op = op->next) {
        code[++pc] = op;
        if (op->target && op->op != LABEL) {
            if (!op->target->position || op->target->position > (size_t)operations)
                r_unsupported(e, op->token, "this text view control-flow edge");
            if (op->target->position < (size_t)pc) rewind[op->target->position] = pc;
        }
        if (!omitted_check(op) && op->op == COPY && op->a > 0 && op->a < n && f->slots[op->a].heap_owned &&
            op->next && op->next->op == DROP && op->next->dst == op->a) {
            HeapLoan *moved = loans + op->a;
            if (moved->first && pc >= moved->first && pc <= moved->last) {
                moved->blocked = true;
                moved->events += 2;
            }
        }
        if (omitted_check(op) || op->op == IF_TAG || op->op == IF_REASON) continue;
        if (op->op == DROP && leaving_drop(f, op, n)) continue;
        int changed = op->op == REMOVE || op->op == POP || op->op == TABLE_REMOVE ? op->a : 0;
        for (int k = 0; k < 2; ++k) {
            int owner = k ? changed : op->dst;
            if (owner <= 0 || owner >= n || (k && owner == op->dst)) continue;
            HeapLoan *loan = loans + owner;
            if (!f->slots[owner].heap_owned || !loan->first) continue;
            if (pc >= loan->first && pc <= loan->last) {
                ++loan->events;
                loan->drop = !k && op->op == DROP ? pc : 0;
            }
            text_loan_owner_event(loan->first, loan->last, pc, !k && op->op == DROP, &loan->write, &loan->end,
                                  &loan->blocked);
        }
    }
    text_loan_rewinds(rewind, operations);
    for (int j = 1; j < n; ++j) {
        HeapLoan loan = loans[j];
        if (!loan.first) continue;
        int deferred = 0;
        if (loan.blocked && loan.events == 1 && loan.drop && !loan.end) {
            deferred = straight(code, loan.drop, loan.last) ? loan.last : closed_region(code, operations, loan.drop, loan.last);
            if (deferred) {
                loan.blocked = false;
                loan.last = deferred;
                loan.end = deferred + 1;
            }
        }
        if (loan.blocked ||
            (!text_loan_interval(loan.first, loan.last, loan.write, loan.end, rewind[loan.write], rewind[loan.last]) &&
             !loan_iteration(f, loan, j, rewind, n))) {
            if (snapshot_loan(f, j, n)) return false;
            r_unsupported(e, f->instance->function->name, "a view of built text that may outlive or see a change to it");
        }
        if (deferred) {
            if (!f->heap_skip) {
                f->heap_skip = allocate(((size_t)operations + 2) * sizeof(*f->heap_skip));
                f->heap_release = allocate(((size_t)operations + 2) * sizeof(*f->heap_release));
            }
            if (f->heap_release[loan.last]) r_unsupported(e, f->instance->function->name, "two deferred text releases");
            f->heap_skip[loan.drop] = true;
            f->heap_release[loan.last] = j;
        }
    }
    return true;
}

void r_heap_deferred(Risc *e, RFunction *f, Instruction *op, int position) {
    (void)op;
    if (!f->heap_release || !f->heap_release[position]) return;
    int slot = f->heap_release[position];
    r_heap_release_slot(e, f, slot);
    r_write(e, f, slot, 0, RR_ZERO);
}

void r_heap_parameters(RFunction *f) {
    int n = native_body(f->instance)->slots;
    for (int j = 1; j < n; ++j)
        if (f->slots[j].written && f->slots[j].static_text) {
            f->slots[j].static_text = false;
            f->slots[j].heap_borrowed = true;
        }
}

static void heap_slots(Risc *e, RFunction *f);

void r_heap_slots(Risc *e, RFunction *f) {
    if (!e->heap) return;
    int n = native_body(f->instance)->slots, arguments = f->instance->arguments;
    for (;;) {
        heap_slots(e, f);
        if (prove_loans(e, f)) return;
        f->heap_skip = NULL;
        f->heap_release = NULL;
        for (int j = arguments + 1; j < n; ++j) {
            RSlot *slot = f->slots + j;
            slot->heap_owned = slot->heap_borrowed = slot->wide = false;
            slot->loan_root = slot->row_words = 0;
            slot->list_type = slot->table_type = 0;
        }
    }
}

static void heap_slots(Risc *e, RFunction *f) {
    Instance *body = native_body(f->instance);
    int n = body->slots, arguments = f->instance->arguments;
    for (Instruction *op = f->first; op; op = op->next) {
        if (omitted_check(op) || op->dst <= 0 || op->dst >= n) continue;
        if (op->op == CONCAT || op->op == TEXT_EXTEND || op->op == TEXT_JOIN || op->op == TEXT_FORMAT || scalar_format(op) ||
            text_result(op))
            f->slots[op->dst].heap_owned = true;
        if ((op->op == CONCAT || op->op == TEXT_EXTEND || op->op == TEXT_JOIN) && (op->imm & WIDE_TEXT))
            f->slots[op->dst].wide = true;
        if (op->op == TRANSCODE) {
            f->slots[op->dst].heap_owned = true;
            f->slots[op->dst].wide = wide_string(op->imm & 255);
        }
        if (text_result(op)) f->slots[op->dst].wide = wide_string(op->callee->result);
        Record *fields = text_record_result(op);
        for (int k = 0; fields && k < fields->slots && op->dst + k < n; ++k)
            if (string(unit_storage(fields->flat[k]))) {
                f->slots[op->dst + k].heap_owned = true;
                f->slots[op->dst + k].wide = wide_string(unit_storage(fields->flat[k]));
            }
        if (text_result(op) && r_table_bytes(unit_storage(op->callee->result)))
            f->slots[op->dst].table_type = unit_storage(op->callee->result);
        if ((op->op == TABLE_CLEAR || op->op == TABLE_NEW) && r_table_bytes((Type)op->imm)) {
            f->slots[op->dst].heap_owned = true;
            f->slots[op->dst].table_type = (Type)op->imm;
        }
        if (op->op == TABLE_REMOVE && !(op->imm & 255) && op->a > 0 && op->a < n &&
            table_text(instruction_type(op->imm >> 32)))
            f->slots[op->dst].heap_owned = true;
        if (text_result(op) && !string(op->callee->result) && !r_table_bytes(unit_storage(op->callee->result))) {
            f->slots[op->dst].list_type = unit_storage(op->callee->result);
            f->slots[op->dst].row_words = r_heap_row_words(unit_storage(op->callee->result));
        }
        if (op->op == ROW_NEW && row_list(op)) {
            f->slots[op->dst].heap_owned = true;
            f->slots[op->dst].list_type = (Type)(op->contract->type | LIST);
            f->slots[op->dst].row_words = record_words(op->contract);
        }
        if (op->op == NEW_LIST && r_heap_list_type(instruction_type(op->imm)) && !op->a && !op->b && !op->c) {
            f->slots[op->dst].heap_owned = true;
            f->slots[op->dst].list_type = instruction_type(op->imm);
        }
        if (op->op == TABLE_COLLECT && r_heap_list_type(instruction_type(op->imm))) {
            f->slots[op->dst].heap_owned = true;
            f->slots[op->dst].list_type = instruction_type(op->imm);
        }
        if ((op->op == REMOVE || op->op == POP) && r_text_list_type(instruction_type(op->imm)))
            f->slots[op->dst].heap_owned = true;
        if (op->op == STRING_OP && (op->imm & 255) == JOIN && r_text_list_type(instruction_type(op->imm >> 8)))
            f->slots[op->dst].heap_owned = true;
        if (op->op == TEXT_REPEAT) {
            f->slots[op->dst].heap_owned = true;
            f->slots[op->dst].wide = (op->imm & WIDE_TEXT) != 0;
        }
        if (op->op == STRING_OP && r_heap_owned_method(op)) {
            f->slots[op->dst].heap_owned = true;
            f->slots[op->dst].wide = wide_string((Type)(op->imm >> 8));
        }
        if (op->op == STRING_OP && (op->imm & 255) == SPLIT && byte_string(instruction_type(op->imm >> 8))) {
            f->slots[op->dst].heap_owned = true;
            f->slots[op->dst].list_type = LIST | STR_VIEW;
        }
    }
    for (bool snapshots = true; snapshots;) {
        snapshots = false;
        bool owned_views = false;
        for (bool changed = true; changed;) {
            changed = false;
            for (Instruction *op = f->first; op; op = op->next) {
                if (omitted_check(op) || (op->op != COPY && op->op != CLONE) || !heap_type(op->imm) || op->dst <= 0 ||
                    op->dst >= n || f->slots[op->dst].heap_owned) continue;
                if (op->op != CLONE && !row_clone(op) && !f->slots[op->a].heap_owned && !snapshot_copy(f, op, n)) continue;
                if (f->slots[op->dst].heap_borrowed) snapshots = true;
                f->slots[op->dst].heap_owned = changed = true;
                f->slots[op->dst].heap_borrowed = false;
                f->slots[op->dst].wide = f->slots[op->a].wide;
                f->slots[op->dst].table_type = f->slots[op->a].table_type;
                f->slots[op->dst].list_type = f->slots[op->a].list_type;
                f->slots[op->dst].row_words = f->slots[op->a].row_words;
            }
        }
        if (snapshots)
            for (int j = arguments + 1; j < n; ++j) {
                if (!f->slots[j].heap_owned) f->slots[j].heap_borrowed = false;
                f->slots[j].loan_root = 0;
            }
        for (bool changed = true; changed;) {
            changed = false;
            for (Instruction *op = f->first; op; op = op->next) {
                if (omitted_check(op) || op->op != ROW_GET || op->a <= 0 || op->a >= n || !op->contract) continue;
                RSlot source = f->slots[op->a];
                Record *rows = row_record(source);
                if (!rows || !(source.heap_owned || source.heap_borrowed)) continue;
                unsigned offset, count;
                row_part(op, &offset, &count);
                for (unsigned k = 0; k < count && op->dst + (int)k < n; ++k) {
                    RSlot *view = f->slots + op->dst + k;
                    if (!row_text(rows, (int)(offset + k)) || view->heap_borrowed || view->heap_owned) continue;
                    if (view->snapshot) {
                        view->heap_owned = true;
                        view->wide = wide_string(unit_storage(rows->flat[offset + k]));
                        changed = owned_views = true;
                        continue;
                    }
                    view->heap_borrowed = true;
                    view->wide = wide_string(unit_storage(rows->flat[offset + k]));
                    view->loan_root = source.heap_owned ? (uint32_t)op->a : source.loan_root;
                    changed = true;
                }
            }
            for (Instruction *op = f->first; op; op = op->next) {
                if (omitted_check(op) || op->dst <= arguments || op->dst >= n || op->a <= 0 || op->a >= n ||
                    f->slots[op->dst].heap_borrowed || f->slots[op->dst].heap_owned) continue;
                RSlot source = f->slots[op->a];
                bool view = (text_view(op) || table_view(f, op) || item_view(f, op)) &&
                            (source.heap_borrowed || source.heap_owned);
                if (!view && !(op->op == COPY && heap_type(op->imm) && source.heap_borrowed)) continue;
                if ((item_view(f, op) || table_view(f, op) || text_slice(op)) && f->slots[op->dst].snapshot) {
                    f->slots[op->dst].heap_owned = changed = owned_views = true;
                    continue;
                }
                f->slots[op->dst].heap_borrowed = changed = true;
                f->slots[op->dst].wide = source.wide;
                f->slots[op->dst].table_type = table_view(f, op) || item_view(f, op) ? 0 : source.table_type;
                f->slots[op->dst].list_type = table_view(f, op) || item_view(f, op) ? 0 : source.list_type;
                f->slots[op->dst].row_words = source.row_words;
                f->slots[op->dst].loan_root = source.heap_owned ? (uint32_t)op->a : source.loan_root;
            }
        }
        snapshots = owned_views;
        for (Instruction *op = f->first; op && !snapshots; op = op->next)
            snapshots = !omitted_check(op) && snapshot_copy(f, op, n);
    }
    for (Instruction *op = f->first; op; op = op->next)
        if (!omitted_check(op) && op->dst > 0 && op->dst < n && heap_text(f, op->dst) &&
            (op->op == COPY || op->op == CLONE || op->op == VIEW) && string(instruction_type(op->imm)))
            f->slots[op->dst].wide = wide_string(instruction_type(op->imm));
    for (bool changed = true; changed;) {
        changed = false;
        for (Instruction *op = f->first; op; op = op->next) {
            if (!omitted_check(op) && (op->op == COPY || op->op == CLONE) && op->dst > 0 && op->dst < n && op->a > 0 &&
                op->a < n && heap_text(f, op->dst) && !f->slots[op->dst].table_type && f->slots[op->a].table_type) {
                f->slots[op->dst].table_type = f->slots[op->a].table_type;
                changed = true;
            }
            if (omitted_check(op) || (op->op != COPY && op->op != CLONE) || op->dst <= 0 || op->dst >= n || op->a <= 0 ||
                op->a >= n || !heap_text(f, op->dst) || f->slots[op->dst].list_type || !f->slots[op->a].list_type)
                continue;
            f->slots[op->dst].list_type = f->slots[op->a].list_type;
            f->slots[op->dst].row_words = f->slots[op->a].row_words;
            changed = true;
        }
    }
    for (Instruction *op = f->first; op; op = op->next) {
        if (omitted_check(op) || op->dst <= 0 || op->dst >= n || op->a <= 0 || op->a >= n) continue;
        RSlot source = f->slots[op->a], *target = f->slots + op->dst;
        if (!target->heap_borrowed || target->heap_owned || !(text_view(op) || op->op == COPY) ||
            !(source.heap_owned || source.heap_borrowed)) continue;
        uint32_t root = source.heap_owned ? (uint32_t)op->a : source.loan_root;
        if (root != target->loan_root) r_unsupported(e, op->token, "a view of more than one built text");
    }
    bool any = false;
    for (int j = 1; j < n; ++j) {
        if (!f->slots[j].heap_owned) continue;
        any = true;
        if (j <= arguments)
            r_unsupported(e, f->instance->function->name, "reassigning a text parameter with built text");
        if (f->slots[j].heap_borrowed)
            r_unsupported(e, f->instance->function->name, "a variable holding both built and borrowed text");
    }
    for (Instruction *op = f->first; op; op = op->next) {
        if (omitted_check(op)) continue;
        if (op->dst > 0 && op->dst < n && f->slots[op->dst].heap_owned && !writes_owned_text(op))
            r_unsupported(e, op->token, "this built text destination");
        switch (op->op) {
        case LABEL: case JUMP: case IF_REASON: case IF_TAG: case CATCH: case DROP: continue;
        case INVOKE:
            for (int j = 0; j < op->callee->arguments; ++j) {
                if (op->tail && f->slots[op->a + j].heap_owned)
                    r_unsupported(e, op->token, "built text in a tail call");
            }
            continue;
        case FINISH:
            if (op->a && f->result_words) {
                Record *r = record(unit_storage(f->instance->result));
                for (int k = 0; k < r->slots; ++k) {
                    if (!heap_text(f, op->a + k)) continue;
                    if (typed_outcome_payload(op) || !string(unit_storage(r->flat[k])))
                        r_unsupported(e, op->token, "returning built text in this native subset");
                    any = true;
                }
            } else if (heap_text(f, op->a)) {
                if (typed_outcome_payload(op) || !heap_type(unit_storage(f->instance->result)))
                    r_unsupported(e, op->token, "returning built text in this native subset");
                any = true;
            }
            continue;
        default:
            break;
        }
        if ((op->op == COPY || op->op == CLONE) && heap_text(f, op->a)) any = true;
        if ((list_change(op->op) || op->op == ROW_SET || op->op == ROW_APPEND) && op->dst > 0 && op->dst < n &&
            f->slots[op->dst].heap_borrowed)
            r_unsupported(e, op->token, "changing a borrowed list");
        if ((op->op == REMOVE || op->op == POP) && op->a > 0 && op->a < n && !f->slots[op->a].heap_owned)
            r_unsupported(e, op->token, "changing a borrowed list");
        if ((op->op == TABLE_PUT || op->op == TABLE_CLEAR) && op->dst > 0 && op->dst < n && f->slots[op->dst].heap_borrowed)
            r_unsupported(e, op->token, "changing a borrowed table");
        if (op->op == TABLE_REMOVE && op->a > 0 && op->a < n && !f->slots[op->a].heap_owned)
            r_unsupported(e, op->token, "changing a borrowed table");
        check_operand(e, f, op, op->a);
        check_operand(e, f, op, op->b);
        check_operand(e, f, op, op->c);
    }
    for (int j = 1; j < n; ++j) {
        if (items(f->slots[j])) e->items = any = true;
        Record *rows = row_record(f->slots[j]);
        if (rows && row_texts(rows)) e->text_rows = any = true;
    }
    if (any) f->calls = true;
}

static void copy_bytes(Risc *e) {
    Label *words = r_label(), *loop = r_label(), *done = r_label();
    r_bind(e, words);
    r_load(e, RR_T3, 8);
    r_branch(e, RC_BELOW, RR_T2, RR_T3, loop);
    if (!e->arm) {
        r_binary(e, BIT_OR, RR_T5, RR_T0, RR_T1);
        r_shift(e, LEFT, RR_T5, RR_T5, 61);
        r_branch(e, RC_NE, RR_T5, RR_ZERO, loop);
    }
    r_memory(e, true, 8, RR_T3, RR_T1, 0);
    r_memory(e, false, 8, RR_T3, RR_T0, 0);
    r_step(e, RR_T0, RR_T0, 8);
    r_step(e, RR_T1, RR_T1, 8);
    r_step(e, RR_T2, RR_T2, -8);
    r_jump(e, words);
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_T2, RR_ZERO, done);
    r_memory(e, true, 1, RR_T3, RR_T1, 0);
    r_memory(e, false, 1, RR_T3, RR_T0, 0);
    r_step(e, RR_T0, RR_T0, 1);
    r_step(e, RR_T1, RR_T1, 1);
    r_step(e, RR_T2, RR_T2, -1);
    r_jump(e, loop);
    r_bind(e, done);
}

static void in_heap(Risc *e, RRegister pointer, Label *outside) {
    r_global(e, RR_T0, e->heap_at);
    r_memory(e, true, 8, RR_T1, RR_T0, HEAP_BASE);
    r_branch(e, RC_BELOW, pointer, RR_T1, outside);
    r_memory(e, true, 8, RR_T1, RR_T0, HEAP_END);
    r_branch(e, RC_AT_LEAST, pointer, RR_T1, outside);
}

static void allocator(Risc *e) {
    Label *loop = r_label(), *sized = r_label(), *bump = r_label(), *ready = r_label(), *none = r_label();
    r_bind(e, &e->heap_alloc);
    r_step(e, RR_T0, RR_A0, 8);
    r_load(e, RR_T1, HEAP_LARGEST);
    r_branch(e, RC_BELOW, RR_T1, RR_T0, none);
    r_load(e, RR_T1, 16);
    r_load(e, RR_T2, 0);
    r_bind(e, loop);
    r_branch(e, RC_AT_LEAST, RR_T1, RR_T0, sized);
    r_shift(e, LEFT, RR_T1, RR_T1, 1);
    r_step(e, RR_T2, RR_T2, 1);
    r_jump(e, loop);
    r_bind(e, sized);
    r_global(e, RR_T3, e->heap_at);
    r_memory(e, true, 8, RR_T4, RR_T3, R_HEAP_ROOM);
    r_load(e, RR_T0, UINT64_MAX);
    r_binary(e, BIT_XOR, RR_T0, RR_T4, RR_T0);
    r_branch(e, RC_BELOW, RR_T0, RR_T1, none);
    r_binary(e, ADD, RR_T4, RR_T4, RR_T1);
    r_memory(e, false, 8, RR_T4, RR_T3, R_HEAP_ROOM);
    r_shift(e, LEFT, RR_T4, RR_T2, 3);
    r_binary(e, ADD, RR_T4, RR_T3, RR_T4);
    r_memory(e, true, 8, RR_T5, RR_T4, HEAP_FREE);
    r_branch(e, RC_EQ, RR_T5, RR_ZERO, bump);
    r_memory(e, true, 8, RR_T0, RR_T5, 0);
    r_memory(e, false, 8, RR_T0, RR_T4, HEAP_FREE);
    r_move(e, RR_A0, RR_T5);
    r_return(e);
    r_bind(e, bump);
    r_memory(e, true, 8, RR_T5, RR_T3, HEAP_NEXT);
    r_branch(e, RC_NE, RR_T5, RR_ZERO, ready);
    r_load(e, RR_A0, 0);
    r_load(e, RR_A1, HEAP_BYTES);
    r_load(e, RR_A2, 3);
    r_load(e, RR_A3, MAP_FLAGS);
    r_load(e, RR_A4, UINT64_MAX);
    r_load(e, RR_A5, 0);
    r_syscall(e, LINUX_MMAP_CALL);
    r_load(e, RR_T0, (uint64_t)-4096);
    r_branch(e, RC_AT_LEAST, RR_A0, RR_T0, none);
    r_memory(e, false, 8, RR_A0, RR_T3, HEAP_BASE);
    r_load(e, RR_T0, HEAP_BYTES);
    r_binary(e, ADD, RR_T0, RR_A0, RR_T0);
    r_memory(e, false, 8, RR_T0, RR_T3, HEAP_END);
    r_move(e, RR_T5, RR_A0);
    r_bind(e, ready);
    r_memory(e, true, 8, RR_T0, RR_T3, HEAP_END);
    r_binary(e, SUB, RR_T4, RR_T0, RR_T5);
    r_branch(e, RC_BELOW, RR_T4, RR_T1, none);
    r_binary(e, ADD, RR_T4, RR_T5, RR_T1);
    r_memory(e, false, 8, RR_T4, RR_T3, HEAP_NEXT);
    r_memory(e, false, 8, RR_T2, RR_T5, 0);
    r_step(e, RR_A0, RR_T5, 8);
    r_return(e);
    r_bind(e, none);
    r_load(e, RR_A0, 0);
    r_return(e);
}

static void release(Risc *e) {
    Label *done = r_label();
    r_bind(e, &e->heap_release);
    in_heap(e, RR_A0, done);
    r_step(e, RR_T2, RR_A0, -8);
    r_memory(e, true, 8, RR_T1, RR_T2, 0);
    r_load(e, RR_T3, 16);
    r_binary(e, LEFT, RR_T3, RR_T3, RR_T1);
    r_memory(e, true, 8, RR_T2, RR_T0, R_HEAP_ROOM);
    r_binary(e, SUB, RR_T2, RR_T2, RR_T3);
    r_memory(e, false, 8, RR_T2, RR_T0, R_HEAP_ROOM);
    r_step(e, RR_T2, RR_A0, -8);
    r_shift(e, LEFT, RR_T1, RR_T1, 3);
    r_binary(e, ADD, RR_T1, RR_T0, RR_T1);
    r_memory(e, true, 8, RR_T3, RR_T1, HEAP_FREE);
    r_memory(e, false, 8, RR_T3, RR_A0, 0);
    r_memory(e, false, 8, RR_A0, RR_T1, HEAP_FREE);
    r_bind(e, done);
    r_return(e);
}

static void build(Risc *e, bool replace) {
    Label *failed = r_label();
    r_step(e, RR_SP, RR_SP, -48);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    for (unsigned k = 0; k < 4; ++k) r_memory(e, false, 8, (RRegister)(RR_A0 + k), RR_SP, 8 + 8 * k);
    r_binary(e, ADD, RR_A0, RR_A1, RR_A3);
    r_call(e, &e->heap_alloc);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, failed);
    r_move(e, RR_T0, RR_A0);
    for (unsigned k = 0; k < 2; ++k) {
        r_memory(e, true, 8, RR_T1, RR_SP, 8 + 16 * k);
        r_memory(e, true, 8, RR_T2, RR_SP, 16 + 16 * k);
        copy_bytes(e);
    }
    r_memory(e, true, 8, RR_A1, RR_SP, 16);
    r_memory(e, true, 8, RR_T2, RR_SP, 32);
    r_binary(e, ADD, RR_A1, RR_A1, RR_T2);
    r_binary(e, SUB, RR_A0, RR_T0, RR_A1);
    if (replace) {
        r_memory(e, false, 8, RR_A0, RR_SP, 24);
        r_memory(e, false, 8, RR_A1, RR_SP, 32);
        r_memory(e, true, 8, RR_A0, RR_SP, 8);
        r_call(e, &e->heap_release);
        r_memory(e, true, 8, RR_A0, RR_SP, 24);
        r_memory(e, true, 8, RR_A1, RR_SP, 32);
    }
    r_bind(e, failed);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    r_step(e, RR_SP, RR_SP, 48);
    r_return(e);
}

static void extend(Risc *e) {
    Label *grow = r_label();
    r_bind(e, &e->heap_extend);
    in_heap(e, RR_A0, grow);
    r_step(e, RR_T2, RR_A0, -8);
    r_memory(e, true, 8, RR_T1, RR_T2, 0);
    r_load(e, RR_T3, 16);
    r_binary(e, LEFT, RR_T3, RR_T3, RR_T1);
    r_step(e, RR_T3, RR_T3, -8);
    r_binary(e, ADD, RR_T4, RR_A1, RR_A3);
    r_branch(e, RC_BELOW, RR_T3, RR_T4, grow);
    r_binary(e, ADD, RR_T0, RR_A0, RR_A1);
    r_move(e, RR_T1, RR_A2);
    r_move(e, RR_T2, RR_A3);
    copy_bytes(e);
    r_move(e, RR_A1, RR_T4);
    r_return(e);
    r_bind(e, grow);
    build(e, true);
}

static void reserve(Risc *e) {
    Label *grow = r_label(), *failed = r_label();
    r_bind(e, &e->heap_reserve);
    in_heap(e, RR_A0, grow);
    r_step(e, RR_T2, RR_A0, -8);
    r_memory(e, true, 8, RR_T1, RR_T2, 0);
    r_load(e, RR_T3, 16);
    r_binary(e, LEFT, RR_T3, RR_T3, RR_T1);
    r_step(e, RR_T3, RR_T3, -8);
    r_binary(e, ADD, RR_T4, RR_A1, RR_A2);
    r_branch(e, RC_BELOW, RR_T3, RR_T4, grow);
    r_return(e);
    r_bind(e, grow);
    r_step(e, RR_SP, RR_SP, -32);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    r_memory(e, false, 8, RR_A0, RR_SP, 8);
    r_memory(e, false, 8, RR_A1, RR_SP, 16);
    r_binary(e, ADD, RR_A0, RR_A1, RR_A2);
    r_call(e, &e->heap_alloc);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, failed);
    r_memory(e, false, 8, RR_A0, RR_SP, 24);
    r_move(e, RR_T0, RR_A0);
    r_memory(e, true, 8, RR_T1, RR_SP, 8);
    r_memory(e, true, 8, RR_T2, RR_SP, 16);
    copy_bytes(e);
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    r_call(e, &e->heap_release);
    r_memory(e, true, 8, RR_A0, RR_SP, 24);
    r_bind(e, failed);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    r_step(e, RR_SP, RR_SP, 32);
    r_return(e);
}

static void write_text(Risc *e, const char *text, Label *failed) {
    size_t at = e->data.size, length = strlen(text);
    append(&e->data, text, length);
    r_load(e, RR_A0, 1);
    r_address(e, RR_A1, at);
    r_load(e, RR_A2, length);
    r_call(e, &e->writer);
    r_branch(e, RC_NE, RR_A0, RR_ZERO, failed);
}

static void list_printer(Risc *e, unsigned kind, unsigned shift) {
    unsigned width = 1u << shift;
    Label *loop = r_label(), *close = r_label(), *failed = r_label(), *done = r_label();
    r_bind(e, &e->list_print[kind][shift]);
    r_step(e, RR_SP, RR_SP, -32);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    r_memory(e, false, 8, RR_S0, RR_SP, 8);
    r_memory(e, false, 8, RR_S1, RR_SP, 16);
    r_move(e, RR_S0, RR_A0);
    r_move(e, RR_S1, RR_A1);
    write_text(e, "[", failed);
    r_branch(e, RC_EQ, RR_S1, RR_ZERO, close);
    r_bind(e, loop);
    r_memory(e, true, width, RR_A0, RR_S0, 0);
    if (kind == 2) {
        Label *shown = r_label();
        r_move(e, RR_T0, RR_A0);
        r_address(e, RR_A1, e->data.size);
        append(&e->data, "truefalse", 9);
        r_load(e, RR_A2, 4);
        r_branch(e, RC_NE, RR_T0, RR_ZERO, shown);
        r_step(e, RR_A1, RR_A1, 4);
        r_step(e, RR_A2, RR_A2, 1);
        r_bind(e, shown);
        r_load(e, RR_A0, 1);
        r_call(e, &e->writer);
    } else if (kind == 3) {
        r_move(e, RR_A1, RR_ZERO);
        r_call(e, &e->real);
    } else {
        if (!kind && width < 8) r_extend(e, RR_A0, RR_A0, width * 8, false);
        if (kind) r_move(e, RR_A1, RR_ZERO);
        else r_set(e, RC_LT, RR_A1, RR_A0, RR_ZERO);
        r_call(e, &e->decimal);
    }
    r_branch(e, RC_NE, RR_A0, RR_ZERO, failed);
    r_step(e, RR_S0, RR_S0, (int)width);
    r_step(e, RR_S1, RR_S1, -1);
    r_branch(e, RC_EQ, RR_S1, RR_ZERO, close);
    write_text(e, ", ", failed);
    r_jump(e, loop);
    r_bind(e, close);
    write_text(e, "]", failed);
    r_jump(e, done);
    r_bind(e, failed);
    r_load(e, RR_A0, 1);
    r_bind(e, done);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    r_memory(e, true, 8, RR_S0, RR_SP, 8);
    r_memory(e, true, 8, RR_S1, RR_SP, 16);
    r_step(e, RR_SP, RR_SP, 32);
    r_return(e);
}

static void items_walk(Risc *e, bool release, Label *failed) {
    Label *loop = r_label(), *done = r_label();
    r_memory(e, false, 8, RR_A0, RR_SP, 8);
    r_memory(e, false, 8, RR_A1, RR_SP, 16);
    r_memory(e, false, 8, RR_S0, RR_SP, 24);
    r_memory(e, false, 8, RR_S1, RR_SP, 32);
    r_move(e, RR_S0, RR_A0);
    r_move(e, RR_S1, RR_A1);
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_S1, RR_ZERO, done);
    r_memory(e, true, 8, RR_A0, RR_S0, 0);
    if (release) r_call(e, &e->heap_release);
    else {
        r_memory(e, true, 8, RR_A1, RR_S0, 8);
        r_call(e, &e->heap_dup);
        r_branch(e, RC_EQ, RR_A0, RR_ZERO, failed);
        r_memory(e, false, 8, RR_A0, RR_S0, 0);
    }
    r_step(e, RR_S0, RR_S0, 16);
    r_step(e, RR_S1, RR_S1, -1);
    r_jump(e, loop);
    r_bind(e, done);
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    r_memory(e, true, 8, RR_A1, RR_SP, 16);
}

static void items_frame(Risc *e, bool enter) {
    if (enter) {
        r_step(e, RR_SP, RR_SP, -48);
        r_memory(e, false, 8, RR_LR, RR_SP, 0);
        return;
    }
    r_memory(e, true, 8, RR_S0, RR_SP, 24);
    r_memory(e, true, 8, RR_S1, RR_SP, 32);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    r_step(e, RR_SP, RR_SP, 48);
    r_return(e);
}

static void split_scan(Risc *e, bool store) {
    Label *outer = r_label(), *search = r_label(), *compare = r_label(), *next = r_label(), *found = r_label();
    Label *tail = r_label(), *unlimited = r_label();
    r_move(e, RR_T0, RR_ZERO);
    r_move(e, RR_T1, RR_S4);
    r_move(e, RR_T2, RR_ZERO);
    r_bind(e, outer);
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, tail);
    r_branch(e, RC_AT_LEAST, RR_T0, RR_S1, tail);
    r_branch(e, RC_BELOW, RR_S1, RR_S3, tail);
    r_move(e, RR_T3, RR_T0);
    r_bind(e, search);
    r_binary(e, SUB, RR_T4, RR_S1, RR_S3);
    r_branch(e, RC_BELOW, RR_T4, RR_T3, tail);
    r_move(e, RR_A6, RR_ZERO);
    r_bind(e, compare);
    r_branch(e, RC_EQ, RR_A6, RR_S3, found);
    r_binary(e, ADD, RR_T4, RR_S0, RR_T3);
    r_binary(e, ADD, RR_T4, RR_T4, RR_A6);
    r_memory(e, true, 1, RR_T4, RR_T4, 0);
    r_binary(e, ADD, RR_T5, RR_S2, RR_A6);
    r_memory(e, true, 1, RR_T5, RR_T5, 0);
    r_branch(e, RC_NE, RR_T4, RR_T5, next);
    r_step(e, RR_A6, RR_A6, 1);
    r_jump(e, compare);
    r_bind(e, next);
    r_step(e, RR_T3, RR_T3, 1);
    r_jump(e, search);
    r_bind(e, found);
    if (store) {
        r_binary(e, ADD, RR_T4, RR_S0, RR_T0);
        r_memory(e, false, 8, RR_T4, RR_A5, 0);
        r_binary(e, SUB, RR_T4, RR_T3, RR_T0);
        r_memory(e, false, 8, RR_T4, RR_A5, 8);
        r_step(e, RR_A5, RR_A5, 16);
    }
    r_step(e, RR_T2, RR_T2, 1);
    r_branch(e, RC_LT, RR_T1, RR_ZERO, unlimited);
    r_step(e, RR_T1, RR_T1, -1);
    r_bind(e, unlimited);
    r_binary(e, ADD, RR_T0, RR_T3, RR_S3);
    r_jump(e, outer);
    r_bind(e, tail);
    if (store) {
        r_binary(e, ADD, RR_T4, RR_S0, RR_T0);
        r_memory(e, false, 8, RR_T4, RR_A5, 0);
        r_binary(e, SUB, RR_T4, RR_S1, RR_T0);
        r_memory(e, false, 8, RR_T4, RR_A5, 8);
    }
    r_step(e, RR_T2, RR_T2, 1);
}

static void splitter(Risc *e) {
    Label *none = r_label();
    r_bind(e, &e->items_split);
    r_step(e, RR_SP, RR_SP, -64);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    for (unsigned k = 0; k < 5; ++k) r_memory(e, false, 8, (RRegister)(RR_S0 + k), RR_SP, 8 + 8 * k);
    r_move(e, RR_S0, RR_A0);
    r_move(e, RR_S1, RR_A1);
    r_move(e, RR_S2, RR_A2);
    r_move(e, RR_S3, RR_A3);
    r_move(e, RR_S4, RR_A4);
    split_scan(e, false);
    r_memory(e, false, 8, RR_T2, RR_SP, 48);
    r_shift(e, LEFT, RR_A0, RR_T2, 4);
    r_call(e, &e->heap_alloc);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, none);
    r_memory(e, false, 8, RR_A0, RR_SP, 56);
    r_move(e, RR_A5, RR_A0);
    split_scan(e, true);
    r_memory(e, true, 8, RR_A0, RR_SP, 56);
    r_memory(e, true, 8, RR_A1, RR_SP, 48);
    r_call(e, &e->items_dup);
    r_memory(e, true, 8, RR_A1, RR_SP, 48);
    r_bind(e, none);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    for (unsigned k = 0; k < 5; ++k) r_memory(e, true, 8, (RRegister)(RR_S0 + k), RR_SP, 8 + 8 * k);
    r_step(e, RR_SP, RR_SP, 64);
    r_return(e);
}

static void items_frame_saved(Risc *e, bool enter, unsigned saved) {
    if (enter) {
        r_step(e, RR_SP, RR_SP, -96);
        r_memory(e, false, 8, RR_LR, RR_SP, 0);
        for (unsigned k = 0; k < saved; ++k) r_memory(e, false, 8, (RRegister)(RR_S0 + k), RR_SP, 8 + 8 * (int)k);
        return;
    }
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    for (unsigned k = 0; k < saved; ++k) r_memory(e, true, 8, (RRegister)(RR_S0 + k), RR_SP, 8 + 8 * (int)k);
    r_step(e, RR_SP, RR_SP, 96);
    r_return(e);
}

static void item_load(Risc *e, RRegister pointer, RRegister length, RRegister base, RRegister index) {
    r_shift(e, LEFT, RR_T5, index, 4);
    r_binary(e, ADD, RR_T5, base, RR_T5);
    r_memory(e, true, 8, pointer, RR_T5, 0);
    r_memory(e, true, 8, length, RR_T5, 8);
}

static void items_ordering(Risc *e) {
    Label *loop = r_label(), *first = r_label(), *after = r_label(), *before = r_label(), *same = r_label();
    r_bind(e, &e->items_order);
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_A1, RR_ZERO, first);
    r_branch(e, RC_EQ, RR_A3, RR_ZERO, after);
    r_memory(e, true, 1, RR_T0, RR_A0, 0);
    r_memory(e, true, 1, RR_T1, RR_A2, 0);
    r_branch(e, RC_BELOW, RR_T0, RR_T1, before);
    r_branch(e, RC_BELOW, RR_T1, RR_T0, after);
    r_step(e, RR_A0, RR_A0, 1);
    r_step(e, RR_A2, RR_A2, 1);
    r_step(e, RR_A1, RR_A1, -1);
    r_step(e, RR_A3, RR_A3, -1);
    r_jump(e, loop);
    r_bind(e, first);
    r_branch(e, RC_EQ, RR_A3, RR_ZERO, same);
    r_bind(e, before);
    r_load(e, RR_A0, (uint64_t)-1);
    r_return(e);
    r_bind(e, after);
    r_load(e, RR_A0, 1);
    r_return(e);
    r_bind(e, same);
    r_move(e, RR_A0, RR_ZERO);
    r_return(e);
}

static void items_searcher(Risc *e) {
    Label *loop = r_label(), *miss = r_label(), *done = r_label(), *found = r_label();
    r_bind(e, &e->items_search);
    items_frame_saved(e, true, 7);
    r_move(e, RR_S0, RR_A0);
    r_move(e, RR_S1, RR_A1);
    r_move(e, RR_S2, RR_A2);
    r_move(e, RR_S3, RR_A3);
    r_move(e, RR_S4, RR_A4);
    r_move(e, RR_S5, RR_ZERO);
    r_move(e, RR_S6, RR_ZERO);
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_S5, RR_S1, done);
    item_load(e, RR_A0, RR_A1, RR_S0, RR_S5);
    r_move(e, RR_A2, RR_S2);
    r_move(e, RR_A3, RR_S3);
    r_call(e, &e->items_order);
    r_branch(e, RC_NE, RR_A0, RR_ZERO, miss);
    r_branch(e, RC_EQ, RR_S4, RR_ZERO, found);
    r_step(e, RR_S6, RR_S6, 1);
    r_bind(e, miss);
    r_step(e, RR_S5, RR_S5, 1);
    r_jump(e, loop);
    r_bind(e, found);
    r_move(e, RR_A0, RR_S5);
    items_frame_saved(e, false, 7);
    r_bind(e, done);
    r_move(e, RR_A0, RR_S6);
    Label *counted = r_label();
    r_branch(e, RC_NE, RR_S4, RR_ZERO, counted);
    r_load(e, RR_A0, (uint64_t)-1);
    r_bind(e, counted);
    items_frame_saved(e, false, 7);
    r_bind(e, &e->items_equal);
    Label *differ = r_label(), *each = r_label(), *equal = r_label();
    r_branch(e, RC_NE, RR_A1, RR_A3, differ);
    items_frame_saved(e, true, 4);
    r_move(e, RR_S0, RR_A0);
    r_move(e, RR_S1, RR_A1);
    r_move(e, RR_S2, RR_A2);
    r_move(e, RR_S3, RR_ZERO);
    r_bind(e, each);
    r_branch(e, RC_EQ, RR_S3, RR_S1, equal);
    item_load(e, RR_A0, RR_A1, RR_S0, RR_S3);
    item_load(e, RR_A2, RR_A3, RR_S2, RR_S3);
    r_call(e, &e->items_order);
    r_step(e, RR_S3, RR_S3, 1);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, each);
    r_move(e, RR_A0, RR_ZERO);
    items_frame_saved(e, false, 4);
    r_bind(e, equal);
    r_load(e, RR_A0, 1);
    items_frame_saved(e, false, 4);
    r_bind(e, differ);
    r_move(e, RR_A0, RR_ZERO);
    r_return(e);
}

static void items_sorter(Risc *e) {
    Label *outer = r_label(), *inner = r_label(), *place = r_label(), *done = r_label();
    r_bind(e, &e->items_sort);
    items_frame_saved(e, true, 6);
    r_move(e, RR_S0, RR_A0);
    r_move(e, RR_S1, RR_A1);
    r_load(e, RR_S2, 1);
    r_bind(e, outer);
    r_branch(e, RC_AT_LEAST, RR_S2, RR_S1, done);
    item_load(e, RR_S4, RR_S5, RR_S0, RR_S2);
    r_move(e, RR_S3, RR_S2);
    r_bind(e, inner);
    r_branch(e, RC_EQ, RR_S3, RR_ZERO, place);
    r_step(e, RR_T0, RR_S3, -1);
    item_load(e, RR_A0, RR_A1, RR_S0, RR_T0);
    r_move(e, RR_A2, RR_S4);
    r_move(e, RR_A3, RR_S5);
    r_call(e, &e->items_order);
    r_branch(e, RC_GE, RR_ZERO, RR_A0, place);
    r_shift(e, LEFT, RR_T5, RR_S3, 4);
    r_binary(e, ADD, RR_T5, RR_S0, RR_T5);
    r_step(e, RR_T4, RR_T5, -16);
    for (int k = 0; k < 2; ++k) {
        r_memory(e, true, 8, RR_T0, RR_T4, 8 * k);
        r_memory(e, false, 8, RR_T0, RR_T5, 8 * k);
    }
    r_step(e, RR_S3, RR_S3, -1);
    r_jump(e, inner);
    r_bind(e, place);
    r_shift(e, LEFT, RR_T5, RR_S3, 4);
    r_binary(e, ADD, RR_T5, RR_S0, RR_T5);
    r_memory(e, false, 8, RR_S4, RR_T5, 0);
    r_memory(e, false, 8, RR_S5, RR_T5, 8);
    r_step(e, RR_S2, RR_S2, 1);
    r_jump(e, outer);
    r_bind(e, done);
    items_frame_saved(e, false, 6);
}

static void reverser(Risc *e, unsigned kind) {
    unsigned shift = kind == 2;
    Label *none = r_label(), *loop = r_label(), *done = r_label(), *sized = r_label(), *copy = r_label();
    r_bind(e, &e->text_reverse[kind]);
    r_step(e, RR_SP, RR_SP, -32);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    r_memory(e, false, 8, RR_A0, RR_SP, 8);
    r_memory(e, false, 8, RR_A1, RR_SP, 16);
    r_shift(e, LEFT, RR_A0, RR_A1, shift);
    r_call(e, &e->heap_alloc);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, none);
    r_memory(e, true, 8, RR_T0, RR_SP, 8);
    r_memory(e, true, 8, RR_T1, RR_SP, 16);
    r_move(e, RR_T2, RR_ZERO);
    r_shift(e, LEFT, RR_T3, RR_T1, shift);
    r_binary(e, ADD, RR_T3, RR_A0, RR_T3);
    r_bind(e, loop);
    r_branch(e, RC_AT_LEAST, RR_T2, RR_T1, done);
    r_load(e, RR_T4, 1);
    if (kind == 1) {
        r_binary(e, ADD, RR_T5, RR_T0, RR_T2);
        r_memory(e, true, 1, RR_T5, RR_T5, 0);
        static const unsigned limits[] = {0x80, 0xE0, 0xF0};
        for (unsigned k = 0; k < 3; ++k) {
            Label *small = r_label();
            r_load(e, RR_A2, limits[k]);
            r_branch(e, RC_BELOW, RR_T5, RR_A2, small);
            r_step(e, RR_T4, RR_T4, 1);
            r_bind(e, small);
        }
        r_binary(e, SUB, RR_A2, RR_T1, RR_T2);
        r_branch(e, RC_AT_LEAST, RR_A2, RR_T4, sized);
        r_move(e, RR_T4, RR_A2);
    } else if (kind == 2) {
        r_shift(e, LEFT, RR_T5, RR_T2, 1);
        r_binary(e, ADD, RR_T5, RR_T0, RR_T5);
        r_memory(e, true, 2, RR_A2, RR_T5, 0);
        r_load(e, RR_A3, 0xFC00);
        r_binary(e, BIT_AND, RR_A2, RR_A2, RR_A3);
        r_load(e, RR_A4, 0xD800);
        r_branch(e, RC_NE, RR_A2, RR_A4, sized);
        r_step(e, RR_A2, RR_T2, 1);
        r_branch(e, RC_AT_LEAST, RR_A2, RR_T1, sized);
        r_memory(e, true, 2, RR_A2, RR_T5, 2);
        r_binary(e, BIT_AND, RR_A2, RR_A2, RR_A3);
        r_load(e, RR_A4, 0xDC00);
        r_branch(e, RC_NE, RR_A2, RR_A4, sized);
        r_load(e, RR_T4, 2);
    }
    r_bind(e, sized);
    r_shift(e, LEFT, RR_A2, RR_T4, shift);
    r_binary(e, SUB, RR_T3, RR_T3, RR_A2);
    r_shift(e, LEFT, RR_A3, RR_T2, shift);
    r_binary(e, ADD, RR_A3, RR_T0, RR_A3);
    r_move(e, RR_A4, RR_T3);
    r_bind(e, copy);
    r_memory(e, true, 1, RR_A5, RR_A3, 0);
    r_memory(e, false, 1, RR_A5, RR_A4, 0);
    r_step(e, RR_A3, RR_A3, 1);
    r_step(e, RR_A4, RR_A4, 1);
    r_step(e, RR_A2, RR_A2, -1);
    r_branch(e, RC_NE, RR_A2, RR_ZERO, copy);
    r_binary(e, ADD, RR_T2, RR_T2, RR_T4);
    r_jump(e, loop);
    r_bind(e, done);
    r_memory(e, true, 8, RR_A1, RR_SP, 16);
    r_bind(e, none);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    r_step(e, RR_SP, RR_SP, 32);
    r_return(e);
}

static void rows_walk(Risc *e, bool release) {
    Label *row = r_label(), *word = r_label(), *next = r_label(), *rows_done = r_label(), *failed = r_label();
    Label *skip = r_label();
    r_bind(e, release ? &e->rows_release : &e->rows_dup);
    r_step(e, RR_SP, RR_SP, -64);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    for (unsigned k = 0; k < 5; ++k) r_memory(e, false, 8, (RRegister)(RR_S0 + k), RR_SP, 8 + 8 * k);
    r_memory(e, false, 8, RR_A0, RR_SP, 48);
    r_memory(e, false, 8, RR_A1, RR_SP, 56);
    r_move(e, RR_S0, RR_A0);
    r_move(e, RR_S1, RR_A1);
    r_move(e, RR_S2, RR_A2);
    r_move(e, RR_S3, RR_A3);
    r_bind(e, row);
    r_branch(e, RC_EQ, RR_S1, RR_ZERO, rows_done);
    r_move(e, RR_S4, RR_ZERO);
    r_bind(e, word);
    r_shift(e, LEFT, RR_T0, RR_S4, 3);
    r_branch(e, RC_AT_LEAST, RR_T0, RR_S2, next);
    r_load(e, RR_T1, 1);
    r_binary(e, LEFT, RR_T1, RR_T1, RR_S4);
    r_binary(e, BIT_AND, RR_T1, RR_T1, RR_S3);
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, skip);
    r_binary(e, ADD, RR_T0, RR_S0, RR_T0);
    r_memory(e, true, 8, RR_A0, RR_T0, 0);
    if (release) r_call(e, &e->heap_release);
    else {
        r_memory(e, true, 8, RR_A1, RR_T0, 8);
        r_call(e, &e->heap_dup);
        r_branch(e, RC_EQ, RR_A0, RR_ZERO, failed);
        r_shift(e, LEFT, RR_T0, RR_S4, 3);
        r_binary(e, ADD, RR_T0, RR_S0, RR_T0);
        r_memory(e, false, 8, RR_A0, RR_T0, 0);
    }
    r_bind(e, skip);
    r_step(e, RR_S4, RR_S4, 1);
    r_jump(e, word);
    r_bind(e, next);
    r_binary(e, ADD, RR_S0, RR_S0, RR_S2);
    r_step(e, RR_S1, RR_S1, -1);
    r_jump(e, row);
    r_bind(e, rows_done);
    r_memory(e, true, 8, RR_A0, RR_SP, 48);
    if (release) r_call(e, &e->heap_release);
    else r_memory(e, true, 8, RR_A1, RR_SP, 56);
    r_bind(e, failed);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    for (unsigned k = 0; k < 5; ++k) r_memory(e, true, 8, (RRegister)(RR_S0 + k), RR_SP, 8 + 8 * k);
    r_step(e, RR_SP, RR_SP, 64);
    r_return(e);
}

static void repeater(Risc *e) {
    Label *none = r_label(), *loop = r_label(), *done = r_label();
    r_bind(e, &e->text_repeat);
    r_step(e, RR_SP, RR_SP, -48);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    r_memory(e, false, 8, RR_A0, RR_SP, 8);
    r_memory(e, false, 8, RR_A1, RR_SP, 16);
    r_memory(e, false, 8, RR_A2, RR_SP, 24);
    r_binary(e, MUL, RR_A0, RR_A1, RR_A2);
    r_memory(e, false, 8, RR_A0, RR_SP, 32);
    r_call(e, &e->heap_alloc);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, none);
    r_memory(e, false, 8, RR_A0, RR_SP, 40);
    r_move(e, RR_T0, RR_A0);
    r_bind(e, loop);
    r_memory(e, true, 8, RR_T4, RR_SP, 24);
    r_branch(e, RC_EQ, RR_T4, RR_ZERO, done);
    r_step(e, RR_T4, RR_T4, -1);
    r_memory(e, false, 8, RR_T4, RR_SP, 24);
    r_memory(e, true, 8, RR_T1, RR_SP, 8);
    r_memory(e, true, 8, RR_T2, RR_SP, 16);
    copy_bytes(e);
    r_jump(e, loop);
    r_bind(e, done);
    r_memory(e, true, 8, RR_A0, RR_SP, 40);
    r_memory(e, true, 8, RR_A1, RR_SP, 32);
    r_bind(e, none);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    r_step(e, RR_SP, RR_SP, 48);
    r_return(e);
}

static void ascii_case(Risc *e) {
    Label *none = r_label(), *loop = r_label(), *done = r_label(), *keep = r_label();
    r_bind(e, &e->text_case);
    r_step(e, RR_SP, RR_SP, -32);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    r_memory(e, false, 8, RR_A0, RR_SP, 8);
    r_memory(e, false, 8, RR_A1, RR_SP, 16);
    r_memory(e, false, 8, RR_A2, RR_SP, 24);
    r_move(e, RR_A0, RR_A1);
    r_call(e, &e->heap_alloc);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, none);
    r_memory(e, true, 8, RR_T0, RR_SP, 8);
    r_memory(e, true, 8, RR_T1, RR_SP, 16);
    r_memory(e, true, 8, RR_T2, RR_SP, 24);
    r_move(e, RR_T3, RR_A0);
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, done);
    r_memory(e, true, 1, RR_T4, RR_T0, 0);
    r_binary(e, SUB, RR_T5, RR_T4, RR_T2);
    r_load(e, RR_A3, 26);
    r_branch(e, RC_AT_LEAST, RR_T5, RR_A3, keep);
    r_load(e, RR_A3, 32);
    r_binary(e, BIT_XOR, RR_T4, RR_T4, RR_A3);
    r_bind(e, keep);
    r_memory(e, false, 1, RR_T4, RR_T3, 0);
    r_step(e, RR_T0, RR_T0, 1);
    r_step(e, RR_T3, RR_T3, 1);
    r_step(e, RR_T1, RR_T1, -1);
    r_jump(e, loop);
    r_bind(e, done);
    r_memory(e, true, 8, RR_A1, RR_SP, 16);
    r_bind(e, none);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    r_step(e, RR_SP, RR_SP, 32);
    r_return(e);
}

static void items_helpers(Risc *e) {
    if (e->items_orders) {
        items_ordering(e);
        items_searcher(e);
        items_sorter(e);
    }
    if (e->items_splits) splitter(e);
    Label *failed = r_label(), *broken = r_label(), *keep = r_label();
    r_bind(e, &e->items_dup);
    items_frame(e, true);
    items_walk(e, false, failed);
    items_frame(e, false);
    r_bind(e, failed);
    r_memory(e, true, 8, RR_A1, RR_SP, 16);
    r_move(e, RR_A0, RR_ZERO);
    items_frame(e, false);
    r_bind(e, &e->items_release);
    items_frame(e, true);
    items_walk(e, true, broken);
    r_bind(e, broken);
    r_call(e, &e->heap_release);
    items_frame(e, false);
    if (e->items_joins) {
        Label *sized = r_label(), *loop = r_label(), *done = r_label(), *none = r_label();
        r_bind(e, &e->items_join);
        r_step(e, RR_SP, RR_SP, -64);
        r_memory(e, false, 8, RR_LR, RR_SP, 0);
        r_memory(e, false, 8, RR_S0, RR_SP, 8);
        r_memory(e, false, 8, RR_S1, RR_SP, 16);
        r_memory(e, false, 8, RR_S2, RR_SP, 24);
        r_memory(e, false, 8, RR_A2, RR_SP, 32);
        r_memory(e, false, 8, RR_A3, RR_SP, 40);
        r_move(e, RR_S0, RR_A0);
        r_move(e, RR_S1, RR_A1);
        r_move(e, RR_T0, RR_ZERO);
        r_branch(e, RC_EQ, RR_A1, RR_ZERO, sized);
        r_step(e, RR_T1, RR_A1, -1);
        r_binary(e, MUL, RR_T0, RR_T1, RR_A3);
        r_move(e, RR_T1, RR_A0);
        r_move(e, RR_T2, RR_A1);
        r_bind(e, loop);
        r_branch(e, RC_EQ, RR_T2, RR_ZERO, sized);
        r_memory(e, true, 8, RR_T3, RR_T1, 8);
        r_binary(e, ADD, RR_T0, RR_T0, RR_T3);
        r_step(e, RR_T1, RR_T1, 16);
        r_step(e, RR_T2, RR_T2, -1);
        r_jump(e, loop);
        r_bind(e, sized);
        r_memory(e, false, 8, RR_T0, RR_SP, 48);
        r_move(e, RR_A0, RR_T0);
        r_call(e, &e->heap_alloc);
        r_branch(e, RC_EQ, RR_A0, RR_ZERO, none);
        r_memory(e, false, 8, RR_A0, RR_SP, 56);
        r_move(e, RR_S2, RR_A0);
        Label *each = r_label(), *last = r_label();
        r_bind(e, each);
        r_branch(e, RC_EQ, RR_S1, RR_ZERO, done);
        r_move(e, RR_T0, RR_S2);
        r_memory(e, true, 8, RR_T1, RR_S0, 0);
        r_memory(e, true, 8, RR_T2, RR_S0, 8);
        r_binary(e, ADD, RR_S2, RR_S2, RR_T2);
        copy_bytes(e);
        r_step(e, RR_S0, RR_S0, 16);
        r_step(e, RR_S1, RR_S1, -1);
        r_branch(e, RC_EQ, RR_S1, RR_ZERO, last);
        r_move(e, RR_T0, RR_S2);
        r_memory(e, true, 8, RR_T1, RR_SP, 32);
        r_memory(e, true, 8, RR_T2, RR_SP, 40);
        r_binary(e, ADD, RR_S2, RR_S2, RR_T2);
        copy_bytes(e);
        r_jump(e, each);
        r_bind(e, last);
        r_bind(e, done);
        r_memory(e, true, 8, RR_A0, RR_SP, 56);
        r_memory(e, true, 8, RR_A1, RR_SP, 48);
        r_bind(e, none);
        r_memory(e, true, 8, RR_LR, RR_SP, 0);
        r_memory(e, true, 8, RR_S0, RR_SP, 8);
        r_memory(e, true, 8, RR_S1, RR_SP, 16);
        r_memory(e, true, 8, RR_S2, RR_SP, 24);
        r_step(e, RR_SP, RR_SP, 64);
        r_return(e);
    }
    if (e->items_prints) {
        Label *loop = r_label(), *close = r_label(), *bad = r_label(), *done = r_label();
        r_bind(e, &e->items_print);
        r_step(e, RR_SP, RR_SP, -32);
        r_memory(e, false, 8, RR_LR, RR_SP, 0);
        r_memory(e, false, 8, RR_S0, RR_SP, 8);
        r_memory(e, false, 8, RR_S1, RR_SP, 16);
        r_move(e, RR_S0, RR_A0);
        r_move(e, RR_S1, RR_A1);
        write_text(e, "[", bad);
        r_branch(e, RC_EQ, RR_S1, RR_ZERO, close);
        r_bind(e, loop);
        r_load(e, RR_A0, 1);
        r_memory(e, true, 8, RR_A1, RR_S0, 0);
        r_memory(e, true, 8, RR_A2, RR_S0, 8);
        r_call(e, &e->writer);
        r_branch(e, RC_NE, RR_A0, RR_ZERO, bad);
        r_step(e, RR_S0, RR_S0, 16);
        r_step(e, RR_S1, RR_S1, -1);
        r_branch(e, RC_EQ, RR_S1, RR_ZERO, close);
        write_text(e, ", ", bad);
        r_jump(e, loop);
        r_bind(e, close);
        write_text(e, "]", bad);
        r_jump(e, done);
        r_bind(e, bad);
        r_load(e, RR_A0, 1);
        r_bind(e, done);
        r_memory(e, true, 8, RR_LR, RR_SP, 0);
        r_memory(e, true, 8, RR_S0, RR_SP, 8);
        r_memory(e, true, 8, RR_S1, RR_SP, 16);
        r_step(e, RR_SP, RR_SP, 32);
        r_return(e);
    }
    (void)keep;
}

static void decimal_text(Risc *e) {
    Label *positive = r_label(), *next = r_label(), *done = r_label();
    r_bind(e, &e->heap_decimal);
    r_step(e, RR_SP, RR_SP, -64);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    r_memory(e, false, 8, RR_A0, RR_SP, 8);
    r_memory(e, false, 8, RR_A1, RR_SP, 16);
    r_step(e, RR_T3, RR_SP, 64);
    r_move(e, RR_T4, RR_ZERO);
    r_branch(e, RC_EQ, RR_A3, RR_ZERO, positive);
    r_branch(e, RC_GE, RR_A2, RR_ZERO, positive);
    r_binary(e, SUB, RR_A2, RR_ZERO, RR_A2);
    r_load(e, RR_T4, 1);
    r_bind(e, positive);
    r_load(e, RR_T2, 10);
    r_bind(e, next);
    r_binary(e, R_UDIV, RR_T0, RR_A2, RR_T2);
    if (e->arm) r_msub(e, RR_T1, RR_T0, RR_T2, RR_A2);
    else r_binary(e, R_UREM, RR_T1, RR_A2, RR_T2);
    r_step(e, RR_T3, RR_T3, -1);
    r_step(e, RR_T1, RR_T1, '0');
    r_memory(e, false, 1, RR_T1, RR_T3, 0);
    r_move(e, RR_A2, RR_T0);
    r_branch(e, RC_NE, RR_A2, RR_ZERO, next);
    r_branch(e, RC_EQ, RR_T4, RR_ZERO, done);
    r_step(e, RR_T3, RR_T3, -1);
    r_load(e, RR_T1, '-');
    r_memory(e, false, 1, RR_T1, RR_T3, 0);
    r_bind(e, done);
    r_move(e, RR_A2, RR_T3);
    r_step(e, RR_A3, RR_SP, 64);
    r_binary(e, SUB, RR_A3, RR_A3, RR_T3);
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    r_memory(e, true, 8, RR_A1, RR_SP, 16);
    r_call(e, &e->heap_extend);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    r_step(e, RR_SP, RR_SP, 64);
    r_return(e);
}

static unsigned table_key_kind(Type type) {
    Type k = unqualified(table_key(type) & ~(Type)TAINT);
    return k == STR ? 3 : k == BOOL ? 2 : unsigned_type(k) ? 1 : 0;
}

static unsigned table_value_kind(Type type) {
    Type value = table_item(type);
    if (value == UNKNOWN) return 5;
    Type v = unqualified(value & ~(Type)TAINT);
    return v == STR ? 6 : v == F32 ? 4 : floating(v) ? 3 : v == BOOL ? 2 : unsigned_type(v) ? 1 : 0;
}

void r_heap_note_table(Risc *e, Type type) {
    e->tables[shape_index(shape_of(type))] = true;
}

void r_heap_note_table_print(Risc *e, Type type) {
    r_heap_note_table(e, type);
    e->table_prints[table_key_kind(type)][table_value_kind(type)] = true;
}

static void table_entries(Risc *e, RRegister dst, RRegister block, RRegister scratch) {
    r_memory(e, true, 8, scratch, block, TABLE_CAP);
    r_shift(e, LEFT, scratch, scratch, 2);
    r_binary(e, ADD, dst, block, scratch);
    r_step(e, dst, dst, TABLE_INDEX);
}

static void same_bytes(Risc *e, RRegister x, RRegister y, RRegister count, RRegister a, RRegister b, Label *differ) {
    Label *loop = r_label(), *done = r_label();
    r_bind(e, loop);
    r_branch(e, RC_EQ, count, RR_ZERO, done);
    r_memory(e, true, 1, a, x, 0);
    r_memory(e, true, 1, b, y, 0);
    r_branch(e, RC_NE, a, b, differ);
    r_step(e, x, x, 1);
    r_step(e, y, y, 1);
    r_step(e, count, count, -1);
    r_jump(e, loop);
    r_bind(e, done);
}

static void table_finder(Risc *e, TableShape s) {
    Label *loop = r_label(), *next = r_label(), *absent = r_label(), *found = r_label();
    r_bind(e, &e->table_find[shape_index(s)]);
    if (s.key == 2) {
        Label *hashing = r_label(), *hashed = r_label();
        r_load(e, RR_T0, UINT64_C(0xcbf29ce484222325));
        r_load(e, RR_T4, UINT64_C(0x100000001b3));
        r_move(e, RR_T1, RR_A1);
        r_move(e, RR_T2, RR_A3);
        r_bind(e, hashing);
        r_branch(e, RC_EQ, RR_T2, RR_ZERO, hashed);
        r_memory(e, true, 1, RR_T3, RR_T1, 0);
        r_binary(e, BIT_XOR, RR_T0, RR_T0, RR_T3);
        r_binary(e, MUL, RR_T0, RR_T0, RR_T4);
        r_step(e, RR_T1, RR_T1, 1);
        r_step(e, RR_T2, RR_T2, -1);
        r_jump(e, hashing);
        r_bind(e, hashed);
    } else {
        r_load(e, RR_T1, UINT64_C(0x9E3779B97F4A7C15));
        r_binary(e, MUL, RR_T0, RR_A1, RR_T1);
    }
    r_memory(e, true, 8, RR_T5, RR_A0, TABLE_CAP);
    r_step(e, RR_T4, RR_T5, -1);
    r_shift(e, R_LSR, RR_T1, RR_T0, 29);
    r_binary(e, BIT_XOR, RR_T0, RR_T0, RR_T1);
    r_binary(e, BIT_AND, RR_T0, RR_T0, RR_T4);
    r_shift(e, LEFT, RR_T3, RR_T5, 2);
    r_binary(e, ADD, RR_T3, RR_T3, RR_A0);
    r_step(e, RR_T3, RR_T3, TABLE_INDEX);
    r_bind(e, loop);
    r_shift(e, LEFT, RR_T1, RR_T0, 2);
    r_binary(e, ADD, RR_T1, RR_T1, RR_A0);
    r_memory(e, true, 4, RR_T2, RR_T1, TABLE_INDEX);
    r_branch(e, RC_EQ, RR_T2, RR_ZERO, absent);
    r_load(e, RR_T5, TABLE_TOMB);
    r_branch(e, RC_EQ, RR_T2, RR_T5, next);
    r_step(e, RR_T2, RR_T2, -1);
    r_load(e, RR_T5, shape_bytes(s));
    r_binary(e, MUL, RR_T2, RR_T2, RR_T5);
    r_binary(e, ADD, RR_T2, RR_T2, RR_T3);
    if (s.key == 2) {
        r_memory(e, true, 8, RR_T5, RR_T2, 16);
        r_branch(e, RC_NE, RR_T5, RR_A3, next);
        r_memory(e, true, 8, RR_A5, RR_T2, 8);
        r_move(e, RR_A6, RR_A1);
        r_move(e, RR_A7, RR_A3);
        same_bytes(e, RR_A5, RR_A6, RR_A7, RR_T5, RR_A2, next);
        r_jump(e, found);
    } else {
        r_memory(e, true, 8, RR_T5, RR_T2, 8);
        r_branch(e, RC_NE, RR_T5, RR_A1, next);
    }
    r_bind(e, found);
    r_move(e, RR_A0, RR_T2);
    r_step(e, RR_A2, RR_T1, TABLE_INDEX);
    r_return(e);
    r_bind(e, next);
    r_step(e, RR_T0, RR_T0, 1);
    r_binary(e, BIT_AND, RR_T0, RR_T0, RR_T4);
    r_jump(e, loop);
    r_bind(e, absent);
    r_step(e, RR_A2, RR_T1, TABLE_INDEX);
    r_move(e, RR_A0, RR_ZERO);
    r_return(e);
}

static void table_slot(Risc *e, TableShape s, RRegister dst, RRegister block) {
    r_memory(e, true, 8, RR_T0, block, TABLE_USED);
    table_entries(e, dst, block, RR_T2);
    r_load(e, RR_T2, shape_bytes(s));
    r_binary(e, MUL, RR_T2, RR_T0, RR_T2);
    r_binary(e, ADD, dst, dst, RR_T2);
}

static void table_linked(Risc *e, RRegister block) {
    r_memory(e, true, 8, RR_T0, block, TABLE_USED);
    r_step(e, RR_T0, RR_T0, 1);
    r_memory(e, false, 4, RR_T0, RR_A2, 0);
    r_memory(e, false, 8, RR_T0, block, TABLE_USED);
}

static void table_size(Risc *e, TableShape s, RRegister dst, RRegister cap) {
    r_shift(e, R_LSR, RR_T5, cap, 1);
    r_load(e, dst, shape_bytes(s));
    r_binary(e, MUL, RR_T5, RR_T5, dst);
    r_shift(e, LEFT, dst, cap, 2);
    r_binary(e, ADD, dst, dst, RR_T5);
    r_step(e, dst, dst, TABLE_INDEX);
}

static void table_rebuilder(Risc *e, TableShape s) {
    unsigned words = shape_bytes(s) / 8;
    Label *zero = r_label(), *zeroed = r_label(), *loop = r_label(), *next = r_label(), *finished = r_label();
    Label *done = r_label(), *failed = r_label();
    r_bind(e, &e->table_rebuild[shape_index(s)]);
    r_step(e, RR_SP, RR_SP, -48);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    r_memory(e, false, 8, RR_A0, RR_SP, 8);
    r_memory(e, false, 8, RR_A1, RR_SP, 40);
    table_size(e, s, RR_A0, RR_A1);
    r_call(e, &e->heap_alloc);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, failed);
    r_memory(e, false, 8, RR_A0, RR_SP, 16);
    r_memory(e, true, 8, RR_T1, RR_SP, 40);
    r_shift(e, LEFT, RR_T1, RR_T1, 2);
    r_binary(e, ADD, RR_T1, RR_T1, RR_A0);
    r_step(e, RR_T1, RR_T1, TABLE_INDEX);
    r_move(e, RR_T0, RR_A0);
    r_bind(e, zero);
    r_branch(e, RC_AT_LEAST, RR_T0, RR_T1, zeroed);
    r_memory(e, false, 8, RR_ZERO, RR_T0, 0);
    r_step(e, RR_T0, RR_T0, 8);
    r_jump(e, zero);
    r_bind(e, zeroed);
    r_memory(e, true, 8, RR_T1, RR_SP, 40);
    r_memory(e, false, 8, RR_T1, RR_A0, TABLE_CAP);
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    in_heap(e, RR_A0, done);
    r_memory(e, false, 8, RR_ZERO, RR_SP, 24);
    r_bind(e, loop);
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    r_memory(e, true, 8, RR_T0, RR_SP, 24);
    r_memory(e, true, 8, RR_T1, RR_A0, TABLE_USED);
    r_branch(e, RC_AT_LEAST, RR_T0, RR_T1, finished);
    table_entries(e, RR_T2, RR_A0, RR_T3);
    r_load(e, RR_T3, shape_bytes(s));
    r_binary(e, MUL, RR_T3, RR_T0, RR_T3);
    r_binary(e, ADD, RR_T2, RR_T2, RR_T3);
    r_memory(e, false, 8, RR_T2, RR_SP, 32);
    r_memory(e, true, 8, RR_T3, RR_T2, 0);
    r_branch(e, RC_EQ, RR_T3, RR_ZERO, next);
    r_memory(e, true, 8, RR_A1, RR_T2, 8);
    if (s.key == 2) r_memory(e, true, 8, RR_A3, RR_T2, 16);
    r_memory(e, true, 8, RR_A0, RR_SP, 16);
    r_call(e, &e->table_find[shape_index(s)]);
    r_memory(e, true, 8, RR_A0, RR_SP, 16);
    table_slot(e, s, RR_T1, RR_A0);
    r_memory(e, true, 8, RR_T3, RR_SP, 32);
    for (unsigned k = 0; k < words; ++k) {
        r_memory(e, true, 8, RR_T4, RR_T3, (int)(8 * k));
        r_memory(e, false, 8, RR_T4, RR_T1, (int)(8 * k));
    }
    table_linked(e, RR_A0);
    r_bind(e, next);
    r_memory(e, true, 8, RR_T0, RR_SP, 24);
    r_step(e, RR_T0, RR_T0, 1);
    r_memory(e, false, 8, RR_T0, RR_SP, 24);
    r_jump(e, loop);
    r_bind(e, finished);
    r_call(e, &e->heap_release);
    r_bind(e, done);
    r_memory(e, true, 8, RR_A0, RR_SP, 16);
    r_bind(e, failed);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    r_step(e, RR_SP, RR_SP, 48);
    r_return(e);
}

static void duplicate_text(Risc *e, int pointer, int length, Label *failed) {
    r_memory(e, true, 8, RR_A0, RR_SP, pointer);
    r_memory(e, true, 8, RR_A1, RR_SP, length);
    r_call(e, &e->heap_dup);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, failed);
    r_memory(e, false, 8, RR_A0, RR_SP, pointer);
}

static void table_putter(Risc *e, TableShape s) {
    unsigned index = shape_index(s);
    int value = value_offset(s);
    Label *fresh = r_label(), *search = r_label(), *absent = r_label(), *grow = r_label(), *wider = r_label();
    Label *sized = r_label(), *insert = r_label(), *done = r_label(), *failed = r_label(), *unkeyed = r_label();
    r_bind(e, &e->table_put[index]);
    r_step(e, RR_SP, RR_SP, -64);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    r_memory(e, false, 8, RR_A0, RR_SP, 8);
    r_memory(e, false, 8, RR_A1, RR_SP, 16);
    r_memory(e, false, 8, RR_A2, RR_SP, 24);
    r_memory(e, false, 8, RR_A3, RR_SP, 32);
    r_memory(e, false, 8, RR_A5, RR_SP, 40);
    r_memory(e, false, 8, RR_A6, RR_SP, 48);
    if (s.value == 2) duplicate_text(e, 40, 48, failed);
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    in_heap(e, RR_A0, fresh);
    r_bind(e, search);
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    r_memory(e, true, 8, RR_A1, RR_SP, 24);
    r_memory(e, true, 8, RR_A3, RR_SP, 32);
    r_call(e, &e->table_find[index]);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, absent);
    if (s.value == 2) {
        r_memory(e, false, 8, RR_A0, RR_SP, 56);
        r_memory(e, true, 8, RR_A0, RR_A0, value);
        r_call(e, &e->heap_release);
        r_memory(e, true, 8, RR_A0, RR_SP, 56);
    }
    for (unsigned k = 0; k < s.value; ++k) {
        r_memory(e, true, 8, RR_T0, RR_SP, (int)(40 + 8 * k));
        r_memory(e, false, 8, RR_T0, RR_A0, value + (int)(8 * k));
    }
    r_jump(e, done);
    r_bind(e, absent);
    if (s.key == 2) {
        r_memory(e, false, 8, RR_A2, RR_SP, 56);
        duplicate_text(e, 24, 32, unkeyed);
        r_memory(e, true, 8, RR_A2, RR_SP, 56);
    }
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    r_memory(e, true, 8, RR_T0, RR_A0, TABLE_USED);
    r_memory(e, true, 8, RR_T1, RR_A0, TABLE_CAP);
    r_binary(e, ADD, RR_T0, RR_T0, RR_T0);
    r_branch(e, RC_AT_LEAST, RR_T0, RR_T1, grow);
    r_bind(e, insert);
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    table_slot(e, s, RR_T1, RR_A0);
    r_load(e, RR_T3, 1);
    r_memory(e, false, 8, RR_T3, RR_T1, 0);
    for (unsigned k = 0; k < s.key; ++k) {
        r_memory(e, true, 8, RR_T3, RR_SP, (int)(24 + 8 * k));
        r_memory(e, false, 8, RR_T3, RR_T1, (int)(8 + 8 * k));
    }
    for (unsigned k = 0; k < s.value; ++k) {
        r_memory(e, true, 8, RR_T3, RR_SP, (int)(40 + 8 * k));
        r_memory(e, false, 8, RR_T3, RR_T1, value + (int)(8 * k));
    }
    table_linked(e, RR_A0);
    r_memory(e, true, 8, RR_T0, RR_SP, 16);
    r_step(e, RR_T0, RR_T0, 1);
    r_memory(e, false, 8, RR_T0, RR_SP, 16);
    r_jump(e, done);
    r_bind(e, grow);
    r_memory(e, true, 8, RR_T0, RR_SP, 16);
    r_step(e, RR_T0, RR_T0, 1);
    r_shift(e, LEFT, RR_T0, RR_T0, 2);
    r_load(e, RR_A1, 8);
    r_bind(e, wider);
    r_branch(e, RC_AT_LEAST, RR_A1, RR_T0, sized);
    r_shift(e, LEFT, RR_A1, RR_A1, 1);
    r_jump(e, wider);
    r_bind(e, fresh);
    if (s.key == 2) duplicate_text(e, 24, 32, unkeyed);
    r_load(e, RR_A1, 8);
    r_bind(e, sized);
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    r_call(e, &e->table_rebuild[index]);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, unkeyed);
    r_memory(e, false, 8, RR_A0, RR_SP, 8);
    r_memory(e, true, 8, RR_A1, RR_SP, 24);
    r_memory(e, true, 8, RR_A3, RR_SP, 32);
    r_call(e, &e->table_find[index]);
    r_jump(e, insert);
    r_bind(e, done);
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    r_memory(e, true, 8, RR_A1, RR_SP, 16);
    r_jump(e, failed);
    r_bind(e, unkeyed);
    r_move(e, RR_A0, RR_ZERO);
    r_bind(e, failed);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    r_step(e, RR_SP, RR_SP, 64);
    r_return(e);
}

static void table_remover(Risc *e, TableShape s) {
    unsigned index = shape_index(s);
    int value = value_offset(s);
    Label *absent = r_label(), *done = r_label();
    r_bind(e, &e->table_remove[index]);
    r_step(e, RR_SP, RR_SP, -32);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    r_memory(e, false, 8, RR_A1, RR_SP, 8);
    r_branch(e, RC_EQ, RR_A1, RR_ZERO, absent);
    r_move(e, RR_A1, RR_A2);
    r_call(e, &e->table_find[index]);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, absent);
    r_memory(e, false, 8, RR_ZERO, RR_A0, 0);
    r_load(e, RR_T0, TABLE_TOMB);
    r_memory(e, false, 4, RR_T0, RR_A2, 0);
    if (s.value) r_memory(e, true, 8, RR_T0, RR_A0, value);
    else r_move(e, RR_T0, RR_ZERO);
    r_memory(e, false, 8, RR_T0, RR_SP, 16);
    if (s.value == 2) r_memory(e, true, 8, RR_T0, RR_A0, value + 8);
    else r_move(e, RR_T0, RR_ZERO);
    r_memory(e, false, 8, RR_T0, RR_SP, 24);
    if (s.key == 2) {
        r_memory(e, true, 8, RR_A0, RR_A0, 8);
        r_call(e, &e->heap_release);
    }
    r_memory(e, true, 8, RR_A1, RR_SP, 8);
    r_step(e, RR_A1, RR_A1, -1);
    r_memory(e, true, 8, RR_A0, RR_SP, 16);
    r_memory(e, true, 8, RR_A3, RR_SP, 24);
    r_load(e, RR_A2, 1);
    r_jump(e, done);
    r_bind(e, absent);
    r_memory(e, true, 8, RR_A1, RR_SP, 8);
    r_move(e, RR_A0, RR_ZERO);
    r_move(e, RR_A3, RR_ZERO);
    r_move(e, RR_A2, RR_ZERO);
    r_bind(e, done);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    r_step(e, RR_SP, RR_SP, 32);
    r_return(e);
}

static void each_text(Risc *e, TableShape s, bool release, Label *failed) {
    Label *loop = r_label(), *next = r_label(), *done = r_label();
    int value = value_offset(s);
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    table_entries(e, RR_T0, RR_A0, RR_T1);
    r_memory(e, true, 8, RR_T1, RR_A0, TABLE_USED);
    r_load(e, RR_T2, shape_bytes(s));
    r_binary(e, MUL, RR_T1, RR_T1, RR_T2);
    r_binary(e, ADD, RR_T1, RR_T1, RR_T0);
    r_memory(e, false, 8, RR_T0, RR_SP, 16);
    r_memory(e, false, 8, RR_T1, RR_SP, 24);
    r_bind(e, loop);
    r_memory(e, true, 8, RR_T0, RR_SP, 16);
    r_memory(e, true, 8, RR_T1, RR_SP, 24);
    r_branch(e, RC_AT_LEAST, RR_T0, RR_T1, done);
    r_memory(e, true, 8, RR_T2, RR_T0, 0);
    r_branch(e, RC_EQ, RR_T2, RR_ZERO, next);
    for (int part = 0; part < 2; ++part) {
        int offset = part ? value : 8;
        if ((part ? s.value : s.key) != 2) continue;
        r_memory(e, true, 8, RR_T0, RR_SP, 16);
        r_memory(e, true, 8, RR_A0, RR_T0, offset);
        if (release) r_call(e, &e->heap_release);
        else {
            r_memory(e, true, 8, RR_A1, RR_T0, offset + 8);
            r_call(e, &e->heap_dup);
            r_branch(e, RC_EQ, RR_A0, RR_ZERO, failed);
            r_memory(e, true, 8, RR_T0, RR_SP, 16);
            r_memory(e, false, 8, RR_A0, RR_T0, offset);
        }
    }
    r_bind(e, next);
    r_memory(e, true, 8, RR_T0, RR_SP, 16);
    r_step(e, RR_T0, RR_T0, (int)shape_bytes(s));
    r_memory(e, false, 8, RR_T0, RR_SP, 16);
    r_jump(e, loop);
    r_bind(e, done);
}

static void table_copier(Risc *e, TableShape s) {
    Label *keep = r_label(), *failed = r_label(), *done = r_label();
    r_bind(e, &e->table_copy[shape_index(s)]);
    in_heap(e, RR_A0, keep);
    r_step(e, RR_SP, RR_SP, -48);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    r_memory(e, false, 8, RR_A0, RR_SP, 8);
    r_memory(e, false, 8, RR_A1, RR_SP, 32);
    r_memory(e, true, 8, RR_T0, RR_A0, TABLE_CAP);
    table_size(e, s, RR_A0, RR_T0);
    r_memory(e, false, 8, RR_A0, RR_SP, 40);
    r_call(e, &e->heap_alloc);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, done);
    r_move(e, RR_T0, RR_A0);
    r_memory(e, true, 8, RR_T1, RR_SP, 8);
    r_memory(e, true, 8, RR_T2, RR_SP, 40);
    copy_bytes(e);
    r_memory(e, true, 8, RR_T1, RR_SP, 40);
    r_binary(e, SUB, RR_A0, RR_T0, RR_T1);
    if (s.key == 2 || s.value == 2) {
        r_memory(e, false, 8, RR_A0, RR_SP, 8);
        each_text(e, s, false, failed);
        r_memory(e, true, 8, RR_A0, RR_SP, 8);
        r_jump(e, done);
        r_bind(e, failed);
        r_move(e, RR_A0, RR_ZERO);
    }
    r_bind(e, done);
    r_memory(e, true, 8, RR_A1, RR_SP, 32);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    r_step(e, RR_SP, RR_SP, 48);
    r_bind(e, keep);
    r_return(e);
}

static void table_releaser(Risc *e, TableShape s) {
    Label *keep = r_label(), *unused = r_label();
    r_bind(e, &e->table_release[shape_index(s)]);
    in_heap(e, RR_A0, keep);
    r_step(e, RR_SP, RR_SP, -32);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    r_memory(e, false, 8, RR_A0, RR_SP, 8);
    each_text(e, s, true, unused);
    r_bind(e, unused);
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    r_call(e, &e->heap_release);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    r_step(e, RR_SP, RR_SP, 32);
    r_bind(e, keep);
    r_return(e);
}

static void table_comparer(Risc *e, TableShape s) {
    unsigned index = shape_index(s);
    int value = value_offset(s);
    Label *loop = r_label(), *next = r_label(), *same = r_label(), *different = r_label(), *done = r_label();
    r_bind(e, &e->table_equal[index]);
    r_step(e, RR_SP, RR_SP, -48);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    r_branch(e, RC_NE, RR_A1, RR_A3, different);
    r_branch(e, RC_EQ, RR_A1, RR_ZERO, same);
    r_memory(e, false, 8, RR_A2, RR_SP, 8);
    r_memory(e, true, 8, RR_T0, RR_A0, TABLE_USED);
    table_entries(e, RR_T1, RR_A0, RR_T2);
    r_load(e, RR_T2, shape_bytes(s));
    r_binary(e, MUL, RR_T0, RR_T0, RR_T2);
    r_binary(e, ADD, RR_T0, RR_T0, RR_T1);
    r_memory(e, false, 8, RR_T0, RR_SP, 16);
    r_memory(e, false, 8, RR_T1, RR_SP, 24);
    r_bind(e, loop);
    r_memory(e, true, 8, RR_T1, RR_SP, 24);
    r_memory(e, true, 8, RR_T0, RR_SP, 16);
    r_branch(e, RC_AT_LEAST, RR_T1, RR_T0, same);
    r_memory(e, true, 8, RR_T2, RR_T1, 0);
    r_branch(e, RC_EQ, RR_T2, RR_ZERO, next);
    r_memory(e, true, 8, RR_A1, RR_T1, 8);
    if (s.key == 2) r_memory(e, true, 8, RR_A3, RR_T1, 16);
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    r_call(e, &e->table_find[index]);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, different);
    if (s.value) {
        r_memory(e, true, 8, RR_T1, RR_SP, 24);
        if (s.value == 2) {
            r_memory(e, true, 8, RR_A7, RR_T1, value + 8);
            r_memory(e, true, 8, RR_T2, RR_A0, value + 8);
            r_branch(e, RC_NE, RR_A7, RR_T2, different);
            r_memory(e, true, 8, RR_A5, RR_T1, value);
            r_memory(e, true, 8, RR_A6, RR_A0, value);
            same_bytes(e, RR_A5, RR_A6, RR_A7, RR_T2, RR_T3, different);
        } else {
            r_memory(e, true, 8, RR_T2, RR_T1, value);
            r_memory(e, true, 8, RR_T3, RR_A0, value);
            r_branch(e, RC_NE, RR_T2, RR_T3, different);
        }
    }
    r_bind(e, next);
    r_memory(e, true, 8, RR_T1, RR_SP, 24);
    r_step(e, RR_T1, RR_T1, (int)shape_bytes(s));
    r_memory(e, false, 8, RR_T1, RR_SP, 24);
    r_jump(e, loop);
    r_bind(e, same);
    r_load(e, RR_A0, 1);
    r_jump(e, done);
    r_bind(e, different);
    r_move(e, RR_A0, RR_ZERO);
    r_bind(e, done);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    r_step(e, RR_SP, RR_SP, 48);
    r_return(e);
}

static void table_shown(Risc *e, unsigned kind, bool text, RRegister entry, int offset, Label *failed) {
    if (text) {
        r_memory(e, true, 8, RR_A1, entry, offset);
        r_memory(e, true, 8, RR_A2, entry, offset + 8);
        r_load(e, RR_A0, 1);
        r_call(e, &e->writer);
        r_branch(e, RC_NE, RR_A0, RR_ZERO, failed);
        return;
    }
    r_memory(e, true, 8, RR_A0, entry, offset);
    if (kind == 2) {
        Label *shown = r_label();
        r_move(e, RR_T0, RR_A0);
        r_address(e, RR_A1, e->data.size);
        append(&e->data, "truefalse", 9);
        r_load(e, RR_A2, 4);
        r_branch(e, RC_NE, RR_T0, RR_ZERO, shown);
        r_step(e, RR_A1, RR_A1, 4);
        r_step(e, RR_A2, RR_A2, 1);
        r_bind(e, shown);
        r_load(e, RR_A0, 1);
        r_call(e, &e->writer);
    } else if (kind == 3 || kind == 4) {
        r_load(e, RR_A1, kind == 4);
        r_call(e, &e->real);
    } else {
        if (kind) r_move(e, RR_A1, RR_ZERO);
        else r_set(e, RC_LT, RR_A1, RR_A0, RR_ZERO);
        r_call(e, &e->decimal);
    }
    r_branch(e, RC_NE, RR_A0, RR_ZERO, failed);
}

static void table_printer(Risc *e, unsigned key, unsigned value) {
    bool set = value == 5;
    TableShape s = {key == 3 ? 2 : 1, set ? 0 : value == 6 ? 2 : 1};
    unsigned bytes = shape_bytes(s);
    Label *loop = r_label(), *next = r_label(), *close = r_label(), *empty = r_label(), *failed = r_label();
    Label *done = r_label(), *first = r_label();
    r_bind(e, &e->table_print[key][value]);
    r_step(e, RR_SP, RR_SP, -48);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    r_memory(e, false, 8, RR_S0, RR_SP, 8);
    r_memory(e, false, 8, RR_S1, RR_SP, 16);
    r_memory(e, false, 8, RR_S2, RR_SP, 24);
    r_branch(e, RC_EQ, RR_A1, RR_ZERO, empty);
    table_entries(e, RR_S0, RR_A0, RR_T0);
    r_memory(e, true, 8, RR_S1, RR_A0, TABLE_USED);
    r_load(e, RR_T0, bytes);
    r_binary(e, MUL, RR_S1, RR_S1, RR_T0);
    r_binary(e, ADD, RR_S1, RR_S1, RR_S0);
    r_load(e, RR_S2, 1);
    write_text(e, "{", failed);
    r_bind(e, loop);
    r_branch(e, RC_AT_LEAST, RR_S0, RR_S1, close);
    r_memory(e, true, 8, RR_T0, RR_S0, 0);
    r_branch(e, RC_EQ, RR_T0, RR_ZERO, next);
    r_branch(e, RC_NE, RR_S2, RR_ZERO, first);
    write_text(e, ", ", failed);
    r_bind(e, first);
    r_move(e, RR_S2, RR_ZERO);
    table_shown(e, key, key == 3, RR_S0, 8, failed);
    if (!set) {
        write_text(e, ": ", failed);
        table_shown(e, value, value == 6, RR_S0, value_offset(s), failed);
    }
    r_bind(e, next);
    r_step(e, RR_S0, RR_S0, (int)bytes);
    r_jump(e, loop);
    r_bind(e, close);
    write_text(e, "}", failed);
    r_jump(e, done);
    r_bind(e, empty);
    write_text(e, set ? "set()" : "{}", failed);
    r_jump(e, done);
    r_bind(e, failed);
    r_load(e, RR_A0, 1);
    r_bind(e, done);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    r_memory(e, true, 8, RR_S0, RR_SP, 8);
    r_memory(e, true, 8, RR_S1, RR_SP, 16);
    r_memory(e, true, 8, RR_S2, RR_SP, 24);
    r_step(e, RR_SP, RR_SP, 48);
    r_return(e);
}

static void table_collector(Risc *e, unsigned shift) {
    Label *loop = r_label(), *next = r_label(), *done = r_label(), *none = r_label();
    unsigned width = 1u << shift;
    r_bind(e, &e->table_collect[shift]);
    r_step(e, RR_SP, RR_SP, -80);
    r_memory(e, false, 8, RR_LR, RR_SP, 0);
    r_memory(e, false, 8, RR_S0, RR_SP, 8);
    r_memory(e, false, 8, RR_S1, RR_SP, 16);
    r_memory(e, false, 8, RR_S2, RR_SP, 24);
    r_memory(e, false, 8, RR_A1, RR_SP, 32);
    r_memory(e, false, 8, RR_A2, RR_SP, 40);
    r_memory(e, false, 8, RR_A3, RR_SP, 48);
    r_move(e, RR_S1, RR_A1);
    table_entries(e, RR_S0, RR_A0, RR_T1);
    r_shift(e, LEFT, RR_A0, RR_A1, shift);
    r_call(e, &e->heap_alloc);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, none);
    r_memory(e, false, 8, RR_A0, RR_SP, 56);
    r_move(e, RR_S2, RR_A0);
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_S1, RR_ZERO, done);
    r_memory(e, true, 8, RR_T0, RR_S0, 0);
    r_branch(e, RC_EQ, RR_T0, RR_ZERO, next);
    r_memory(e, true, 8, RR_T1, RR_SP, 48);
    r_binary(e, ADD, RR_T1, RR_S0, RR_T1);
    if (width == 16) {
        r_memory(e, true, 8, RR_A0, RR_T1, 0);
        r_memory(e, true, 8, RR_A1, RR_T1, 8);
        r_memory(e, false, 8, RR_A1, RR_S2, 8);
        r_call(e, &e->heap_dup);
        r_branch(e, RC_EQ, RR_A0, RR_ZERO, none);
        r_memory(e, false, 8, RR_A0, RR_S2, 0);
    } else {
        r_memory(e, true, 8, RR_T2, RR_T1, 0);
        r_memory(e, false, width, RR_T2, RR_S2, 0);
    }
    r_step(e, RR_S2, RR_S2, (int)width);
    r_step(e, RR_S1, RR_S1, -1);
    r_bind(e, next);
    r_memory(e, true, 8, RR_T0, RR_SP, 40);
    r_binary(e, ADD, RR_S0, RR_S0, RR_T0);
    r_jump(e, loop);
    r_bind(e, done);
    r_memory(e, true, 8, RR_A0, RR_SP, 56);
    r_memory(e, true, 8, RR_A1, RR_SP, 32);
    r_bind(e, none);
    r_memory(e, true, 8, RR_LR, RR_SP, 0);
    r_memory(e, true, 8, RR_S0, RR_SP, 8);
    r_memory(e, true, 8, RR_S1, RR_SP, 16);
    r_memory(e, true, 8, RR_S2, RR_SP, 24);
    r_step(e, RR_SP, RR_SP, 80);
    r_return(e);
}

static void table_helpers(Risc *e) {
    for (unsigned shift = 0; shift < 5; ++shift)
        if (e->collects[shift]) table_collector(e, shift);
    for (unsigned key = 1; key <= 2; ++key)
        for (unsigned value = 0; value <= 2; ++value) {
            TableShape s = {key, value};
            if (!e->tables[shape_index(s)]) continue;
            table_finder(e, s);
            table_rebuilder(e, s);
            table_putter(e, s);
            table_remover(e, s);
            table_copier(e, s);
            table_releaser(e, s);
            table_comparer(e, s);
        }
    for (unsigned key = 0; key < 4; ++key)
        for (unsigned value = 0; value < 7; ++value)
            if (e->table_prints[key][value]) table_printer(e, key, value);
}

static void sorter(Risc *e, unsigned kind, unsigned shift);

static void below(Risc *e, RRegister value, unsigned limit, Label *target) {
    r_load(e, RR_T5, limit);
    r_branch(e, RC_BELOW, value, RR_T5, target);
}

static void continuation(Risc *e, RRegister dst, int offset) {
    r_memory(e, true, 1, RR_T4, RR_T0, offset);
    r_extend(e, RR_T4, RR_T4, 6, true);
    r_shift(e, LEFT, dst, dst, 6);
    r_binary(e, BIT_OR, dst, dst, RR_T4);
}

static void transcode_frame(Risc *e, bool enter) {
    if (enter) r_step(e, RR_SP, RR_SP, -48);
    r_memory(e, !enter, 8, RR_LR, RR_SP, 0);
    r_memory(e, !enter, 8, RR_S2, RR_SP, 32);
    r_memory(e, !enter, 8, RR_S3, RR_SP, 40);
    if (!enter) r_step(e, RR_SP, RR_SP, 48);
}

static void widener(Risc *e) {
    Label *loop = r_label(), *two = r_label(), *three = r_label(), *store = r_label(), *done = r_label();
    Label *failed = r_label();
    r_bind(e, &e->heap_widen);
    transcode_frame(e, true);
    r_memory(e, false, 8, RR_A0, RR_SP, 8);
    r_memory(e, false, 8, RR_A1, RR_SP, 16);
    r_binary(e, ADD, RR_A0, RR_A1, RR_A1);
    r_step(e, RR_A0, RR_A0, 2);
    r_call(e, &e->heap_alloc);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, failed);
    r_memory(e, true, 8, RR_T0, RR_SP, 8);
    r_memory(e, true, 8, RR_T1, RR_SP, 16);
    r_binary(e, ADD, RR_T1, RR_T0, RR_T1);
    r_move(e, RR_T2, RR_A0);
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_T0, RR_T1, done);
    r_memory(e, true, 1, RR_T3, RR_T0, 0);
    r_step(e, RR_T0, RR_T0, 1);
    below(e, RR_T3, 0x80, store);
    below(e, RR_T3, 0xE0, two);
    below(e, RR_T3, 0xF0, three);
    r_extend(e, RR_T3, RR_T3, 3, true);
    continuation(e, RR_T3, 0);
    continuation(e, RR_T3, 1);
    continuation(e, RR_T3, 2);
    r_step(e, RR_T0, RR_T0, 3);
    r_step(e, RR_T3, RR_T3, -65536);
    r_shift(e, R_LSR, RR_T4, RR_T3, 10);
    r_step(e, RR_T4, RR_T4, 0xD800);
    r_memory(e, false, 2, RR_T4, RR_T2, 0);
    r_step(e, RR_T2, RR_T2, 2);
    r_extend(e, RR_T3, RR_T3, 10, true);
    r_step(e, RR_T3, RR_T3, 0xDC00);
    r_jump(e, store);
    r_bind(e, three);
    r_extend(e, RR_T3, RR_T3, 4, true);
    continuation(e, RR_T3, 0);
    continuation(e, RR_T3, 1);
    r_step(e, RR_T0, RR_T0, 2);
    r_jump(e, store);
    r_bind(e, two);
    r_extend(e, RR_T3, RR_T3, 5, true);
    continuation(e, RR_T3, 0);
    r_step(e, RR_T0, RR_T0, 1);
    r_bind(e, store);
    r_memory(e, false, 2, RR_T3, RR_T2, 0);
    r_step(e, RR_T2, RR_T2, 2);
    r_jump(e, loop);
    r_bind(e, done);
    r_binary(e, SUB, RR_A1, RR_T2, RR_A0);
    r_shift(e, R_LSR, RR_A1, RR_A1, 1);
    r_bind(e, failed);
    transcode_frame(e, false);
    r_return(e);
}

static void narrower(Risc *e) {
    Label *loop = r_label(), *done = r_label(), *invalid = r_label(), *failed = r_label();
    r_bind(e, &e->heap_narrow);
    transcode_frame(e, true);
    r_move(e, RR_S2, RR_A0);
    r_move(e, RR_S3, RR_A1);
    r_load(e, RR_A2, 3);
    r_binary(e, MUL, RR_A0, RR_A1, RR_A2);
    r_step(e, RR_A0, RR_A0, 1);
    r_call(e, &e->heap_alloc);
    r_load(e, RR_A1, 0);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, failed);
    r_memory(e, false, 8, RR_A0, RR_SP, 8);
    r_move(e, RR_T1, RR_A0);
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_S3, RR_ZERO, done);
    r_wide_scalar(e, invalid);
    r_jump(e, loop);
    r_bind(e, invalid);
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    r_call(e, &e->heap_release);
    r_load(e, RR_A0, 0);
    r_load(e, RR_A1, 1);
    r_jump(e, failed);
    r_bind(e, done);
    r_memory(e, true, 8, RR_A0, RR_SP, 8);
    r_binary(e, SUB, RR_A1, RR_T1, RR_A0);
    r_bind(e, failed);
    transcode_frame(e, false);
    r_return(e);
}

void r_heap_helpers(Risc *e) {
    if (!e->heap) return;
    size_t start = e->code.size;
    decimal_text(e);
    for (unsigned kind = 0; kind < 4; ++kind)
        for (unsigned shift = 0; shift < 4; ++shift)
            if (e->list_prints[kind][shift]) list_printer(e, kind, shift);
    for (unsigned kind = 0; kind < 2; ++kind)
        for (unsigned shift = 0; shift < 4; ++shift)
            if (e->list_sorts[kind][shift]) sorter(e, kind, shift);
    table_helpers(e);
    if (e->items) items_helpers(e);
    for (unsigned kind = 0; kind < 3; ++kind)
        if (e->reverses[kind]) reverser(e, kind);
    if (e->cases) ascii_case(e);
    if (e->repeats) repeater(e);
    if (e->text_rows) {
        rows_walk(e, false);
        rows_walk(e, true);
    }
    for (unsigned wide = 0; wide < 2; ++wide)
        if (e->unicode_cases[wide]) r_unicode_case(e, wide);
    if (e->widens) widener(e);
    if (e->narrows) narrower(e);
    allocator(e);
    release(e);
    reserve(e);
    r_bind(e, &e->heap_join);
    build(e, false);
    extend(e);
    Label *keep = r_label();
    r_bind(e, &e->heap_dup);
    in_heap(e, RR_A0, keep);
    r_move(e, RR_A2, RR_ZERO);
    r_move(e, RR_A3, RR_ZERO);
    r_jump(e, &e->heap_join);
    r_bind(e, keep);
    r_return(e);
    list_region(e->program, start, e->code.size, "rt_heap");
}

static void argument(Risc *e, RFunction *f, int slot, unsigned part, RRegister target) {
    RRegister value = r_read(e, f, slot, part, target);
    if (value != target) r_move(e, target, value);
}

void r_heap_release_slot(Risc *e, RFunction *f, int slot) {
    if (f->slots[slot].table_type && r_table_text(f->slots[slot].table_type)) {
        r_heap_release_table(e, f, slot);
        return;
    }
    Label *skip = r_label();
    RRegister value = r_read(e, f, slot, 0, RR_A0);
    r_branch(e, RC_EQ, value, RR_ZERO, skip);
    if (value != RR_A0) r_move(e, RR_A0, value);
    Record *rows = row_record(f->slots[slot]);
    if (items(f->slots[slot])) {
        argument(e, f, slot, 1, RR_A1);
        r_call(e, &e->items_release);
    } else if (rows && row_texts(rows)) {
        argument(e, f, slot, 1, RR_A1);
        r_load(e, RR_A2, 8 * f->slots[slot].row_words);
        r_load(e, RR_A3, row_texts(rows));
        r_call(e, &e->rows_release);
    } else r_call(e, &e->heap_release);
    r_bind(e, skip);
}

void r_heap_store(Risc *e, RFunction *f, int slot) {
    r_heap_release_slot(e, f, slot);
    r_write(e, f, slot, 0, RR_A3);
    r_write(e, f, slot, 1, RR_A1);
}

static void call(Risc *e, RFunction *f, Instruction *op, Label *helper) {
    r_call(e, helper);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, r_failure(e, op->token, E_MEMORY));
    r_move(e, RR_A3, RR_A0);
    if (f->handlers) r_success(e);
}

static unsigned list_shift(RSlot slot) {
    if (items(slot)) return 4;
    return slot.list_type && !slot.row_words ? (unsigned)__builtin_ctz(element_bytes(element(slot.list_type))) : 0;
}

static void row_address(Risc *e, RFunction *f, Instruction *op, int list, int index, unsigned offset) {
    RRegister at = r_read(e, f, index, 0, RR_T0);
    r_move(e, RR_T0, at);
    r_move(e, RR_T1, r_length(e, f, list, RR_T1));
    r_branch(e, RC_AT_LEAST, RR_T0, RR_T1, r_failure(e, op->token, P_INDEX));
    r_load(e, RR_T1, 8 * f->slots[list].row_words);
    r_binary(e, MUL, RR_T0, RR_T0, RR_T1);
    r_move(e, RR_T3, r_read(e, f, list, 0, RR_T3));
    r_binary(e, ADD, RR_T3, RR_T3, RR_T0);
    if (offset) r_step(e, RR_T3, RR_T3, (int)(8 * offset));
}

static void row_part(Instruction *op, unsigned *offset, unsigned *count) {
    Record *r = op->contract;
    int column = (int)(op->imm / ROW_COLUMN) - 1;
    *offset = column < 0 ? 0 : (unsigned)r->fields[column].offset;
    *count = column < 0 ? (unsigned)r->slots : (unsigned)value_slots(r->fields[column].type);
}

static void row_store(Risc *e, RFunction *f, Record *r, unsigned offset, int first, unsigned count) {
    unsigned base = row_word(r, (int)offset);
    for (unsigned k = 0; k < count; ++k) {
        unsigned word = row_word(r, (int)(offset + k)) - base;
        r_memory(e, false, 8, r_read(e, f, first + (int)k, 0, RR_T2), RR_T3, 8 * word);
        if (row_text(r, (int)(offset + k)))
            r_memory(e, false, 8, r_read(e, f, first + (int)k, 1, RR_T2), RR_T3, 8 * word + 8);
    }
}

static void row_own(Risc *e, Instruction *op, Record *r, unsigned offset, unsigned count, bool release) {
    unsigned base = row_word(r, (int)offset);
    r_move(e, RR_A7, RR_T3);
    for (unsigned k = 0; k < count; ++k) {
        if (!row_text(r, (int)(offset + k))) continue;
        unsigned word = row_word(r, (int)(offset + k)) - base;
        Label *kept = r_label();
        if (release) {
            r_memory(e, true, 8, RR_A0, RR_A7, 8 * word);
            r_call(e, &e->heap_release);
            continue;
        }
        r_memory(e, true, 8, RR_A0, RR_A7, 8 * word);
        r_memory(e, true, 8, RR_A1, RR_A7, 8 * word + 8);
        r_branch(e, RC_EQ, RR_A0, RR_ZERO, kept);
        r_call(e, &e->heap_dup);
        r_branch(e, RC_EQ, RR_A0, RR_ZERO, r_failure(e, op->token, E_MEMORY));
        r_memory(e, false, 8, RR_A0, RR_A7, 8 * word);
        r_bind(e, kept);
    }
    r_move(e, RR_T3, RR_A7);
}

static bool row_has_text(Record *r, unsigned offset, unsigned count) {
    for (unsigned k = 0; k < count; ++k)
        if (row_text(r, (int)(offset + k))) return true;
    return false;
}

void r_heap_take_copy(Risc *e, RFunction *f, Instruction *op, int slot) {
    Label *kept = r_label();
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, kept);
    if (f->slots[slot].wide) r_shift(e, LEFT, RR_A1, RR_A1, 1);
    r_call(e, &e->heap_dup);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, r_failure(e, op->token, E_MEMORY));
    if (f->slots[slot].wide) r_shift(e, R_LSR, RR_A1, RR_A1, 1);
    r_bind(e, kept);
    r_move(e, RR_A3, RR_A0);
    r_heap_store(e, f, slot);
}

void r_heap_row(Risc *e, RFunction *f, Instruction *op) {
    unsigned offset, count;
    if (op->op == CHECK_INDEX) {
        row_address(e, f, op, op->a, op->b, 0);
        return;
    }
    row_part(op, &offset, &count);
    Record *r = row_record(f->slots[op->op == ROW_GET ? op->a : op->dst]);
    if (op->op == ROW_GET) {
        row_address(e, f, op, op->a, op->b, row_word(r, (int)offset));
        unsigned base = row_word(r, (int)offset);
        for (unsigned k = 0; k < count; ++k) {
            unsigned word = row_word(r, (int)(offset + k)) - base;
            if (row_text(r, (int)(offset + k)) && f->slots[op->dst + (int)k].heap_owned) {
                r_move(e, RR_A7, RR_T3);
                r_memory(e, true, 8, RR_A0, RR_T3, 8 * word);
                r_memory(e, true, 8, RR_A1, RR_T3, 8 * word + 8);
                r_heap_take_copy(e, f, op, op->dst + (int)k);
                r_move(e, RR_T3, RR_A7);
                continue;
            }
            if (row_text(r, (int)(offset + k))) {
                r_memory(e, true, 8, RR_T2, RR_T3, 8 * word);
                r_memory(e, true, 8, RR_T4, RR_T3, 8 * word + 8);
                r_write(e, f, op->dst + (int)k, 0, RR_T2);
                r_write(e, f, op->dst + (int)k, 1, RR_T4);
                continue;
            }
            RRegister dst = r_destination(f, op->dst + (int)k, RR_T2);
            r_memory(e, true, 8, dst, RR_T3, 8 * word);
            r_write(e, f, op->dst + (int)k, 0, dst);
        }
        return;
    }
    row_address(e, f, op, op->dst, op->b, row_word(r, (int)offset));
    bool text = row_has_text(r, offset, count);
    if (text) {
        row_own(e, op, r, offset, count, true);
        row_address(e, f, op, op->dst, op->b, row_word(r, (int)offset));
    }
    row_store(e, f, r, offset, op->a, count);
    if (text) row_own(e, op, r, offset, count, false);
    if (text && f->handlers) r_success(e);
}

static void push_row(Risc *e, RFunction *f, Instruction *op) {
    unsigned bytes = 8 * f->slots[op->dst].row_words;
    argument(e, f, op->dst, 0, RR_A0);
    argument(e, f, op->dst, 1, RR_A1);
    r_load(e, RR_A2, bytes);
    r_binary(e, MUL, RR_A1, RR_A1, RR_A2);
    call(e, f, op, &e->heap_reserve);
    r_move(e, RR_T0, r_read(e, f, op->dst, 1, RR_T0));
    r_load(e, RR_T1, bytes);
    r_binary(e, MUL, RR_T1, RR_T0, RR_T1);
    r_binary(e, ADD, RR_T3, RR_A0, RR_T1);
    r_step(e, RR_T0, RR_T0, 1);
    r_write(e, f, op->dst, 1, RR_T0);
    r_write(e, f, op->dst, 0, RR_A0);
    Record *r = row_record(f->slots[op->dst]);
    row_store(e, f, r, 0, op->a, (unsigned)r->slots);
    if (row_has_text(r, 0, (unsigned)r->slots)) {
        row_own(e, op, r, 0, (unsigned)r->slots, false);
        if (f->handlers) r_success(e);
    }
}

void r_heap_duplicate(Risc *e, RFunction *f, Instruction *op, int slot) {
    if (f->slots[slot].table_type) {
        call(e, f, op, &e->table_copy[shape_index(shape_of(f->slots[slot].table_type))]);
        return;
    }
    unsigned shift = f->slots[slot].wide ? 1 : list_shift(f->slots[slot]), row = 8 * f->slots[slot].row_words;
    if (row) {
        r_load(e, RR_A4, row);
        r_binary(e, MUL, RR_A1, RR_A1, RR_A4);
    } else if (shift) r_shift(e, LEFT, RR_A1, RR_A1, shift);
    call(e, f, op, &e->heap_dup);
    if (row) {
        r_load(e, RR_A4, row);
        r_binary(e, R_UDIV, RR_A1, RR_A1, RR_A4);
    } else if (shift) r_shift(e, R_LSR, RR_A1, RR_A1, shift);
    if (items(f->slots[slot])) call(e, f, op, &e->items_dup);
    Record *rows = row_record(f->slots[slot]);
    if (rows && row_texts(rows)) {
        r_load(e, RR_A2, 8 * f->slots[slot].row_words);
        r_load(e, RR_A3, row_texts(rows));
        call(e, f, op, &e->rows_dup);
    }
}

void r_heap_print_table(Risc *e, RFunction *f, Instruction *op) {
    Type type = f->slots[op->a].table_type;
    argument(e, f, op->a, 0, RR_A0);
    argument(e, f, op->a, 1, RR_A1);
    r_call(e, &e->table_print[table_key_kind(type)][table_value_kind(type)]);
}

static void empty_table(Risc *e, RFunction *f, int slot) {
    size_t at = (e->data.size + 7) & ~(size_t)7;
    uint64_t zero = 0;
    append(&e->data, &zero, at - e->data.size);
    append(&e->data, &zero, 8);
    r_address(e, RR_A3, at);
    r_move(e, RR_A1, RR_ZERO);
    r_heap_store(e, f, slot);
}

static void key_words(Risc *e, RFunction *f, TableShape s, int slot) {
    argument(e, f, slot, 0, RR_A2);
    if (s.key == 2) argument(e, f, slot, 1, RR_A3);
    else r_move(e, RR_A3, RR_ZERO);
}

static void table_put(Risc *e, RFunction *f, Instruction *op) {
    TableShape s = shape_of(f->slots[op->dst].table_type);
    argument(e, f, op->dst, 0, RR_A0);
    argument(e, f, op->dst, 1, RR_A1);
    key_words(e, f, s, op->a);
    if (s.value) argument(e, f, op->b, 0, RR_A5);
    else r_move(e, RR_A5, RR_ZERO);
    if (s.value == 2) argument(e, f, op->b, 1, RR_A6);
    else r_move(e, RR_A6, RR_ZERO);
    call(e, f, op, &e->table_put[shape_index(s)]);
    r_write(e, f, op->dst, 0, RR_A3);
    r_write(e, f, op->dst, 1, RR_A1);
}

static RRegister table_cursor_entry(Risc *e, RFunction *f, Instruction *op) {
    TableShape s = shape_of(f->slots[op->a].table_type);
    r_move(e, RR_T2, r_read(e, f, op->a, 0, RR_T2));
    table_entries(e, RR_T3, RR_T2, RR_T0);
    r_move(e, RR_T0, r_read(e, f, op->b, 0, RR_T0));
    r_step(e, RR_T0, RR_T0, -1);
    r_load(e, RR_T1, shape_bytes(s));
    r_binary(e, MUL, RR_T0, RR_T0, RR_T1);
    r_binary(e, ADD, RR_T3, RR_T3, RR_T0);
    return RR_T3;
}

static void table_step(Risc *e, RFunction *f, Instruction *op) {
    TableShape s = shape_of(f->slots[op->a].table_type);
    Label *loop = r_label(), *missing = r_label(), *found = r_label(), *done = r_label();
    r_move(e, RR_T0, r_read(e, f, op->b, 0, RR_T0));
    r_move(e, RR_T1, r_length(e, f, op->a, RR_T1));
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, missing);
    r_move(e, RR_T2, r_read(e, f, op->a, 0, RR_T2));
    r_memory(e, true, 8, RR_T1, RR_T2, TABLE_USED);
    table_entries(e, RR_T3, RR_T2, RR_T4);
    r_load(e, RR_T5, shape_bytes(s));
    r_bind(e, loop);
    r_branch(e, RC_AT_LEAST, RR_T0, RR_T1, missing);
    r_binary(e, MUL, RR_T4, RR_T0, RR_T5);
    r_binary(e, ADD, RR_T4, RR_T4, RR_T3);
    r_memory(e, true, 8, RR_T4, RR_T4, 0);
    r_branch(e, RC_NE, RR_T4, RR_ZERO, found);
    r_step(e, RR_T0, RR_T0, 1);
    r_jump(e, loop);
    r_bind(e, missing);
    r_load(e, RR_T4, 0);
    r_jump(e, done);
    r_bind(e, found);
    r_load(e, RR_T4, 1);
    r_bind(e, done);
    r_step(e, RR_T0, RR_T0, 1);
    r_write(e, f, op->b, 0, RR_T0);
    r_write(e, f, op->dst, 0, RR_T4);
}

void r_heap_release_table(Risc *e, RFunction *f, int slot) {
    TableShape s = shape_of(f->slots[slot].table_type);
    argument(e, f, slot, 0, RR_A0);
    r_call(e, s.key == 2 || s.value == 2 ? &e->table_release[shape_index(s)] : &e->heap_release);
}

void r_heap_note_collect(Risc *e, Type list) {
    e->collects[r_text_list_type(list) ? 4 : __builtin_ctz(element_bytes(element(list)))] = true;
}

static void collect(Risc *e, RFunction *f, Instruction *op) {
    TableShape s = shape_of(f->slots[op->a].table_type);
    Type list = instruction_type(op->imm);
    unsigned shift = r_text_list_type(list) ? 4 : (unsigned)__builtin_ctz(element_bytes(element(list)));
    argument(e, f, op->a, 0, RR_A0);
    argument(e, f, op->a, 1, RR_A1);
    r_load(e, RR_A2, shape_bytes(s));
    r_load(e, RR_A3, op->imm & TABLE_VALUES ? (uint64_t)value_offset(s) : 8);
    call(e, f, op, &e->table_collect[shift]);
    r_heap_store(e, f, op->dst);
}

void r_heap_split(Risc *e, RFunction *f, Instruction *op) {
    argument(e, f, op->b, 1, RR_A3);
    r_branch(e, RC_EQ, RR_A3, RR_ZERO, r_failure(e, op->token, E_SEPARATOR));
    argument(e, f, op->a, 0, RR_A0);
    argument(e, f, op->a, 1, RR_A1);
    argument(e, f, op->b, 0, RR_A2);
    argument(e, f, op->b, 1, RR_A3);
    if (op->c) argument(e, f, op->c, 0, RR_A4);
    else r_load(e, RR_A4, UINT64_MAX);
    call(e, f, op, &e->items_split);
    r_heap_store(e, f, op->dst);
}

bool r_heap_items_compare(Risc *e, RFunction *f, Instruction *op) {
    Operator kind = (Operator)((op->imm >> 8) & 255);
    RRegister result = RR_A0;
    if (kind == CONTAINS && op->b > 0 && items(f->slots[op->b])) {
        argument(e, f, op->b, 0, RR_A0);
        argument(e, f, op->b, 1, RR_A1);
        argument(e, f, op->a, 0, RR_A2);
        argument(e, f, op->a, 1, RR_A3);
        r_move(e, RR_A4, RR_ZERO);
        r_call(e, &e->items_search);
        r_shift(e, R_LSR, RR_A0, RR_A0, 63);
        if (!((op->imm >> 16) & 1)) {
            r_load(e, RR_T0, 1);
            r_binary(e, BIT_XOR, RR_A0, RR_A0, RR_T0);
        }
    } else if ((kind == EQ || kind == NE) && op->a > 0 && items(f->slots[op->a])) {
        argument(e, f, op->a, 0, RR_A0);
        argument(e, f, op->a, 1, RR_A1);
        argument(e, f, op->b, 0, RR_A2);
        argument(e, f, op->b, 1, RR_A3);
        r_call(e, &e->items_equal);
        if (kind == NE) {
            r_load(e, RR_T0, 1);
            r_binary(e, BIT_XOR, RR_A0, RR_A0, RR_T0);
        }
    } else return false;
    if (op->op == IF_COMPARE) r_branch(e, RC_NE, result, RR_ZERO, op->target);
    else r_write(e, f, op->dst, 0, result);
    return true;
}

bool r_heap_items_search(Risc *e, RFunction *f, Instruction *op) {
    if (!op->b || op->a <= 0 || !items(f->slots[op->a])) return false;
    argument(e, f, op->a, 0, RR_A0);
    argument(e, f, op->a, 1, RR_A1);
    argument(e, f, op->b, 0, RR_A2);
    argument(e, f, op->b, 1, RR_A3);
    r_load(e, RR_A4, op->op == COUNT);
    r_call(e, &e->items_search);
    if (op->op == FIND && (op->reasons & ABSENT_MASK))
        r_branch(e, RC_LT, RR_A0, RR_ZERO, r_failure(e, op->token, R_ABSENT));
    r_write(e, f, op->dst, 0, RR_A0);
    return true;
}

static unsigned text_kind(Type type) {
    return wide_string(type) ? 2 : unqualified(type & ~(Type)TAINT) == UTF8 ? 1 : 0;
}

void r_heap_note_text_method(Risc *e, Instruction *op) {
    unsigned method = op->imm & 255;
    unsigned kind = text_kind((Type)(op->imm >> 8));
    if (method == TEXT_REVERSED) e->reverses[kind] = true;
    else if (kind) e->unicode_cases[kind == 2] = true;
    else e->cases = true;
}

void r_heap_text_method(Risc *e, RFunction *f, Instruction *op) {
    unsigned method = op->imm & 255;
    argument(e, f, op->a, 0, RR_A0);
    argument(e, f, op->a, 1, RR_A1);
    if (method == TEXT_REVERSED) call(e, f, op, &e->text_reverse[text_kind((Type)(op->imm >> 8))]);
    else if (text_kind((Type)(op->imm >> 8))) {
        r_load(e, RR_A2, method == UPPER);
        call(e, f, op, &e->unicode_case[text_kind((Type)(op->imm >> 8)) == 2]);
    } else {
        r_load(e, RR_A2, method == UPPER ? 'a' : 'A');
        call(e, f, op, &e->text_case);
    }
    r_heap_store(e, f, op->dst);
}

void r_heap_repeat(Risc *e, RFunction *f, Instruction *op) {
    bool grow = (op->imm & GROW_TEXT) != 0, wide = (op->imm & WIDE_TEXT) != 0;
    Type count = (Type)(op->imm & 255);
    Label *empty = r_label(), *done = r_label();
    r_move(e, RR_A2, r_read(e, f, op->b, 0, RR_A2));
    if (unsigned_type(count)) r_branch(e, RC_EQ, RR_A2, RR_ZERO, empty);
    else r_branch(e, RC_GE, RR_ZERO, RR_A2, empty);
    argument(e, f, op->a, 1, RR_A1);
    r_branch(e, RC_EQ, RR_A1, RR_ZERO, empty);
    if (grow) {
        r_load(e, RR_T0, 1);
        r_branch(e, RC_EQ, RR_A2, RR_T0, done);
    }
    r_load(e, RR_T0, INT32_MAX);
    Label *memory = r_failure(e, op->token, E_MEMORY);
    r_branch(e, RC_BELOW, RR_T0, RR_A2, memory);
    r_binary(e, MUL, RR_T1, RR_A1, RR_A2);
    r_branch(e, RC_BELOW, RR_T0, RR_T1, memory);
    if (wide) r_shift(e, LEFT, RR_A1, RR_A1, 1);
    argument(e, f, op->a, 0, RR_A0);
    call(e, f, op, &e->text_repeat);
    if (wide) r_shift(e, R_LSR, RR_A1, RR_A1, 1);
    r_heap_store(e, f, op->dst);
    r_jump(e, done);
    r_bind(e, empty);
    empty_text(e, RR_A3);
    r_move(e, RR_A1, RR_ZERO);
    r_heap_store(e, f, op->dst);
    r_bind(e, done);
}

void r_heap_join_items(Risc *e, RFunction *f, Instruction *op) {
    argument(e, f, op->a, 0, RR_A0);
    argument(e, f, op->a, 1, RR_A1);
    argument(e, f, op->b, 0, RR_A2);
    argument(e, f, op->b, 1, RR_A3);
    call(e, f, op, &e->items_join);
    r_heap_store(e, f, op->dst);
}

void r_heap_table(Risc *e, RFunction *f, Instruction *op) {
    switch (op->op) {
    case TABLE_COLLECT: collect(e, f, op); break;
    case TABLE_CLEAR: empty_table(e, f, op->dst); break;
    case TABLE_NEW: empty_table(e, f, op->dst); table_put(e, f, op); break;
    case TABLE_PUT: table_put(e, f, op); break;
    case TABLE_GET: {
        TableShape s = shape_of(f->slots[op->a].table_type);
        unsigned mode = (unsigned)(op->imm & 255);
        Label *absent = r_label(), *done = r_label();
        key_words(e, f, s, op->b);
        argument(e, f, op->a, 0, RR_A0);
        r_move(e, RR_A1, RR_A2);
        r_move(e, RR_T0, r_length(e, f, op->a, RR_T0));
        r_branch(e, RC_EQ, RR_T0, RR_ZERO, absent);
        r_call(e, &e->table_find[shape_index(s)]);
        r_branch(e, RC_EQ, RR_A0, RR_ZERO, absent);
        if (mode == LOOKUP_VALUE) {
            if (s.value == 2) r_memory(e, true, 8, RR_A1, RR_A0, value_offset(s) + 8);
            r_memory(e, true, 8, RR_A0, RR_A0, value_offset(s));
        } else r_load(e, RR_A0, mode == LOOKUP_MEMBER);
        r_jump(e, done);
        r_bind(e, absent);
        if (mode == LOOKUP_VALUE) r_jump(e, r_failure(e, op->token, R_ABSENT));
        else r_load(e, RR_A0, mode == LOOKUP_ABSENT);
        r_bind(e, done);
        if (f->handlers) r_success(e);
        if (mode == LOOKUP_VALUE && s.value == 2 && f->slots[op->dst].heap_owned) {
            r_heap_take_copy(e, f, op, op->dst);
            break;
        }
        r_write(e, f, op->dst, 0, RR_A0);
        if (mode == LOOKUP_VALUE && s.value == 2) r_write(e, f, op->dst, 1, RR_A1);
        break;
    }
    case TABLE_REMOVE: {
        TableShape s = shape_of(f->slots[op->a].table_type);
        bool discard = (op->imm & 255) != 0, owned = s.value == 2 && op->dst && !discard;
        Label *done = r_label();
        if (owned) r_heap_release_slot(e, f, op->dst);
        argument(e, f, op->a, 0, RR_A0);
        argument(e, f, op->a, 1, RR_A1);
        key_words(e, f, s, op->b);
        r_call(e, &e->table_remove[shape_index(s)]);
        r_write(e, f, op->a, 1, RR_A1);
        if (!discard) {
            r_branch(e, RC_NE, RR_A2, RR_ZERO, done);
            r_jump(e, r_failure(e, op->token, R_ABSENT));
        }
        r_bind(e, done);
        if (s.value == 2 && !owned) r_call(e, &e->heap_release);
        if (f->handlers) r_success(e);
        if (op->dst && !discard) {
            r_write(e, f, op->dst, 0, RR_A0);
            if (s.value == 2) r_write(e, f, op->dst, 1, RR_A3);
        }
        break;
    }
    case TABLE_STEP: table_step(e, f, op); break;
    case TABLE_READ: {
        TableShape s = shape_of(f->slots[op->a].table_type);
        bool value = (op->imm & 1) != 0, text = value ? s.value == 2 : s.key == 2;
        int offset = value ? value_offset(s) : 8;
        RRegister entry = table_cursor_entry(e, f, op);
        if (text && f->slots[op->dst].heap_owned) {
            r_memory(e, true, 8, RR_A1, entry, offset + 8);
            r_memory(e, true, 8, RR_A0, entry, offset);
            r_heap_take_copy(e, f, op, op->dst);
            break;
        }
        RRegister dst = r_destination(f, op->dst, RR_T2);
        if (text) {
            r_memory(e, true, 8, RR_T1, entry, offset + 8);
            r_write(e, f, op->dst, 1, RR_T1);
        }
        r_memory(e, true, 8, dst, entry, offset);
        r_write(e, f, op->dst, 0, dst);
        break;
    }
    case TABLE_EQUAL:
        argument(e, f, op->a, 0, RR_A0);
        argument(e, f, op->a, 1, RR_A1);
        argument(e, f, op->b, 0, RR_A2);
        argument(e, f, op->b, 1, RR_A3);
        r_call(e, &e->table_equal[shape_index(shape_of(f->slots[op->a].table_type))]);
        r_write(e, f, op->dst, 0, RR_A0);
        break;
    default: fatal("invalid native table operation");
    }
}

static unsigned print_kind(Type item) {
    return floating(item) ? 3 : unqualified(item) == BOOL ? 2 : unsigned_type(item) ? 1 : 0;
}

void r_heap_print_list(Risc *e, RFunction *f, Instruction *op) {
    RSlot list = f->slots[op->a];
    if (items(list)) {
        argument(e, f, op->a, 0, RR_A0);
        argument(e, f, op->a, 1, RR_A1);
        r_call(e, &e->items_print);
        return;
    }
    unsigned kind = print_kind(element(list.list_type));
    argument(e, f, op->a, 0, RR_A0);
    argument(e, f, op->a, 1, RR_A1);
    r_call(e, &e->list_print[kind][list_shift(list)]);
}

void r_heap_note_list_print(Risc *e, RSlot list) {
    if (items(list)) {
        e->items = e->items_prints = true;
        return;
    }
    unsigned kind = print_kind(element(list.list_type));
    e->list_prints[kind][list_shift(list)] = true;
    if (kind < 2) e->prints = true;
    if (kind == 3) e->prints_real = true;
}

static void element_load(Risc *e, Type item, RRegister dst, RRegister base) {
    unsigned width = element_bytes(item);
    r_memory(e, true, width, dst, base, 0);
    if (integer(item) && !unsigned_type(item) && width < 8) r_extend(e, dst, dst, width * 8, false);
}

static void element_at(Risc *e, RRegister dst, RRegister base, RRegister index, unsigned shift) {
    if (shift) {
        r_shift(e, LEFT, dst, index, shift);
        r_binary(e, ADD, dst, base, dst);
    } else r_binary(e, ADD, dst, base, index);
}

static void list_index(Risc *e, RFunction *f, Instruction *op, int list, int index, bool end) {
    r_move(e, RR_T0, r_read(e, f, index, 0, RR_T0));
    r_move(e, RR_T1, r_length(e, f, list, RR_T1));
    if (op->imm & RELATIVE) r_binary(e, ADD, RR_T0, RR_T0, RR_T1);
    Label *bad = r_failure(e, op->token, P_INDEX);
    if (end) r_branch(e, RC_BELOW, RR_T1, RR_T0, bad);
    else r_branch(e, RC_AT_LEAST, RR_T0, RR_T1, bad);
}

static void insert(Risc *e, RFunction *f, Instruction *op) {
    unsigned shift = list_shift(f->slots[op->dst]), width = 1u << shift;
    list_index(e, f, op, op->dst, op->a, true);
    argument(e, f, op->dst, 0, RR_A0);
    argument(e, f, op->dst, 1, RR_A1);
    if (shift) r_shift(e, LEFT, RR_A1, RR_A1, shift);
    r_load(e, RR_A2, width);
    call(e, f, op, &e->heap_reserve);
    r_write(e, f, op->dst, 0, RR_A0);
    list_index(e, f, op, op->dst, op->a, true);
    Label *loop = r_label(), *done = r_label();
    element_at(e, RR_T2, RR_A0, RR_T1, shift);
    element_at(e, RR_T3, RR_A0, RR_T0, shift);
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_T2, RR_T3, done);
    r_step(e, RR_T2, RR_T2, -(int)width);
    r_memory(e, true, width, RR_T4, RR_T2, 0);
    r_memory(e, false, width, RR_T4, RR_T2, (int)width);
    r_jump(e, loop);
    r_bind(e, done);
    r_memory(e, false, width, r_read(e, f, op->b, 0, RR_T4), RR_T3, 0);
    r_step(e, RR_T1, RR_T1, 1);
    r_write(e, f, op->dst, 1, RR_T1);
}

static void take(Risc *e, RFunction *f, Instruction *op) {
    RSlot list = f->slots[op->a];
    unsigned shift = list_shift(list), width = 1u << shift;
    if (op->op == POP) {
        r_move(e, RR_T1, r_length(e, f, op->a, RR_T1));
        r_branch(e, RC_EQ, RR_T1, RR_ZERO, r_failure(e, op->token, P_INDEX));
        r_step(e, RR_T0, RR_T1, -1);
    } else list_index(e, f, op, op->a, op->b, false);
    r_move(e, RR_T5, r_read(e, f, op->a, 0, RR_T5));
    element_at(e, RR_T2, RR_T5, RR_T0, shift);
    element_load(e, element(list.list_type), RR_T4, RR_T2);
    r_step(e, RR_T1, RR_T1, -1);
    element_at(e, RR_T3, RR_T5, RR_T1, shift);
    Label *loop = r_label(), *done = r_label();
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_T2, RR_T3, done);
    r_memory(e, true, width, RR_T5, RR_T2, (int)width);
    r_memory(e, false, width, RR_T5, RR_T2, 0);
    r_step(e, RR_T2, RR_T2, (int)width);
    r_jump(e, loop);
    r_bind(e, done);
    r_write(e, f, op->a, 1, RR_T1);
    if (op->dst) r_write(e, f, op->dst, 0, RR_T4);
}

static void reverse(Risc *e, RFunction *f, Instruction *op) {
    unsigned shift = list_shift(f->slots[op->dst]), width = 1u << shift;
    Label *loop = r_label(), *done = r_label();
    r_move(e, RR_T0, r_read(e, f, op->dst, 0, RR_T0));
    r_move(e, RR_T1, r_length(e, f, op->dst, RR_T1));
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, done);
    r_step(e, RR_T1, RR_T1, -1);
    element_at(e, RR_T1, RR_T0, RR_T1, shift);
    r_bind(e, loop);
    r_branch(e, RC_AT_LEAST, RR_T0, RR_T1, done);
    r_memory(e, true, width, RR_T2, RR_T0, 0);
    r_memory(e, true, width, RR_T3, RR_T1, 0);
    r_memory(e, false, width, RR_T3, RR_T0, 0);
    r_memory(e, false, width, RR_T2, RR_T1, 0);
    r_step(e, RR_T0, RR_T0, (int)width);
    r_step(e, RR_T1, RR_T1, -(int)width);
    r_jump(e, loop);
    r_bind(e, done);
}

static unsigned sort_kind(Type item) {
    return unsigned_type(item) || unqualified(item) == BOOL ? 1 : 0;
}

void r_heap_note_sort(Risc *e, RSlot list) {
    e->list_sorts[sort_kind(element(list.list_type))][list_shift(list)] = true;
}

static void sorted_load(Risc *e, unsigned kind, unsigned width, RRegister dst, RRegister base, int offset) {
    r_memory(e, true, width, dst, base, offset);
    if (!kind && width < 8) r_extend(e, dst, dst, width * 8, false);
}

static void sorter(Risc *e, unsigned kind, unsigned shift) {
    unsigned width = 1u << shift;
    RCondition less = kind ? RC_BELOW : RC_LT;
    Label *outer = r_label(), *largest = r_label(), *sift = r_label(), *compare = r_label(), *exchange = r_label();
    Label *done = r_label();
    r_bind(e, &e->list_sort[kind][shift]);
    r_load(e, RR_T4, 2);
    r_branch(e, RC_BELOW, RR_A1, RR_T4, done);
    r_shift(e, R_LSR, RR_T0, RR_A1, 1);
    r_move(e, RR_T1, RR_A1);
    r_bind(e, outer);
    r_branch(e, RC_EQ, RR_T0, RR_ZERO, largest);
    r_step(e, RR_T0, RR_T0, -1);
    r_move(e, RR_T2, RR_T0);
    r_jump(e, sift);
    r_bind(e, largest);
    r_step(e, RR_T1, RR_T1, -1);
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, done);
    element_at(e, RR_A2, RR_A0, RR_T1, shift);
    r_memory(e, true, width, RR_A4, RR_A0, 0);
    r_memory(e, true, width, RR_A5, RR_A2, 0);
    r_memory(e, false, width, RR_A5, RR_A0, 0);
    r_memory(e, false, width, RR_A4, RR_A2, 0);
    r_move(e, RR_T2, RR_ZERO);
    r_bind(e, sift);
    r_binary(e, ADD, RR_T3, RR_T2, RR_T2);
    r_step(e, RR_T3, RR_T3, 1);
    r_branch(e, RC_AT_LEAST, RR_T3, RR_T1, outer);
    element_at(e, RR_A2, RR_A0, RR_T3, shift);
    sorted_load(e, kind, width, RR_A5, RR_A2, 0);
    r_step(e, RR_T4, RR_T3, 1);
    r_branch(e, RC_AT_LEAST, RR_T4, RR_T1, compare);
    sorted_load(e, kind, width, RR_A4, RR_A2, (int)width);
    r_branch(e, less, RR_A4, RR_A5, compare);
    r_branch(e, RC_EQ, RR_A4, RR_A5, compare);
    r_move(e, RR_T3, RR_T4);
    r_move(e, RR_A5, RR_A4);
    r_step(e, RR_A2, RR_A2, (int)width);
    r_bind(e, compare);
    element_at(e, RR_A3, RR_A0, RR_T2, shift);
    sorted_load(e, kind, width, RR_A4, RR_A3, 0);
    r_branch(e, less, RR_A4, RR_A5, exchange);
    r_jump(e, outer);
    r_bind(e, exchange);
    r_memory(e, false, width, RR_A5, RR_A3, 0);
    r_memory(e, false, width, RR_A4, RR_A2, 0);
    r_move(e, RR_T2, RR_T3);
    r_jump(e, sift);
    r_bind(e, done);
    r_return(e);
}

static void sort(Risc *e, RFunction *f, Instruction *op) {
    RSlot list = f->slots[op->dst];
    argument(e, f, op->dst, 0, RR_A0);
    argument(e, f, op->dst, 1, RR_A1);
    r_call(e, &e->list_sort[sort_kind(element(list.list_type))][list_shift(list)]);
}

static void extend_list(Risc *e, RFunction *f, Instruction *op) {
    unsigned shift = list_shift(f->slots[op->dst]);
    argument(e, f, op->dst, 0, RR_A0);
    argument(e, f, op->dst, 1, RR_A1);
    argument(e, f, op->a, 0, RR_A2);
    argument(e, f, op->a, 1, RR_A3);
    if (shift) {
        r_shift(e, LEFT, RR_A1, RR_A1, shift);
        r_shift(e, LEFT, RR_A3, RR_A3, shift);
    }
    call(e, f, op, &e->heap_extend);
    if (shift) r_shift(e, R_LSR, RR_A1, RR_A1, shift);
    r_write(e, f, op->dst, 0, RR_A3);
    r_write(e, f, op->dst, 1, RR_A1);
}

static void insert_item(Risc *e, RFunction *f, Instruction *op);
static void take_item(Risc *e, RFunction *f, Instruction *op);
static void reverse_items(Risc *e, RFunction *f, Instruction *op);
static void extend_items(Risc *e, RFunction *f, Instruction *op);
static void set_item(Risc *e, RFunction *f, Instruction *op);

void r_heap_list_change(Risc *e, RFunction *f, Instruction *op) {
    if (items(f->slots[op->op == REMOVE || op->op == POP ? op->a : op->dst])) {
        switch (op->op) {
        case INSERT: insert_item(e, f, op); return;
        case REMOVE: case POP: take_item(e, f, op); return;
        case REVERSE: reverse_items(e, f, op); return;
        case EXTEND: extend_items(e, f, op); return;
        case SET: set_item(e, f, op); return;
        case SORT:
            argument(e, f, op->dst, 0, RR_A0);
            argument(e, f, op->dst, 1, RR_A1);
            r_call(e, &e->items_sort);
            return;
        default: fatal("invalid native text list change");
        }
    }
    switch (op->op) {
    case INSERT: insert(e, f, op); break;
    case REMOVE: case POP: take(e, f, op); break;
    case REVERSE: reverse(e, f, op); break;
    case SORT: sort(e, f, op); break;
    case EXTEND: extend_list(e, f, op); break;
    default: fatal("invalid native list change");
    }
}

static void item_copy(Risc *e, RFunction *f, Instruction *op, int slot, bool moved) {
    argument(e, f, slot, 0, RR_A0);
    if (moved) {
        r_move(e, RR_A6, RR_A0);
        r_write(e, f, slot, 0, RR_ZERO);
        return;
    }
    Label *kept = r_label();
    argument(e, f, slot, 1, RR_A1);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, kept);
    r_call(e, &e->heap_dup);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, r_failure(e, op->token, E_MEMORY));
    r_bind(e, kept);
    r_move(e, RR_A6, RR_A0);
}

static bool item_moved(RFunction *f, Instruction *op, int slot) {
    Instruction *next = op->next;
    return f->slots[slot].heap_owned && next && next->op == DROP && next->dst == slot && !omitted_check(next);
}

static void item_store(Risc *e, RFunction *f, RRegister at, int slot) {
    r_memory(e, false, 8, RR_A6, at, 0);
    r_memory(e, false, 8, r_read(e, f, slot, 1, RR_T4), at, 8);
}

static void push_item(Risc *e, RFunction *f, Instruction *op) {
    item_copy(e, f, op, op->a, item_moved(f, op, op->a));
    argument(e, f, op->dst, 0, RR_A0);
    argument(e, f, op->dst, 1, RR_A1);
    r_shift(e, LEFT, RR_A1, RR_A1, 4);
    r_load(e, RR_A2, 16);
    r_call(e, &e->heap_reserve);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, r_failure(e, op->token, E_MEMORY));
    r_write(e, f, op->dst, 0, RR_A0);
    r_move(e, RR_T0, r_read(e, f, op->dst, 1, RR_T0));
    r_shift(e, LEFT, RR_T1, RR_T0, 4);
    r_binary(e, ADD, RR_A7, RR_A0, RR_T1);
    item_store(e, f, RR_A7, op->a);
    r_step(e, RR_T0, RR_T0, 1);
    r_write(e, f, op->dst, 1, RR_T0);
    if (f->handlers) r_success(e);
}

static void set_item(Risc *e, RFunction *f, Instruction *op) {
    list_index(e, f, op, op->dst, op->b, false);
    item_copy(e, f, op, op->a, item_moved(f, op, op->a));
    list_index(e, f, op, op->dst, op->b, false);
    r_move(e, RR_T5, r_read(e, f, op->dst, 0, RR_T5));
    element_at(e, RR_A7, RR_T5, RR_T0, 4);
    r_memory(e, true, 8, RR_A0, RR_A7, 0);
    r_call(e, &e->heap_release);
    item_store(e, f, RR_A7, op->a);
    if (f->handlers) r_success(e);
}

static void insert_item(Risc *e, RFunction *f, Instruction *op) {
    list_index(e, f, op, op->dst, op->a, true);
    item_copy(e, f, op, op->b, item_moved(f, op, op->b));
    argument(e, f, op->dst, 0, RR_A0);
    argument(e, f, op->dst, 1, RR_A1);
    r_shift(e, LEFT, RR_A1, RR_A1, 4);
    r_load(e, RR_A2, 16);
    r_call(e, &e->heap_reserve);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, r_failure(e, op->token, E_MEMORY));
    r_write(e, f, op->dst, 0, RR_A0);
    list_index(e, f, op, op->dst, op->a, true);
    Label *loop = r_label(), *done = r_label();
    element_at(e, RR_T2, RR_A0, RR_T1, 4);
    element_at(e, RR_A7, RR_A0, RR_T0, 4);
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_T2, RR_A7, done);
    r_step(e, RR_T2, RR_T2, -16);
    for (int k = 0; k < 2; ++k) {
        r_memory(e, true, 8, RR_T4, RR_T2, 8 * k);
        r_memory(e, false, 8, RR_T4, RR_T2, 16 + 8 * k);
    }
    r_jump(e, loop);
    r_bind(e, done);
    item_store(e, f, RR_A7, op->b);
    r_move(e, RR_T1, r_length(e, f, op->dst, RR_T1));
    r_step(e, RR_T1, RR_T1, 1);
    r_write(e, f, op->dst, 1, RR_T1);
    if (f->handlers) r_success(e);
}

static void take_item(Risc *e, RFunction *f, Instruction *op) {
    if (op->op == POP) {
        r_move(e, RR_T1, r_length(e, f, op->a, RR_T1));
        r_branch(e, RC_EQ, RR_T1, RR_ZERO, r_failure(e, op->token, P_INDEX));
        r_step(e, RR_T0, RR_T1, -1);
    } else list_index(e, f, op, op->a, op->b, false);
    r_move(e, RR_A7, r_read(e, f, op->a, 0, RR_A7));
    element_at(e, RR_T2, RR_A7, RR_T0, 4);
    r_memory(e, true, 8, RR_A4, RR_T2, 0);
    r_memory(e, true, 8, RR_A5, RR_T2, 8);
    r_step(e, RR_T1, RR_T1, -1);
    element_at(e, RR_T3, RR_A7, RR_T1, 4);
    Label *loop = r_label(), *done = r_label();
    r_bind(e, loop);
    r_branch(e, RC_EQ, RR_T2, RR_T3, done);
    for (int k = 0; k < 2; ++k) {
        r_memory(e, true, 8, RR_T5, RR_T2, 16 + 8 * k);
        r_memory(e, false, 8, RR_T5, RR_T2, 8 * k);
    }
    r_step(e, RR_T2, RR_T2, 16);
    r_jump(e, loop);
    r_bind(e, done);
    r_write(e, f, op->a, 1, RR_T1);
    if (op->dst) {
        r_heap_release_slot(e, f, op->dst);
        r_write(e, f, op->dst, 0, RR_A4);
        r_write(e, f, op->dst, 1, RR_A5);
    } else {
        r_move(e, RR_A0, RR_A4);
        r_call(e, &e->heap_release);
    }
}

static void reverse_items(Risc *e, RFunction *f, Instruction *op) {
    Label *loop = r_label(), *done = r_label();
    r_move(e, RR_T0, r_read(e, f, op->dst, 0, RR_T0));
    r_move(e, RR_T1, r_length(e, f, op->dst, RR_T1));
    r_branch(e, RC_EQ, RR_T1, RR_ZERO, done);
    r_step(e, RR_T1, RR_T1, -1);
    element_at(e, RR_T1, RR_T0, RR_T1, 4);
    r_bind(e, loop);
    r_branch(e, RC_AT_LEAST, RR_T0, RR_T1, done);
    for (int k = 0; k < 2; ++k) {
        r_memory(e, true, 8, RR_T2, RR_T0, 8 * k);
        r_memory(e, true, 8, RR_T3, RR_T1, 8 * k);
        r_memory(e, false, 8, RR_T3, RR_T0, 8 * k);
        r_memory(e, false, 8, RR_T2, RR_T1, 8 * k);
    }
    r_step(e, RR_T0, RR_T0, 16);
    r_step(e, RR_T1, RR_T1, -16);
    r_jump(e, loop);
    r_bind(e, done);
}

static void extend_items(Risc *e, RFunction *f, Instruction *op) {
    argument(e, f, op->dst, 0, RR_A0);
    argument(e, f, op->dst, 1, RR_A1);
    argument(e, f, op->a, 0, RR_A2);
    argument(e, f, op->a, 1, RR_A3);
    r_shift(e, LEFT, RR_A1, RR_A1, 4);
    r_shift(e, LEFT, RR_A3, RR_A3, 4);
    r_call(e, &e->heap_extend);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, r_failure(e, op->token, E_MEMORY));
    r_move(e, RR_A6, RR_A0);
    r_shift(e, R_LSR, RR_A7, RR_A1, 4);
    r_move(e, RR_T0, r_read(e, f, op->dst, 1, RR_T0));
    r_shift(e, LEFT, RR_T0, RR_T0, 4);
    r_binary(e, ADD, RR_A0, RR_A6, RR_T0);
    argument(e, f, op->a, 1, RR_A1);
    r_write(e, f, op->dst, 0, RR_A6);
    r_write(e, f, op->dst, 1, RR_A7);
    r_call(e, &e->items_dup);
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, r_failure(e, op->token, E_MEMORY));
    if (f->handlers) r_success(e);
}

static void push(Risc *e, RFunction *f, Instruction *op) {
    if (items(f->slots[op->dst])) {
        push_item(e, f, op);
        return;
    }
    unsigned shift = list_shift(f->slots[op->dst]);
    argument(e, f, op->dst, 0, RR_A0);
    argument(e, f, op->dst, 1, RR_A1);
    if (shift) r_shift(e, LEFT, RR_A1, RR_A1, shift);
    r_load(e, RR_A2, 1u << shift);
    call(e, f, op, &e->heap_reserve);
    r_move(e, RR_T0, r_read(e, f, op->dst, 1, RR_T0));
    if (shift) r_shift(e, LEFT, RR_T1, RR_T0, shift);
    else r_move(e, RR_T1, RR_T0);
    r_binary(e, ADD, RR_T1, RR_A0, RR_T1);
    r_memory(e, false, 1u << shift, r_read(e, f, op->a, 0, RR_T2), RR_T1, 0);
    r_step(e, RR_T0, RR_T0, 1);
    r_write(e, f, op->dst, 0, RR_A0);
    r_write(e, f, op->dst, 1, RR_T0);
}

static bool moved_by_next(RFunction *f, Instruction *op) {
    Instruction *next = op->next;
    return f->slots[op->a].heap_owned && next && next->op == DROP && next->dst == op->a && !omitted_check(next);
}

static void extend_slot(Risc *e, RFunction *f, Instruction *op, int slot) {
    unsigned shift = op->op == TEXT_JOIN && (op->imm & WIDE_TEXT) ? 1 : 0;
    argument(e, f, op->dst, 0, RR_A0);
    argument(e, f, op->dst, 1, RR_A1);
    argument(e, f, slot, 0, RR_A2);
    argument(e, f, slot, 1, RR_A3);
    if (shift) {
        r_shift(e, LEFT, RR_A1, RR_A1, shift);
        r_shift(e, LEFT, RR_A3, RR_A3, shift);
    }
    call(e, f, op, &e->heap_extend);
    if (shift) r_shift(e, R_LSR, RR_A1, RR_A1, shift);
    r_write(e, f, op->dst, 0, RR_A3);
    r_write(e, f, op->dst, 1, RR_A1);
}

static void join_parts(Risc *e, RFunction *f, Instruction *op) {
    int count = (int)(op->imm & TEXT_PARTS), first = 0;
    if (!(op->imm & GROW_TEXT)) {
        argument(e, f, op->a, 0, RR_A0);
        argument(e, f, op->a, 1, RR_A1);
        if (count > 1) {
            argument(e, f, op->a + 1, 0, RR_A2);
            argument(e, f, op->a + 1, 1, RR_A3);
        } else {
            r_move(e, RR_A2, RR_ZERO);
            r_move(e, RR_A3, RR_ZERO);
        }
        if (op->imm & WIDE_TEXT) {
            r_shift(e, LEFT, RR_A1, RR_A1, 1);
            r_shift(e, LEFT, RR_A3, RR_A3, 1);
        }
        call(e, f, op, &e->heap_join);
        if (op->imm & WIDE_TEXT) r_shift(e, R_LSR, RR_A1, RR_A1, 1);
        r_heap_store(e, f, op->dst);
        first = 2;
    }
    for (int j = first; j < count; ++j) extend_slot(e, f, op, op->a + j);
}

static void empty_text(Risc *e, RRegister dst) {
    size_t at = e->data.size;
    append(&e->data, "", 1);
    r_address(e, dst, at);
}

static void format_parts(Risc *e, RFunction *f, Instruction *op) {
    bool single = op->op == FORMAT;
    int count = single ? 1 : (int)(op->imm & TEXT_PARTS);
    empty_text(e, RR_A3);
    r_move(e, RR_A1, RR_ZERO);
    r_heap_store(e, f, op->dst);
    for (int j = 0; j < count; ++j) {
        Type type = single ? unqualified(op->imm) : (unsigned char)op->text[j];
        int slot = op->a + j;
        if (string(type)) {
            extend_slot(e, f, op, slot);
            continue;
        }
        if (floating(type)) {
            argument(e, f, op->dst, 0, RR_A2);
            argument(e, f, op->dst, 1, RR_A3);
            argument(e, f, slot, 0, RR_A0);
            r_load(e, RR_A1, unqualified(type) == F32);
            call(e, f, op, &e->real_text);
            r_write(e, f, op->dst, 0, RR_A3);
            r_write(e, f, op->dst, 1, RR_A1);
            continue;
        }
        argument(e, f, op->dst, 0, RR_A0);
        argument(e, f, op->dst, 1, RR_A1);
        if (unqualified(type) == BOOL) {
            Label *shown = r_label();
            r_move(e, RR_T0, r_read(e, f, slot, 0, RR_T0));
            r_address(e, RR_A2, e->data.size);
            append(&e->data, "truefalse", 9);
            r_load(e, RR_A3, 4);
            r_branch(e, RC_NE, RR_T0, RR_ZERO, shown);
            r_step(e, RR_A2, RR_A2, 4);
            r_step(e, RR_A3, RR_A3, 1);
            r_bind(e, shown);
            call(e, f, op, &e->heap_extend);
        } else {
            argument(e, f, slot, 0, RR_A2);
            r_load(e, RR_A3, !unsigned_type(type));
            call(e, f, op, &e->heap_decimal);
        }
        r_write(e, f, op->dst, 0, RR_A3);
        r_write(e, f, op->dst, 1, RR_A1);
    }
}

void r_heap_instruction(Risc *e, RFunction *f, Instruction *op) {
    switch (op->op) {
    case TEXT_FORMAT: case FORMAT: format_parts(e, f, op); break;
    case TEXT_JOIN: join_parts(e, f, op); break;
    case ROW_APPEND: push_row(e, f, op); break;
    case TRANSCODE:
        argument(e, f, op->a, 0, RR_A0);
        argument(e, f, op->a, 1, RR_A1);
        if (f->slots[op->dst].wide) call(e, f, op, &e->heap_widen);
        else {
            r_call(e, &e->heap_narrow);
            Label *built = r_label();
            r_branch(e, RC_NE, RR_A0, RR_ZERO, built);
            r_branch(e, RC_NE, RR_A1, RR_ZERO, r_failure(e, op->token, E_ENCODING));
            r_jump(e, r_failure(e, op->token, E_MEMORY));
            r_bind(e, built);
            r_move(e, RR_A3, RR_A0);
            if (f->handlers) r_success(e);
        }
        r_heap_store(e, f, op->dst);
        break;
    case ROW_NEW:
    case NEW_LIST: {
        size_t at = (e->data.size + 7) & ~(size_t)7;
        uint64_t zero = 0;
        append(&e->data, &zero, at - e->data.size);
        append(&e->data, &zero, 8);
        r_address(e, RR_A3, at);
        r_move(e, RR_A1, RR_ZERO);
        r_heap_store(e, f, op->dst);
        break;
    }
    case APPEND: push(e, f, op); break;
    case CONCAT: case TEXT_EXTEND:
        argument(e, f, op->a, 0, RR_A0);
        argument(e, f, op->a, 1, RR_A1);
        argument(e, f, op->b, 0, RR_A2);
        argument(e, f, op->b, 1, RR_A3);
        if (op->imm & WIDE_TEXT) {
            r_shift(e, LEFT, RR_A1, RR_A1, 1);
            r_shift(e, LEFT, RR_A3, RR_A3, 1);
        }
        call(e, f, op, op->op == CONCAT ? &e->heap_join : &e->heap_extend);
        if (op->imm & WIDE_TEXT) r_shift(e, R_LSR, RR_A1, RR_A1, 1);
        if (op->op == CONCAT) r_heap_store(e, f, op->dst);
        else {
            r_write(e, f, op->dst, 0, RR_A3);
            r_write(e, f, op->dst, 1, RR_A1);
        }
        break;
    case COPY: case CLONE:
        if (op->a == op->dst) break;
        if (op->op == COPY && moved_by_next(f, op)) {
            argument(e, f, op->a, 0, RR_A3);
            argument(e, f, op->a, 1, RR_A1);
            r_heap_store(e, f, op->dst);
            r_write(e, f, op->a, 0, RR_ZERO);
            break;
        }
        if (f->slots[op->a].static_text) {
            argument(e, f, op->a, 0, RR_A3);
            argument(e, f, op->a, 1, RR_A1);
        } else {
            argument(e, f, op->a, 0, RR_A0);
            argument(e, f, op->a, 1, RR_A1);
            r_heap_duplicate(e, f, op, op->a);
        }
        r_heap_store(e, f, op->dst);
        break;
    case DROP:
        r_heap_release_slot(e, f, op->dst);
        r_write(e, f, op->dst, 0, RR_ZERO);
        break;
    default:
        fatal("invalid native text operation");
    }
}
