#ifndef QS_NOTEBOOK_H
#define QS_NOTEBOOK_H

#include "compiler.h"

enum { MAX_NOTEBOOK_CELLS = 4096 };

typedef struct {
    unsigned open, start, end, close, line, lines;
    const char *name;
} NotebookCell;

typedef struct Notebook {
    NotebookCell *cells;
    unsigned count, capacity;
    NotebookCell *selected;
} Notebook;

typedef struct {
    const char *cell, *expect, *reviewed, *bundle;
    unsigned allowed;
    bool plan, json, restricted;
} NotebookRun;

static inline bool notebook_path(const char *path) {
    size_t n = strlen(path);
    return n > 5 && !strcmp(path + n - 5, ".q.md");
}

static inline NotebookCell *notebook_cell(const Source *source, unsigned offset) {
    const Notebook *book = source ? source->book : NULL;
    if (!book) return NULL;
    unsigned lo = 0, hi = book->count;
    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        NotebookCell *cell = book->cells + mid;
        if (offset < cell->start) hi = mid;
        else if (offset > cell->end) lo = mid + 1;
        else return cell;
    }
    return NULL;
}

static inline bool notebook_entry(Program *p, Function *f) {
    const Source *source = &p->root->source;
    Notebook *book = source->book;
    if (!book || !book->selected || f->implicit) return true;
    return source == f->name->source && notebook_cell(source, f->name->start) == book->selected;
}

void notebook_read(Source *source);
void notebook_open(Source *source);
bool notebook_prose(const char *bytes, size_t length);
void notebook_complete(Token *first, Token *end);
bool notebook_name(const char *name);
void notebook_tangle(Source *source, const char *output);
Buffer notebook_import(Source *source, char *output);
Buffer notebook_export(Source *source);
Buffer notebook_html(Source *source, const char *bundle);
int notebook_capture(Program *program, Buffer image, const char *bundle);
const char *notebook_record(Source *source, const char *bundle);
int notebook_exchange(int argc, char **argv, bool document);
int notebook_editor(Program *program, char *path);
bool notebook_option(NotebookRun *run, int argc, char **argv, int *position);
int notebook_select(Program *program, NotebookRun *run);
void notebook_guard(Program *program, const NotebookRun *run);

#endif
