#include "server_workspace.h"
#include "server_cache.h"
#include "query_data.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    const char *cursor, *end;
} Input;

typedef struct {
    const char *text;
    size_t length;
} Line;

static void change(Workspace *workspace, const char *name, const char *text) {
    char path[PATH_MAX];
    if (!workspace_path(workspace, name, path)) fatal("patch path outside the workspace or not a source file");
    if (!workspace_update(workspace, path, text, NULL)) fatal("invalid or oversized source replacement");
}

void apply_changes(Workspace *workspace, const Json *changes) {
    if (!changes || (changes->type != JSON_OBJECT && changes->type != JSON_ARRAY) || !changes->items)
        fatal("expected source replacements in patch");
    for (const Json *item = changes->items; item; item = item->next) {
        if (changes->type == JSON_ARRAY) {
            const char *path = json_string(item, "path");
            change(workspace, path ? path : json_string(item, "file"), json_string(item, "text"));
        } else {
            if (item->type != JSON_TEXT) fatal("expected patch replacement text");
            change(workspace, item->key, item->text);
        }
    }
}

static bool starts(const Input *in, const char *prefix) {
    size_t length = strlen(prefix);
    return length <= (size_t)(in->end - in->cursor) && !memcmp(in->cursor, prefix, length);
}

static Line line(Input *in) {
    if (in->cursor == in->end) fatal("unexpected end of patch");
    const char *first = in->cursor;
    const char *newline = memchr(first, '\n', (size_t)(in->end - first));
    in->cursor = newline ? newline + 1 : in->end;
    return (Line){first, (size_t)(in->cursor - first)};
}

static char *file_name(Input *in, const char *prefix, const char *git) {
    if (!starts(in, prefix)) fatal("expected '%s' file header in patch", prefix);
    Line header = line(in);
    char *name = slice(header.text + 4, header.length - 4);
    name[strcspn(name, "\t\r\n")] = 0;
    if (!strncmp(name, git, 2)) name += 2;
    if (!*name) fatal("empty patch path");
    return name;
}

static unsigned decimal(const char **s) {
    if (**s < '0' || **s > '9') fatal("expected patch line number");
    unsigned result = 0;
    do {
        result = result * 10 + (unsigned)(*(*s)++ - '0');
        if (result > MAX_SOURCE + 1) fatal("patch line number out of range");
    } while (**s >= '0' && **s <= '9');
    return result;
}

static unsigned hunk_range(const char **s, char sign, unsigned *count) {
    if (**s != sign) fatal("invalid patch range");
    ++*s;
    unsigned start = decimal(s);
    *count = 1;
    if (**s == ',') {
        ++*s;
        *count = decimal(s);
    }
    if (!start && *count) fatal("invalid initial patch line");
    return *count ? start - 1 : start;
}

static void emit_line(Buffer *out, Line data) {
    if (data.length > MAX_SOURCE - out->size) fatal("patched source exceeds size limit");
    append(out, data.text, data.length);
}

