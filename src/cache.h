#ifndef QS_CACHE_H
#define QS_CACHE_H

#include "compiler.h"

typedef struct {
    const unsigned char *data;
    size_t left;
    bool invalid;
} Reader;

typedef struct {
    Digest key, signature;
    Buffer data;
    bool changed;
} CachePart;

static inline Reader reader(Buffer b) {
    return (Reader){.data = b.data, .left = b.size};
}

static inline bool finished(Reader *r) {
    return !r->invalid && !r->left;
}

static inline const unsigned char *take_bytes(Reader *r, size_t size) {
    if (r->invalid || size > r->left) {
        r->invalid = true;
        return NULL;
    }
    const unsigned char *data = r->data;
    if (size) r->data += size;
    r->left -= size;
    return data;
}

static inline void put_number(Buffer *b, uint64_t x) {
    unsigned char bytes[10];
    size_t n = 0;
    while (x >= 128) {
        bytes[n++] = (unsigned char)(x | 128);
        x >>= 7;
    }
    bytes[n++] = (unsigned char)x;
    append(b, bytes, n);
}

static inline uint64_t read_number(Reader *r, uint64_t limit) {
    uint64_t x = 0;
    for (unsigned i = 0; i <= 63 && r->left; i += 7) {
        unsigned char byte = *r->data++;
        --r->left;
        if (i == 63 && byte > 1) break;
        x |= (uint64_t)(byte & 127) << i;
        if (byte & 128) continue;
        if (x <= limit) return x;
        break;
    }
    r->invalid = true;
    return 0;
}

static inline void put_blob(Buffer *b, const void *data, size_t size) {
    put_number(b, size);
    append(b, data, size);
}

static inline void put_string(Buffer *b, const char *s) {
    put_blob(b, s, strlen(s));
}

static inline Buffer read_blob(Reader *r) {
    size_t size = read_number(r, r->left);
    const unsigned char *data = take_bytes(r, size);
    return (Buffer){.data = (unsigned char *)data, .size = data ? size : 0};
}

static inline char *read_string(Reader *r) {
    Buffer b = read_blob(r);
    if (b.size && memchr(b.data, 0, b.size)) r->invalid = true;
    return slice((const char *)b.data, b.size);
}

static inline bool same_digest(Digest x, Digest y) {
    return !memcmp(x.bytes, y.bytes, sizeof(x));
}

void cache_open(Program *p, const char *path, const char *kind);
void cache_close(Program *p);
void cache_clean(void);
const char *compiler_identity(Program *p, bool remember);
Digest cache_key(Program *p, const char *name);
Buffer cache_load(Program *p, Digest key);
Buffer cache_load_sized(Program *p, Digest key, size_t size);
bool cache_present(Program *p, Digest key);
void cache_store(Program *p, Digest key, Buffer value);
bool cache_local(Program *p);
bool cache_read_part(Program *p, CachePart *part);
void cache_prepare_part(Program *p, CachePart *part, Digest key, Buffer data);
void cache_publish_parts(Program *p, CachePart *parts, unsigned count);
void cache_input(Program *p, const char *path, const char *resolved);
bool restore_result(Program *p, Buffer *image, Buffer *header);
void save_result(Program *p, Buffer image, Buffer header);

#endif
