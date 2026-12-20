#include "compiler.h"
#include <stdio.h>

enum { LIMIT = 1 << 20 };

int main(void) {
    _Alignas(64) static unsigned char data[LIMIT + 63];
    uint32_t header[3];
    for (;;) {
        size_t n = fread(header, 1, sizeof(header), stdin);
        if (!n && feof(stdin)) break;
        if (n != sizeof(header)) return 1;
        unsigned length = header[0], offset = header[1], chunk = header[2];
        if (length > LIMIT || offset >= 64 || !chunk) return 1;
        unsigned char *source = data + offset;
        if (fread(source, 1, length, stdin) != length) return 1;
        Hash hash = hash_start();
        hash_bytes(&hash, NULL, 0);
        for (unsigned at = 0; at < length;) {
            unsigned step = length - at < chunk ? length - at : chunk;
            hash_bytes(&hash, source + at, step);
            at += step;
        }
        Digest single = digest(source, length), streamed = hash_end(&hash);
        if (memcmp(single.bytes, streamed.bytes, sizeof(single.bytes))) return 2;
        if (puts(digest_hex(single)) == EOF) return 1;
    }
    release_all();
    return ferror(stdin) || fflush(stdout);
}
