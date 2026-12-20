#include "incremental.h"
#include "work.h"
#include "source_queue.h"
#include "artifact.h"
#include <stdlib.h>

struct Dependency {
    const char *path, *resolved;
    Dependency *next;
};

void cache_input(Program *p, const char *path, const char *resolved) {
    if (!p->cache) return;
    Dependency *d = allocate(sizeof(Dependency));
    d->path = p->inputs ? path : slice(resolved, strlen(resolved));
    d->resolved = slice(resolved, strlen(resolved));
    d->next = p->inputs;
    p->inputs = d;
}

static Token *read_notice(Reader *r) {
    Source *source = allocate(sizeof(Source));
    source->path = read_string(r);
    Token *token = allocate(sizeof(Token));
    token->source = source;
    token->line = (unsigned)read_number(r, MAX_SOURCE + 1);
    token->column = (unsigned)read_number(r, MAX_SOURCE + 1);
    return token;
}

static Digest result_key(Program *p, Buffer manifest) {
    Digest scope = cache_key(p, "result");
    Hash h = hash_start();
    hash_bytes(&h, &scope, sizeof(scope));
    hash_bytes(&h, manifest.data, manifest.size);
    return hash_end(&h);
}

bool restore_result(Program *p, Buffer *image, Buffer *header) {
    if (!p->cache) return false;
    Buffer manifest = cache_load(p, cache_key(p, "manifest"));
    if (!manifest.size) return false;
    Reader r = reader(manifest);
    size_t count = read_number(&r, MAX_FILES);
    Module *modules = NULL;
    for (size_t j = 0; j < count; ++j) {
        Module *m = allocate(sizeof(Module));
        m->source.path = read_string(&r);
        m->source.length = read_number(&r, MAX_SOURCE);
        const unsigned char *hash = take_bytes(&r, sizeof(Digest));
        if (!hash) return false;
        memcpy(&m->fingerprint, hash, sizeof(Digest));
        m->next = modules;
        modules = m;
    }
    if (!current_inputs(p, modules) || (count > 1 && !current_owners(p, &r))) return false;
    while (r.left && !r.invalid) {
        char *path = read_string(&r);
        char *resolved = read_string(&r);
        char *now = realpath(path, NULL);
        if (!now) return false;
        bool same = !strcmp(now, resolved);
        free(now);
        if (!same) return false;
    }
    if (!count || !finished(&r)) return false;
    r = reader(cache_load(p, result_key(p, manifest)));
    if (!r.left) return false;
    unsigned n = (unsigned)read_number(&r, MAX_TOKENS);
    Notice *notes = NULL, **tail = &notes;
    for (unsigned i = 0; i < n && !r.invalid; ++i) {
        Notice *notice = allocate(sizeof(Notice));
        notice->where = read_notice(&r);
        notice->message = read_string(&r);
        *tail = notice;
        tail = &notice->next;
    }
    Buffer code = read_blob(&r), declarations = read_blob(&r), record = read_blob(&r);
    Artifact art = {.arch = p->arch};
    art.kind = (ArtifactKind)read_number(&r, STATIC_ARCHIVE);
    art.entry = read_number(&r, code.size);
    art.data = read_number(&r, code.size);
    art.bss = read_number(&r, 128u << 20);
    if (!finished(&r) || (record.size && record.size != sizeof(Digest)) || art.kind != p->artifact.kind)
        return false;
    if (art.kind) {
        ImageError failure;
        if ((declarations.size != 0) != p->library || !check_image(code, art, p->cpu, NULL, &failure)) return false;
    } else if (art.entry || art.data || art.bss || declarations.size ||
               code.size != (p->querying ? sizeof(Digest) : 0)) return false;
    if (record.size) memcpy(&p->build_record_key, record.data, sizeof(Digest));
    if (p->recording && (!record.size || !cache_present(p, p->build_record_key))) return false;
    for (Notice *notice = notes; notice; notice = notice->next)
        warning(p, notice->where, "%s", notice->message);
    if (p->warnings && p->warnings_as_errors) fatal("warnings treated as errors");
    p->modules = modules;
    p->module_count = (int)count;
    p->artifact = art;
    p->cache_hit = true;
    *image = code;
    *header = declarations;
    return true;
}

void save_result(Program *p, Buffer image, Buffer header) {
    if (!p->cache || image.size + header.size > (90u << 20)) return;
    finish_incremental(p);
    Buffer manifest = {0};
    put_number(&manifest, (unsigned)p->module_count);
    for (Module *m = p->modules; m; m = m->next) {
        put_string(&manifest, m->source.path);
        put_number(&manifest, m->source.length);
        append(&manifest, &m->fingerprint, sizeof(Digest));
    }
    if (p->module_count > 1) save_owners(p, &manifest);
    for (Dependency *d = p->inputs; d; d = d->next) {
        put_string(&manifest, d->path);
        put_string(&manifest, d->resolved);
    }
    Buffer contents = {0};
    put_number(&contents, p->warnings);
    for (Notice *notice = p->notices; notice; notice = notice->next) {
        Token *t = notice->where;
        put_string(&contents, t->source->path);
        put_number(&contents, t->line);
        put_number(&contents, t->column);
        put_string(&contents, notice->message);
        if (contents.size > (4u << 20)) return;
    }
    put_blob(&contents, image.data, image.size);
    put_blob(&contents, header.data, header.size);
    put_blob(&contents, &p->build_record_key, p->recording ? sizeof(Digest) : 0);
    put_number(&contents, p->artifact.kind);
    put_number(&contents, p->artifact.entry);
    put_number(&contents, p->artifact.data);
    put_number(&contents, p->artifact.bss);
    cache_store(p, result_key(p, manifest), contents);
    cache_store(p, cache_key(p, "manifest"), manifest);
}
