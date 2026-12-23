#include "compiler.h"
#include "notebook.h"
#include <ctype.h>
#include <string.h>

static bool word(Token *t) {
    return t->kind == NAME || t->kind == CHARACTER || t->kind == STRING ||
           t->kind == REAL || t->kind == NUMBER || t->kind == TAIL;
}

static bool prefix(Token *first, Token *t, Token *before) {
    if (is(t, "*")) {
        if (t > first && t[-1].kind == NAME && (type_name(t[-1].text) || t[-1].record_use))
            return true;
    }
    if (is(t, "!") || is(t, "~")) return true;
    if (!is(t, "+") && !is(t, "-") && !is(t, "&") && !is(t, "*")) return false;
    if (!before || t->newline || is(before, "return") || is(before, "if") ||
        is(before, "else") || is(before, "in")) return true;
    return !word(before) && !is(before, ")") && !is(before, "]");
}

static bool standard(Token *t) {
    return is(t, "stdio") || is(t, "stdlib") || is(t, "math") || is(t, "db") || is(t, "notebook") || is(t, "thread") || is(t, "sched");
}

static bool space(Token *a, Token *b, bool unary) {
    if (!a || a->kind == PART || a->kind == HOLE || b->kind == HOLE) return false;
    if (is(a, "section") && is(b, ".") && a->end < b->start) return true;
    if (a->end < b->start && is(b, "(") &&
        (is(a, "target") || is(a, "property") || is(a, "assume") || is(a, "note") || is(a, "move"))) return true;
    if (is(b, ",") || is(b, ";") || is(b, ")") || is(b, "]") || is(b, ".") ||
        is(b, "++") || is(b, "--") || is(b, ":") || is(b, "?")) return false;
    if (is(a, "(") || is(a, "[") || is(a, ".") || is(a, ":") || is(a, "#")) return false;
    if (is(a, "..") || is(b, "..") || is(a, "->") || is(b, "->")) return false;
    if (is(a, "{") && is(b, "}")) return false;
    if (unary) return is(a, b->text);
    if (is(b, "(") && (is(a, ")") || is(a, "]") ||
        (a->kind == NAME && !is(a, "if") && !is(a, "while") && !is(a, "for") &&
         !is(a, "return") && !is(a, "assert") && !is(a, "in") && !is(a, "else") &&
         !is(a, "match") && !is(a, "apply") && !is(a, "precheck")))) return false;
    if (is(b, "[") && (is(a, ")") || is(a, "]") || (word(a) && !is(a, "return") &&
        !is(a, "in") && !is(a, "else") && !is(a, "match") && !is(a, "assert") && !is(a, "goto")))) return false;
    if ((is(a, "<") && standard(b)) || (standard(a) && is(b, ">"))) return false;
    if ((a->kind == NUMBER || a->kind == REAL) && b->kind == NAME && a->end == b->start) return false;
    return true;
}

static void indent(Buffer *out, unsigned level) {
    for (unsigned i = 0; i < level; ++i) append(out, "    ", 4);
}

static void whitespace(Buffer *out, const char *p, unsigned from, unsigned to, unsigned level, bool force_line) {
    unsigned breaks = 0;
    for (unsigned j = from; j < to && breaks < 2; ++j) breaks += p[j] == '\n';
    if (force_line || breaks) {
        append(out, "\n\n", breaks > 1 ? 2 : 1);
        indent(out, level);
    } else append(out, " ", 1);
}

static bool gap(Buffer *out, Source *source, unsigned from, unsigned to, unsigned level, bool final) {
    char *p = source->bytes;
    unsigned start = from;
    while (start < to && isspace((unsigned char)p[start])) ++start;
    if (start == to) return false;
    if (out->size) whitespace(out, p, from, start, level, false);
    unsigned end = to;
    while (end > start && isspace((unsigned char)p[end - 1])) --end;
    append(out, p + start, end - start);
    if (!final) whitespace(out, p, end, to, level, false);
    return true;
}

