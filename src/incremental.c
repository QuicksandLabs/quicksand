#include "native_slice_inline.h"
#include "task_layout.h"
#include "incremental.h"
#include "native_ops.h"
#include "native_pins.h"
#include "native_target.h"
#include "context.h"
#include "generic.h"
#include "pipeline.h"
#include "query_trace.h"
#include "rows.h"
#include "usage.h"
#include <limits.h>

enum { STAGE_LIMIT = 90 << 20, PART_FUNCTIONS = 256 };

#define FORMAT_BOUND_REQUEST (UINT64_C(1) << 32)

struct Syntax {
    Digest key, signature;
    Buffer tree;
    Token *deferred;
    size_t records_size;
    bool complex, review, independent;
    struct Saved *saved;
};

typedef struct Saved {
    Digest syntax;
    Buffer tree, instances;
    struct Saved *next;
} Saved;

struct Incremental {
    Saved **buckets;
    size_t mask;
    Digest previous, scope;
    Digest *shapes;
    Function **functions;
    CachePart *loaded, *pending;
    Saved *entries;
    unsigned count, prior_count;
    bool simple, querying;
};

static unsigned prefix(Digest key) {
    unsigned n;
    memcpy(&n, &key, sizeof(n));
    return n;
}

static Digest get_digest(Reader *r) {
    Digest key = {0};
    const unsigned char *data = take_bytes(r, sizeof(key));
    if (data) memcpy(&key, data, sizeof(key));
    return key;
}

static bool read_entries(Reader r, Saved *entries, unsigned count) {
    for (unsigned j = 0; j < count && !r.invalid; ++j) {
        entries[j].syntax = get_digest(&r);
        entries[j].tree = read_blob(&r);
        entries[j].instances = read_blob(&r);
    }
    return finished(&r);
}

static unsigned part_count(unsigned functions) {
    return (functions + PART_FUNCTIONS - 1) / PART_FUNCTIONS;
}

static unsigned part_size(unsigned count, unsigned n) {
    unsigned left = count - n * PART_FUNCTIONS;
    return left < PART_FUNCTIONS ? left : PART_FUNCTIONS;
}

static Digest stage_key(Program *p, unsigned n) {
    return cache_key(p, format("stages/%u", n));
}

static void read_part(Program *p, unsigned n) {
    Incremental *inc = p->incremental;
    CachePart *part = inc->loaded + n;
    Saved *entries = inc->entries + n * PART_FUNCTIONS;
    unsigned count = part_size(inc->prior_count, n);
    part->key = stage_key(p, n);
    if (cache_read_part(p, part) && read_entries(reader(part->data), entries, count)) return;
    part->data = (Buffer){0};
    memset(entries, 0, count * sizeof(Saved));
}

void begin_incremental(Program *p) {
    if (!p->cache && !p->querying && !p->lean_model) return;
    Incremental *inc = p->incremental = allocate(sizeof(Incremental));
    if (p->lean_model) return;
    Reader r = reader(cache_load(p, cache_key(p, "stages")));
    if (!r.left) return;
    inc->previous = get_digest(&r);
    unsigned header = (unsigned)read_number(&r, 2 * MAX_INSTANCES + 1);
    unsigned count = header >> 1;
    if (!count || r.invalid) return;
    inc->entries = allocate(count * sizeof(Saved));
    if (header & 1) {
        unsigned parts = part_count(count);
        inc->loaded = allocate(parts * sizeof(CachePart));
        size_t limit = STAGE_LIMIT;
        for (unsigned j = 0; j < parts; ++j) {
            CachePart *part = inc->loaded + j;
            part->data.size = read_number(&r, limit);
            if (part->data.size < part_size(count, j) * (sizeof(Digest) + 2)) return;
            limit -= part->data.size;
            part->signature = get_digest(&r);
        }
        if (!finished(&r)) return;
        inc->prior_count = count;
        parallel_indices(p, parts, read_part);
    } else if (!read_entries(r, inc->entries, count)) return;
    size_t cap = 16;
    while (cap < count * 2) cap *= 2;
    inc->mask = cap - 1;
    inc->buckets = allocate(cap * sizeof(*inc->buckets));
    for (unsigned j = 0; j < count; ++j) {
        Saved *saved = inc->entries + j;
        if (!saved->tree.size) continue;
        unsigned bucket = prefix(saved->syntax) & inc->mask;
        saved->next = inc->buckets[bucket];
        inc->buckets[bucket] = saved;
    }
}

void hash_tokens(Hash *h, Token *start, Token *end) {
    _Static_assert(TAIL < 16 && MAX_SOURCE < (1 << 27), "token identity must fit in 32 bits");
    unsigned char block[256];
    size_t used = 0;
    for (Token *t = start; t < end; ++t) {
        uint32_t meta = ((uint32_t)t->length << 5) | (unsigned)t->kind |
                        (t != start && t->newline ? 16u : 0u);
        size_t span = sizeof(meta) + t->length;
        if (span > sizeof(block) - used) {
            hash_bytes(h, block, used);
            used = 0;
            if (span > sizeof(block)) {
                hash_bytes(h, &meta, sizeof(meta));
                hash_bytes(h, t->text, t->length);
                continue;
            }
        }
        memcpy(block + used, &meta, sizeof(meta));
        memcpy(block + used + sizeof(meta), t->text, t->length);
        used += span;
    }
    hash_bytes(h, block, used);
}

static Hash module_path(Module *m) {
    if (m->path_prefix) return *m->path_prefix;
    Hash h = hash_start();
    hash_string(&h, m->source.path);
    return h;
}

static void identify(Program *p, Function *f) {
    Syntax *syntax = f->syntax = allocate(sizeof(Syntax));
    Hash h = module_path(f->module);
    hash_type_rules(&h, f->module);
    if (f->receiver) hash_string(&h, f->receiver->name->text);
    hash_bytes(&h, &f->implicit, sizeof(f->implicit));
    hash_tokens(&h, f->start, f->end);
    syntax->key = hash_end(&h);
    Incremental *inc = p->incremental;
    if (!inc->buckets) return;
    size_t bucket = prefix(syntax->key) & inc->mask;
    for (Saved *s = inc->buckets[bucket]; s; s = s->next) {
        if (same_digest(s->syntax, syntax->key)) {
            syntax->saved = s;
            break;
        }
    }
}

static bool primitive_scope(Module *m) {
    if (m->records || m->atomics) return false;
    for (Import *i = m->imports; i; i = i->next)
        if (i->module && (i->module->records || i->module->atomics)) return false;
    return true;
}

static bool token_ref(Buffer *out, Function *f, Token *t) {
    if (!t) put_number(out, 0);
    else if (t == f->name) put_number(out, 1);
    else {
        if ((uintptr_t)t < (uintptr_t)f->start || (uintptr_t)t >= (uintptr_t)f->end) return false;
        put_number(out, (size_t)(t - f->start) + 2);
    }
    return true;
}

static Token *read_token(Reader *r, Function *f) {
    size_t id = read_number(r, (size_t)(f->end - f->start) + 1);
    if (id == 1) return f->name;
    return id ? f->start + (id - 2) : NULL;
}

static bool syntax_type(Function *f, Node *n) {
    if (n->type < 256) return true;
    if (table_type(n->type)) return valid_table_type(n->type);
    if ((n->type & LIST) && list_leaf(n->type) < 256 && (n->type & 31) < UNION_SLOT) return true;
    if (!f->scheme || (n->kind != CAST && n->kind != ASSIGN && n->kind != MEASURE)) return false;
    unsigned id = variable_index(n->type);
    return id < f->scheme->count && n->type == (variable_type(id) | (n->type & (LIST | LIST_LEVELS)));
}

static bool encode_nodes(Buffer *b, Function *f, Node *node, int depth) {
    if (depth > MAX_DEPTH * 4) return false;
    for (Node *n = node; n; n = n->next) {
        if (n->kind >= APPLY || !syntax_type(f, n) || !n->token) return false;
        if (n->kind == GOTO || n->kind == GOTO_LABEL || n->kind == BECOME ||
            n->kind == HOIST || n->kind == UNSWITCH) f->syntax->complex = true;
        if (n->kind == ASSERT || n->kind == PRECHECK || n->kind == COALESCE || n->kind == CLAUSE ||
            n->bound || n->invariants)
            f->syntax->review = true;
        if (n->kind == TUPLE || n->kind == DESTRUCT || n->kind == QUANTIFIER || n->kind == CPU_DISPATCH ||
            ((n->type & 31) >= UNION_SLOT && !vector_type(n->type))) f->syntax->complex = true;
        put_number(b, n->kind);
        if (!token_ref(b, f, n->token) || !token_ref(b, f, n->name)) return false;
        put_number(b, n->type);
        put_number(b, (unsigned)n->mode);
        Node *fields[] = {n->a, n->b, n->c, n->d, n->bound, n->invariants};
        unsigned mask = n->next ? 64 : 0;
        if (n->alignment || n->preference || n->unroll) mask |= 128;
        if (n->kind == ASSIGN && (n->row_layout || (n->name && is(n->name, "scalar")))) f->syntax->complex = true;
        for (unsigned j = 0; j < 6; ++j) if (fields[j]) mask |= 1u << j;
        put_number(b, mask);
        if (mask & 128)
            put_number(b, n->alignment | ((unsigned)(n->preference + 101) << 8) | ((unsigned)n->unroll << 16));
        for (unsigned j = 0; j < 6; ++j)
            if (fields[j] && !encode_nodes(b, f, fields[j], depth + 1)) return false;
    }
    return true;
}

