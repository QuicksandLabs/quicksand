#include "server_protocol.h"
#include <ctype.h>

enum { POSITION_BLOCK = 128 };

typedef struct {
    unsigned line, character;
} Position;

typedef struct {
    const char *name, *uri;
    Module *module;
    Position *positions;
} File;

typedef struct {
    File *file;
    unsigned first, end;
} Span;

typedef struct Selection {
    const char *name, *type, *symbol;
    Span use, declaration;
    struct Selection *next;
} Selection;

typedef struct {
    File files[MAX_FILES];
    unsigned count, cursor;
    File *current;
    QTable *tables;
} Editor;

static Position advance(Position position, const char *text, unsigned first, unsigned end) {
    for (unsigned i = first; i < end; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c == '\n') {
            ++position.line;
            position.character = 0;
        } else if (c != '\r' && (c & 192) != 128) position.character += 1 + (c >= 240);
    }
    return position;
}

static Position position(File *file, unsigned offset) {
    if (!file || !file->module) return (Position){0};
    Source *source = &file->module->source;
    if (offset > source->length) offset = (unsigned)source->length;
    unsigned block = offset / POSITION_BLOCK;
    if (!file->positions) {
        unsigned count = (unsigned)source->length / POSITION_BLOCK + 1;
        file->positions = allocate((size_t)count * sizeof(Position));
        for (unsigned i = 1; i < count; ++i)
            file->positions[i] = advance(file->positions[i - 1], source->bytes,
                                         (i - 1) * POSITION_BLOCK, i * POSITION_BLOCK);
    }
    return advance(file->positions[block], source->bytes, block * POSITION_BLOCK, offset);
}

static void write_range(Buffer *out, Span span) {
    Position start = position(span.file, span.first), end = position(span.file, span.end);
    char range[160];
    int n = snprintf(range, sizeof(range), "{\"start\":{\"line\":%u,\"character\":%u},"
                     "\"end\":{\"line\":%u,\"character\":%u}}", start.line, start.character, end.line, end.character);
    if (n < 0 || (size_t)n >= sizeof(range)) fatal("invalid source position");
    append(out, range, (size_t)n);
}

static void location(Buffer *out, Span span) {
    File *file = span.file;
    if (!file->uri) file->uri = file_uri(file->module->source.path);
    q_write(out, "{\"uri\":");
    json_quote(out, file->uri);
    q_write(out, ",\"range\":");
    write_range(out, span);
    append(out, "}", 1);
}

static void diagnostic(Buffer *out, File *file, const char *message, const Token *token, bool warning) {
    Span span = {file, 0, 0};
    if (file->module && token->source == &file->module->source) {
        span.first = token->start;
        span.end = token->end < token->start ? token->start : token->end;
    } else if (token->source && token->source->path) {
        message = format("%s:%u:%u: %s", token->source->path, token->line, token->column, message);
    }
    q_write(out, "{\"range\":");
    write_range(out, span);
    q_write(out, warning ? ",\"severity\":2" : ",\"severity\":1");
    q_write(out, ",\"source\":\"quicksand\",\"message\":");
    json_quote(out, message);
    append(out, "}", 1);
}

static Module *find_module(Program *program, const char *path) {
    for (Module *m = program->modules; m; m = m->next)
        if (m->source.path && q_same(m->source.path, path)) return m;
    return NULL;
}

void editor_diagnostics(Buffer *out, const Request *request, const Analysis *analysis) {
    if (request->publish) {
        q_write(out, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":");
        json_quote(out, request->uri);
        if (request->versioned) q_write(out, format(",\"version\":%lld", (long long)request->version));
        q_write(out, ",\"diagnostics\":[");
    } else q_write(out, "{\"kind\":\"full\",\"items\":[");
    if (!request->clear) {
        File file = {.module = find_module(analysis->program, request->path)};
        bool any = false;
        if (!analysis->valid) {
            diagnostic(out, &file, analysis->failure->message, &analysis->failure->location, false);
            any = true;
        }
        for (Notice *n = analysis->program->notices; n; n = n->next) {
            if (!file.module || n->where->source != &file.module->source) continue;
            if (any) append(out, ",", 1);
            diagnostic(out, &file, n->message, n->where, true);
            any = true;
        }
    }
    q_write(out, request->publish ? "]}}" : "]}");
}

