#include "check.h"
#include "context_db.h"
#include "context.h"
#include "effects.h"
#include "query.h"
#include <string.h>

typedef struct Writer {
    Instance *instance;
    struct Writer *next;
} Writer;

typedef struct Catalog {
    Node *site, *protection;
    Instance *creator;
    int slot;
    Writer *writers;
    Token *table;
    Record *row, *handles[DB_KINDS];
    bool accessed;
    struct Catalog *next;
} Catalog;

typedef struct Capability {
    Catalog *catalog;
    unsigned rights;
} Capability;

Token *database_origin(Type type, const char **table) {
    Record *r = record(type);
    Catalog *c = r && r->capability ? r->capability->catalog : NULL;
    if (table) *table = c && c->table ? c->table->text : NULL;
    return c ? c->site->token : NULL;
}

Token *database_row(Type type) {
    Record *r = record(type);
    Record *row = r && r->capability ? r->capability->catalog->row : NULL;
    return row ? row->name : NULL;
}

bool database_transaction(Type type) {
    Record *r = record(type);
    return r && r->capability && r->capability->rights == DB_TX;
}

static Type handle(Catalog *c, unsigned rights) {
    static const char *const names[] = {"Db", "Transaction", "Db.get", "Db.get", "Cap", "Protected", "View"};
    _Static_assert(sizeof(names) / sizeof(*names) == DB_KINDS, "capability names");
    if (c->handles[rights]) return c->handles[rights]->type;
    Token *name = allocate(sizeof(Token));
    *name = *c->site->token;
    name->text = slice(names[rights], strlen(names[rights]));
    name->length = strlen(name->text);
    Record *r = new_record(NULL, name);
    r->defined = true;
    r->count = r->slots = 1;
    r->fields = allocate(sizeof(Field));
    r->fields->type = UNION_SLOT;
    r->flat = &r->fields->type;
    r->alignment = r->bytes = 8;
    if (rights == DB_VIEW) {
        r->slots = c->row->slots;
        r->flat = c->row->flat;
        r->bytes = c->row->bytes;
    }
    r->capability = allocate(sizeof(Capability));
    *r->capability = (Capability){c, rights};
    c->handles[rights] = r;
    return r->type;
}

/* Read-only catalog facts for principal inference. The transaction handle
 * uses the same nominal type factory as concrete specialization. */
bool database_principal_layout(Type type, unsigned *rights, Type *row, bool *protected_source) {
    Record *r = record(type);
    if (!r || r->type != type || !r->capability) return false;
    Capability *cap = r->capability;
    *rights = cap->rights;
    *row = cap->catalog->row ? cap->catalog->row->type : UNKNOWN;
    *protected_source = cap->catalog->protection != NULL;
    return true;
}

Type database_principal_transaction(Type type) {
    Record *r = record(type);
    if (!r || !r->capability || r->capability->rights != DB_FULL || r->capability->catalog->protection)
        return UNKNOWN;
    return handle(r->capability->catalog, DB_TX);
}

/* These only describe the already-existing catalog's narrower nominal
 * result type. They neither construct nor change any runtime grant. */
Type database_principal_only(Type type) {
    Record *r=record(type);
    if (!r || r->type != type || !r->capability) return UNKNOWN;
    Capability *cap=r->capability;
    if (cap->rights == DB_READER || cap->rights == DB_FILTERED) return type;
    if (cap->rights != DB_FULL) return UNKNOWN;
    return handle(cap->catalog,DB_READER);
}

Type database_principal_restrict(Type type) {
    Record *r=record(type);
    if (!r || r->type != type || !r->capability) return UNKNOWN;
    Capability *cap=r->capability;
    if (cap->rights != DB_READER && cap->rights != DB_FILTERED) return UNKNOWN;
    return handle(cap->catalog,DB_FILTERED);
}