static Node *decode_nodes(Reader *r, Function *f, int depth) {
    if (depth > MAX_DEPTH * 4) {
        r->invalid = true;
        return NULL;
    }
    Node *head = NULL, **tail = &head;
    while (!r->invalid) {
        Node *n = allocate(sizeof(Node));
        n->kind = (Kind)read_number(r, APPLY - 1);
        if (n->kind == GOTO || n->kind == GOTO_LABEL || n->kind == BECOME ||
            n->kind == HOIST || n->kind == UNSWITCH) f->syntax->complex = true;
        if (n->kind == CPU_DISPATCH) f->cpu_regions = true;
        n->token = read_token(r, f);
        n->name = read_token(r, f);
        if (n->kind == RELEASE && (!n->name || n->name->kind != NAME)) r->invalid = true;
        if (n->kind == ISEL && !form_name(n->name)) r->invalid = true;
        if (n->kind == ASSIGN && n->name) {
            if (is(n->name, "scalar")) f->syntax->complex = true;
            else if (!register_token(n->name)) r->invalid = true;
        }
        n->type = (Type)read_number(r, UINT32_MAX);
        if (!syntax_type(f, n)) r->invalid = true;
        if (n->kind == TUPLE || n->kind == DESTRUCT || n->kind == QUANTIFIER || n->kind == CPU_DISPATCH ||
            ((n->type & 31) >= UNION_SLOT && !vector_type(n->type))) f->syntax->complex = true;
        n->mode = (int)(unsigned)read_number(r, UINT_MAX);
        if ((n->kind == EACH || n->kind == WHILE || n->kind == FOR) && (unsigned)n->peel > MAX_UNROLL)
            r->invalid = true;
        unsigned mask = (unsigned)read_number(r, 255);
        if (mask & 128) {
            unsigned hints = (unsigned)read_number(r, (MAX_UNROLL << 16) | (202u << 8) | 255);
            n->alignment = (uint8_t)(hints & 255);
            n->unroll = (uint16_t)(hints >> 16);
            unsigned probability = (hints >> 8) & 255;
            if (probability > 202 || (n->unroll && n->kind != EACH && n->kind != WHILE && n->kind != FOR))
                r->invalid = true;
            n->preference = (int8_t)((int)probability - 101);
            if (n->kind == ASSIGN) {
                if (n->row_layout > ROW_BLOCK + 28) r->invalid = true;
                if (n->row_layout) f->syntax->complex = true;
            }
            if ((n->kind == EACH || n->kind == WHILE || n->kind == FOR) &&
                n->interleave && (n->interleave != 1 || !n->unroll)) r->invalid = true;
            if (n->kind == ASSIGN) {
                if (n->text_access > TEXT_GROW || (n->text_access && !string(n->type))) r->invalid = true;
            } else if (n->alignment && n->alignment != 16 && n->alignment != 32 && n->alignment != 64)
                r->invalid = true;
        }
        if (!n->token) r->invalid = true;
        Node **fields[] = {&n->a, &n->b, &n->c, &n->d, &n->bound, &n->invariants};
        for (unsigned j = 0; j < 6; ++j) {
            if (mask & (1u << j)) *fields[j] = decode_nodes(r, f, depth + 1);
        }
        if (n->kind == ISEL && !n->a) r->invalid = true;
        if (n->kind == HOIST && (!n->token || !is(n->token, "hoist") || !n->a || n->b || n->name))
            r->invalid = true;
        if (n->kind == UNSWITCH && (!n->token || !is(n->token, "unswitch") || !n->a || !n->b ||
            (n->b->kind != FOR && n->b->kind != EACH && n->b->kind != WHILE) || n->name)) r->invalid = true;
        if (n->kind == ASSIGN && n->name && (!n->a || n->a->kind != IDENT || !n->b || n->bound ||
            n->row_layout || !n->a->token || is(n->a->token, "_"))) r->invalid = true;
        if (n->kind == OBJECTIVE && (!n->a || n->mode || n->name || !n->token || !is(n->token, "target")))
            r->invalid = true;
        if (n->kind == BLOCK) {
            int labels = 0;
            for (Node *child = n->a; child; child = child->next) labels += child->kind == GOTO_LABEL;
            if (labels != n->mode) r->invalid = true;
        }
        if (n->kind == GOTO_LABEL && (!n->token || n->token->kind != NAME || n->a || n->b || n->name))
            r->invalid = true;
        if (n->kind == BECOME && (!n->token || !is(n->token, "become") || !n->a ||
            (n->a->kind != CALL && n->a->kind != METHOD) || n->b || n->name)) r->invalid = true;
        if (n->kind == GOTO) {
            if (!n->token || !is(n->token, "goto") || !n->b || (!n->a && n->b->next)) r->invalid = true;
            for (Node *entry = n->b; entry; entry = entry->next)
                if (entry->kind != IDENT || !entry->token || entry->token->kind != NAME) r->invalid = true;
        }
        if (n->kind == SPREAD && (!n->a || n->name || n->mode || !n->token || !is(n->token, "...")))
            r->invalid = true;
        if (n->kind == SELECTION_BLOCK && (!valid_selection((unsigned)n->mode) || !n->a || n->a->kind != BLOCK))
            r->invalid = true;
        if (n->kind == ENCODING_BLOCK && (n->mode < ENCODE_SHORT || n->mode > CAP_YMM ||
            !n->name || !n->a || n->a->kind != BLOCK)) r->invalid = true;
        *tail = n;
        tail = &n->next;
        if (!(mask & 64)) break;
    }
    return head;
}

static unsigned body_flags(Reader *r, Function *f, bool restore) {
    unsigned flags = (unsigned)read_number(r, 31);
    if (flags & 8) {
        Token *last = NULL;
        for (Token *t; (t = read_token(r, f)); last = t) {
            if (t == f->name || (last && t <= last) ||
                (restore && (!use_type_rule(f->module, t) || !t->type_use))) {
                r->invalid = true;
                return 0;
            }
        }
    }
    return flags;
}

static Node *decode_body(Function *f, Token *open) {
    Reader r = reader(f->syntax->tree);
    unsigned flags = body_flags(&r, f, false);
    Node *body = decode_nodes(&r, f, 0);
    if (!finished(&r) || !body || body->kind != BLOCK || body->token != open ||
        ((flags >> 1) & 1) != f->syntax->complex) return NULL;
    f->explicit_locals = flags & 1;
    return body;
}

bool review_clauses(Function *f) {
    return !f->syntax || !f->syntax->tree.size || f->syntax->review;
}

Node *function_body(Program *p, Function *f) {
    if (f->body) return f->body;
    Syntax *syntax = f->syntax;
    if (!syntax || !syntax->deferred) fatal("missing function body");
    Token *open = syntax->deferred;
    syntax->deferred = NULL;
    f->body = decode_body(f, open);
    if (!f->body) {
        syntax->tree = (Buffer){0};
        syntax->saved = NULL;
        f->explicit_locals = false;
        f->body = parse_block(p, f, open);
    }
    return f->body;
}

bool restore_body(Program *p, Function *f, Token **at, Token *end) {
    if (!p->incremental || !p->incremental->buckets || !is(*at, "{") ||
        p->has_context || f->constraint || !primitive_scope(f->module)) return false;
    int depth = 1;
    Token *t = *at + 1;
    for (; t < end && depth; ++t) {
        if (is(t, "{")) ++depth;
        if (is(t, "}")) --depth;
    }
    if (depth) return false;
    f->end = t;
    identify(p, f);
    Saved *saved = f->syntax->saved;
    if (!saved || !saved->tree.size) return false;
    Reader r = reader(saved->tree);
    unsigned flags = body_flags(&r, f, true);
    if (read_number(&r, APPLY - 1) != BLOCK || read_token(&r, f) != *at || r.invalid) return false;
    f->syntax->review = flags & 4;
    f->syntax->independent = flags & 16;
    f->syntax->tree = saved->tree;
    if (p->querying || (flags & 2) || !saved->instances.size) {
        f->body = decode_body(f, *at);
        if (!f->body) {
            f->syntax->tree = (Buffer){0};
            f->syntax->saved = NULL;
            return false;
        }
    } else {
        f->explicit_locals = flags & 1;
        f->syntax->deferred = *at;
    }
    *at = t;
    ++p->parsed_hits;
    return true;
}

static bool scalar_nodes(Function *f, Node *node, unsigned depth) {
    if (depth > MAX_DEPTH) return false;
    for (Node *n = node; n; n = n->next) {
        if (n->bound || n->invariants || n->name || n->d) return false;
        switch (n->kind) {
        case LITERAL:
            if (n->token->kind != NUMBER && n->token->kind != REAL && n->token->kind != CHARACTER &&
                !is(n->token, "true") && !is(n->token, "false")) return false;
            break;
        case IDENT: {
            int j = 0;
            while (j < f->count && !is(n->token, f->params[j].name->text)) ++j;
            if (j == f->count) return false;
            break;
        }
        case IF:
            if (n->mode) return false;
            break;
        case BLOCK: case RETURN: case UNARY: case BINARY: case CHAIN: case CONDITIONAL:
            break;
        case CAST:
            if (!integer(n->type) && !floating(n->type)) return false;
            break;
        default:
            return false;
        }
        if (n->a && !scalar_nodes(f, n->a, depth + 1)) return false;
        if (n->b && !scalar_nodes(f, n->b, depth + 1)) return false;
        if (n->c && !scalar_nodes(f, n->c, depth + 1)) return false;
    }
    return true;
}

static bool independent_signature(Function *f) {
    if (f->receiver || f->scheme || f->constraint || f->test || f->implicit || f->contracts ||
        f->targets || f->trial || f->transaction || f->addresses || f->parallel || f->result_names ||
        f->cpu_regions || f->rest || f->keywords || is(f->name, "main")) return false;
    if (f->result && f->result != VOID && !integer(f->result) && !floating(f->result) &&
        unqualified(f->result) != BOOL) return false;
    for (int j = 0; j < f->count; ++j) {
        Param *p = &f->params[j];
        if (p->shape || p->atomic || !p->name ||
            (!integer(p->type) && !floating(p->type) && unqualified(p->type) != BOOL)) return false;
    }
    return true;
}

bool independent_body(Function *f) {
    if (!independent_signature(f)) return false;
    if (f->syntax && f->syntax->tree.size) return f->syntax->independent;
    return f->body && scalar_nodes(f, f->body, 0);
}

static void save_body(Function *f) {
    Buffer b = {0};
    put_number(&b, f->explicit_locals);
    if (f->module->type_rules && f->module->imports) {
        for (Token *t = f->body->token; t < f->end; ++t) {
            if (t->type_use && !token_ref(&b, f, t)) return;
        }
        if (b.size > 1) {
            b.data[0] |= 8;
            put_number(&b, 0);
        }
    }
    if (encode_nodes(&b, f, f->body, 0)) {
        f->syntax->independent = independent_body(f);
        b.data[0] |= (f->syntax->complex << 1) | (f->syntax->review << 2) | (f->syntax->independent << 4);
        f->syntax->tree = b;
    }
}

static void signature_key(Program *p, unsigned n) {
    Function *f = p->incremental->functions[n];
    if (!f->syntax) identify(p, f);
    if (p->cache && !f->syntax->tree.size && !p->has_context && !f->constraint && primitive_scope(f->module))
        save_body(f);
    if (f->implicit) return;
    Hash h = hash_start();
    hash_tokens(&h, f->start, f->body ? f->body->token : f->syntax->deferred);
    f->syntax->signature = hash_end(&h);
}

