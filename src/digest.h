#ifndef QS_DIGEST_H
#define QS_DIGEST_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    unsigned char bytes[32];
} Digest;

typedef struct {
    uint32_t state[8];
    uint64_t length;
    unsigned char block[64];
} Hash;

Hash hash_start(void);
void hash_bytes(Hash *hash, const void *data, size_t length);
void hash_field(Hash *hash, const void *data, size_t length);
void hash_string(Hash *hash, const char *text);
Digest hash_end(Hash *hash);
Digest digest(const void *data, size_t length);
char *digest_hex(Digest value);

#endif