// The principal pass names the very same opaque capability types as
// concrete lowering. These factories do not read a row, run a policy,
// grant permission, or otherwise change a runtime capability.
Type database_principal_protected_handle(Type type) {
    Record *r = record(type);
    if (!r || r->type != type || !r->capability) return UNKNOWN;
    Capability *cap = r->capability;
    if (cap->rights == DB_HANDLE || cap->rights == DB_VIEW || !cap->catalog->protection || !cap->catalog->row)
        return UNKNOWN;
    return handle(cap->catalog, DB_HANDLE);
}

Type database_principal_open(Type type) {
    Record *r = record(type);
    if (!r || r->type != type || !r->capability ||
        r->capability->rights != DB_HANDLE || !r->capability->catalog->row) return UNKNOWN;
    return handle(r->capability->catalog, DB_VIEW);
}

static Instruction *operation(Check *s, Token *t, Opcode op, int dst, int a, int b, unsigned width) {
    if (s->context) charge_work(s, t);
    Instruction *i = emit(s, t, op, dst, a, b, width);
    i->reasons = 1u << E_DENIED;
    if (op == DB_OPEN) i->reasons |= 1u << E_REVOKED;
    if (op == DB_NEW || op == DB_BEGIN || op == DB_WRITE || op == DB_RESTRICT)
        i->reasons |= 1u << E_MEMORY;
    fallible(s, i, ERROR | (op == DB_READ ? NONE : 0));
    return i;
}

Ref memory_database(Check *s, Node *n) {
    if (n->b) error(n->token, "db.memory takes no arguments");
    if (s->unevaluated) error(n->token, "cannot inspect a database capability");
    Catalog *c = s->program->catalogs;
    while (c && (c->site != n || c->creator != s->instance)) c = c->next;
    if (!c) {
        c = allocate(sizeof(Catalog));
        c->site = n;
        c->creator = s->instance;
        c->next = s->program->catalogs;
        s->program->catalogs = c;
    } else {
        c->protection = NULL;
        c->accessed = false;
    }
    int dst = slots(s, n->token, 1);
    c->slot = dst;
    operation(s, n->token, DB_NEW, dst, 0, 0, 0);
    return reference(dst, handle(c, DB_FULL));
}

Ref authority(Check *s, Node *expr) {
    Ref cap = value(s, expr, UNKNOWN);
    Record *r = record(cap.type);
    if (!r || !r->capability || r->capability->rights == DB_TX || r->capability->rights == DB_VIEW)
        error(expr->token, "authority requires a scoped capability");
    return cap;
}

static void flat_row(Token *t, Record *row) {
    if (!row || !row->count || row->count > DB_MAX_FIELDS || row->tuple || row->tag_type ||
        row->destroyers || row->capability || row->view_of || row->dynamic || vector_type(row->type))
        error(t, "expected a flat database row with 1 to %d fields", DB_MAX_FIELDS);
    for (int j = 0; j < row->count; ++j) {
        Type type = row->fields[j].type;
        if ((type & TAINT) || (!integer(type) && !floating(type) && type != BOOL))
            error(t, "memory database rows require trusted scalar fields");
    }
    value_slots(row->type);
}

void database_principal_row(Token *site, Type type) {
    Record *r = record(type);
    if (!r || r->type != type) error(site, "expected a trusted flat database row");
    flat_row(site, r);
}

static void schema(Catalog *c, Token *t, Record *row) {
    flat_row(t, row);
    if (c->row && c->row != row) error(t, "memory database row type mismatch");
    c->row = row;
}

static void table_name(Catalog *c, Node *expr) {
    Token *table = expr->token;
    if (expr->kind != LITERAL || table->kind != STRING || !table->length || memchr(table->text, 0, table->length))
        error(table, "expected a literal table name");
    if (c->table && (table->length != c->table->length || memcmp(table->text, c->table->text, table->length)))
        unsupported(table, "multiple tables in one memory database");
    c->table = table;
}