void group_inputs(Program *p) {
    Incremental *inc = p->incremental;
    if (!inc) return;
    inc->simple = p->cache && !p->has_context;
    inc->querying = p->querying;
    Hash h = hash_start();
    for (Module *m = p->modules; m; m = m->next) {
        if (!primitive_scope(m)) inc->simple = false;
        hash_string(&h, m->source.path);
        hash_type_rules(&h, m);
        for (Import *i = m->imports; i; i = i->next) {
            hash_string(&h, i->alias->text);
            hash_string(&h, i->module ? i->module->source.path : i->standard ? i->standard->text : "");
            hash_bytes(&h, &i->qualified, sizeof(i->qualified));
        }
        for (Function *f = m->functions; f; f = f->next) {
            f->ordinal = inc->count++;
            hash_string(&h, f->name->text);
            hash_bytes(&h, &f->test, sizeof(f->test));
            bool example = f->example != NULL;
            hash_bytes(&h, &example, sizeof(example));
            hash_bytes(&h, &f->implicit, sizeof(f->implicit));
            hash_bytes(&h, &f->name->file_local, sizeof(f->name->file_local));
        }
    }
    inc->scope = hash_end(&h);
    inc->functions = allocate((size_t)inc->count * sizeof(Function *));
    for (Module *m = p->modules; m; m = m->next)
        for (Function *f = m->functions; f; f = f->next)
            inc->functions[f->ordinal] = f;
    parallel_indices(p, inc->count, signature_key);
}

static bool portable(Type t) {
    if (vector_type(t)) return true;
    if (table_type(t)) return valid_table_type(t);
    return t && (t < 256 || ((t & LIST) && list_leaf(t) < 256)) && (t & 31) < UNION_SLOT;
}

static bool valid_vector(Instruction *op, int slots, unsigned cpu) {
    Type type = op->imm & 255;
    if (!vector_type(type) || (op->imm >> 16) || op->target || op->reasons) return false;
    Type lane = vector_scalar(type);
    unsigned kind = op->imm >> 8;
    unsigned inputs = 1;
    switch (op->op) {
    case VECTOR_MATH:
        if (kind == NEG) {
            if (lane == BOOL) return false;
        } else if (kind == NOT || kind == INVERT) {
            if (floating(lane) || (kind == NOT && lane != BOOL)) return false;
        } else {
            inputs = 2;
            if (kind >= BIT_AND && kind <= BIT_XOR) {
                if (floating(lane)) return false;
            } else if (lane == BOOL || kind > (floating(lane) ? DIV : MUL)) return false;
        }
        break;
    case VECTOR_COMPARE:
        if (kind < EQ || kind > (lane == BOOL ? NE : GE)) return false;
        inputs = 2;
        break;
    case VECTOR_REDUCE:
        if (kind > VECTOR_ALL || (kind != VECTOR_SUM && lane != BOOL)) return false;
        break;
    case VECTOR_SQRT:
        if (kind || !floating(lane)) return false;
        break;
    case VECTOR_FMA:
        if (kind || !floating(lane) || !(profile_features(cpu) & CPU_HAS_FMA)) return false;
        inputs = 3;
        break;
    case VECTOR_SELECT:
        if (kind) return false;
        inputs = 3;
        break;
    case COPY: case VECTOR_BUILD: case VECTOR_SPLAT:
        if (kind) return false;
        break;
    default: return false;
    }
    int ids[] = {op->dst, op->a, op->b, op->c};
    int outputs = vector_slots(op, 0);
    for (unsigned k = 0; k < 4; ++k) {
        int offset = ids[k];
        if (k > inputs) {
            if (offset) return false;
            continue;
        }
        int count = vector_slots(op, k);
        if (offset < 1 || offset > slots - count) return false;
        if (k && offset < op->dst + outputs && op->dst < offset + count &&
            (op->op != COPY || offset != op->dst)) return false;
    }
    return true;
}

static bool eligible(Instance *i) {
    Function *f = i->function;
    if (typed_outcome_body(i) || i->observed_text_result || i->text_observer_caller) return false;
    if (i->profile || f->cpu_regions || i->proofs || i->projections || f->trial ||
        i->pointers || i->borrow_layout || f->addresses) return false;
    if (!f->syntax || !f->syntax->tree.size || f->syntax->complex || f->contracts ||
        i->context || i->recursive || i->resources || i->needs_cleanup || i->external_imports) return false;
    for (int j = 0; j < f->count; ++j)
        if (!portable(i->args[j])) return false;
    return true;
}

static size_t dimension_bytes(Instance *i) {
    return i->sizes ? i->function->scheme->count * sizeof(*i->sizes) : 0;
}

static void save_arguments(Buffer *b, Instance *i) {
    size_t types = (size_t)i->function->count * sizeof(Type);
    size_t dimensions = dimension_bytes(i);
    put_number(b, types + dimensions);
    if (types) append(b, i->args, types);
    if (dimensions) append(b, i->sizes, dimensions);
}

static bool matches(Instance *i, Buffer args) {
    size_t types = (size_t)i->function->count * sizeof(Type);
    size_t dimensions = dimension_bytes(i);
    return args.size == types + dimensions && (!types || !memcmp(args.data, i->args, types)) &&
           (!dimensions || !memcmp(args.data + types, i->sizes, dimensions));
}

static Instance *callee(Incremental *inc, Reader *r, uint64_t result) {
    size_t id = read_number(r, inc->count - 1);
    Digest sig = get_digest(r);
    Buffer args = read_blob(r);
    Function *f = inc->functions[id];
    if (r->invalid || !same_digest(f->syntax->signature, sig)) return NULL;
    for (Instance *c = f->specializations; c; c = c->sibling) {
        if (c->active || c->result != result || !matches(c, args)) continue;
        if (!portable(c->result) || !eligible(c)) return NULL;
        return c;
    }
    return NULL;
}

static uint8_t *read_access(Reader *r, Instance *i, Instance *caller) {
    uint8_t *access = NULL;
    for (int j = 0; j < i->function->count; ++j) {
        if (!string(i->args[j])) continue;
        if (!access) access = allocate((size_t)i->function->count);
        unsigned limit = TEXT_GROW + (caller ? caller->function->count : 0);
        access[j] = (uint8_t)read_number(r, limit);
        if (access[j] >= TEXT_FORWARD && (!caller || !string(caller->args[access[j] - TEXT_FORWARD])))
            r->invalid = true;
    }
    return access;
}

static void write_access(Buffer *b, Instance *i, uint8_t *access) {
    for (int j = 0; j < i->function->count; ++j)
        if (string(i->args[j])) put_number(b, access ? access[j] : TEXT_READ);
}

static bool valid_table_ir(Instruction *op, int slots) {
    if (op->op < TABLE_NEW || op->op > TABLE_EQUAL) return true;
    if (!op->dst || op->dst >= slots || op->c) return false;
    Type info = (Type)op->imm;
    Type high = (Type)(op->imm >> 32);
    bool input = op->a && op->a < slots;
    bool pair = input && op->b && op->b < slots;
    switch (op->op) {
    case TABLE_NEW:
        return input && valid_table_type(info) && (table_item(info) ? pair : !op->b) && high && high <= MAX_SLOTS;
    case TABLE_CLEAR: return !op->a && !op->b && valid_table_type(info) && !high;
    case TABLE_PUT: return input && valid_table_type(info) && !high && (!!op->b == !!table_item(info));
    case TABLE_GET: case TABLE_READ: case TABLE_REMOVE:
        if (!pair || !portable(high) || table_type(high) || !table_scalar(list_leaf(high))) return false;
        if (op->op == TABLE_GET) return !info || (info <= LOOKUP_ABSENT && unqualified(high) == BOOL);
        return info <= 1;
    case TABLE_STEP: return pair && !op->imm;
    case TABLE_REPLACE: return pair && !high && valid_table_type(info) && table_item(info);
    case TABLE_COLLECT:
        return input && !op->b && !high && (info & LIST) && !(info & ~(LIST_LEVELS | 255u | TABLE_VALUES)) &&
               table_scalar(list_leaf(instruction_type(info)));
    case TABLE_UPDATE: return input && !op->b && !high && valid_table_type(info);
    case TABLE_COMBINE: return pair && valid_table_type(high) && !table_item(high) && info <= TABLE_DIFFERENCE;
    case TABLE_EQUAL: return pair && op->imm <= 1;
    default: return false;
    }
}

static bool valid_array(Instance *i, Instruction *op, int slots, int arguments) {
    uint64_t info = op->imm;
    Type type = instruction_type(info);
    uint32_t count = (uint32_t)(info >> 32);
    unsigned mode = array_mode(info);
    bool owned = (info & PACK_OWNED) != 0;
    if (!op->dst || op->dst >= slots || op->b || op->c || op->contract || op->pack_layout ||
        !count || count > MAX_LENGTH || mode > ARRAY_VALUES || !sequence(type) ||
        !table_scalar(list_leaf(type)) || (mode == ARRAY_TEXT) != string(type) ||
        info != (array_info(type, count, mode, NULL) | (info & PACK_OWNED)) ||
        owned != !!(op->reasons & (1u << E_MEMORY)) ||
        (op->reasons & ~((1u << E_MEMORY) | (1u << P_INDEX)))) return false;
    size_t bytes = array_payload(NULL, type, count);
    if (bytes > (owned ? MAX_HEAP : MAX_STACK - ALLOCATION_ALIGNMENT)) return false;
    if (op->dst <= arguments) {
        if (owned || op->a != op->dst || mode != (string(type) ? ARRAY_TEXT : ARRAY_COPY)) return false;
        int slot = 1;
        for (int j = 0; j < i->function->count; slot += value_slots(i->args[j++]))
            if (slot == op->dst) return i->args[j] == type && parameter_shape(i, j) == count;
        return false;
    }
    if (!!op->a != (mode >= ARRAY_COPY) || op->a >= op->dst) return false;
    if (mode == ARRAY_CHARS) return unqualified(element(type)) == U8;
    if (mode == ARRAY_ZERO || mode == ARRAY_VALUES) {
        if (sequence(element(type))) return false;
        if (mode == ARRAY_VALUES && (count > MAX_ARGS || op->a <= arguments ||
            op->a > op->dst - (int)count)) return false;
    }
    return true;
}