static Span source_span(Editor *editor, const char *span) {
    size_t length;
    unsigned first, end;
    if (!q_span_interval(span, &length, &first, &end)) fatal("invalid source range");
    for (unsigned i = 0; i < editor->count; ++i) {
        File *file = editor->files + i;
        if (strlen(file->name) != length || memcmp(file->name, span, length)) continue;
        if (end > file->module->source.length) fatal("invalid source offsets");
        return (Span){file, first, end};
    }
    fatal("source unavailable for span");
}

static const char *field(QTable *table, unsigned row, const char *key) {
    return q_get(table, row, q_column(table, key)).data.text;
}

static Span name_span(QTable *table, unsigned row, Span full) {
    unsigned line = (unsigned)q_get(table, row, q_column(table, "line")).data.integer;
    unsigned col = (unsigned)q_get(table, row, q_column(table, "column")).data.integer;
    Tokens tokens = full.file->module->tokens;
    size_t lo = 0, hi = tokens.count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        Token *t = tokens.data + mid;
        if (t->line < line || (t->line == line && t->column < col)) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= tokens.count) return full;
    Token *t = tokens.data + lo;
    if (t->line != line || t->column != col || t->start < full.first || t->end > full.end) return full;
    return (Span){full.file, t->start, t->end};
}

static bool selected(const Editor *editor, Span span) {
    return editor->current == span.file && span.first <= editor->cursor && editor->cursor < span.end;
}

static void declarations(Editor *editor, QTableId kind, Selection *selection, Buffer *out, bool *comma) {
    QTable *table = &editor->tables[kind];
    bool function = kind == QT_FUNCTIONS;
    unsigned file = q_column(table, "file"), generated = function ? q_column(table, "generated") : 0;
    for (unsigned i = 0; i < table->count; ++i) {
        if (!q_same(q_get(table, i, file).data.text, editor->current->name)) continue;
        if (function && q_get(table, i, generated).data.integer) continue;
        Span body = source_span(editor, field(table, i, "span"));
        Span name = name_span(table, i, body);
        if (!out && !selected(editor, name)) continue;
        const char *label = field(table, i, "name");
        const char *detail = field(table, i, function ? "signature" : "kind");
        if (!out) {
            *selection = (Selection){label, detail, field(table, i, "symbol"), name, name, NULL};
            return;
        }
        if (*comma) append(out, ",", 1);
        *comma = true;
        q_write(out, "{\"name\":");
        json_quote(out, label);
        q_write(out, function ? ",\"kind\":12" : ",\"kind\":23");
        q_write(out, ",\"detail\":");
        json_quote(out, detail);
        q_write(out, ",\"range\":");
        write_range(out, body);
        q_write(out, ",\"selectionRange\":");
        write_range(out, name);
        append(out, "}", 1);
    }
}

typedef struct {
    unsigned *prefix;
    unsigned char *bytes;
    unsigned length;
} SymbolFilter;

static SymbolFilter symbol_filter(const char *query) {
    unsigned n = (unsigned)strlen(query);
    if (n > MAX_SOURCE) fatal("workspace symbol query too long");
    SymbolFilter filter = {allocate(n * sizeof(unsigned)), allocate(n), n};
    for (unsigned i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)tolower((unsigned char)query[i]);
        filter.bytes[i] = c;
        if (!i) continue;
        unsigned j = filter.prefix[i - 1];
        while (j && filter.bytes[j] != c) j = filter.prefix[j - 1];
        filter.prefix[i] = j + (filter.bytes[j] == c);
    }
    return filter;
}

static bool symbol_match(const char *label, SymbolFilter filter) {
    if (!filter.length) return true;
    unsigned j = 0;
    for (const char *p = label; *p; ++p) {
        unsigned char c = (unsigned char)tolower((unsigned char)*p);
        while (j && filter.bytes[j] != c) j = filter.prefix[j - 1];
        if (filter.bytes[j] == c && ++j == filter.length) return true;
    }
    return false;
}