static unsigned selector(Check *s, Record *row, Node *expr) {
    if (expr->kind != FIELD || expr->a->kind != IDENT || find_record(s->module, expr->a->token) != row)
        error(expr->token, "expected a field selector on %s", row->name->text);
    for (int j = 0; j < row->count; ++j) {
        Field field = row->fields[j];
        if (!is(expr->name, field.name->text)) continue;
        if (field.scope != s->module && private_name(field.name)) error(expr->name, "private field");
        if (field.type != I32) error(expr->name, "a source selector requires an int field");
        return (unsigned)field.offset;
    }
    error(expr->name, "unknown field on %s", row->name->text);
}

static Ref protect(Check *s, Node *n, Ref db, Catalog *c) {
    Token *t = n->name;
    if (s->instance != c->creator || c->accessed)
        error(t, "protection must be registered at the source before any read");
    if (c->protection && c->protection != n) error(t, "cannot replace a mandatory source policy");
    Node *arg = n->b;
    if (!arg || arg->name || arg->a->kind != IDENT) error(t, "protect requires a row type");
    Record *row = find_record(s->module, arg->a->token);
    schema(c, t, row);
    static const char *const fields[] = {"table", "key", "owner", "tenant", "open"};
    enum { SELECTIONS = sizeof(fields) / sizeof(*fields) };
    Node *args[SELECTIONS] = {0};
    for (arg = arg->next; arg; arg = arg->next) {
        unsigned j = 0;
        while (j < SELECTIONS && (!arg->name || !is(arg->name, fields[j]))) ++j;
        if (j == SELECTIONS || args[j]) error(arg->token, "unknown or duplicate protect argument");
        args[j] = arg->a;
    }
    for (int j = 0; j < SELECTIONS; ++j) if (!args[j]) error(t, "missing protect argument '%s'", fields[j]);
    table_name(c, args[0]);
    unsigned key = selector(s, row, args[1]);
    unsigned owner = selector(s, row, args[2]);
    unsigned tenant = selector(s, row, args[3]);
    Function *f = args[4]->kind == IDENT ? resolve(s->module, args[4]->token) : NULL;
    if (!f || f->count != 2 || f->params[1].type != row->type || f->params[0].copy ||
        f->params[1].copy || f->contracts || (f->params[0].type & TAINT))
        error(args[4]->token, "open requires a policy on a trusted principal and the declared row");
    Record *viewer = record(f->params[0].type);
    flat_row(args[4]->token, viewer);
    if (viewer->slots + row->slots > DB_MAX_FIELDS) error(t, "too many policy fields");
    Type types[] = {viewer->type, row->type};
    Instance *policy = specialize_profile(s->program, f, types, s->call_depth + 1, NULL, s->profile);
    if (policy->result != BOOL) error(t, "open policy must return bool");
    c->protection = n;
    unsigned layout = db_layout((unsigned)row->slots, key, owner, tenant, (unsigned)viewer->slots);
    int dst = slots(s, t, 1);
    operation(s, t, DB_PROTECT, dst, db.slot, 0, layout)->callee = policy;
    return reference(dst, handle(c, DB_ROWS));
}

static Node *positional(Node *call, int count) {
    Node *arg = call->b;
    while (arg && !arg->name && count) {
        --count;
        arg = arg->next;
    }
    if (arg || count) error(call->name, "wrong arguments to '%s'", call->name->text);
    return call->b;
}

static Ref transaction(Check *s, Node *n, Ref db, Catalog *c) {
    Node *body = NULL;
    bool serializable = false;
    for (Node *arg = n->b; arg; arg = arg->next) {
        if (arg->name && is(arg->name, "body") && !body && arg->a->kind == TRANSACTION_BODY)
            body = arg->a;
        else if (arg->name && is(arg->name, "isolation") && !serializable &&
                 arg->a->kind == IDENT && is(arg->a->token, "serializable")) serializable = true;
        else error(arg->token, "expected isolation = serializable and body = tx => { ... }");
    }
    Token *t = n->name;
    if (!body || !serializable) error(t, "a transaction requires a serializable body");
    Function *f = &((TransactionBody *)body)->function;
    Type type = handle(c, DB_TX);
    Instance *child = specialize_profile(s->program, f, &type, s->call_depth + 1, s->context, s->profile);
    remember_call(s, f, child);
    int tx = slots(s, t, 1);
    operation(s, t, DB_BEGIN, tx, db.slot, 0, 0)->catalog = c;
    int dst = slots(s, t, value_slots(child->result));
    Instruction *call_op = emit(s, t, INVOKE, dst, tx, 0, child->result);
    call_op->callee = child;
    fallible(s, call_op, 0);
    if (child->result != NEVER) operation(s, t, DB_COMMIT, 0, tx, 0, 0);
    return reference(dst, child->result);
}