static bool decode_ir(Incremental *inc, Instance *i, Reuse *saved, unsigned cpu) {
    Reader r = reader(saved->ir);
    Type result = (Type)read_number(&r, UINT32_MAX);
    int slots = (int)read_number(&r, MAX_SLOTS);
    int arguments = (int)read_number(&r, MAX_SLOTS);
    int results = (int)read_number(&r, MAX_SLOTS);
    unsigned reasons = (unsigned)read_number(&r, UINT_MAX);
    bool compact_raw_safe = read_number(&r, 1) != 0;
    uint8_t *access = read_access(&r, i, NULL);
    bool result_text_view = read_number(&r, 1) != 0;
    uint64_t text_result_aliases = read_number(&r, UINT64_MAX);
    size_t count = read_number(&r, MAX_TOKENS);
    int expected = 0;
    for (int j = 0; j < i->function->count; ++j) expected += value_slots(i->args[j]);
    if (r.invalid || !count || count > r.left || slots <= arguments || !portable(result) ||
        (i->result && result != i->result) || results != value_slots(result) ||
        arguments != expected) return false;
    Label **labels = allocate((count + 1) * sizeof(*labels));
    Instruction *ops = allocate(count * sizeof(*ops));
    bool single_path = false, arrays = false, stable = true, formats = false, scalar_slices = false;
    for (size_t pc = 0; pc < count; ++pc) {
        Instruction *op = ops + pc;
        _Static_assert(KEEP_ALIVE <= 256, "cached opcode width");
        unsigned code = (unsigned)read_number(&r, 0x3ffff);
        op->op = (Opcode)(code & 255);
        op->encoding = (uint8_t)((code >> 8) & 7);
        op->owned_text_elements = (code >> 11) & 1;
        op->slice_plan = (uint8_t)((code >> 12) & 3);
        op->cell_read_alias = (code >> 14) & 1;
        op->owned_element_read = (code >> 15) & 1;
        op->tuple_stage = (code >> 16) & 1;
        op->persistent_owner_copy = (code >> 17) & 1;
        if (op->op == STACK_ARGS || op->op >= THREAD_START ||
            (op->encoding && !valid_encoding(op->encoding, cpu))) return false;
        op->token = read_token(&r, i->function);
        op->dst = (int)read_number(&r, slots);
        unsigned max_a = op->op == IF_REASON ? R_COUNT - 1 : op->op == IF_TAG ? PANIC : (unsigned)slots;
        op->a = (int)read_number(&r, max_a);
        op->b = (int)read_number(&r, slots - 1);
        op->c = (int)read_number(&r, slots - 1);
        op->imm = read_number(&r, UINT64_MAX);
        if (typed_outcome_payload(op)) return false;
        Type slice_type = instruction_type(op->imm);
        Type slice_item = element(slice_type);
        bool flat_scalar = (slice_type & LIST) && list_depth(slice_type) == 1 &&
                           (integer(slice_item) || floating(slice_item) || unqualified(slice_item) == BOOL);
        if ((op->op == VIEW && flat_scalar) || op->slice_plan || op->cell_read_alias)
            scalar_slices = true; // Every cached layout decision must be re-proved.
        if (op->slice_plan > SLICE_COPY || (op->slice_plan && (op->op != VIEW || !flat_scalar)) ||
            (op->cell_read_alias && (op->op != COPY || !flat_scalar))) return false;
        if (op->owned_text_elements && ((op->op != NEW_LIST && op->op != APPEND) ||
            !(instruction_type(op->imm) & LIST) || !string(element(instruction_type(op->imm))))) return false;
        if (op->owned_element_read && (op->op != GET || !(slice_type & LIST) || !owned_type(slice_item))) return false;
        if (op->tuple_stage && (op->op != COPY || !owned_type(op->imm))) return false;
        if (op->persistent_owner_copy && op->op != COPY) return false;
        if (op->op == IF_COMPARE && (op->imm >> 16) > 2) return false;
        if (op->op == MATH && (op->imm >> 16)) {
            if ((op->imm >> 23) || !op->dst || !op->a || !op->b) return false;
            op->form = (uint8_t)(op->imm >> 16);
            op->imm &= UINT16_MAX;
            if (!valid_form(op->form, op->imm >> 8, op->imm & 255)) return false;
            if (op->form == BMI2_SHIFT && !(profile_features(cpu) & CPU_HAS_BMI2)) return false;
            if (op->form == CONSTANT_DIVISOR) {
                op->divisor = read_number(&r, UINT64_MAX);
                if (!valid_divisor(op)) return false;
            }
        }
        if (op->op == IF_TRUE || op->op == IF_FALSE) {
            op->direction = (uint8_t)read_number(&r, ONLY_NEXT);
            single_path |= op->direction != BOTH_PATHS;
        }
        op->handled = (unsigned)read_number(&r, UINT_MAX);
        op->reasons = (unsigned)read_number(&r, UINT_MAX);
        if (op->slice_plan &&
            ((op->slice_plan == SLICE_COPY) != ((op->reasons & (1u << E_MEMORY)) != 0))) return false;
        op->required = (unsigned)read_number(&r, UINT_MAX);
        if (op->op == INVOKE || (op->reasons & PANIC_MASK)) op->discarded = read_number(&r, 1);
        size_t target = read_number(&r, count);
        if (r.invalid || !op->token || (op->op == LABEL && target != pc + 1)) return false;
        if (!valid_failure_output(op, arguments) || !valid_list_path(op, slots) ||
            !valid_table_ir(op, slots)) return false;
        if (op->op == ARRAY_STORAGE) {
            if (!valid_array(i, op, slots, arguments)) return false;
            arrays = true;
        }
        if (target) {
            if (!labels[target]) labels[target] = allocate(sizeof(Label));
            op->target = labels[target];
            if (op->op == LABEL) {
                uint64_t alignment = op->imm & 252;
                if (alignment && alignment != 16 && alignment != 32 && alignment != 64) return false;
                unsigned unroll = (op->imm >> 8) & 65535;
                if (unroll > MAX_UNROLL || (op->imm >> 60)) return false;
                op->target->unroll = (uint16_t)unroll;
                op->target->interleave = (op->imm >> 58) & 1;
                op->target->bounded_loop = (op->imm >> 59) & 1;
                if (op->target->interleave && !unroll) return false;
                if ((op->imm >> 57) & 1) {
                    op->target->peel = (uint16_t)read_number(&r, MAX_UNROLL);
                    if (!op->target->peel) return false;
                }
                op->target->counted = (op->imm >> 56) & 1;
                op->target->first_slot = (uint16_t)(op->imm >> 24);
                op->target->past_slot = (uint16_t)(op->imm >> 40);
                if (op->target->past_slot > slots || op->target->first_slot > op->target->past_slot ||
                    ((unroll || op->target->peel) && op->target->first_slot <= arguments)) return false;
                op->target->alignment = (uint8_t)alignment;
                op->target->detached = (op->imm & 1) != 0;
                op->target->resume = (op->imm & 2) != 0;
                op->imm = 0;
            } else if (target <= pc && expand_loop(op->target)) {
                if (op->target->position || (op->op != JUMP && op->op != IF_COMPARE)) return false;
                if (op->op == IF_COMPARE) {
                    uint64_t kind = op->imm >> 8;
                    if (!op->target->counted || !op->a || !op->b || (op->imm & 255) != I64 ||
                        (kind != LT && kind != LE && kind != NE)) return false;
                }
                op->target->position = pc + 1;
            }
        }
        if (vector_op(op)) {
            if (!valid_vector(op, slots, cpu)) return false;
        } else if (op->op == PIN || op->op == UNPIN) {
            if (op->dst || op->a <= arguments || op->a >= slots || op->b || op->c ||
                op->target || op->reasons || op->imm > (EXPLICIT_RELEASE | UINT16_MAX) ||
                pin_index(op) >= PIN_COUNT || !pin_type(op->imm & 255) ||
                (op->op == PIN && ((op->imm & EXPLICIT_RELEASE) || !register_token(op->token)))) return false;
        } else if (op->op == CHECK_INDEX) {
            if (op->dst || !op->a || op->a >= slots || !op->b || op->c ||
                (op->imm & ~(uint64_t)(RELATIVE | LIST_LEVELS | 255)) ||
                !sequence(instruction_type(op->imm))) return false;
        } else if (op->op == SET && (op->imm & STREAM_STORE)) {
            if (!op->dst || op->dst >= slots || !op->a || op->a >= slots || !op->b ||
                ((uint32_t)op->imm & ~(STREAM_STORE | RELATIVE | 255u)) ||
                !stream_type(instruction_type(op->imm))) return false;
        } else if (op->op == REDUCE) {
            Type list = op->imm & 255;
            Type item = element(list);
            unsigned kind = (op->imm >> 8) & 255;
            uint64_t split = op->imm >> 16;
            if (!op->dst || !op->a || op->b || op->c || !(list & LIST) ||
                kind > MAXIMUM || split > MAX_SPLIT || (split && kind != SUM) ||
                (!integer(item) && !floating(item) && !(kind != SUM && string(item)))) return false;
        } else if (op->op >= ITER_BEGIN && op->op <= ITER_NEXT) {
            if (!op->dst || !op->a || op->c || op->imm > 255) return false;
            if (op->op == ITER_BEGIN) {
                if (op->imm || op->b) return false;
            } else {
                Type type = element(op->imm);
                if (!sequence(op->imm) || (!integer(type) && !floating(type) && unqualified(type) != BOOL))
                    return false;
                if ((op->op == ITER_END) != !op->b || (op->op == ITER_NEXT && op->b != op->dst)) return false;
            }
        } else if (op->op == TEXT || op->op == TEXT16) {
            unsigned width = op->op == TEXT16 ? 2 : 1;
            if (op->imm > MAX_SOURCE / width) return false;
            op->text = (char *)take_bytes(&r, op->imm * width);
        } else if (op->op == TRANSCODE) {
            if (op->imm > 255 || !string(op->imm) || !op->a || !op->dst) return false;
            if (!op->text) return false;
        } else if (op->op == TEXT_FORMAT) {
            if (op->imm & FORMAT_BOUND_REQUEST) {
                op->imm &= ~FORMAT_BOUND_REQUEST;
                if ((op->imm >> 16) || op->target || op->reasons != (1u << E_MEMORY)) return false;
                op->scratch = UINT32_MAX;
                formats = true;
            }
            size_t n = op->imm & TEXT_PARTS, blocks = op->imm >> 16;
            if (!n || blocks > MAX_STACK / 16 || op->b || op->c) return false;
            op->text = (char *)take_bytes(&r, n);
            if (!op->text) return false;
            for (size_t j = 0; j < n; ++j) {
                Type type = unqualified((unsigned char)op->text[j]);
                if (type & LIST) {
                    type = element(type);
                    if (blocks && !formatted_width(type)) return false;
                }
                if (type != BOOL && !integer(type) && !floating(type) && !string(type)) return false;
            }
        } else if (op->op == INVOKE) {
            if (i->function->syntax->independent) return false;
            op->callee = callee(inc, &r, op->imm);
            if (!op->callee) return false;
            // The ownership of a managed result can depend on the
            // callee's table argument even when its result type and
            // signature are unchanged. The cached caller has discarded
            // source binding markers, so re-lower it whenever this
            // dependency was not restored transitively.
            if (owned_type(op->callee->result) &&
                (!op->callee->restored || !op->callee->reuse->stable_dependencies)) {
                for (int j = 0; j < op->callee->function->count; ++j)
                    if (table_type(op->callee->args[j])) return false;
            }
            if (stable && (!op->callee->restored || !op->callee->reuse->stable_dependencies)) {
                for (int j = 0; j < op->callee->function->count; ++j)
                    if (sequence(op->callee->args[j])) stable = false;
            }
            op->actual_access = read_access(&r, op->callee, i);
        }
        if (op->op != IF_REASON && op->op != IF_TAG) {
            int args = op->callee ? op->callee->arguments : 1;
            int dst = op->callee ? op->callee->results : 1;
            if (op->op == TEXT_JOIN || op->op == TEXT_FORMAT) {
                args = (int)(op->imm & TEXT_PARTS);
                if (!args || !op->a || !op->dst) return false;
                if (op->op == TEXT_JOIN && (op->imm > (TEXT_PARTS | GROW_TEXT | WIDE_TEXT) ||
                    op->b != (op->imm & GROW_TEXT ? op->dst : 0))) return false;
            }
            if (op->dst > slots - dst || op->a > slots - args ||
                (op->op == VIEW && op->b > slots - 2)) return false;
        }
        if (pc) ops[pc - 1].next = op;
    }
    for (size_t pc = 0; pc < count; ++pc) {
        if (labels[pc + 1] && ops[pc].op != LABEL) return false;
        if (ops[pc].op == LABEL && expand_loop(ops[pc].target) && !ops[pc].target->position) return false;
    }
    if (!stable) {
        if (arrays) return false;
        for (int j = 0; j < i->function->count; ++j)
            if (i->function->params[j].shape) return false;
    }
    Buffer imports = read_blob(&r);
    if (imports.size && imports.size != import_bytes(i->function->module)) return false;
    if (imports.size) i->import_uses = imports.data;
    size_t warnings = read_number(&r, MAX_TOKENS);
    if (r.invalid || warnings > r.left / 2) return false;
    for (size_t k = 0; k < warnings; ++k) {
        Token *name = read_token(&r, i->function);
        if (!name || name->kind != NAME) return false;
        local_notice(i, name, read_number(&r, 1));
    }
    Buffer registers = read_blob(&r);
    if (inc->querying && !query_restore_trace(i, &r, slots)) return false;
    if (!finished(&r)) return false;
    Type declared = i->result;
    i->first = ops;
    i->last = ops + count - 1;
    i->slots = slots;
    i->result = result;
    i->arguments = arguments;
    i->results = results;
    i->reason_mask = reasons;
    i->text_access = access;
    i->result_text_view = result_text_view;
    i->text_result_aliases = text_result_aliases;
    i->arrays = arrays;
    i->format_bounds = formats;
    i->has_scalar_slices = scalar_slices;
    if (!restore_leaf_layout(i, registers)) {
        i->result = declared;
        return false;
    }
    saved->restored_layout = registers.size != 0;
    saved->stable_dependencies = stable;
    i->compact_raw_known = true;
    i->compact_raw_safe = compact_raw_safe;
    i->restored = true;
    if (single_path) restore_paths(i);
    return true;
}