static void workspace_symbols(Buffer *out, Editor *editor, const char *query) {
    QTableId kinds[] = {QT_TYPES, QT_FIELDS, QT_FUNCTIONS};
    SymbolFilter filter = symbol_filter(query);
    bool comma = false;
    append(out, "[", 1);
    for (unsigned k = 0; k < sizeof(kinds) / sizeof(*kinds); ++k) {
        QTable *table = editor->tables + kinds[k];
        bool function = kinds[k] == QT_FUNCTIONS;
        unsigned generated = function ? q_column(table, "generated") : 0;
        for (unsigned i = 0; i < table->count; ++i) {
            if (function && q_get(table, i, generated).data.integer) continue;
            const char *label = field(table, i, "name");
            if (!symbol_match(label, filter)) continue;
            Span body = source_span(editor, field(table, i, "span"));
            Span name = name_span(table, i, body);
            const char *owner = function ? field(table, i, "receiver") :
                                kinds[k] == QT_FIELDS ? field(table, i, "owner") : NULL;
            unsigned kind = function ? (owner ? 6 : 12) : kinds[k] == QT_FIELDS ? 8 : 23;
            if (comma) append(out, ",", 1);
            comma = true;
            q_write(out, "{\"name\":");
            json_quote(out, label);
            q_write(out, format(",\"kind\":%u,\"containerName\":", kind));
            json_quote(out, owner ? owner : name.file->name);
            q_write(out, ",\"location\":");
            location(out, name);
            append(out, "}", 1);
            if (out->size > MESSAGE_BYTES) fatal("workspace symbol response too large");
        }
    }
    append(out, "]", 1);
}

static bool same_span(Span a, Span b) {
    return a.file == b.file && a.first == b.first && a.end == b.end;
}

static void add_selection(Selection *selection, Selection value) {
    if (!selection->use.file || value.use.end - value.use.first < selection->use.end - selection->use.first) {
        *selection = value;
        return;
    }
    if (!same_span(selection->use, value.use)) return;
    unsigned count = 1;
    for (;;) {
        bool same = selection->symbol == value.symbol ||
                    (selection->symbol && value.symbol && q_same(selection->symbol, value.symbol));
        if (same && q_same(selection->type, value.type)) return;
        if (!selection->next) break;
        selection = selection->next;
        if (++count > 1024) fatal("too many resolutions at this position");
    }
    selection->next = allocate(sizeof(Selection));
    *selection->next = value;
}

static void select_used(Editor *editor, Selection *selection, QTableId kind) {
    QTable *table = &editor->tables[kind];
    unsigned file = q_column(table, "file"), column = q_column(table, "span");
    for (unsigned i = 0; i < table->count; ++i) {
        if (!q_same(q_get(table, i, file).data.text, editor->current->name)) continue;
        Span use = source_span(editor, q_get(table, i, column).data.text);
        if (!selected(editor, use)) continue;
        Selection found = {.use = use, .type = field(table, i, "type")};
        if (kind == QT_REFS) {
            found.symbol = field(table, i, "symbol");
            found.name = field(table, i, "name");
            found.declaration = source_span(editor, field(table, i, "declaration"));
        }
        add_selection(selection, found);
    }
}

typedef struct {
    const char **slots;
    unsigned mask;
} SymbolSet;

static const char **symbol_slot(SymbolSet set, const char *symbol) {
    unsigned i = (unsigned)q_hash_text(symbol) & set.mask;
    while (set.slots[i] && !q_same(set.slots[i], symbol)) i = (i + 1) & set.mask;
    return set.slots + i;
}

static SymbolSet selected_symbols(const Selection *selection) {
    unsigned count = 0, capacity = 8;
    for (const Selection *s = selection; s; s = s->next) ++count;
    while (capacity < 2 * count) capacity *= 2;
    SymbolSet set = {allocate(capacity * sizeof(const char *)), capacity - 1};
    for (const Selection *s = selection; s; s = s->next) *symbol_slot(set, s->symbol) = s->symbol;
    return set;
}

static bool first_declaration(const Selection *selection, const Selection *current) {
    for (const Selection *s = selection; s != current; s = s->next)
        if (same_span(s->declaration, current->declaration)) return false;
    return true;
}

static void definitions(Buffer *out, const Selection *selection) {
    bool multiple = false;
    for (const Selection *s = selection->next; s; s = s->next)
        if (!same_span(s->declaration, selection->declaration)) multiple = true;
    if (multiple) append(out, "[", 1);
    for (const Selection *s = selection; s; s = s->next) {
        if (!first_declaration(selection, s)) continue;
        if (s != selection) append(out, ",", 1);
        location(out, s->declaration);
    }
    if (multiple) append(out, "]", 1);
}

static void emit_reference(Buffer *out, Span span, bool highlight, bool *any) {
    if (*any) append(out, ",", 1);
    *any = true;
    if (!highlight) location(out, span);
    else {
        q_write(out, "{\"kind\":1,\"range\":");
        write_range(out, span);
        append(out, "}", 1);
    }
}

