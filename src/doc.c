#include "doc.h"
#include "members.h"
#include "query_data.h"
#include "type_labels.h"
#include <stdlib.h>

typedef struct Example {
    Function *function;
    struct Example *next;
} Example;

typedef struct {
    Token *first, *end, *name, *owner;
    Function *function;
    Example *examples, *last;
} Declaration;

struct Documentation {
    Declaration *items;
    size_t count, capacity;
};

void doc_declaration(struct Documentation *docs, Token *first, Token *end, Token *name,
                     Token *owner, Function *function) {
    if (private_name(name) || (owner && private_name(owner))) return;
    if (function && function->example) {
        if (!docs->count || docs->items[docs->count - 1].name != name)
            error(first, "example has no matching declaration");
        Declaration *item = docs->items + docs->count - 1;
        Example *example = allocate(sizeof(Example));
        example->function = function;
        if (item->last) item->last->next = example;
        else item->examples = example;
        item->last = example;
        return;
    }
    if (function) end = function->body->token;
    else if (!owner && !is(first, "type")) {
        for (Token *t = first; t < end; ++t) {
            if (is(t, "{")) {
                end = t;
                break;
            }
        }
    }
    while (end > first && is(end - 1, ";")) --end;
    if (end <= first) error(first, "empty declaration");
    if (docs->count == docs->capacity) {
        size_t old = docs->capacity * sizeof(Declaration);
        docs->capacity = docs->capacity ? docs->capacity * 2 : 32;
        docs->items = resize_array(docs->items, old, old, docs->capacity * sizeof(Declaration));
    }
    docs->items[docs->count++] = (Declaration){.first = first, .end = end, .name = name,
                                                .owner = owner, .function = function};
}

void html_text(Buffer *out, const char *bytes, size_t length) {
    size_t start = 0;
    for (size_t i = 0; i < length; ++i) {
        const char *replacement;
        switch (bytes[i]) {
            case '&': replacement = "&amp;"; break;
            case '<': replacement = "&lt;"; break;
            case '>': replacement = "&gt;"; break;
            case '"': replacement = "&quot;"; break;
            case '\'': replacement = "&#39;"; break;
            default: continue;
        }
        append(out, bytes + start, i - start);
        q_write(out, replacement);
        start = i + 1;
    }
    append(out, bytes + start, length - start);
}

static void text(Buffer *out, const char *s) {
    html_text(out, s, strlen(s));
}

static void code(Buffer *out, Token *first, Token *end) {
    q_write(out, "<pre><code>");
    html_text(out, first->source->bytes + first->start, end[-1].end - first->start);
    q_write(out, "</code></pre>\n");
}

static size_t skip_blanks(const char *bytes, size_t n) {
    while (bytes[n] == ' ' || bytes[n] == '\t') ++n;
    return n;
}

static void description(Buffer *out, Token *first) {
    const char *bytes = first->source->bytes;
    size_t stop = first->start;
    while (stop && (bytes[stop - 1] == ' ' || bytes[stop - 1] == '\t')) --stop;
    if (!stop || bytes[stop - 1] != '\n') return;
    size_t start = stop;
    while (start) {
        size_t line = start - 1;
        while (line && bytes[line - 1] != '\n') --line;
        size_t pos = skip_blanks(bytes, line);
        if (start - pos < 4 || memcmp(bytes + pos, "///", 3)) break;
        start = line;
    }
    if (start == stop) return;
    q_write(out, "<pre>");
    while (start < stop) {
        size_t pos = skip_blanks(bytes, start) + 3;
        if (bytes[pos] == ' ') ++pos;
        size_t end = pos;
        while (end < stop && bytes[end] != '\n') ++end;
        start = end + 1;
        if (end > pos && bytes[end - 1] == '\r') --end;
        html_text(out, bytes + pos, end - pos);
        if (start < stop) append(out, "\n", 1);
    }
    q_write(out, "</pre>\n");
}

static void alternatives(Buffer *out, const char *tag, unsigned mask) {
    q_write(out, tag);
    if (!mask) return;
    append(out, "(", 1);
    bool first = true;
    for (unsigned j = P_OVERFLOW; j < R_COUNT; ++j) {
        if (!(mask & (1u << j))) continue;
        if (!first) q_write(out, " | ");
        first = false;
        q_write(out, reason_name(j));
    }
    append(out, ")", 1);
}