bool restore_checks(Program *p, Instance *i) {
    Incremental *inc = p->incremental;
    if (!inc || !inc->simple || !eligible(i)) return false;
    if (!same_digest(inc->previous, inc->scope) && !independent_body(i->function)) return false;
    Saved *entry = i->function->syntax->saved;
    if (!entry) return false;
    if (p->coverage) {
        Function *f = i->function;
        if (!f->start || !f->end) return false;
        for (Token *t = f->start; t < f->end; ++t)
            if (is(t, "match")) return false;
    }
    Reader r = reader(entry->instances);
    while (r.left && !r.invalid) {
        Buffer args = read_blob(&r);
        Reuse saved;
        saved.ir = read_blob(&r);
        saved.machine_key = get_digest(&r);
        saved.code = read_blob(&r);
        if (r.invalid || !matches(i, args)) continue;
        if (!decode_ir(inc, i, &saved, p->cpu)) return false;
        i->reuse = allocate(sizeof(Reuse));
        *i->reuse = saved;
        return true;
    }
    return false;
}

static size_t layout_proof_index(const Instruction *op, size_t capacity) {
    uintptr_t key = (uintptr_t)op;
    return ((key >> 4) ^ (key >> 17)) & (capacity - 1);
}

static LayoutDischarge *layout_proof(LayoutDischarge **table, size_t capacity, Instruction *op) {
    if (!capacity) return NULL;
    size_t j = layout_proof_index(op, capacity);
    while (table[j] && table[j]->instruction != op) j = (j + 1) & (capacity - 1);
    return table[j];
}

void save_checks(Program *p, Instance *i) {
    if (!p->incremental || !p->incremental->simple || !eligible(i) || !portable(i->result)) return;
    size_t count = 0;
    for (Instruction *op = i->first; op; op = op->next) {
        if ((op->op == IF_FALSE && op->requirement) || tag_arm(op) || op->op == STACK_ARGS ||
            op->op >= THREAD_START ||
            (op->op >= ENTER_SCOPE && op->op < ITER_BEGIN) ||
            op->dispatch || (op->op != INVOKE && op->receiver) || op->contract ||
            op->resource || !op->token || ++count > MAX_TOKENS) return;
        if (op->callee && (!eligible(op->callee) || !portable(op->callee->result))) return;
        if (vector_op(op) && !valid_vector(op, i->slots, p->cpu)) return;
        if (op->op == ARRAY_STORAGE && !valid_array(i, op, i->slots, i->arguments)) return;
    }
    // Preserve checked reasons independently of the storage ABI.
    // Native unique stores and edits discharged allocation failures
    // after flow; another caller may require the generic representation.
    size_t proofs = 0, capacity = 0;
    unsigned checked_reasons = i->reason_mask;
    for (LayoutDischarge *d = i->layout_discharges; d; d = d->next) {
        ++proofs;
        checked_reasons |= d->reasons & ~d->instruction->handled;
    }
    LayoutDischarge **table = NULL;
    if (proofs) {
        capacity = 2;
        while (capacity < 2 * proofs) capacity *= 2;
        table = allocate(capacity * sizeof(*table));
        for (LayoutDischarge *d = i->layout_discharges; d; d = d->next) {
            size_t j = layout_proof_index(d->instruction, capacity);
            while (table[j] && table[j]->instruction != d->instruction) j = (j + 1) & (capacity - 1);
            table[j] = d;
        }
    }
    Buffer b = {0};
    put_number(&b, i->result);
    put_number(&b, i->slots);
    put_number(&b, i->arguments);
    put_number(&b, i->results);
    put_number(&b, checked_reasons);
    put_number(&b, i->compact_raw_safe);
    write_access(&b, i, i->text_access);
    put_number(&b, i->result_text_view);
    put_number(&b, i->text_result_aliases);
    put_number(&b, count);
    for (Instruction *op = i->first; op; op = op->next) {
        put_number(&b, op->op | (op->encoding << 8) | (op->owned_text_elements << 11) |
                   (op->slice_plan << 12) | (op->cell_read_alias << 14) |
                   (op->owned_element_read << 15) | (op->tuple_stage << 16) |
                   (op->persistent_owner_copy << 17));
        if (!token_ref(&b, i->function, op->token)) return;
        put_number(&b, op->dst);
        put_number(&b, op->a);
        put_number(&b, op->b);
        put_number(&b, op->c);
        if (op->op == LABEL) {
            Label *l = op->target;
            // Counted loops affect native machine alignment even without
            // an explicit expansion directive. Preserve the flag when a
            // cached caller must be re-encoded after a callee ABI change.
            uint64_t value = l->alignment | l->detached | (l->resume << 1) |
                             ((uint64_t)l->counted << 56);
            if (l->unroll || l->peel)
                value |= ((uint64_t)l->unroll << 8) | ((uint64_t)l->first_slot << 24) |
                         ((uint64_t)l->past_slot << 40);
            if (l->peel) value |= UINT64_C(1) << 57;
            if (l->interleave) value |= UINT64_C(1) << 58;
            if (l->bounded_loop) value |= UINT64_C(1) << 59;
            put_number(&b, value);
            if (l->peel) put_number(&b, l->peel);
        } else if (pending_format(op)) put_number(&b, op->imm | FORMAT_BOUND_REQUEST);
        else put_number(&b, op->imm | ((uint64_t)op->form << 16));
        if (op->form == CONSTANT_DIVISOR) put_number(&b, op->divisor);
        if (op->op == IF_TRUE || op->op == IF_FALSE) put_number(&b, op->direction);
        LayoutDischarge *proof = layout_proof(table, capacity, op);
        unsigned reasons = op->reasons | (proof ? proof->reasons : 0);
        Label *target = op->target ? op->target : proof ? proof->target : NULL;
        put_number(&b, op->handled);
        put_number(&b, reasons);
        put_number(&b, op->required);
        if (op->op == INVOKE || (reasons & PANIC_MASK)) put_number(&b, op->discarded);
        put_number(&b, target ? target->position : 0);
        if (op->op == TEXT || op->op == TEXT16) {
            unsigned width = op->op == TEXT16 ? 2 : 1;
            if (op->imm > MAX_SOURCE / width) return;
            append(&b, op->text, op->imm * width);
        } else if (op->op == TEXT_FORMAT) {
            append(&b, op->text, op->imm & TEXT_PARTS);
        } else if (op->op == INVOKE) {
            Function *f = op->callee->function;
            put_number(&b, f->ordinal);
            append(&b, &f->syntax->signature, sizeof(Digest));
            save_arguments(&b, op->callee);
            write_access(&b, op->callee, op->actual_access);
        }
        if (b.size > (16u << 20)) return;
    }
    put_blob(&b, i->import_uses, i->import_uses ? import_bytes(i->function->module) : 0);
    size_t warnings = 0;
    for (LocalNotice *n = i->locals; n; n = n->next) ++warnings;
    put_number(&b, warnings);
    for (LocalNotice *n = i->locals; n; n = n->next) {
        if (!token_ref(&b, i->function, n->name)) return;
        put_number(&b, n->unchanged);
    }
    save_leaf_layout(i, &b);
    if (p->querying && !query_save_trace(i, &b)) return;
    i->reuse = allocate(sizeof(Reuse));
    i->reuse->ir = b;
}

