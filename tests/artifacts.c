#include "artifact.h"
#include <assert.h>
#include <elf.h>
#include <stdlib.h>

static uint32_t sample(uint32_t *seed) {
    return *seed = *seed * 1664525u + 1013904223u;
}

static ArtifactKind inspect_bytes(unsigned char *bytes, size_t length) {
    Buffer b = {.data = bytes, .size = length};
    ImageError error = {0};
    Architecture arch = ARCH_AMD64;
    if (length >= sizeof(Elf64_Ehdr)) {
        Elf64_Ehdr h;
        memcpy(&h, bytes, sizeof(h));
        if (h.e_machine == EM_AARCH64) arch = ARCH_AARCH64;
        if (h.e_machine == EM_RISCV) arch = ARCH_RISCV64;
    }
    ArtifactKind result = check_image(b, (Artifact){.arch = arch}, 3, NULL, &error);
    if (!result) assert(error.message && error.offset <= length);
    return result;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    FILE *input = fopen(argv[1], "rb");
    assert(input && !fseek(input, 0, SEEK_END));
    long size = ftell(input);
    assert(size > 128 && size < (1 << 20));
    rewind(input);
    size_t n = (size_t)size;
    unsigned char *raw = malloc(n + 10);
    assert(raw);
    unsigned char *bytes = raw + 3;
    assert(fread(bytes, 1, n, input) == n && !fclose(input));
    ArtifactKind kind = inspect_bytes(bytes, n);
    assert(kind);
    for (size_t i = 0; i < n; ++i) {
        assert(!inspect_bytes(bytes, i));
        bytes[i] ^= 255;
        ArtifactKind altered = inspect_bytes(bytes, n);
        assert(!altered || altered == kind);
        bytes[i] ^= 255;
    }
    uint32_t random = 0x98ca0db4;
    for (unsigned i = 0; i < 20000; ++i) {
        size_t pos = sample(&random) % (n - 7);
        uint64_t old;
        memcpy(&old, bytes + pos, sizeof(old));
        uint64_t value = sample(&random);
        if (i & 1) value = UINT64_MAX - value;
        if (!(i & 7)) value = (i & 8) ? 0 : UINT64_MAX;
        memcpy(bytes + pos, &value, sizeof(value));
        inspect_bytes(bytes, n);
        memcpy(bytes + pos, &old, sizeof(old));
    }
    assert(inspect_bytes(bytes, n) == kind);
    free(raw);
    return 0;
}