static void same_tokens(Tokens a, Tokens b) {
    if (a.count != b.count) fatal("formatting would change the token stream");
    for (size_t i = 0; i < a.count; ++i) {
        Token *x = a.data + i, *y = b.data + i;
        if (x->kind != y->kind || x->length != y->length || memcmp(x->text, y->text, x->length))
            error(x, "formatting would change this token");
    }
}

static bool after_label(Token *first, Token *t) {
    if (t - first < 2 || !is(t - 1, ":") || t[-2].kind != NAME || is(t, ";")) return false;
    return t - first == 2 || t[-2].newline || is(t - 3, "{") || is(t - 3, ";");
}

static bool function_arrow(Token *first, Token *arrow) {
    if (arrow - first < 3 || !is(arrow, "->") || !is(arrow - 1, ")")) return false;
    unsigned depth = 0;
    for (Token *t = arrow - 1; t > first && arrow - t <= MAX_ARGS * 64; --t) {
        if (is(t, ")")) ++depth;
        if (is(t, "(") && !--depth) return is(t - 1, "fn");
    }
    return false;
}

static Buffer format_range(Source *source, Token *first, Token *end, unsigned start, unsigned limit) {
    Buffer out = {0};
    unsigned level = 0;
    Token *previous = NULL;
    bool unary = false;
    for (Token *t = first; t != end; ++t) {
        unsigned from = previous ? previous->end : start;
        if (is(t, "}") && level) --level;
        bool comment = gap(&out, source, from, t->start, level, false);
        if (!comment && previous && previous->kind != PART && previous->kind != HOLE && t->kind != HOLE) {
            bool empty = is(previous, "{") && is(t, "}");
            bool line = t->newline || (!empty && (is(previous, "{") || is(t, "}")));
            if (line) whitespace(&out, source->bytes, from, t->start, level, true);
            else if (space(previous, t, unary) || after_label(first, t) || function_arrow(first, t) ||
                     function_arrow(first, previous)) append(&out, " ", 1);
        }
        append(&out, source->bytes + t->start, t->end - t->start);
        if (is(t, "{")) ++level;
        unary = prefix(first, t, previous);
        previous = t;
    }
    gap(&out, source, previous ? previous->end : start, limit, level, true);
    if (out.size) append(&out, "\n", 1);
    return out;
}

static Buffer format_notebook(Source *source, Tokens tokens) {
    Notebook *book = source->book;
    Buffer out = {0};
    Token *first = tokens.data;
    unsigned pos = 0;
    for (unsigned i = 0; i < book->count; ++i) {
        NotebookCell *cell = book->cells + i;
        Token *end = first;
        while (end->kind != END && end->start < cell->end) ++end;
        append(&out, source->bytes + pos, cell->start - pos);
        Buffer body = format_range(source, first, end, cell->start, cell->end);
        size_t from = 0;
        if (cell->start >= 2 && source->bytes[cell->start - 2] == '\r') {
            for (size_t j = 0; j < body.size; ++j) {
                if (body.data[j] != '\n' || (j && body.data[j - 1] == '\r')) continue;
                append(&out, body.data + from, j - from);
                append(&out, "\r\n", 2);
                from = j + 1;
            }
        }
        if (from < body.size) append(&out, body.data + from, body.size - from);
        first = end;
        pos = cell->end;
    }
    append(&out, source->bytes + pos, source->length - pos);
    return out;
}

Buffer formatted(Source *source) {
    Tokens tokens = lex(source);
    Buffer out = source->book ? format_notebook(source, tokens) :
                 format_range(source, tokens.data, tokens.data + tokens.count - 1, 0, (unsigned)source->length);
    if (out.size > MAX_SOURCE) fatal("formatted source exceeds input limit");
    Source *result = allocate(sizeof(Source));
    *result = (Source){source->path, (char *)out.data, out.size, NULL};
    if (out.size) same_tokens(tokens, lex(result));
    if (source->book && out.size) {
        if (source->book->count != result->book->count) fatal("formatting would change the notebook cells");
        for (unsigned i = 0; i < source->book->count; ++i)
            if (strcmp(source->book->cells[i].name, result->book->cells[i].name))
                fatal("formatting would change a notebook cell");
    }
    return out;
}