static void instance_shape(Program *p, Instance *i) {
    Function *f = i->function;
    Hash h = module_path(f->module);
    hash_string(&h, f->receiver ? f->receiver->name->text : "");
    hash_string(&h, f->name->text);
    hash_bytes(&h, &f->syntax->signature, sizeof(Digest));
    hash_bytes(&h, &f->count, sizeof(f->count));
    for (int j = 0; j < f->count; ++j) {
        hash_string(&h, type_string(i->args[j]));
        if (pointer_type(i->args[j])) {
            bool indexed = (i->args[j] & INDEX_POINTER) != 0;
            hash_bytes(&h, &indexed, sizeof(indexed));
        }
        if (f->params[j].atomic) hash_bytes(&h, &f->params[j].atomic, sizeof(f->params[j].atomic));
    }
    if (i->sizes) hash_bytes(&h, i->sizes, f->scheme->count * sizeof(*i->sizes));
    if (i->borrow_layout) {
        hash_string(&h, "projected-fields");
        hash_bytes(&h, &i->borrow_layout->size, sizeof(i->borrow_layout->size));
        hash_bytes(&h, i->borrow_layout->bits, i->borrow_layout->size);
    }
    hash_string(&h, type_string(i->result));
    hash_string(&h, context_key(i));
    hash_bytes(&h, &i->profile, sizeof(i->profile));
    hash_bytes(&h, &i->reason_mask, sizeof(i->reason_mask));
    hash_bytes(&h, &i->packed_result, sizeof(i->packed_result));
    hash_bytes(&h, &i->compact_call, sizeof(i->compact_call));
    hash_bytes(&h, &i->typed_arguments, sizeof(i->typed_arguments));
    if (i->typed_plain_packet) hash_string(&h, "native-plain-word-packet");
    if (i->accounted_calls) hash_string(&h, "accounted-native-calls");
    if (i->static_stack) hash_string(&h, "closed-static-stack-unaccounted-native");
    if (i->typed_register_result) hash_string(&h, "typed-register-result-forward");
    if (i->typed_register_span_result) hash_string(&h, "typed-register-span-result");
    if (constant_span_leaf_plan(native_body(i), NULL)) hash_string(&h, "register-only-constant-span-leaf");
    if (i->native_frame_register_result) hash_string(&h, "native-frame-register-result");
    Instance *reason_body=native_body(i);
    for (int j = 1; j < reason_body->slots; ++j) if (reason_body->storage[j].raw_handle) {
        hash_string(&h, "native-linear-handle");
        hash_bytes(&h, &j, sizeof(j));
    }
    for (Instruction *op=reason_body->first;op;op=op->next)
        if (op->op == CATCH && op->dst && reason_body->storage[op->dst].text_home == TEXT_HOME_SPAN) {
            hash_string(&h,p->reason_span_mode == REASON_SPANS_NATIVE_HEADERS ? "native-diagnostic-header-reason-span" :
                           p->reason_span_mode == REASON_SPANS_HEADERS ? "native-static-header-reason-span" : "native-code-reason-span");
            hash_bytes(&h,&op->dst,sizeof(op->dst));
        }
    if (i->task_word_packet) hash_string(&h, "scalar-task-word-packet");
    if (i->thread_word_packet) hash_string(&h, "native-thread-word-packet");
    if (i->thread_borrow_relay) hash_string(&h, "native-thread-borrow-relay");
    if (i->parallel_word_packet) hash_string(&h, "native-parallel-word-packet");
    if (i->parallel_output_packet) hash_string(&h, "native-parallel-disjoint-output");
    if (native_thread_span_packet(i)) hash_string(&h, "native-thread-rest-span-launch");
    if (i->typed_register_arguments) hash_string(&h, "typed-register-arguments");
    if (i->typed_register_arguments) hash_bytes(&h, &i->typed_register_arguments, sizeof(i->typed_register_arguments));
    hash_bytes(&h, &i->typed_text_borrowed, sizeof(i->typed_text_borrowed));
    hash_bytes(&h, &i->typed_text_result, sizeof(i->typed_text_result));
    if (i->typed_text_unique_result) hash_string(&h, "unique-whole-text-result");
    hash_bytes(&h, &i->result_text_view, sizeof(i->result_text_view));
    hash_bytes(&h, &i->text_result_aliases, sizeof(i->text_result_aliases));
    hash_bytes(&h, &i->typed_text_arguments, sizeof(i->typed_text_arguments));
    hash_bytes(&h, &i->typed_text_spans, sizeof(i->typed_text_spans));
    hash_bytes(&h, &i->typed_list_arguments, sizeof(i->typed_list_arguments));
    hash_bytes(&h, &i->typed_list_take_arguments, sizeof(i->typed_list_take_arguments));
    if (i->typed_header_arguments || i->typed_row_arguments || i->outcome_header_result) {
        hash_string(&h,"native-collection-owner-packet");
        hash_bytes(&h,&i->typed_header_arguments,sizeof(i->typed_header_arguments));
        hash_bytes(&h,&i->typed_row_arguments,sizeof(i->typed_row_arguments));
        hash_bytes(&h,&i->outcome_header_result,sizeof(i->outcome_header_result));
    }
    if (p->has_native_managed_outcomes) {
        OutcomeRow row=i->outcome_result.count ? i->outcome_result : f->outcome_row;
        for (size_t k=0;k<row.count;++k) {
            Record *r=record(row.items[k].payload);
            if (!r || !r->outcome_text) continue;
            for (int j=0;j<r->slots;++j) {
                if (native_outcome_row_list(r->flat[j])) {
                    Record *item=record(element(r->flat[j]));
                    const RowLayout *layout=(const RowLayout *)item->outcome_row_layout;
                    if (layout) {
                        hash_string(&h,"native-outcome-row-layout");
                        hash_bytes(&h,&j,sizeof(j));
                        hash_field(&h,layout,row_layout_size(layout->count,layout->slots));
                    }
                } else if (nested_header_list_type(r->flat[j])) {
                    const RowLayout *layout=(const RowLayout *)native_outcome_nested_header_layout(r->type,j);
                    hash_string(&h,"native-nested-header-outcome-layout");
                    hash_bytes(&h,&j,sizeof(j));
                    hash_field(&h,layout,row_layout_size(layout->count,layout->slots));
                } else if (native_header_list_type(r->flat[j])) {
                    unsigned modes[]={(unsigned)j,native_outcome_text_mode(r->type,j),native_outcome_header_literal(r->type,j)};
                    hash_string(&h,"native-outcome-header-layout");
                    hash_bytes(&h,modes,sizeof(modes));
                }
            }
        }
    }
    if (i->typed_table_arguments) {
        hash_string(&h, "borrowed-native-table-arguments");
        hash_bytes(&h, &i->typed_table_arguments, sizeof(i->typed_table_arguments));
    }
    if (i->typed_fixed_arguments) {
        hash_string(&h, "fixed-pointer-arguments");
        hash_bytes(&h, &i->typed_fixed_arguments, sizeof(i->typed_fixed_arguments));
    }
    if (i->typed_table_result) {
        hash_string(&h, "unique-native-table-result");
        if (i->typed_table_result != TABLE_RESULT_SCALAR)
            hash_bytes(&h, &i->typed_table_result, sizeof(i->typed_table_result));
    }
    hash_bytes(&h, &i->typed_list_result, sizeof(i->typed_list_result));
    if (i->typed_list_borrowed_result) hash_string(&h, "native-list-borrow-result");
    hash_bytes(&h, &i->typed_piece_result, sizeof(i->typed_piece_result));
    if (i->immortal_text_arguments) {
        hash_string(&h,"immortal-text-arguments");
        hash_bytes(&h,&i->immortal_text_arguments,sizeof(i->immortal_text_arguments));
    }
    if (typed_product_result_mask(i)) {
        hash_string(&h, "native-static-product-result");
        hash_bytes(&h, &i->typed_product_text, sizeof(i->typed_product_text));
        if (i->typed_product_owned) {
            hash_string(&h, "unique-product-leaves");
            hash_bytes(&h, &i->typed_product_owned, sizeof(i->typed_product_owned));
        }
        if (i->typed_product_lists) {
            hash_string(&h, "unique-product-packed-lists");
            hash_bytes(&h, &i->typed_product_lists, sizeof(i->typed_product_lists));
        }
    }
    if (i->typed_list_unique_result) hash_string(&h, "unique-packed-list-result");
    if (i->typed_text_take_arguments) {
        hash_string(&h, "private-native-text-argument");
        hash_bytes(&h, &i->typed_text_take_arguments, sizeof(i->typed_text_take_arguments));
    }
    hash_bytes(&h, &i->compact_frame, sizeof(i->compact_frame));
    hash_bytes(&h, &i->call_stack_bytes, sizeof(i->call_stack_bytes));
    bool writes_receiver = i->receiver_result != UNKNOWN;
    hash_bytes(&h, &writes_receiver, sizeof(writes_receiver));
    hash_bytes(&h, &i->tail_slots, sizeof(i->tail_slots));
    if (i->tail_outcomes) {
        hash_string(&h, "native-sibling-outcome-packet");
        if (i->tail_text_cells) hash_bytes(&h, &i->tail_text_cells, sizeof(i->tail_text_cells));
        if (i->tail_collection_packet) {
            hash_string(&h,"native-tail-collection-exchange");
            hash_bytes(&h,&i->tail_list_cells,sizeof(i->tail_list_cells));
            hash_bytes(&h,&i->tail_borrow_text_arguments,sizeof(i->tail_borrow_text_arguments));
            hash_bytes(&h,&i->tail_take_list_arguments,sizeof(i->tail_take_list_arguments));
        }
        for (size_t j = 0; j < i->tail_outcomes->count; ++j) {
            OutcomeAlternative item = i->tail_outcomes->items[j];
            hash_bytes(&h, &item.family, sizeof(item.family));
            hash_string(&h, type_string(item.payload));
            Record *r = record(item.payload);
            if (r && r->module) hash_bytes(&h, &r->module->fingerprint, sizeof(r->module->fingerprint));
        }
    }
    if (i->cpu_outcome_packet) hash_string(&h, "native-cpu-outcome-arguments");
    if (i->dispatch_outcomes) {
        hash_string(&h, "native-dispatch-outcome-packet");
        for (size_t j = 0; j < i->dispatch_outcomes->count; ++j) {
            OutcomeAlternative item = i->dispatch_outcomes->items[j];
            hash_bytes(&h, &item.family, sizeof(item.family));
            if (item.payload) hash_string(&h, type_string(item.payload));
            else hash_bytes(&h, &item.builtin, sizeof(item.builtin));
            Record *r = record(item.payload);
            if (r && r->module) hash_bytes(&h, &r->module->fingerprint, sizeof(r->module->fingerprint));
        }
    }
    hash_bytes(&h, &i->effects, sizeof(i->effects));
    p->incremental->shapes[i->ordinal] = hash_end(&h);
}

