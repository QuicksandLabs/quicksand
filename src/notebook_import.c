#include "notebook.h"
#include "pipeline.h"
#include "query_data.h"
#include "server_json.h"
#include <strings.h>

typedef struct {
    const char *key;
    unsigned count;
} CellKey;

typedef struct {
    Buffer text;
    CellKey *keys;
    unsigned *positions;
    unsigned count, foreign, fenced;
} Incoming;

static const char *source_text(const Json *cell) {
    const Json *source = json_get(cell, "source");
    if (source && source->type == JSON_TEXT) return source->text;
    if (!source || source->type != JSON_ARRAY) fatal("expected a string or array of lines as notebook cell source");
    Buffer body = {0};
    for (const Json *part = source->items; part; part = part->next) {
        if (part->type != JSON_TEXT) fatal("expected text lines in notebook cell source");
        q_write(&body, part->text);
    }
    return q_finish(&body);
}

static const char *language(const Json *metadata, bool kernel) {
    const char *label = json_string(metadata, "language");
    if (!label) label = json_string(json_get(metadata, "vscode"), "languageId");
    if (label || !kernel) return label;
    const Json *spec = json_get(metadata, "kernelspec");
    label = json_string(spec, "language");
    if (!label) label = json_string(json_get(metadata, "language_info"), "name");
    return label ? label : json_string(spec, "name");
}

static unsigned fence_width(const char *text, char marker) {
    unsigned longest = 2;
    for (const char *p = text; *p;) {
        if (*p != marker) {
            ++p;
            continue;
        }
        const char *start = p;
        while (*p == marker) ++p;
        if (p - start > longest) longest = (unsigned)(p - start);
    }
    return longest + 1;
}

static void fence(Incoming *book, const char *body, const char *info, const char *name) {
    unsigned ticks = fence_width(body, '`'), waves = fence_width(body, '~');
    unsigned n = ticks <= waves ? ticks : waves;
    char *delimiter = allocate(n);
    memset(delimiter, ticks <= waves ? '`' : '~', n);
    Buffer *out = &book->text;
    append(out, delimiter, n);
    q_write(out, info);
    if (name) q_write(out, name);
    append(out, "\n", 1);
    if (name) book->positions[book->count++] = (unsigned)out->size;
    q_write(out, body);
    if (out->data[out->size - 1] != '\n') append(out, "\n", 1);
    append(out, delimiter, n);
    append(out, "\n", 1);
}

static const char *cell_name(Incoming *book, const Json *cell, const char *body) {
    const Json *metadata = json_get(cell, "metadata");
    const Json *named = json_get(json_get(metadata, "quicksand"), "name");
    if (named) {
        if (named->type != JSON_TEXT || !notebook_name(named->text)) fatal("invalid Quicksand notebook cell name");
        return named->text;
    }
    const char *name = json_string(metadata, "name");
    if (!notebook_name(name)) name = json_string(cell, "id");
    if (notebook_name(name)) return name;
    Digest content = digest(body, strlen(body));
    const char *key = digest_hex(content);
    unsigned mask = 2 * MAX_NOTEBOOK_CELLS - 1;
    unsigned position = (content.bytes[0] | content.bytes[1] << 8) & mask;
    while (book->keys[position].key && strcmp(book->keys[position].key, key))
        position = (position + 1) & mask;
    CellKey *entry = book->keys + position;
    entry->key = key;
    unsigned index = ++entry->count;
    return index == 1 ? format("cell_%.16s", key) : format("cell_%.16s_%u", key, index);
}

static void convert(Incoming *book, const Json *input) {
    unsigned version;
    if (!json_number(input, "nbformat", &version) || version != 4) fatal("expected a Jupyter notebook in nbformat 4");
    const Json *cells = json_get(input, "cells");
    if (!cells || cells->type != JSON_ARRAY) fatal("expected an array of notebook cells");
    const char *fallback = language(json_get(input, "metadata"), true);
    book->positions = allocate(MAX_NOTEBOOK_CELLS * sizeof(unsigned));
    book->keys = allocate(2 * MAX_NOTEBOOK_CELLS * sizeof(CellKey));
    for (const Json *cell = cells->items; cell; cell = cell->next) {
        const char *kind = json_string(cell, "cell_type");
        if (!kind) fatal("missing notebook cell type");
        const char *body = source_text(cell);
        const char *label = language(json_get(cell, "metadata"), false);
        if (!label) label = fallback;
        Buffer *out = &book->text;
        if (out->size && out->data[out->size - 1] != '\n') append(out, "\n", 1);
        if (!strcmp(kind, "markdown")) {
            if (notebook_prose(body, strlen(body))) q_write(out, body);
            else {
                fence(book, body, "markdown", NULL);
                ++book->fenced;
            }
        } else if (!strcmp(kind, "code") && label && !strcasecmp(label, "quicksand")) {
            if (book->count == MAX_NOTEBOOK_CELLS) fatal("too many named cells");
            fence(book, body, "q cell ", cell_name(book, cell, body));
        } else if (!strcmp(kind, "code") || !strcmp(kind, "raw")) {
            fence(book, body, "text", NULL);
            ++book->foreign;
        } else fatal("unsupported notebook cell type");
        if (out->size > MAX_SOURCE) fatal("imported notebook exceeds source limit");
    }
}

Buffer notebook_import(Source *source, char *output) {
    JsonDoc *doc = allocate(sizeof(JsonDoc));
    if (!json_parse(doc, source->bytes, source->length)) {
        const char *reason = doc->error;
        json_free(doc);
        fatal("invalid notebook: %s", reason);
    }
    Incoming *book = allocate(sizeof(Incoming));
    Failure *failure = allocate(sizeof(Failure));
    Failure *previous = catch_errors(failure);
    if (setjmp(failure->resume)) {
        json_free(doc);
        catch_errors(previous);
        fatal("invalid notebook: %s", failure->message);
    }
    convert(book, doc->root);
    json_free(doc);
    catch_errors(previous);
    Source *result = allocate(sizeof(Source));
    *result = (Source){output, (char *)book->text.data, book->text.size, NULL};
    notebook_open(result);
    if (result->book->count != book->count) fatal("inconsistent cell count after import");
    for (unsigned i = 0; i < book->count; ++i)
        if (book->positions[i] != result->book->cells[i].start) fatal("inconsistent cell boundaries after import");
    if (book->foreign)
        fprintf(stderr, "qs: warning: preserved %u foreign or raw cells as inert text\n", book->foreign);
    if (book->fenced)
        fprintf(stderr, "qs: warning: preserved %u ambiguous Markdown cells as inert fenced text\n", book->fenced);
    return book->text;
}
