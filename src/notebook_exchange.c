#include "notebook.h"
#include "doc.h"
#include "query_data.h"
#include "server_json.h"

static void add_cell(Buffer *out, const char *body, size_t length, NotebookCell *cell, unsigned ordinal) {
    if (!cell && !length) return;
    if (out->data[out->size - 1] != '[') append(out, ",", 1);
    if (cell) {
        const char *hash = digest_hex(digest(cell->name, strlen(cell->name)));
        q_write(out, format("{\"id\":\"q-%.32s\",\"cell_type\":\"code\",\"metadata\":"
                            "{\"language\":\"quicksand\",\"quicksand\":{\"name\":", hash));
        json_quote(out, cell->name);
        q_write(out, "}},\"execution_count\":null,\"outputs\":[],\"source\":");
    } else {
        q_write(out, format("{\"id\":\"markdown-%u\",\"cell_type\":\"markdown\","
                            "\"metadata\":{},\"source\":", ordinal));
    }
    json_quote(out, slice(body, length));
    append(out, "}", 1);
}

Buffer notebook_export(Source *source) {
    Buffer out = {0};
    q_write(&out, "{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{\"kernelspec\":"
                  "{\"name\":\"quicksand\",\"display_name\":\"Quicksand\",\"language\":\"quicksand\"},"
                  "\"language_info\":{\"name\":\"quicksand\"}},\"cells\":[");
    unsigned pos = 0;
    Notebook *book = source->book;
    for (unsigned i = 0; i < book->count; ++i) {
        NotebookCell *cell = book->cells + i;
        add_cell(&out, source->bytes + pos, cell->open - pos, NULL, i);
        add_cell(&out, source->bytes + cell->start, cell->end - cell->start, cell, i);
        pos = cell->close;
    }
    add_cell(&out, source->bytes + pos, source->length - pos, NULL, book->count);
    q_write(&out, "]}\n");
    if (out.size > MAX_SOURCE) fatal("exported notebook exceeds input limit");
    return out;
}

static void prose(Buffer *out, const char *bytes, size_t length) {
    if (!length) return;
    q_write(out, "<pre>");
    html_text(out, bytes, length);
    q_write(out, "</pre>\n");
}

Buffer notebook_html(Source *source, const char *bundle) {
    const char *record = bundle ? notebook_record(source, bundle) : NULL;
    Buffer out = {0};
    q_write(&out, "<!doctype html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">"
                  "<meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none'; base-uri 'none'\">"
                  "<title>Quicksand notebook</title></head><body><main>\n");
    unsigned pos = 0;
    for (unsigned i = 0; i < source->book->count; ++i) {
        NotebookCell *cell = source->book->cells + i;
        prose(&out, source->bytes + pos, cell->open - pos);
        q_write(&out, format("<section id=\"cell-%s\"><h2>%s</h2><pre><code>", cell->name, cell->name));
        html_text(&out, source->bytes + cell->start, cell->end - cell->start);
        q_write(&out, record ? "</code></pre></section>\n" : "</code></pre><p>Output omitted.</p></section>\n");
        pos = cell->close;
    }
    prose(&out, source->bytes + pos, source->length - pos);
    if (record) {
        q_write(&out, "<section id=\"output\"><h2>Recorded output for the complete run</h2><pre>");
        html_text(&out, record, strlen(record));
        q_write(&out, "</pre></section>\n");
    } else if (bundle) q_write(&out, "<p>Stale output omitted.</p>\n");
    q_write(&out, "</main></body></html>\n");
    return out;
}

static bool extension(const char *path, const char *suffix) {
    size_t n = strlen(path), m = strlen(suffix);
    return n > m && !strcmp(path + n - m, suffix);
}

int notebook_exchange(int argc, char **argv, bool document) {
    bool importing = !document && !strcmp(argv[2], "import"), html = document, chosen = false;
    char *path = NULL, *output = NULL;
    const char *bundle = NULL;
    for (int i = document ? 2 : 3; i < argc; ++i) {
        char *arg = argv[i];
        if (!strcmp(arg, "-o") || !strcmp(arg, "--out")) {
            if (output || ++i >= argc || !*argv[i]) fatal("expected one notebook output path");
            output = argv[i];
        } else if (!importing && (!strcmp(arg, "--bundle") || !strncmp(arg, "--bundle=", 9))) {
            const char *file = arg[8] ? arg + 9 : ++i < argc ? argv[i] : NULL;
            if (bundle || !file || !*file || *file == '-') fatal("expected one notebook output bundle");
            bundle = file;
        } else if (!importing && !document && (!strcmp(arg, "--html") || !strcmp(arg, "--ipynb"))) {
            if (chosen) fatal("expected one notebook export format");
            html = !strcmp(arg, "--html");
            chosen = true;
        } else if (*arg == '-') fatal("unknown notebook option '%s'", arg);
        else if (path) fatal("expected a single notebook path");
        else path = arg;
    }
    const char *input = importing ? ".ipynb" : ".q.md";
    if (bundle && !html) fatal("recorded outputs can only be rendered as static HTML");
    if (!path || !extension(path, input)) fatal("expected a %s notebook", input);
    const char *suffix = importing ? ".q.md" : html ? ".html" : ".ipynb";
    if (!output && !document)
        output = format("%.*s%s", (int)(strlen(path) - strlen(input)), path, suffix);
    if (output && !extension(output, suffix)) fatal("expected %s notebook output", suffix);
    Source *source = allocate(sizeof(Source));
    *source = read_source(path);
    Buffer result;
    if (importing) result = notebook_import(source, output);
    else {
        notebook_open(source);
        result = html ? notebook_html(source, bundle) : notebook_export(source);
    }
    if (output) write_new(output, result, NULL, (Buffer){0});
    else if (fwrite(result.data, 1, result.size, stdout) != result.size || fflush(stdout))
        fatal("cannot write rendered notebook");
    return 0;
}