static void instance_key(Program *p, Instance *i) {
    if (!i->reuse && !p->querying && !p->lean_model) return;
    const Digest *shapes = p->incremental->shapes;
    Hash h = hash_start();
    hash_bytes(&h, &shapes[i->ordinal], sizeof(Digest));
    hash_bytes(&h, &i->function->syntax->key, sizeof(Digest));
    hash_bytes(&h, &p->arch, sizeof(p->arch));
    hash_bytes(&h, &p->cpu, sizeof(p->cpu));
    hash_bytes(&h, &p->explicit_target, sizeof(p->explicit_target));
    hash_bytes(&h, &p->model, sizeof(p->model));
    hash_bytes(&h, &p->threaded, sizeof(p->threaded));
    hash_bytes(&h, &p->numa, sizeof(p->numa));
    hash_bytes(&h, &i->thread_entry, sizeof(i->thread_entry));
    if (i->thread_entry && p->native_thread_words) hash_string(&h, "native-thread-only-runtime");
    if (i->thread_entry && p->typed_thread_results) hash_string(&h, "typed-thread-result-transfer-runtime");
    hash_bytes(&h, &p->testing, sizeof(p->testing));
    hash_bytes(&h, &p->examples, sizeof(p->examples));
    hash_bytes(&h, &p->library, sizeof(p->library));
    hash_bytes(&h, &p->proof_budget, sizeof(p->proof_budget));
    hash_bytes(&h, &p->written_budget, sizeof(p->written_budget));
    if (i->immortal_header_list_slots) {
        hash_string(&h,"immortal-header-list-argument-packet");
        hash_bytes(&h,i->immortal_header_list_slots,(size_t)i->slots*sizeof(bool));
    }
    if (i->row_plan)
        for (int j=1;j<i->slots;++j) if (native_row_home(i->row_plan[j])) {
            const RowLayout *layout=native_row_layout(i->row_plan[j]);
            unsigned slot[]={(unsigned)j,i->row_plan[j].borrowed_list,i->row_plan[j].slice_home};
            hash_string(&h,"native-row-packet-layout");
            hash_bytes(&h,slot,sizeof(slot));
            hash_field(&h,layout,row_layout_size(layout->count,layout->slots));
        }
    if (i->outcome_header_slots)
        for (int j=1;j<i->slots;++j) if (i->outcome_header_slots[j]) {
            unsigned pattern[]={ (unsigned)j,i->outcome_header_slots[j] };
            hash_string(&h,"native-header-list-slot-mode");
            hash_bytes(&h,pattern,sizeof(pattern));
        }
    bool unlocated = i->function->syntax->independent && !i->lowered && !i->reason_mask &&
                     !i->thread_entry && !i->function->depth_limit && !p->library && !p->testing;
    unsigned index = 0;
    for (Instruction *op = i->first; op; op = op->next, ++index) {
        if (!op->native || op->reasons || op->inactive || op->target || op->callee) unlocated = false;
        if (op->native_empty_row_copy) {
            hash_string(&h,"native-empty-recursive-row-copy");
            hash_bytes(&h,&index,sizeof(index));
        }
        if (op->native_header_slice_source) {
            unsigned range[]={index,op->native_header_slice_source,op->native_header_slice_result};
            hash_string(&h,"native-header-snapshot-mode");
            hash_bytes(&h,range,sizeof(range));
        }
        if (op->row_slice_plan) {
            unsigned slice[] = {index, op->row_slice_plan, op->dst, op->a,op->native_outcome_row_slice};
            hash_string(&h, "native-row-slice");
            hash_bytes(&h, slice, sizeof(slice));
        }
        if (op->native_product_forward) {
            hash_string(&h, "forward-caller-product-packet");
            hash_bytes(&h, &index, sizeof(index));
        }
        if (op->native_lazy_fixed) {
            hash_string(&h, "native-lazy-fixed-array");
            hash_bytes(&h, &index, sizeof(index));
        }
        if (op->native_stream_owner) {
            hash_string(&h, "native-unique-stream-owner");
            hash_bytes(&h, &index, sizeof(index));
        }
        if (op->native_fixed_owner) {
            hash_string(&h, "native-unique-fixed-array");
            hash_bytes(&h, &index, sizeof(index));
        }
        if (op->outcome_local_loans) {
            hash_string(&h, "local-outcome-loans");
            hash_bytes(&h, &index, sizeof(index));
            hash_bytes(&h, &op->outcome_local_loans, sizeof(op->outcome_local_loans));
        }
        if (op->native_static_reason) {
            hash_string(&h, "native-static-reason-header");
            hash_bytes(&h, &index, sizeof(index));
        }
        if (op->native_join_deferred_move) {
            unsigned move[] = {index, op->dst, op->a};
            hash_string(&h, "deferred-join-native-loan-or-move");
            hash_bytes(&h, move, sizeof(move));
        }
        if (op->native_text_last_use) {
            unsigned move[] = {index, op->dst, op->a};
            hash_string(&h, "native-unique-text-last-use-move");
            hash_bytes(&h, move, sizeof(move));
        }
        if (op->native_owner_move) {
            unsigned move[] = {index, op->dst, op->a};
            hash_string(&h, op->op==VIEW ? "native-unique-range-move" : "native-unique-order-move");
            hash_bytes(&h, move, sizeof(move));
        }
        if (op->slice_plan || op->cell_read_alias || op->native_cell) {
            unsigned layout[] = {index, op->op, op->slice_plan, op->cell_read_alias, op->native_cell, op->cell_type, op->scratch, op->cell_extent};
            hash_bytes(&h, layout, sizeof(layout));
            if (op->op == POINTER_EQUAL && op->native_cell && (op->imm >> 31))
                hash_bytes(&h, &op->divisor, sizeof(op->divisor));
        }
        if (op->op == TEXT_FORMAT) {
            uint64_t placement[] = {index, op->op, op->imm, op->scratch};
            hash_bytes(&h, placement, sizeof(placement));
        }
        if (op->op == STACK_ARGS || op->op == ARRAY_STORAGE) {
            uint64_t shape[] = {index, op->op, op->imm, op->spreads};
            hash_bytes(&h, shape, sizeof(shape));
            if (op->contract) hash_field(&h, op->pack_layout, row_metadata(op));
        }
        if (op->op == ROW_NEW) {
            hash_bytes(&h, &index, sizeof(index));
            hash_bytes(&h, &op->op, sizeof(op->op));
            hash_field(&h, op->text, row_metadata(op));
        }
        if ((op->op == NODE_NEW || op->op == POOL_NEW) && op->node_layout) {
            hash_bytes(&h, &index, sizeof(index));
            hash_bytes(&h, &op->op, sizeof(op->op));
            hash_field(&h, op->node_layout, node_layout_bytes(op->node_layout->count));
        }
        if (op->op == SCHED_OPEN || op->op == SCHED_CLOSE) hash_string(&h, "scheduler-duty-packet");
        if (op->op == SAVE_DUTIES || op->op == UNWIND_DUTIES) hash_string(&h, "native-duty-checkpoint");
        if (op->op == GROUP_ENTER || op->op == GROUP_ADD || op->op == GROUP_EXIT) hash_string(&h, "native-thread-group-handle");
        if (empty_duty_pair(op)) hash_string(&h, "empty-duty-pair");
        if (op->op == THREAD_START || op->op == THREAD_JOIN || (op->op == ACQUIRE && op->resource->record->worker))
            hash_string(&h, "native-thread-runtime-handle");
        if (p->task_word_packets && (op->op == SCHED_OPEN || op->op == SCHED_CLOSE ||
                                    op->op == TASK_SPAWN || op->op == TASK_AWAIT))
            hash_string(&h, p->task_word_packets == TASK_RUNTIME_WORD_TYPED_DROPS ? "native-only-typed-result-drop-task-runtime" :
                            p->task_word_packets == TASK_RUNTIME_TYPED_DROPS ? "typed-result-drop-task-runtime" :
                            p->task_word_packets == TASK_RUNTIME_OWNED_TEXT ? "native-unique-text-task-runtime" :
                            p->task_word_packets == TASK_RUNTIME_PRODUCT_CODES ? "native-product-code-task-runtime" :
                            p->task_word_packets == TASK_RUNTIME_PRODUCT_HEADERS ? "native-product-header-task-runtime" :
                            p->task_word_packets == TASK_RUNTIME_PRODUCT ? "native-product-task-runtime" :
                            p->task_word_packets == TASK_RUNTIME_CODES ? "code-only-task-runtime" :
                            p->task_word_packets == TASK_RUNTIME_HEADERS ? "header-only-task-runtime" :
                            p->task_word_packets == TASK_RUNTIME_WORDS ? "word-header-task-runtime" :
                            p->task_word_packets == TASK_RUNTIME_WORD_VALUES ? "word-values-task-runtime" :
                            p->task_word_packets == TASK_RUNTIME_MIXED_VALUES ? "mixed-values-task-runtime" :
                            "mixed-header-task-runtime");
        if (op->op == TASK_SPAWN && op->callee->task_word_packet && op->callee->task_reason_values)
            hash_string(&h, "task-custom-reason-values");
        if (op->op == TASK_SPAWN && op->callee->task_word_packet && op->callee->task_reason_owned)
            hash_string(&h, "task-owned-reason-state");
        size_t count = target_count(op);
        if (op->proven_sum_count) {
            hash_string(&h, "proven-small-sum-extent");
            hash_bytes(&h, &index, sizeof(index));
            hash_bytes(&h, &op->proven_sum_count, sizeof(op->proven_sum_count));
        }
        if (!count && !op->discharged && !op->narrow) continue;
        if (op->op == THREAD_START || op->op == PAR_FOR)
            hash_bytes(&h, &op->callee->stack_bound, sizeof(op->callee->stack_bound));
        if (op->op == THREAD_START && native_thread_span_packet(op->callee))
            hash_string(&h, p->typed_thread_results ? "native-typed-thread-span-launch" : "native-thread-span-launch");
        if (op->parallel_owner_slot) hash_bytes(&h, &op->parallel_owner_slot, sizeof(op->parallel_owner_slot));
        if (op->op == PAR_FOR && op->callee->parallel_word_packet)
            hash_string(&h, op->callee->parallel_output_packet ? "native-parallel-output-call" : "native-parallel-word-call");
        hash_bytes(&h, &index, sizeof(index));
        hash_bytes(&h, &op->op, sizeof(op->op));
        hash_bytes(&h, &op->discharged, sizeof(op->discharged));
        bool narrow = op->narrow;
        hash_bytes(&h, &narrow, sizeof(narrow));
        hash_bytes(&h, &count, sizeof(count));
        for (size_t n = 0; n < count; ++n)
            hash_bytes(&h, &shapes[target_at(op, n)->ordinal], sizeof(Digest));
    }
    if (i->lowered) {
        const uint16_t *pins = i->lowered->body.pin_slots;
        if (pins) hash_bytes(&h, pins, PIN_COUNT * sizeof(*pins));
        for (InlineUse *use = i->lowered->calls; use; use = use->next) {
            Instance *child = use->callee;
            hash_bytes(&h, &shapes[child->ordinal], sizeof(Digest));
            hash_bytes(&h, &child->function->syntax->key, sizeof(Digest));
        }
        for (Instruction *op = i->lowered->body.first; op; op = op->next) {
            uint64_t identity[] = {
                op->op | ((uint64_t)op->profile << 8) | ((uint64_t)op->narrow << 16) |
                ((uint64_t)op->pins << 17) | ((uint64_t)op->form << 33) | ((uint64_t)op->encoding << 41) |
                ((uint64_t)op->tail << 44) | ((uint64_t)op->split_result << 46) |
                ((uint64_t)op->fixed_condition << 47) | ((uint64_t)op->owned_text_elements << 48) |
                ((uint64_t)op->slice_plan << 49) | ((uint64_t)op->cell_read_alias << 51) |
                ((uint64_t)op->native_cell << 52) | ((uint64_t)op->cell_type << 53) |
                ((uint64_t)op->owned_element_read << 61) | ((uint64_t)op->tuple_stage << 62) |
                ((uint64_t)op->persistent_owner_copy << 63),
                op->imm, op->discharged, op->target ? op->target->position : 0,
                (uint64_t)op->dst | ((uint64_t)op->a << 16) | ((uint64_t)op->b << 32) | ((uint64_t)op->c << 48)
            };
            hash_bytes(&h, identity, sizeof(identity));
            if (op->native_stream_owner) hash_string(&h, "native-unique-stream-owner");
            if (op->proven_sum_count) {
                hash_string(&h, "proven-small-sum-extent");
                hash_bytes(&h, &op->proven_sum_count, sizeof(op->proven_sum_count));
            }
            if (op->native_cell) {
                hash_bytes(&h, &op->scratch, sizeof(op->scratch));
                hash_bytes(&h, &op->cell_extent, sizeof(op->cell_extent));
                if (op->op == POINTER_EQUAL && (op->imm >> 31))
                    hash_bytes(&h, &op->divisor, sizeof(op->divisor));
            }
            if (op->op == ACQUIRE && op->resource->cleanup)
                hash_bytes(&h, &shapes[op->resource->cleanup->ordinal], sizeof(Digest));
            if (op->op == ITER_LOAD || op->op == ITER_NEXT)
                hash_bytes(&h, &op->cursor_bytes, sizeof(op->cursor_bytes));
            if (op->form == CONSTANT_DIVISOR) hash_bytes(&h, &op->divisor, sizeof(op->divisor));
            if (op->op == STACK_ARGS || op->op == ARRAY_STORAGE) {
                hash_bytes(&h, &op->spreads, sizeof(op->spreads));
                if (op->contract) hash_field(&h, op->pack_layout, row_metadata(op));
            }
            if (op->op == TEXT || op->op == TEXT16)
                hash_bytes(&h, op->text, op->imm * (op->op == TEXT16 ? 2 : 1));
            if (op->op == TEXT_FORMAT) hash_bytes(&h, op->text, op->imm & TEXT_PARTS);
            if (op->op == ROW_NEW) hash_field(&h, op->text, row_metadata(op));
            if ((op->op == NODE_NEW || op->op == POOL_NEW) && op->node_layout)
                hash_field(&h, op->node_layout, node_layout_bytes(op->node_layout->count));
            for (size_t n = 0; n < target_count(op); ++n)
                hash_bytes(&h, &shapes[target_at(op, n)->ordinal], sizeof(Digest));
        }
    }
    i->key = hash_end(&h);
    if (!i->reuse) return;
    if (unlocated) {
        if (!same_digest(i->key, i->reuse->machine_key)) i->reuse->code = (Buffer){0};
        i->reuse->machine_key = i->key;
        return;
    }
    h = hash_start();
    hash_bytes(&h, &i->key, sizeof(Digest));
    hash_bytes(&h, &i->function->name->line, sizeof(unsigned));
    Instance *body = native_body(i);
    for (Instruction *op = body->first; op; op = op->next) {
        if (op->token) hash_bytes(&h, &op->token->line, sizeof(unsigned));
        hash_bytes(&h, &op->reasons, sizeof(op->reasons));
        hash_bytes(&h, &op->inactive, sizeof(op->inactive));
        if (op->op == INVOKE && op->dst && body->storage[op->dst].inherited_layout) {
            bool packed = body->storage[op->dst].packed;
            hash_bytes(&h, &packed, sizeof(packed));
        }
    }
    Digest key = hash_end(&h);
    if (!same_digest(key, i->reuse->machine_key)) i->reuse->code = (Buffer){0};
    i->reuse->machine_key = key;
}

