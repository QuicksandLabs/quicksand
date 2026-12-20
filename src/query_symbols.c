#include "query_facts.h"
#include "sim_settings.h"
#include "members.h"
#include "notebook.h"
#include "work.h"
#include <stdlib.h>

static QLocation location(QFile *file, Token *site, unsigned start, unsigned end) {
    return (QLocation){file, site->line, site->column, format("%s@%u-%u", file->path, start, end)};
}

QLocation q_location(QFacts *facts, Token *token) {
    for (unsigned i = 0; i < facts->file_count; ++i) {
        QFile *file = facts->files + i;
        if (token->source == &file->module->source)
            return location(file, token, token->start, token->end);
    }
    fatal("query fact has no source file");
}

unsigned q_token_index(const Tokens *tokens, const Token *site) {
    unsigned lo = 0, hi = (unsigned)tokens->count;
    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        if (tokens->data[mid].start < site->start) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

QLocation q_call_location(QFacts *facts, Token *token) {
    QLocation where = q_location(facts, token);
    if (!is(token, "(") && !is(token, ".")) return where;
    Tokens tokens = where.file->module->tokens;
    unsigned i = q_token_index(&tokens, token);
    if (i == 0 || i >= tokens.count || tokens.data[i].start != token->start) return where;
    if (is(token, ".")) ++i;
    else --i;
    if (i >= tokens.count || tokens.data[i].kind != NAME) return where;
    Token *site = tokens.data + i;
    return location(where.file, site, site->start, site->end);
}

static void bounds_of(QFile *file, Node *node, Token **first, unsigned *end, unsigned depth) {
    if (!node || node->token->source != &file->module->source) return;
    if (depth > MAX_DEPTH * 4) fatal("query expression nesting too deep");
    Token *t = node->token;
    if (t->start < (*first)->start) *first = t;
    if (t->end > *end) *end = t->end;
    if (node->name && node->name->end > *end) *end = node->name->end;
    if (node->kind == METHOD || node->kind == CALL || node->kind == ARRAY || node->kind == INDEX ||
        node->kind == TABLE_LITERAL ||
        node->kind == SLICE || node->kind == MEASURE || node->kind == BLOCK ||
        node->kind == COMPREHENSION || node->kind == TUPLE) {
        Tokens tokens = file->module->tokens;
        unsigned i = q_token_index(&tokens, node->kind == METHOD ? node->name : t);
        if (node->kind == METHOD || node->kind == MEASURE) ++i;
        if (i < tokens.count && file->close[i] > *end) *end = file->close[i];
    }
    Node *children[] = {node->a, node->b, node->c, node->d, node->bound, node->invariants};
    for (unsigned i = 0; i < sizeof(children) / sizeof(*children); ++i)
        for (Node *child = children[i]; child; child = child->next)
            bounds_of(file, child, first, end, depth + 1);
}

void q_expression_bounds(QFile *file, Node *node, Token **first, unsigned *end) {
    *first = node->token;
    *end = (*first)->end;
    bounds_of(file, node, first, end, 0);
}

QLocation q_expression_span(QFacts *facts, Node *node) {
    Token *first;
    unsigned end;
    QFile *file = q_location(facts, node->token).file;
    q_expression_bounds(file, node, &first, &end);
    return location(file, first, first->start, end);
}

static QLocation function_span(const QFunction *info) {
    Function *f = info->function;
    if (f->implicit && f->body && f->body->a) {
        Node *first_node = f->body->a, *last_node = first_node;
        while (last_node->next) last_node = last_node->next;
        Token *first = first_node->token;
        unsigned end = first->end;
        bounds_of(info->file, first_node, &first, &end, 0);
        if (last_node != first_node) bounds_of(info->file, last_node, &first, &end, 0);
        Tokens tokens = info->file->module->tokens;
        unsigned i = q_token_index(&tokens, first);
        while (i && i < tokens.count && !tokens.data[i].newline &&
               !is(&tokens.data[i - 1], ";") && !is(&tokens.data[i - 1], "}"))
            first = tokens.data + --i;
        return location(info->file, first, first->start, end);
    }
    if (!f->start || !f->end || f->start == f->end)
        return location(info->file, f->name, f->name->start, f->name->end);
    return location(info->file, f->name, f->start->start, f->end[-1].end);
}

static void delimiters(QFile *file) {
    Tokens tokens = file->module->tokens;
    unsigned *pairs = allocate(tokens.count * sizeof(unsigned));
    unsigned head = UINT32_MAX;
    for (unsigned i = 0; i < tokens.count; ++i) {
        Token *t = tokens.data + i;
        if (is(t, "(") || is(t, "{") || is(t, "[")) {
            pairs[i] = head;
            head = i;
        } else if (head != UINT32_MAX && (is(t, ")") || is(t, "}") || is(t, "]"))) {
            unsigned previous = pairs[head];
            pairs[head] = t->end;
            head = previous;
        }
    }
    file->close = pairs;
}

static int compare_files(const void *x, const void *y) {
    return strcmp(((const QFile *)x)->path, ((const QFile *)y)->path);
}

static QFunction **function_slot(QFacts *facts, Function *f) {
    unsigned mask = facts->capacity - 1;
    unsigned i = (unsigned)(((uintptr_t)f >> 4) * 2654435761u) & mask;
    while (facts->slots[i] && facts->slots[i]->function != f) i = (i + 1) & mask;
    return facts->slots + i;
}

QFunction *q_find_function(QFacts *facts, Function *f) {
    QFunction *info = *function_slot(facts, f);
    if (!info) fatal("unresolved query symbol '%s'", f->name->text);
    return info;
}

static void source_types(QFacts *facts, QFile *file) {
    for (Record *r = file->module->records; r; r = r->next) {
        Tokens *tokens = &file->module->tokens;
        unsigned pos = q_token_index(tokens, r->name);
        const char *kind = r->tag_type ? "union" : pos && pos < tokens->count ? tokens->data[pos - 1].text : "struct";
        QLocation where = q_location(facts, r->name);
        const char *symbol = format("%s::%s", file->path, r->name->text);
        QList *fields = q_array((unsigned)r->count);
        for (int i = 0; i < r->count; ++i)
            fields->items[i] = q_text(r->fields[i].name ? r->fields[i].name->text : "");
        Q_ROW(&facts->index->tables[QT_TYPES], q_text(r->name->text), q_text(kind), q_list(fields),
              q_text(r->base ? r->base->name->text : NULL), q_text(symbol), q_int((int64_t)r->bytes),
              q_int((int64_t)r->alignment), Q_AT(where));
    }
}

static int source_position(const void *left, const void *right) {
    const QFunction *a = *(QFunction *const *)left, *b = *(QFunction *const *)right;
    int file = strcmp(a->file->path, b->file->path);
    if (file) return file;
    unsigned x = a->function->start->start, y = b->function->start->start;
    return (x > y) - (x < y);
}

static void generated_functions(QFacts *facts, Program *program) {
    QFunction **generated = allocate((size_t)program->instance_count * sizeof(QFunction *));
    unsigned count = 0;
    for (Instance *i = program->instances; i; i = i->next) {
        Function *f = i->function;
        QFunction **slot = function_slot(facts, f);
        if (*slot) continue;
        if (!f->start || !f->end || count == (unsigned)program->instance_count)
            fatal("missing origin for generated function");
        QFunction *info = facts->functions + facts->count++;
        *slot = generated[count++] = info;
        info->function = f;
        info->name = f->name->text;
        info->file = q_location(facts, f->name).file;
        info->where = function_span(info);
        info->generated = true;
    }
    qsort(generated, count, sizeof(QFunction *), source_position);
    unsigned ordinal = 0;
    for (unsigned i = 0; i < count; ++i) {
        QFunction *info = generated[i];
        if (!i || info->file != generated[i - 1]->file) ordinal = 0;
        Function *f = info->function;
        const char *role = f->parallel ? "parallel" : f->transaction ? "transaction" :
                           is(f->start, "mock") ? "mock" : "provider";
        info->symbol = format("%s::%s:%s#%u", info->file->path, role, info->name, ++ordinal);
    }
}

void q_collect_files(QFacts *facts, Program *p) {
    const char *root = p->work_root ? p->work_root : work_default(p->root->source.path);
    size_t prefix = strlen(root) + (root[1] != 0);
    facts->files = allocate((size_t)p->module_count * sizeof(QFile));
    for (Module *m = p->modules; m; m = m->next) {
        QFile *file = facts->files + facts->file_count++;
        file->module = m;
        file->path = work_inside(root, m->source.path) ? m->source.path + prefix : m->source.path;
        file->hash = digest_hex(p->cache || p->querying ? m->fingerprint : digest(m->source.bytes, m->source.length));
        for (Function *f = m->functions; f; f = f->next) ++facts->count;
    }
    qsort(facts->files, facts->file_count, sizeof(QFile), compare_files);
    unsigned total = facts->count + (unsigned)p->instance_count;
    for (facts->capacity = 16; facts->capacity < total * 2; facts->capacity *= 2) {}
    facts->slots = allocate(facts->capacity * sizeof(QFunction *));
    facts->functions = allocate(total * sizeof(QFunction));
    unsigned next = 0;
    for (unsigned i = 0; i < facts->file_count; ++i) {
        QFile *file = facts->files + i;
        Source *src = &file->module->source;
        delimiters(file);
        unsigned lines = src->length && src->bytes[src->length - 1] != '\n';
        for (size_t j = 0; j < src->length; ++j) lines += src->bytes[j] == '\n';
        QLocation where = {file, 1, 1, format("%s@0-%zu", file->path, src->length)};
        Q_ROW(&facts->index->tables[QT_FILES], q_text(file->path), q_int(lines),
              q_int((int64_t)src->length), Q_AT(where));
        Q_ROW(&facts->index->tables[QT_SOURCES], q_text(file->path), q_text(src->bytes), q_text(src->path));
        for (unsigned j = 0; src->book && j < src->book->count; ++j) {
            NotebookCell *cell = src->book->cells + j;
            unsigned n = cell->end - cell->start;
            const char *span = format("%s@%u-%u", file->path, cell->start, cell->end);
            QLocation pos = {file, cell->line, 1, span};
            Q_ROW(&facts->index->tables[QT_CELLS], q_text(cell->name), q_int(j + 1), q_int(cell->lines), q_int(n),
                  q_text(digest_hex(digest(src->bytes + cell->start, n))), Q_AT(pos));
        }
        source_types(facts, file);
        for (Function *f = file->module->functions; f; f = f->next) {
            QFunction *info = facts->functions + next++;
            info->function = f;
            info->name = f->name->text;
            info->file = file;
            info->where = function_span(info);
            const char *scope = f->receiver ? format("%s.", f->receiver->name->text) :
                                f->example ? "example:" : sim_block(f) ? "sim:" : f->test ? "test:" : "";
            info->symbol = format("%s::%s%s%s", file->path, scope, info->name, member_suffix(f));
            *function_slot(facts, f) = info;
        }
    }
    generated_functions(facts, p);
}