Ref database_method(Check *s, Node *n, Ref receiver) {
    Token *t = n->name;
    Capability *cap = record(receiver.type)->capability;
    Catalog *c = cap->catalog;
    if (s->unevaluated) error(t, "cannot inspect a database operation");
    if (cap->rights == DB_VIEW) error(t, "protected view needs an authorized projection");
    if (cap->rights == DB_HANDLE) {
        if (!is(t, "open") || n->b) error(t, "a protected handle only accepts open() without arguments");
        int dst = slots(s, t, c->row->slots);
        Instruction *op = operation(s, t, DB_OPEN, dst, receiver.slot, 0, (unsigned)c->row->slots);
        if (s->program->querying || s->program->recording) query_database(s->instance, n, receiver.type, op);
        return reference(dst, handle(c, DB_VIEW));
    }
    if (cap->rights == DB_FULL && is(t, "protect")) return protect(s, n, receiver, c);
    if (is(t, "get")) {
        Node *arg = positional(n, cap->rights == DB_ROWS ? 1 : 2);
        if (cap->rights != DB_ROWS) {
            if (arg->a->kind != IDENT) error(t, "get requires a row type and key");
            schema(c, t, find_record(s->module, arg->a->token));
            arg = arg->next;
        }
        Record *row = c->row;
        Ref key = value(s, arg->a, I32);
        if (c->protection) {
            int dst = slots(s, t, 1);
            if (s->context) charge_work(s, t);
            emit(s, t, DB_CAP, dst, receiver.slot, key.slot, 0);
            return reference(dst, handle(c, DB_HANDLE));
        }
        c->accessed = true;
        int dst = slots(s, t, row->slots);
        Instruction *op = operation(s, t, DB_READ, dst, receiver.slot, key.slot, (unsigned)row->slots);
        if (s->program->querying || s->program->recording) query_database(s->instance, n, receiver.type, op);
        return reference(dst, row->type);
    }
    bool reader = cap->rights == DB_READER || cap->rights == DB_FILTERED;
    if (is(t, "restrict") && reader) {
        Node *arg = n->b;
        if (!arg || arg->next || !arg->name || !is(arg->name, "get") || arg->a->kind != IDENT)
            error(t, "expected restrict(get = predicate)");
        Function *f = resolve(s->module, arg->a->token);
        if (!f || f->count != 1 || f->params[0].type != I32 || f->params[0].copy || f->contracts)
            error(t, "get restriction requires a predicate of one int key");
        Type type = I32;
        Instance *policy = specialize_profile(s->program, f, &type, s->call_depth + 1, NULL, s->profile);
        if (policy->result != BOOL) error(t, "get restriction must return bool");
        int dst = slots(s, t, 1);
        Instruction *i = cap->rights == DB_FILTERED ?
            operation(s, t, DB_RESTRICT, dst, receiver.slot, 0, BOOL) :
            emit(s, t, DB_RESTRICT, dst, receiver.slot, 0, BOOL);
        i->callee = policy;
        return reference(dst, handle(c, DB_FILTERED));
    }
    if ((cap->rights == DB_FULL || reader) && is(t, "only")) {
        Node *selector = positional(n, 1)->a;
        if (selector->kind != FIELD || selector->a->kind != IDENT ||
            !is(selector->a->token, "Db") || !is(selector->name, "get"))
            error(t, "expected Db.get as the operation selector");
        if (reader) return receiver;
        int dst = slots(s, t, 1);
        emit(s, t, DB_ONLY, dst, receiver.slot, 0, 0);
        return reference(dst, handle(c, DB_READER));
    }
    if (is(t, "restrict")) error(t, "select Db.get with only before restricting it");
    if (cap->rights != DB_FULL && cap->rights != DB_TX) error(t, "operation not permitted by this capability");
    if (c->protection) error(t, "protected source does not permit raw writes");
    if (s->guards) check_region_write(s, t, receiver.type, receiver.slot);
    if (is(t, "transaction") && cap->rights == DB_FULL) return transaction(s, n, receiver, c);
    if (!is(t, "put")) error(t, "unsupported database operation '%s'", t->text);
    Node *arg = positional(n, 3);
    table_name(c, arg->a);
    Ref key = value(s, arg->next->a, I32);
    Ref row = value(s, arg->next->next->a, UNKNOWN);
    if (row.type & TAINT) error(t, "untrusted database row");
    schema(c, t, record(row.type));
    Instruction *op = operation(s, t, DB_WRITE, key.slot, receiver.slot, row.slot, (unsigned)c->row->slots);
    op->catalog = c;
    if (s->program->querying || s->program->recording) query_database(s->instance, n, receiver.type, op);
    return reference(0, VOID);
}

