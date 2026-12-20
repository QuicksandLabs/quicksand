#include "query_plan.h"
#include <stdio.h>

static void escaped(Buffer *out, const char *text, bool json) {
    const unsigned char *s = (const unsigned char *)text;
    size_t n = strlen(text);
    if (json) append(out, "\"", 1);
    for (size_t i = 0; i < n;) {
        unsigned c = s[i];
        if (c == '\t') q_write(out, "\\t");
        else if (c == '\r') q_write(out, "\\r");
        else if (c == '\n') q_write(out, "\\n");
        else if (c == '"' && json) q_write(out, "\\\"");
        else if (c == '\\') q_write(out, "\\\\");
        else if (c < 32 || c == 127) {
            char buffer[7];
            snprintf(buffer, sizeof(buffer), "\\u%04x", c);
            append(out, buffer, 6);
        } else {
            size_t width = scalar_width(s + i, n - i);
            if (!width) q_write(out, "\\ufffd");
            else {
                append(out, s + i, width);
                i += width;
                continue;
            }
        }
        ++i;
    }
    if (json) append(out, "\"", 1);
}

static void write_json(Buffer *out, QValue v, unsigned depth) {
    if (depth > Q_MAX_DEPTH) fatal("query result exceeds array nesting limit");
    if (v.type == QT_TEXT) escaped(out, v.data.text, true);
    else if (v.type == QT_LIST) {
        const QList *list = v.data.list;
        append(out, "[", 1);
        for (unsigned i = 0; i < list->count; ++i) {
            if (i) append(out, ",", 1);
            write_json(out, list->items[i], depth + 1);
        }
        append(out, "]", 1);
    } else q_write(out, q_render(v));
}

const char *q_render(QValue v) {
    switch (v.type) {
    case QT_NULL: return "null";
    case QT_BOOL: return v.data.integer ? "true" : "false";
    case QT_INT: return format("%lld", (long long)v.data.integer);
    case QT_REAL: return format("%.17g", v.data.real);
    case QT_TEXT: return v.data.text;
    case QT_LIST: {
        Buffer out = {0};
        write_json(&out, v, 0);
        return q_finish(&out);
    }
    }
    fatal("invalid query output type");
}

void q_json_string(Buffer *out, const char *text) {
    escaped(out, text, true);
}

void q_json_table(Buffer *out, const QTable *table) {
    const char *labels[Q_MAX_COLUMNS];
    for (unsigned i = 0; i < table->width; ++i) {
        const char *name = table->columns[i].name;
        labels[i] = name;
        unsigned suffix = 2;
        for (unsigned j = 0; j < i;) {
            if (q_same(labels[i], labels[j])) {
                labels[i] = format("%s_%u", name, suffix++);
                j = 0;
            } else ++j;
        }
    }
    append(out, "[", 1);
    for (unsigned i = 0; i < table->count; ++i) {
        if (i) append(out, ",", 1);
        append(out, "{", 1);
        for (unsigned j = 0; j < table->width; ++j) {
            if (j) append(out, ",", 1);
            escaped(out, labels[j], true);
            append(out, ":", 1);
            write_json(out, q_get(table, i, j), 0);
        }
        append(out, "}", 1);
    }
    append(out, "]", 1);
}

static void csv_cell(Buffer *out, QValue value) {
    if (value.type == QT_NULL) return;
    const char *text = q_render(value);
    if (*text && !strpbrk(text, ",\"\r\n")) {
        q_write(out, text);
        return;
    }
    append(out, "\"", 1);
    while (*text) {
        if (*text == '"') append(out, "\"", 1);
        append(out, text++, 1);
    }
    append(out, "\"", 1);
}

static void delimited(Buffer *out, const QTable *table, bool csv) {
    for (unsigned i = 0; i <= table->count; ++i) {
        for (unsigned j = 0; j < table->width; ++j) {
            if (j) append(out, csv ? "," : "\t", 1);
            QValue v = i ? q_get(table, i - 1, j) : q_text(table->columns[j].name);
            if (csv) csv_cell(out, v);
            else if (v.type) escaped(out, q_render(v), false);
            else q_write(out, "\\N");
        }
        q_write(out, csv ? "\r\n" : "\n");
    }
}

static void human_table(Buffer *out, const QTable *table) {
    size_t widths[Q_MAX_COLUMNS] = {0};
    for (unsigned j = 0; j < table->width; ++j) {
        size_t width = strlen(table->columns[j].name);
        for (unsigned i = 0; i < table->count && width < 64; ++i) {
            size_t n = strlen(q_render(q_get(table, i, j)));
            if (n > width) width = n;
        }
        widths[j] = width < 64 ? width : 64;
    }
    for (unsigned i = 0; i <= table->count; ++i) {
        for (unsigned j = 0; j < table->width; ++j) {
            if (j) q_write(out, " | ");
            size_t start = out->size;
            QValue v = i ? q_get(table, i - 1, j) : q_text(table->columns[j].name);
            escaped(out, q_render(v), false);
            if (j + 1 != table->width)
                while (out->size - start < widths[j]) append(out, " ", 1);
        }
        append(out, "\n", 1);
        if (!i) {
            for (unsigned j = 0; j < table->width; ++j) {
                if (j) q_write(out, "-+-");
                for (size_t n = 0; n < widths[j]; ++n) append(out, "-", 1);
            }
            append(out, "\n", 1);
        }
    }
}

Buffer q_format(const QTable *table, const char *mode) {
    Buffer out = {0};
    if (!mode || q_same(mode, "table")) human_table(&out, table);
    else if (q_same(mode, "csv")) delimited(&out, table, true);
    else if (q_same(mode, "text")) delimited(&out, table, false);
    else if (q_same(mode, "json")) {
        q_json_table(&out, table);
        append(&out, "\n", 1);
    }
    else fatal("unknown query format '%s', choose json, csv, text or table", mode);
    return out;
}