void instance_keys(Program *p) {
    if (!p->incremental) return;
    bool needed = p->querying || p->lean_model;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->function->syntax) identify(p, i->function);
        if (i->restored) ++p->checked_hits;
        if (i->reuse) needed = true;
    }
    if (!needed) return;
    p->incremental->shapes = allocate((size_t)p->instance_count * sizeof(Digest));
    parallel(p, instance_shape);
    parallel(p, instance_key);
}

static size_t blob_size(size_t bytes) {
    size_t total = bytes + 1;
    while (bytes >= 128) {
        bytes >>= 7;
        ++total;
    }
    return total;
}

static size_t encoded_size(Function *f) {
    size_t records = 0;
    size_t types = (size_t)f->count * sizeof(Type);
    for (Instance *i = f->specializations; i; i = i->sibling) {
        Reuse *r = i->reuse;
        if (r) records += blob_size(types + dimension_bytes(i)) + sizeof(Digest) +
                          blob_size(r->ir.size) + blob_size(r->code.size);
        if (records > STAGE_LIMIT) return records;
    }
    f->syntax->records_size = records;
    return sizeof(Digest) + blob_size(f->syntax->tree.size) + blob_size(records);
}

static void write_entries(Buffer *b, Function **functions, unsigned count) {
    for (unsigned n = 0; n < count; ++n) {
        Function *f = functions[n];
        Buffer tree = f->syntax->tree;
        append(b, &f->syntax->key, sizeof(Digest));
        put_blob(b, tree.data, tree.size);
        put_number(b, f->syntax->records_size);
        for (Instance *i = f->specializations; i; i = i->sibling) {
            Reuse *r = i->reuse;
            if (!r) continue;
            save_arguments(b, i);
            put_blob(b, r->ir.data, r->ir.size);
            append(b, &r->machine_key, sizeof(Digest));
            put_blob(b, r->code.data, r->code.size);
        }
    }
}

static void prepare_part(Program *p, unsigned n) {
    Incremental *inc = p->incremental;
    CachePart *out = inc->pending + n;
    size_t size = out->data.capacity;
    Buffer b = {.data = allocate(size), .capacity = size};
    write_entries(&b, inc->functions + n * PART_FUNCTIONS, part_size(inc->count, n));
    if (n < part_count(inc->prior_count)) {
        CachePart *old = inc->loaded + n;
        if (old->data.size == b.size && !memcmp(old->data.data, b.data, b.size)) {
            *out = *old;
            return;
        }
    }
    cache_prepare_part(p, out, stage_key(p, n), b);
}

void finish_incremental(Program *p) {
    Incremental *inc = p->incremental;
    if (!p->cache || !inc || inc->count > MAX_INSTANCES) return;
    unsigned parts = part_count(inc->count);
    bool split = parts >= 4 && cache_local(p);
    if (split) inc->pending = allocate((parts + 1) * sizeof(CachePart));
    size_t total = 0;
    for (unsigned n = 0; n < inc->count; ++n) {
        size_t size = encoded_size(inc->functions[n]);
        total += size;
        if (total > STAGE_LIMIT) return;
        if (split) inc->pending[n / PART_FUNCTIONS].data.capacity += size;
    }
    size_t capacity = sizeof(Digest) + 10 + (split ? parts * (sizeof(Digest) + 10) : total);
    Buffer b = {.data = allocate(capacity), .capacity = capacity};
    append(&b, &inc->scope, sizeof(Digest));
    put_number(&b, 2 * inc->count + split);
    Digest root = cache_key(p, "stages");
    if (!split) {
        write_entries(&b, inc->functions, inc->count);
        cache_store(p, root, b);
        return;
    }
    parallel_indices(p, parts, prepare_part);
    for (unsigned j = 0; j < parts; ++j) {
        CachePart *part = inc->pending + j;
        put_number(&b, part->data.size);
        append(&b, &part->signature, sizeof(Digest));
    }
    cache_prepare_part(p, inc->pending + parts, root, b);
    cache_publish_parts(p, inc->pending, parts + 1);
}
