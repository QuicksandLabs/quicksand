#include "explicit_data.h"
#include "notebook.h"
#include <stdlib.h>

static size_t line_end(const char *source, size_t length, size_t start) {
    const char *lf = memchr(source + start, '\n', length - start);
    return lf ? (size_t)(lf - source) + 1 : length;
}

static void insertion(ExplicitFile *file, Insertion edit) {
    size_t length = strlen(edit.text);
    if (file->count == MAX_TOKENS || length > MAX_SOURCE - file->added)
        fatal("too many annotations in %s", file->name);
    file->added += length;
    if (file->count == file->capacity) {
        size_t size = file->count * sizeof(Insertion);
        file->capacity = file->count ? file->count * 2 : 16;
        file->edits = resize_array(file->edits, size, size, file->capacity * sizeof(Insertion));
    }
    file->edits[file->count++] = edit;
}

void explicit_insert(ExplicitFile *file, size_t at, unsigned order, const char *text) {
    insertion(file, (Insertion){.position = at, .order = 10 + order, .text = text});
}

static const char marker[] = "// @qs explicit ";

static bool generated(const char *p) {
    size_t n = sizeof(marker) - 1;
    return !strncmp(p, marker, n) && p[n] >= '1' && p[n] <= '5' && p[n + 1] == ' ';
}

void explicit_validate(ExplicitFile *file) {
    Notebook *book = file->module->source.book;
    Tokens tokens = file->module->tokens;
    file->lines = allocate(tokens.count * sizeof(unsigned));
    size_t line = 0, safe = 0;
    size_t t = 0;
    unsigned depth = 0;
    unsigned cell = 0;
    bool indent = true;
    for (size_t p = 0; p < file->length;) {
        if (book) {
            while (cell < book->count && p >= book->cells[cell].end) ++cell;
            if (cell == book->count) break;
            if (p < book->cells[cell].start) {
                p = line = safe = book->cells[cell].start;
                indent = true;
                continue;
            }
        }
        const char *at = file->source + p;
        if (t + 1 < tokens.count && tokens.data[t].start <= p) {
            Token *tok = tokens.data + t;
            file->lines[t++] = (unsigned)safe;
            if (tok->end > p) p = tok->end;
            indent = false;
        } else if (*at == '\n') {
            line = ++p;
            if (!depth) safe = line;
            indent = true;
        } else if (!depth && !strncmp(at, "//", 2)) {
            size_t end = line_end(file->source, file->length, p);
            if (indent && generated(at))
                insertion(file, (Insertion){.position = line, .skip = end - line, .text = ""});
            p = end;
            line = safe = p;
            indent = true;
        } else if (!strncmp(at, "/*", 2)) {
            ++depth;
            p += 2;
            indent = false;
        } else if (depth && !strncmp(at, "*/", 2)) {
            --depth;
            p += 2;
            indent = false;
        } else {
            if (*at != ' ' && *at != '\t') indent = false;
            ++p;
        }
    }
}

void explicit_note(ExplicitFile *file, Token *at, unsigned level, const char *text) {
    if (!at || !text || !*text || at->source != &file->module->source) return;
    Tokens tokens = file->module->tokens;
    size_t lo = 0, hi = tokens.count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (tokens.data[mid].start < at->start) lo = mid + 1;
        else hi = mid;
    }
    if (lo + 1 >= tokens.count || tokens.data[lo].start != at->start) return;
    size_t start = file->lines[lo];
    const char *line = file->source + start;
    size_t indent = strspn(line, " \t");
    size_t end = line_end(file->source, file->length, start);
    bool crlf = end >= 2 && file->source[end - 2] == '\r' && file->source[end - 1] == '\n';
    if (end == file->length && end > start && file->source[end - 1] != '\n' && start >= 2)
        crlf = file->source[start - 2] == '\r';
    char *note = format("%.*s%s%u %s%s", (int)indent, line, marker, level, text, crlf ? "\r\n" : "\n");
    size_t limit = strlen(note) - 1 - crlf;
    for (size_t p = indent; p < limit;) {
        size_t width = scalar_width((const unsigned char *)note + p, limit - p);
        if (!width || note[p] == 127) note[p] = '?';
        else if ((unsigned char)note[p] < 32) note[p] = ' ';
        p += width ? width : 1;
    }
    insertion(file, (Insertion){.position = start, .order = level, .text = note});
}

static int compare_edits(const void *left, const void *right) {
    const Insertion *a = left, *b = right;
    if (a->position != b->position) return a->position < b->position ? -1 : 1;
    if (a->order != b->order) return a->order < b->order ? -1 : 1;
    return strcmp(a->text, b->text);
}

Buffer explicit_edited(ExplicitFile *file) {
    if (file->count > 1) qsort(file->edits, file->count, sizeof(Insertion), compare_edits);
    Buffer out = {0};
    size_t cursor = 0;
    for (size_t i = 0; i < file->count; ++i) {
        Insertion *edit = file->edits + i;
        if (i && !compare_edits(edit - 1, edit)) continue;
        if (edit->position < cursor || edit->position > file->length || edit->skip > file->length - edit->position)
            fatal("overlapping explicit edits for %s", file->name);
        append(&out, file->source + cursor, edit->position - cursor);
        append(&out, edit->text, strlen(edit->text));
        cursor = edit->position + edit->skip;
    }
    append(&out, file->source + cursor, file->length - cursor);
    if (out.size > MAX_SOURCE) fatal("annotated file exceeds source limit: %s", file->name);
    return out;
}

static size_t line_count(const char *s, size_t length) {
    size_t count = 0;
    for (size_t p = 0; p < length; p = line_end(s, length, p)) ++count;
    return count;
}

static void lines(char prefix, const char *s, size_t length) {
    for (size_t p = 0, end; p < length; p = end) {
        end = line_end(s, length, p);
        putchar(prefix);
        fwrite(s + p, 1, end - p, stdout);
        if (s[end - 1] != '\n') fputs("\n\\ No newline at end of file\n", stdout);
    }
}

void explicit_diff(ExplicitFile *file) {
    const char *before = file->original, *after = file->source;
    size_t a = (size_t)file->pin.st_size, b = file->length;
    size_t prefix = 0, suffix = 0;
    while (prefix < a && prefix < b && before[prefix] == after[prefix]) ++prefix;
    if (prefix == a && prefix == b) return;
    while (prefix && before[prefix - 1] != '\n') --prefix;
    while (suffix < a - prefix && suffix < b - prefix && before[a - 1 - suffix] == after[b - 1 - suffix]) ++suffix;
    while (suffix && ((a > suffix && before[a - suffix - 1] != '\n') ||
                      (b > suffix && after[b - suffix - 1] != '\n'))) --suffix;
    size_t start = prefix;
    for (int i = 0; i < 3 && start; ++i) {
        --start;
        while (start && before[start - 1] != '\n') --start;
    }
    size_t end = a - suffix;
    for (int i = 0; i < 3 && end < a; ++i) end = line_end(before, a, end);
    size_t base = line_count(before, start);
    size_t left = line_count(before + start, end - start);
    size_t right = line_count(after + start, b - (a - end) - start);
    printf("--- a/%s\n+++ b/%s\n@@ -%zu,%zu +%zu,%zu @@\n", file->patch, file->patch,
           base + (left != 0), left, base + (right != 0), right);
    lines(' ', before + start, prefix - start);
    lines('-', before + prefix, a - suffix - prefix);
    lines('+', after + prefix, b - suffix - prefix);
    lines(' ', before + a - suffix, end - (a - suffix));
}
