#include "notebook.h"
#include "query_data.h"
#include "server_json.h"

static void path_name(Buffer *out, const char *path) {
    const char *slash = strrchr(path, '/');
    const char *name = slash ? slash + 1 : path;
    size_t length = strlen(name);
    for (size_t i = 0; i < length;) {
        size_t n = scalar_width((const unsigned char *)name + i, length - i);
        if (!n) fatal("notebook paths must use UTF-8");
        i += n;
    }
    json_quote(out, name);
}

static void prose_lines(Buffer *out, const char *bytes, size_t start, size_t end) {
    while (start < end) {
        const char *lf = memchr(bytes + start, '\n', end - start);
        if (!lf) return;
        bool cr = lf > bytes + start && lf[-1] == '\r';
        append(out, lf - cr, 1 + cr);
        start = (size_t)(lf - bytes) + 1;
    }
}

void notebook_tangle(Source *source, const char *output) {
    Notebook *book = source->book;
    if (!book) fatal("expected a .q.md notebook");
    if (!output) output = slice(source->path, strlen(source->path) - 3);
    size_t n = strlen(output);
    if (n <= 2 || strcmp(output + n - 2, ".q")) fatal("expected .q output");
    Buffer text = {0}, map = {0};
    q_write(&map, "{\"version\":1,\"source\":");
    path_name(&map, source->path);
    q_write(&map, ",\"generated\":");
    path_name(&map, output);
    q_write(&map, ",\"source_digest\":");
    json_quote(&map, digest_hex(digest(source->bytes, source->length)));
    q_write(&map, ",\"cells\":[");
    unsigned position = 0;
    for (unsigned i = 0; i < book->count; ++i) {
        NotebookCell *cell = book->cells + i;
        prose_lines(&text, source->bytes, position, cell->start);
        size_t start = text.size;
        append(&text, source->bytes + cell->start, cell->end - cell->start);
        q_write(&map, i ? ",{\"name\":" : "{\"name\":");
        json_quote(&map, cell->name);
        q_write(&map, format(",\"line\":%u,\"lines\":%u,\"source_start\":%u,\"source_end\":%u,"
                             "\"generated_start\":%zu,\"generated_end\":%zu}",
                             cell->line, cell->lines, cell->start, cell->end, start, text.size));
        position = cell->end;
    }
    q_write(&map, "],\"generated_digest\":");
    json_quote(&map, digest_hex(digest(text.data, text.size)));
    q_write(&map, "}\n");
    write_new(output, text, format("%s.map", output), map);
}
