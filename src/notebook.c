#include "notebook.h"
#include <ctype.h>

static const char *skip_spaces(const char *p, const char *end) {
    while (p < end && (*p == ' ' || *p == '\t')) ++p;
    return p;
}

static bool word(const char **at, const char *end, const char *keyword) {
    size_t n = strlen(keyword);
    const char *p = *at;
    if ((size_t)(end - p) < n || memcmp(p, keyword, n)) return false;
    if (p + n < end && p[n] != ' ' && p[n] != '\t') return false;
    *at = skip_spaces(p + n, end);
    return true;
}

bool notebook_name(const char *name) {
    if (!name || (!isalpha((unsigned char)*name) && *name != '_')) return false;
    for (const char *p = name + 1; *p; ++p)
        if (!isalnum((unsigned char)*p) && *p != '_') return false;
    return true;
}

static NotebookCell *start_cell(Source *source, const char *p, const char *end, unsigned line,
                                unsigned open, unsigned start, uint16_t *slots) {
    Notebook *book = source->book;
    while (end > p && (end[-1] == ' ' || end[-1] == '\t')) --end;
    const char *name = slice(p, (size_t)(end - p));
    Token site = {.source = source, .start = open, .line = line, .column = 1};
    if (!notebook_name(name)) error(&site, "invalid cell name");
    if (book->count == MAX_NOTEBOOK_CELLS) error(&site, "too many named cells");
    unsigned hash = 0;
    for (const char *q = name; *q; ++q) hash = hash * 31u + (unsigned char)*q;
    unsigned mask = 2 * MAX_NOTEBOOK_CELLS - 1;
    unsigned slot = (hash * 2654435761u) & mask;
    while (slots[slot]) {
        if (!strcmp(book->cells[slots[slot] - 1].name, name)) error(&site, "duplicate cell '%s'", name);
        slot = (slot + 1) & mask;
    }
    if (book->count == book->capacity) {
        size_t size = book->count * sizeof(NotebookCell);
        book->capacity = book->count ? book->count * 2 : 8;
        book->cells = resize_array(book->cells, size, size, book->capacity * sizeof(NotebookCell));
    }
    NotebookCell *cell = book->cells + book->count++;
    slots[slot] = (uint16_t)book->count;
    *cell = (NotebookCell){.open = open, .start = start, .line = line + 1, .name = name};
    return cell;
}

static bool scan_fences(Source *source, uint16_t *slots) {
    NotebookCell *cell = NULL;
    unsigned fence = 0, line = 1;
    char marker = 0;
    for (unsigned at = 0, next; at < source->length; at = next, ++line) {
        const char *base = source->bytes + at, *end = memchr(base, '\n', source->length - at);
        if (!end) end = source->bytes + source->length;
        next = (unsigned)(end - source->bytes) + (end != source->bytes + source->length);
        if (end > base && end[-1] == '\r') --end;
        const char *p = base;
        while (p < end && *p == ' ' && p - base < 4) ++p;
        if (p == end || p - base == 4 || (*p != '`' && *p != '~')) continue;
        const char *q = p;
        while (q < end && *q == *p) ++q;
        unsigned width = (unsigned)(q - p);
        if (width < 3) continue;
        q = skip_spaces(q, end);
        if (!fence) {
            fence = width;
            marker = *p;
            if (word(&q, end, "q") && word(&q, end, "cell")) {
                if (!slots) return false;
                cell = start_cell(source, q, end, line, at, next, slots);
            }
        } else if (*p == marker && width >= fence && q == end) {
            if (cell) {
                cell->end = at;
                cell->close = next;
                cell->lines = line - cell->line;
                cell = NULL;
            }
            fence = 0;
        }
    }
    if (cell) {
        Token site = {.source = source, .start = cell->open, .line = cell->line - 1, .column = 1};
        error(&site, "unclosed cell '%s'", cell->name);
    }
    return fence == 0;
}

bool notebook_prose(const char *bytes, size_t length) {
    Source source = {.bytes = (char *)bytes, .length = length};
    return scan_fences(&source, NULL);
}

void notebook_read(Source *source) {
    if (source->book) return;
    source->book = allocate(sizeof(Notebook));
    uint16_t slots[2 * MAX_NOTEBOOK_CELLS] = {0};
    scan_fences(source, slots);
}

void notebook_complete(Token *first, Token *end) {
    NotebookCell *cell = notebook_cell(first->source, first->start);
    if (!cell || first == end || end[-1].end > cell->end)
        error(first, "declaration or statement crosses a cell boundary");
}
