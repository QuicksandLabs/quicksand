#include "source_queue.h"
#include "cache.h"
#include "pipeline.h"
#include "server_workspace.h"
#include "work.h"
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

enum { BATCH_BYTES = 8 << 20, MINIMUM_BYTES = 64 << 10, LEX_BYTES = 16 << 10, HASH_BYTES = 64 << 10 };

typedef struct {
    char *path;
    Token *site;
    Module *module;
    bool valid;
} Input;

typedef struct SourceQueue {
    Input inputs[MAX_FILES];
    unsigned count, start;
} SourceQueue;

static bool current(Module *m) {
    int fd = source_open(m->source.path);
    if (fd < 0) return false;
    struct stat st;
    size_t size = m->source.length;
    bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size == (off_t)size;
    Hash h = hash_start();
    unsigned char bytes[32768];
    while (ok) {
        ssize_t n = read(fd, bytes, sizeof(bytes));
        if (n < 0 && errno == EINTR) continue;
        if (!n) break;
        if (n < 0 || h.length + (size_t)n > size) ok = false;
        else hash_bytes(&h, bytes, (size_t)n);
    }
    return !close(fd) && ok && h.length == size && same_digest(m->fingerprint, hash_end(&h));
}

static void validate(Program *p, unsigned index) {
    Input *input = p->source_queue->inputs + index;
    input->valid = current(input->module);
}

bool current_inputs(Program *p, Module *modules) {
    if (snapshot_active() || !modules) return false;
    size_t bytes = 0, largest = 0;
    unsigned count = 0;
    for (Module *m = modules; m; m = m->next) {
        if (++count > MAX_FILES || m->source.length > MAX_SOURCE) return false;
        bytes += m->source.length;
        if (m->source.length > largest) largest = m->source.length;
    }
    if (p->jobs < 2 || bytes - largest < HASH_BYTES) {
        for (Module *m = modules; m; m = m->next)
            if (!current(m)) return false;
        return true;
    }
    SourceQueue queue = {0};
    for (Module *m = modules; m; m = m->next) queue.inputs[queue.count++].module = m;
    Program work = {.jobs = p->jobs, .source_queue = &queue};
    parallel_files(&work, count, (unsigned)(bytes / HASH_BYTES), validate);
    finish_pool(&work);
    for (unsigned i = 0; i < count; ++i)
        if (!queue.inputs[i].valid) return false;
    return true;
}

static Module *load_source(Program *p, const char *path) {
    Module *m = allocate(sizeof(Module));
    m->source = read_source(path);
    if (p->cache || p->querying) m->fingerprint = digest(m->source.bytes, m->source.length);
    return m;
}

static Input *queued(SourceQueue *queue, const char *path) {
    if (!queue) return NULL;
    for (unsigned i = 0; i < queue->count; ++i)
        if (!strcmp(queue->inputs[i].path, path)) return queue->inputs + i;
    return NULL;
}

Module *read_module(Program *p, const char *path) {
    Input *input = queued(p->source_queue, path);
    return input && input->module ? input->module : load_source(p, path);
}

char *planned_path(Program *p, Token *site) {
    SourceQueue *queue = p->source_queue;
    if (!site || !queue) return NULL;
    for (unsigned i = 0; i < queue->count; ++i)
        if (queue->inputs[i].site == site) return queue->inputs[i].path;
    return NULL;
}

static bool reachable(Program *p, SourceQueue *queue, const char *document) {
    Program preview = {.work_root = import_root(p)};
    size_t bytes = 0;
    for (unsigned i = 0; i < queue->count; ++i) {
        if (memory_reserved() > (384u << 20) || bytes > (64u << 20)) return false;
        Input *input = queue->inputs + i;
        Module *m = input->module = load_source(p, input->path);
        bytes += m->source.length;
        if (!memchr(m->source.bytes, '#', m->source.length)) continue;
        m->tokens = lex(&m->source);
        Token *end = m->tokens.data + m->tokens.count - 1;
        for (Token *t = m->tokens.data; end - t >= 3; ++t) {
            if (!is(t, "#") || (!is(t + 1, "from") && !is(t + 1, "import"))) continue;
            Token *site = t + 2;
            if (site->kind != STRING) continue;
            char *path = resolve_source(&preview, import_path(&preview, site), site);
            if (!strcmp(path, document)) return true;
            if (queued(queue, path)) continue;
            if (queue->count == MAX_FILES) return false;
            queue->inputs[queue->count++] = (Input){.path = path, .site = site};
        }
    }
    return false;
}