static const char *signature(Instance *i) {
    Function *f = i->function;
    Buffer out = {0};
    if (instance_method(f)) {
        q_write(&out, f->receiver->name->text);
        append(&out, ".", 1);
    }
    q_write(&out, f->name->text);
    append(&out, "(", 1);
    int start = instance_method(f);
    for (int j = start; j < f->count; ++j) {
        if (j > start) q_write(&out, ", ");
        if (f->params[j].copy) q_write(&out, "copy ");
        q_write(&out, parameter_label(f, i, j, true));
    }
    q_write(&out, ") -> ");
    q_write(&out, access_type(i->result, f->result_access));
    if (i->outcomes & NONE) q_write(&out, " none");
    if (i->outcomes & ERROR) alternatives(&out, " err", i->reason_mask & ERROR_MASK);
    if (i->outcomes & PANIC) alternatives(&out, " panic", i->reason_mask & PANIC_MASK);
    q_write(&out, pointer_summary(f, i));
    return q_finish(&out);
}

static int by_signature(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void signatures(Buffer *out, Function *f) {
    if (!f->specializations) {
        q_write(out, "<p>No concrete signature inferred.</p>\n");
        return;
    }
    size_t n = 0;
    for (Instance *i = f->specializations; i; i = i->sibling) ++n;
    const char **types = allocate(n * sizeof(*types));
    n = 0;
    for (Instance *i = f->specializations; i; i = i->sibling) types[n++] = signature(i);
    if (n > 1) qsort(types, n, sizeof(*types), by_signature);
    q_write(out, "<p>Inferred signatures</p>\n<pre><code>");
    for (size_t j = 0; j < n; ++j) {
        if (j && !strcmp(types[j - 1], types[j])) continue;
        if (j) append(out, "\n", 1);
        text(out, types[j]);
    }
    q_write(out, "</code></pre>\n");
}

static void declaration(Buffer *out, Declaration *item) {
    q_write(out, format("<section id=\"d%u\"><h2>", item->first->start));
    if (item->owner && !(item->function && is_constructor(item->function))) {
        text(out, item->owner->text);
        append(out, ".", 1);
    }
    text(out, item->name->text);
    q_write(out, "</h2>\n");
    description(out, item->first);
    code(out, item->first, item->end);
    if (item->function) signatures(out, item->function);
    for (Example *e = item->examples; e; e = e->next) {
        Function *f = e->function;
        q_write(out, "<h3>");
        text(out, f->name->text);
        q_write(out, "</h3>\n");
        description(out, f->start);
        code(out, f->start, f->end);
    }
    q_write(out, "</section>\n");
}

static int by_location(const void *a, const void *b) {
    const Declaration *x = a, *y = b;
    int path = strcmp(x->first->source->path, y->first->source->path);
    if (path) return path;
    return (x->first->start > y->first->start) - (x->first->start < y->first->start);
}

static int by_path(const void *a, const void *b) {
    return strcmp((*(Module *const *)a)->source.path, (*(Module *const *)b)->source.path);
}

static void header(Buffer *out, const char *title) {
    q_write(out, "<!doctype html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">"
                 "<meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none'; base-uri 'none'\">"
                 "<title>");
    text(out, title);
    q_write(out, "</title></head><body><main>\n<h1>");
    text(out, title);
    q_write(out, "</h1>\n");
}

void document_program(Program *p, char *path, const char *output) {
    struct Documentation *docs = allocate(sizeof(*docs));
    p->documentation = docs;
    p->no_cache = true;
    p->root = parse(p, path, NULL);
    analyze(p);
    if (docs->count > 1) qsort(docs->items, docs->count, sizeof(Declaration), by_location);
    Module **modules = allocate((size_t)p->module_count * sizeof(*modules));
    size_t count = 0;
    for (Module *m = p->modules; m; m = m->next) modules[count++] = m;
    qsort(modules, count, sizeof(*modules), by_path);
    const char *root = p->root->source.path;
    size_t prefix = (size_t)(strrchr(root, '/') + 1 - root);
    for (size_t i = 0; i < count; ++i) {
        const char *file = modules[i]->source.path;
        while (prefix > 1 && strncmp(root, file, prefix)) {
            --prefix;
            while (prefix > 1 && root[prefix - 1] != '/') --prefix;
        }
    }
    Buffer *pages = allocate((count + 1) * sizeof(*pages));
    header(pages, "Quicksand modules");
    q_write(pages, "<ul>\n");
    size_t at = 0;
    for (size_t i = 0; i < count; ++i) {
        Source *source = &modules[i]->source;
        Buffer *page = pages + i + 1;
        q_write(pages, format("<li><a href=\"%s\">", html_name(i + 1)));
        text(pages, source->path + prefix);
        q_write(pages, "</a></li>\n");
        header(page, source->path + prefix);
        q_write(page, "<nav><a href=\"index.html\">All modules</a></nav>\n");
        while (at < docs->count && docs->items[at].first->source == source)
            declaration(page, docs->items + at++);
        q_write(page, "</main></body></html>\n");
    }
    q_write(pages, "</ul>\n</main></body></html>\n");
    publish_html(output, pages, count + 1);
}