static void references(Buffer *out, Editor *editor, const Request *request, const Selection *selection,
                       bool highlight) {
    QTable *table = &editor->tables[QT_REFS];
    unsigned symbol = q_column(table, "symbol"), span = q_column(table, "span"), kind = q_column(table, "kind");
    SymbolSet accepted = selected_symbols(selection);
    const Json *include = json_get(json_get(request->params, "context"), "includeDeclaration");
    bool any = false;
    append(out, "[", 1);
    if (highlight || (include && include->type == JSON_BOOL && include->number)) {
        for (const Selection *s = selection; s; s = s->next)
            if ((!highlight || s->declaration.file == editor->current) && first_declaration(selection, s))
                emit_reference(out, s->declaration, highlight, &any);
    }
    const char *previous = NULL;
    for (unsigned i = 0; i < table->count; ++i) {
        if (!*symbol_slot(accepted, q_get(table, i, symbol).data.text)) continue;
        if (q_same(q_get(table, i, kind).data.text, "declaration")) continue;
        const char *text = q_get(table, i, span).data.text;
        if (previous && q_same(previous, text)) continue;
        Span use = source_span(editor, text);
        if (highlight && use.file != editor->current) continue;
        emit_reference(out, use, highlight, &any);
        previous = text;
    }
    append(out, "]", 1);
}

void editor_result(Buffer *out, const Request *request, const Analysis *analysis) {
    bool symbols = q_same(request->method, "textDocument/documentSymbol");
    bool workspace = q_same(request->method, "workspace/symbol");
    bool completion = q_same(request->method, "textDocument/completion");
    bool highlight = q_same(request->method, "textDocument/documentHighlight");
    bool hover = q_same(request->method, "textDocument/hover");
    bool refs = highlight || q_same(request->method, "textDocument/references");
    if (!analysis->valid) {
        if (completion) q_write(out, "{\"isIncomplete\":true,\"items\":[]}");
        else q_write(out, symbols || workspace || refs ? "[]" : "null");
        return;
    }
    Editor editor = {.tables = analysis->index->tables};
    QTable *sources = &editor.tables[QT_SOURCES];
    for (unsigned i = 0; i < sources->count; ++i) {
        File *file = editor.files + editor.count++;
        file->name = field(sources, i, "path");
        file->module = find_module(analysis->program, field(sources, i, "absolute"));
        if (!file->module) fatal("source module unavailable");
        if (q_same(file->module->source.path, request->path)) editor.current = file;
    }
    if (!editor.current) fatal("document is outside the compilation");
    if (workspace) {
        workspace_symbols(out, &editor, json_string(request->params, "query"));
        return;
    }
    if (symbols) {
        bool comma = false;
        append(out, "[", 1);
        declarations(&editor, QT_FUNCTIONS, NULL, out, &comma);
        declarations(&editor, QT_TYPES, NULL, out, &comma);
        append(out, "]", 1);
        return;
    }
    const Json *point = json_get(request->params, "position");
    unsigned line, character;
    size_t cursor;
    const Source *source = &editor.current->module->source;
    if (!json_number(point, "line", &line) || !json_number(point, "character", &character) ||
        !text_offset(source->bytes, source->length, line, character, &cursor)) fatal("invalid document position");
    editor.cursor = (unsigned)cursor;
    if (completion) {
        editor_completion(out, analysis, editor.current->module, editor.current->name, editor.cursor);
        return;
    }
    Selection selection = {0};
    select_used(&editor, &selection, QT_REFS);
    if (!selection.symbol) declarations(&editor, QT_FUNCTIONS, &selection, NULL, NULL);
    if (!selection.symbol) declarations(&editor, QT_TYPES, &selection, NULL, NULL);
    if (!selection.symbol && hover) select_used(&editor, &selection, QT_EXPRS);
    if (!selection.use.file) q_write(out, refs ? "[]" : "null");
    else if (refs) references(out, &editor, request, &selection, highlight);
    else if (hover) {
        q_write(out, "{\"contents\":{\"kind\":\"plaintext\",\"value\":");
        Buffer detail = {0};
        for (Selection *s = &selection; s; s = s->next) {
            if (s != &selection) append(&detail, "\n", 1);
            if (s->name) q_write(&detail, format("%s ", s->name));
            q_write(&detail, s->type);
            if (selection.next && s->symbol) q_write(&detail, format(" (%s)", s->symbol));
        }
        json_quote(out, q_finish(&detail));
        q_write(out, "},\"range\":");
        write_range(out, selection.use);
        append(out, "}", 1);
    } else definitions(out, &selection);
}