static bool project_depends_on(Program *p, SourceQueue *queue, const char *document, Failure *failure) {
    Failure *outer = catch_errors(failure);
    if (setjmp(failure->resume)) {
        catch_errors(outer);
        return false;
    }
    bool found = reachable(p, queue, document);
    catch_errors(outer);
    return found;
}

const char *project_source(Program *p, const char *entry, const char *document) {
    const Workspace *workspace = source_workspace();
    char path[PATH_MAX];
    if (!workspace || !workspace_path(workspace, entry, path) || !strcmp(path, document)) return document;
    SourceQueue *queue = allocate(sizeof(SourceQueue));
    queue->inputs[queue->count++].path = slice(path, strlen(path));
    Failure failure;
    if (!project_depends_on(p, queue, document, &failure)) return document;
    p->source_queue = queue;
    return queue->inputs[0].path;
}

static void read_checked(Program *p, Input *input, Failure *failure) {
    Failure *outer = catch_errors(failure);
    if (!setjmp(failure->resume)) {
        Module *m = load_source(p, input->path);
        m->tokens = lex(&m->source);
        input->module = m;
    }
    catch_errors(outer);
}

static void read_file(Program *p, unsigned index) {
    Failure failure;
    SourceQueue *queue = p->source_queue;
    read_checked(p, queue->inputs + queue->start + index, &failure);
}

static unsigned leading_imports(Tokens tokens, Token **sites) {
    Token *at = tokens.data, *end = tokens.data + tokens.count - 1;
    unsigned count = 0;
    while (end - at >= 3 && count < MAX_FILES) {
        if (!is(at, "#") || (at != tokens.data && !at->newline)) break;
        if (!is(at + 1, "from") && !is(at + 1, "import")) break;
        Token *path = at + 2;
        if (path->kind == STRING) sites[count++] = path;
        else if (!is(path, "<")) break;
        at = path + 1;
        while (at < end && !at->newline) ++at;
    }
    return count;
}

static size_t source_bytes(const char *path) {
    Source source;
    if (source_overlay(path, &source)) return source.length;
    struct stat st;
    if (!source_workspace())
        return !lstat(path, &st) && S_ISREG(st.st_mode) && st.st_size > 0 ? (size_t)st.st_size : 0;
    int fd = source_open(path);
    if (fd < 0) return 0;
    bool valid = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0;
    close(fd);
    return valid ? (size_t)st.st_size : 0;
}

static bool loaded(Program *p, const char *path) {
    for (Module *m = p->modules; m; m = m->next)
        if (!strcmp(m->source.path, path)) return true;
    return false;
}

static size_t plan(Program *p, Token **sites, unsigned count, Failure *failure) {
    Program preview = {.work_root = import_root(p)};
    SourceQueue *queue = p->source_queue;
    size_t bytes = 0;
    Failure *outer = catch_errors(failure);
    if (setjmp(failure->resume)) {
        catch_errors(outer);
        return 0;
    }
    for (unsigned i = 0; i < count && queue->count < MAX_FILES; ++i) {
        Token *site = sites[i];
        char *path = resolve_source(&preview, import_path(&preview, site), site);
        if (loaded(p, path) || queued(queue, path)) continue;
        size_t length = source_bytes(path);
        if (!length || length > BATCH_BYTES - bytes) continue;
        bytes += length;
        queue->inputs[queue->count++] = (Input){.path = path, .site = site};
    }
    catch_errors(outer);
    return bytes;
}

void read_imports(Program *p, Module *m) {
    const Workspace *workspace = source_workspace();
    if (watching() || p->notebook_tests || m->source.book ||
        (workspace && (workspace->read_snapshot || workspace->markers))) return;
    Token *sites[MAX_FILES];
    unsigned count = leading_imports(m->tokens, sites);
    if (count < 2) return;
    if (!p->source_queue) p->source_queue = allocate(sizeof(SourceQueue));
    SourceQueue *queue = p->source_queue;
    queue->start = queue->count;
    Failure failure;
    size_t bytes = plan(p, sites, count, &failure);
    unsigned tasks = queue->count - queue->start;
    if (!bytes) queue->count = queue->start;
    else if (tasks > 1 && bytes >= MINIMUM_BYTES)
        parallel_files(p, tasks, (unsigned)(bytes / LEX_BYTES), read_file);
}