static void apply_file(Workspace *workspace, Input *patch) {
    const char *old = file_name(patch, "--- ", "a/");
    const char *next = file_name(patch, "+++ ", "b/");
    bool create = !strcmp(old, "/dev/null"), remove_file = !strcmp(next, "/dev/null");
    if ((create && remove_file) || (!create && !remove_file && strcmp(old, next)))
        fatal("patch must name one source path per file");
    char path[PATH_MAX];
    if (!workspace_path(workspace, create ? next : old, path)) fatal("invalid patch file path");
    Source source;
    if (create) {
        struct stat st;
        if (!lstat(path, &st) || errno != ENOENT || workspace_find(workspace, path))
            fatal("patch would replace an existing file");
        source = (Source){path, "", 0, NULL};
    } else source = read_source(path);
    Input original = {source.bytes, source.bytes + source.length};
    Buffer out = {0};
    unsigned consumed = 0, emitted = 0;
    if (!starts(patch, "@@ ")) fatal("expected a unified diff hunk");
    while (starts(patch, "@@ ")) {
        Line header = line(patch);
        const char *s = slice(header.text + 3, header.length - 3);
        unsigned a, b;
        unsigned before = hunk_range(&s, '-', &a);
        if (*s != ' ') fatal("invalid patch hunk header");
        ++s;
        unsigned after = hunk_range(&s, '+', &b);
        if (strncmp(s, " @@", 3) || before < consumed) fatal("invalid or overlapping patch hunk");
        while (consumed < before) {
            emit_line(&out, line(&original));
            ++consumed;
            ++emitted;
        }
        if (emitted != after) fatal("patch hunk output position mismatch");
        while (a || b) {
            Line raw = line(patch);
            char marker = *raw.text;
            if (marker != ' ' && marker != '+' && marker != '-') fatal("invalid patch hunk line");
            Line content = {raw.text + 1, raw.length - 1};
            if (starts(patch, "\\ No newline at end of file")) {
                line(patch);
                if (!content.length || content.text[content.length - 1] != '\n') fatal("invalid newline marker");
                --content.length;
            }
            if (marker != '+') {
                if (!a) fatal("patch old-line count mismatch");
                Line prior = line(&original);
                if (prior.length != content.length || memcmp(prior.text, content.text, content.length))
                    fatal("patch context does not match '%s' at line %u", path, consumed + 1);
                ++consumed;
                --a;
            }
            if (marker != '-') {
                if (!b) fatal("patch new-line count mismatch");
                emit_line(&out, content);
                ++emitted;
                --b;
            }
        }
    }
    emit_line(&out, (Line){original.cursor, (size_t)(original.end - original.cursor)});
    if (remove_file && out.size) fatal("partial file deletion in patch");
    if (!workspace_update(workspace, path, q_finish(&out), NULL)) fatal("patched workspace is too large");
    if (remove_file) {
        for (unsigned i = 0; i < workspace->count; ++i)
            if (!strcmp(workspace->documents[i].path, path)) workspace->documents[i].deleted = true;
    }
}

void apply_diff(Workspace *workspace, const char *data, size_t length) {
    if (memchr(data, 0, length)) fatal("embedded NUL in patch");
    Input patch = {data, data + length};
    unsigned files = 0;
    while (patch.cursor < patch.end) {
        if (starts(&patch, "diff --git ") || starts(&patch, "index ") ||
            starts(&patch, "new file mode ") || starts(&patch, "deleted file mode ")) {
            line(&patch);
            continue;
        }
        if (++files > MAX_FILES) fatal("too many patched files");
        apply_file(workspace, &patch);
    }
    if (!files) fatal("empty patch");
}

static Workspace proposed;
static JsonDoc document;

static void release_patch(void) {
    workspace_free(&proposed);
    json_free(&document);
}

static Buffer read_patch(const char *path) {
    int fd = STDIN_FILENO;
    if (strcmp(path, "-")) {
        fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        struct stat st;
        if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode)) fatal("expected a regular patch file");
    }
    Buffer input = {0};
    unsigned char data[16384];
    for (;;) {
        ssize_t n = read(fd, data, sizeof(data));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) fatal("cannot read patch: %s", strerror(errno));
        if (!n) break;
        if (input.size + (size_t)n > MESSAGE_BYTES) fatal("patch exceeds size limit");
        append(&input, data, (size_t)n);
    }
    if (fd != STDIN_FILENO) close(fd);
    if (!input.size) fatal("empty patch");
    return input;
}

void check_patch(const char *entry, const char *patch, bool use_server, const char *root) {
    if (atexit(release_patch)) fatal("cannot register patch cleanup");
    if (!workspace_root(&proposed, root ? root : ".")) fatal("cannot resolve workspace");
    char path[PATH_MAX];
    if (!workspace_path(&proposed, entry, path)) fatal("patch entry must be inside the workspace");
    proposed.readonly = true;
    workspace_enter(&proposed);
    if (use_server) server_read_workspace(&proposed);
    Buffer input = read_patch(patch);
    const char *data = (const char *)input.data;
    size_t i = 0;
    while (i < input.size && strchr(" \n\t\r", data[i])) ++i;
    if (i < input.size && (data[i] == '{' || data[i] == '[')) {
        if (!json_parse(&document, data, input.size)) fatal("%s", document.error);
        const Json *files = json_get(document.root, "files");
        apply_changes(&proposed, files ? files : document.root);
    } else apply_diff(&proposed, data, input.size);
}
