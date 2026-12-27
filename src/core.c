#include "pipeline.h"
#include "notebook.h"
#include <stdatomic.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

typedef struct Page {
    struct Page *next;
    size_t size, used;
    max_align_t payload[];
} Page;

typedef struct Array {
    struct Array *next;
    void *data;
} Array;

static _Atomic(Page *) pages;
static _Atomic(Array *) arrays;
static atomic_size_t reserved;
static _Thread_local Page *current;
static _Thread_local Failure *handler;

Failure *catch_errors(Failure *failure) {
    Failure *previous = handler;
    handler = failure;
    return previous;
}

static void reserve(size_t bytes) {
    if (bytes > (512u << 20)) fatal("compiler allocation too large");
    if (atomic_fetch_add_explicit(&reserved, bytes, memory_order_relaxed) + bytes > (1792u << 20))
        fatal("compiler memory limit exceeded");
}

size_t memory_reserved(void) {
    return atomic_load_explicit(&reserved, memory_order_relaxed);
}

void *allocate(size_t size) {
    size_t unit = _Alignof(max_align_t);
    if (size > (512u << 20)) fatal("compiler allocation too large");
    size = (size + unit - 1) / unit * unit;
    if (!size) size = unit;
    if (!current || size > current->size - current->used) {
        size_t count = size < 65536 ? 65536 : size;
        size_t bytes = sizeof(Page) + count;
        reserve(bytes);
        Page *p = calloc(1, bytes);
        if (!p) fatal("out of memory");
        p->size = count;
        p->next = atomic_load_explicit(&pages, memory_order_relaxed);
        while (!atomic_compare_exchange_weak(&pages, &p->next, p)) {}
        if (size == count) return p->payload;
        current = p;
    }
    void *result = (unsigned char *)current->payload + current->used;
    current->used += size;
    return result;
}

void *resize_array(void *data, size_t used, size_t size, size_t next) {
    enum { SMALL = 4096 };
    if (used > size || next <= size || next > (512u << 20)) fatal("invalid buffer growth");
    if (next <= SMALL) {
        void *out = allocate(next);
        if (used) memcpy(out, data, used);
        return out;
    }
    Array *owner;
    size_t header = sizeof(max_align_t);
    if (size > SMALL) {
        memcpy(&owner, (unsigned char *)data - header, sizeof(owner));
        reserve(next - size);
    } else {
        reserve(next + header);
        owner = allocate(sizeof(Array));
        owner->next = atomic_load_explicit(&arrays, memory_order_relaxed);
        while (!atomic_compare_exchange_weak(&arrays, &owner->next, owner)) {}
    }
    unsigned char *base = realloc(owner->data, next + header);
    if (!base) fatal("out of memory growing buffer");
    owner->data = base;
    memcpy(base, &owner, sizeof(owner));
    if (size <= SMALL && used) memcpy(base + header, data, used);
    return base + header;
}

void release_all(void) {
    for (Array *a = atomic_exchange(&arrays, NULL); a; a = a->next) free(a->data);
    Page *p = atomic_exchange(&pages, NULL);
    while (p) {
        Page *next = p->next;
        free(p);
        p = next;
    }
    current = NULL;
    reserved = 0;
}

void reset_compiler(void) {
    release_all();
    reset_records();
    reset_pauses();
}

char *slice(const char *s, size_t n) {
    char *p = allocate(n + 1);
    if (n) memcpy(p, s, n);
    return p;
}

char *format(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) fatal("cannot format text");
    char *p = allocate((size_t)n + 1);
    va_start(ap, fmt);
    vsnprintf(p, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return p;
}

static void __attribute__((format(printf, 3, 0))) diagnostic(Token *t, const char *level, const char *fmt, va_list ap) {
    if (t) fprintf(stderr, "%s:%u:%u: ", t->source->path, t->line, t->column);
    else fputs("qs: ", stderr);
    fprintf(stderr, "%s: ", level);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
}

static void __attribute__((format(printf, 2, 0))) failure(Token *t, const char *fmt, va_list ap) {
    if (!handler) {
        diagnostic(t, "error", fmt, ap);
        return;
    }
    handler->location = t ? *t : (Token){0};
    NotebookCell *cell = t ? notebook_cell(t->source, t->start) : NULL;
    size_t offset = cell ? (size_t)snprintf(handler->message, sizeof(handler->message),
                                            "cell %.96s: ", cell->name) : 0;
    vsnprintf(handler->message + offset, sizeof(handler->message) - offset, fmt, ap);
}

void report_error(Token *where, const char *message) {
    if (where) fprintf(stderr, "%s:%u:%u: ", where->source->path, where->line, where->column);
    else fputs("qs: ", stderr);
    fprintf(stderr, "error: %s\n", message);
}

_Noreturn void fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    failure(NULL, fmt, ap);
    va_end(ap);
    if (handler) longjmp(handler->resume, 1);
    exit(1);
}

_Noreturn void error(Token *where, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    failure(where, fmt, ap);
    va_end(ap);
    if (handler) longjmp(handler->resume, 1);
    exit(1);
}

_Noreturn void unsupported(Token *where, const char *feature) {
    error(where, "unsupported feature in this development profile: %s", feature);
}

void warning(Program *program, Token *where, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) fatal("cannot format warning");
    Notice *notice = allocate(sizeof(Notice));
    notice->where = where;
    notice->message = allocate((size_t)n + 1);
    va_start(ap, fmt);
    vsnprintf(notice->message, (size_t)n + 1, fmt, ap);
    va_end(ap);
    NotebookCell *cell = notebook_cell(where->source, where->start);
    if (cell) notice->message = format("cell %.96s: %s", cell->name, notice->message);
    if (!program->querying) {
        fprintf(stderr, "%s:%u:%u: warning: %s\n", where->source->path, where->line, where->column, notice->message);
    }
    if (program->last_notice) program->last_notice->next = notice;
    else program->notices = notice;
    program->last_notice = notice;
    ++program->warnings;
}

void append(Buffer *b, const void *bytes, size_t n) {
    if (!n) return;
    if (n > (128u << 20) - b->size) fatal("output exceeds size limit");
    if (b->size + n > b->capacity) {
        size_t cap = b->capacity ? b->capacity : 64;
        while (cap < b->size + n) cap *= 2;
        unsigned char *data = resize_array(b->data, b->size, b->capacity, cap);
        b->capacity = cap;
        b->data = data;
    }
    memcpy(b->data + b->size, bytes, n);
    b->size += n;
}