static void storage_lifetime(Catalog *c, Instance *i, Instruction *op) {
    if (op->region_boundary && (c->creator != i || c->slot < op->region_boundary))
        error(op->token, "scoped allocator storage may escape through a database write");
}

static void check_writers(Program *p) {
    Catalog **seen = allocate((size_t)p->instance_count * sizeof(*seen));
    Instance **queue = allocate((size_t)p->instance_count * sizeof(*queue));
    for (Catalog *c = p->catalogs; c; c = c->next) {
        size_t end = 0;
        for (Writer *w = c->writers; w; w = w->next) {
            Instance *i = w->instance;
            if (seen[i->ordinal] == c) continue;
            seen[i->ordinal] = c;
            queue[end++] = i;
        }
        for (size_t j = 0; j < end; ++j) {
            Instance *i = queue[j];
            for (unsigned k = 0; k < i->caller_count; ++k) {
                Caller via = i->callers[k];
                if (!via.op) continue;
                Instance *parent = via.instance;
                storage_lifetime(c, parent, via.op);
                if (parent == c->creator || seen[parent->ordinal] == c) continue;
                seen[parent->ordinal] = c;
                queue[end++] = parent;
            }
        }
    }
}

void validate_database(Program *p) {
    bool scoped_calls = false;
    unsigned permitted = (1u << EFFECT_ALLOC) | (1u << EFFECT_PANIC) |
                         (1u << EFFECT_DB_READ) | (1u << EFFECT_DB_WRITE);
    for (Instance *i = p->instances; i; i = i->next) {
        if (i->function->transaction && (i->effects & ~permitted))
            error(i->function->name, "irreversible effect '%s' in transaction body",
                  effect_name((unsigned)__builtin_ctz(i->effects & ~permitted)));
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->op == INVOKE && op->region_boundary) scoped_calls = true;
            if (op->op == DB_WRITE || op->op == DB_BEGIN) {
                Catalog *c = op->catalog;
                storage_lifetime(c, i, op);
                if (i == c->creator) continue;
                Writer *w = allocate(sizeof(Writer));
                *w = (Writer){i, c->writers};
                c->writers = w;
                continue;
            }
            if (op->op != DB_RESTRICT && op->op != DB_PROTECT) continue;
            Instance *predicate = op->callee;
            if (predicate->effects || predicate->reason_mask || predicate->recursive || predicate->function->stack)
                error(op->token, "capability predicate must be total and free of effects");
            unsigned pc = 0;
            for (Instruction *v = predicate->first; v; v = v->next) {
                ++pc;
                if (target_count(v) || (v->target && v->op != LABEL && v->target->position <= pc))
                    error(op->token, "capability predicate needs a finite, call-free body");
            }
        }
    }
    if (scoped_calls) check_writers(p);
}
