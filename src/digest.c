#include "compiler.h"
#include <string.h>

#if defined(__x86_64__)
#include <cpuid.h>
#include <immintrin.h>
#include <stdatomic.h>
#endif

static const uint32_t constants[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

static uint32_t rotate(uint32_t word, unsigned n) {
    return word >> n | word << (32 - n);
}

static inline void round_word(uint32_t a, uint32_t b, uint32_t c, uint32_t *d,
                              uint32_t e, uint32_t f, uint32_t g, uint32_t *h, uint32_t term) {
    uint32_t s1 = rotate(e, 6) ^ rotate(e, 11) ^ rotate(e, 25);
    uint32_t choice = g ^ (e & (f ^ g));
    uint32_t t1 = *h + s1 + choice + term;
    uint32_t s0 = rotate(a, 2) ^ rotate(a, 13) ^ rotate(a, 22);
    uint32_t majority = (a & b) ^ (c & (a ^ b));
    *d += t1;
    *h = t1 + s0 + majority;
}

static void scalar_words(Hash *hash, const uint32_t *w) {
    uint32_t *v = hash->state;
    uint32_t a = v[0], b = v[1], c = v[2], d = v[3], e = v[4], f = v[5], g = v[6], h = v[7];
    for (unsigned i = 0; i < 64; i += 8) {
        round_word(a, b, c, &d, e, f, g, &h, constants[i] + w[i]);
        round_word(h, a, b, &c, d, e, f, &g, constants[i + 1] + w[i + 1]);
        round_word(g, h, a, &b, c, d, e, &f, constants[i + 2] + w[i + 2]);
        round_word(f, g, h, &a, b, c, d, &e, constants[i + 3] + w[i + 3]);
        round_word(e, f, g, &h, a, b, c, &d, constants[i + 4] + w[i + 4]);
        round_word(d, e, f, &g, h, a, b, &c, constants[i + 5] + w[i + 5]);
        round_word(c, d, e, &f, g, h, a, &b, constants[i + 6] + w[i + 6]);
        round_word(b, c, d, &e, f, g, h, &a, constants[i + 7] + w[i + 7]);
    }
    v[0] += a;
    v[1] += b;
    v[2] += c;
    v[3] += d;
    v[4] += e;
    v[5] += f;
    v[6] += g;
    v[7] += h;
}

static void scalar_block(Hash *hash, const unsigned char *p) {
    uint32_t w[64];
    for (unsigned i = 0; i < 16; ++i) {
        w[i] = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
        p += 4;
    }
    for (unsigned i = 16; i < 64; ++i) {
        uint32_t x = w[i - 15], y = w[i - 2];
        uint32_t s0 = rotate(x, 7) ^ rotate(x, 18) ^ (x >> 3);
        uint32_t s1 = rotate(y, 17) ^ rotate(y, 19) ^ (y >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    scalar_words(hash, w);
}

#if defined(__x86_64__)
static bool supports_sha(void) {
    enum { PORTABLE = 1, NATIVE };
    static atomic_uchar mode;
    unsigned char current = atomic_load_explicit(&mode, memory_order_relaxed);
    if (!current) {
        unsigned a, b, c, d;
        bool supported = __get_cpuid(1, &a, &b, &c, &d) && (c & bit_SSSE3) &&
                         __get_cpuid_count(7, 0, &a, &b, &c, &d) && (b & bit_SHA);
        current = supported ? NATIVE : PORTABLE;
        atomic_store_explicit(&mode, current, memory_order_relaxed);
    }
    return current == NATIVE;
}

static inline __m128i load128(const void *p) {
    __m128i result;
    memcpy(&result, p, sizeof(result));
    return result;
}

__attribute__((target("sha,ssse3")))
static inline void four_rounds(__m128i *abef, __m128i *cdgh, __m128i words, unsigned offset) {
    __m128i terms = _mm_add_epi32(words, load128(constants + offset));
    *cdgh = _mm_sha256rnds2_epu32(*cdgh, *abef, terms);
    *abef = _mm_sha256rnds2_epu32(*abef, *cdgh, _mm_shuffle_epi32(terms, 0x0e));
}

__attribute__((target("sha,ssse3")))
static inline __m128i schedule(__m128i a, __m128i b, __m128i c, __m128i d) {
    __m128i partial = _mm_sha256msg1_epu32(a, b);
    return _mm_sha256msg2_epu32(_mm_add_epi32(partial, _mm_alignr_epi8(d, c, 4)), d);
}

__attribute__((target("sha,ssse3")))
static void native_blocks(Hash *hash, const unsigned char *p, size_t count) {
    const __m128i big_endian = _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
    __m128i left = _mm_shuffle_epi32(load128(hash->state), 0xb1);
    __m128i right = _mm_shuffle_epi32(load128(hash->state + 4), 0xb1);
    __m128i abef = _mm_unpacklo_epi64(right, left);
    __m128i cdgh = _mm_unpackhi_epi64(right, left);
    for (size_t n = 0; n < count; ++n, p += 64) {
        __m128i previous_abef = abef, previous_cdgh = cdgh;
        __m128i a = _mm_shuffle_epi8(load128(p), big_endian);
        __m128i b = _mm_shuffle_epi8(load128(p + 16), big_endian);
        __m128i c = _mm_shuffle_epi8(load128(p + 32), big_endian);
        __m128i d = _mm_shuffle_epi8(load128(p + 48), big_endian);
        four_rounds(&abef, &cdgh, a, 0);
        four_rounds(&abef, &cdgh, b, 4);
        four_rounds(&abef, &cdgh, c, 8);
        four_rounds(&abef, &cdgh, d, 12);
        for (unsigned i = 16; i < 64; i += 16) {
            a = schedule(a, b, c, d);
            four_rounds(&abef, &cdgh, a, i);
            b = schedule(b, c, d, a);
            four_rounds(&abef, &cdgh, b, i + 4);
            c = schedule(c, d, a, b);
            four_rounds(&abef, &cdgh, c, i + 8);
            d = schedule(d, a, b, c);
            four_rounds(&abef, &cdgh, d, i + 12);
        }
        abef = _mm_add_epi32(abef, previous_abef);
        cdgh = _mm_add_epi32(cdgh, previous_cdgh);
    }
    left = _mm_shuffle_epi32(_mm_unpackhi_epi64(abef, cdgh), 0xb1);
    right = _mm_shuffle_epi32(_mm_unpacklo_epi64(abef, cdgh), 0xb1);
    memcpy(hash->state, &left, sizeof(left));
    memcpy(hash->state + 4, &right, sizeof(right));
}

__attribute__((target("avx2")))
static inline __m256i small_sigma0(__m256i v) {
    __m256i a = _mm256_xor_si256(_mm256_srli_epi32(v, 7), _mm256_slli_epi32(v, 25));
    __m256i b = _mm256_xor_si256(_mm256_srli_epi32(v, 18), _mm256_slli_epi32(v, 14));
    return _mm256_xor_si256(_mm256_xor_si256(a, b), _mm256_srli_epi32(v, 3));
}

__attribute__((target("avx2")))
static inline __m256i small_sigma1(__m256i v) {
    __m256i a = _mm256_xor_si256(_mm256_srli_epi32(v, 17), _mm256_slli_epi32(v, 15));
    __m256i b = _mm256_xor_si256(_mm256_srli_epi32(v, 19), _mm256_slli_epi32(v, 13));
    return _mm256_xor_si256(_mm256_xor_si256(a, b), _mm256_srli_epi32(v, 10));
}

__attribute__((target("avx2")))
static inline __m256i pair_words(__m256i a, __m256i b, __m256i c, __m256i d) {
    __m256i terms = _mm256_add_epi32(a, _mm256_alignr_epi8(d, c, 4));
    __m256i first = small_sigma0(_mm256_alignr_epi8(b, a, 4));
    __m256i second = small_sigma1(_mm256_srli_si256(d, 8));
    __m256i partial = _mm256_add_epi32(terms, _mm256_add_epi32(first, second));
    return _mm256_add_epi32(partial, small_sigma1(_mm256_slli_si256(partial, 8)));
}

__attribute__((target("avx2")))
static inline void store_pair(uint32_t *words, __m256i pair) {
    __m128i a = _mm256_castsi256_si128(pair), b = _mm256_extracti128_si256(pair, 1);
    memcpy(words, &a, 16);
    memcpy(words + 64, &b, 16);
}

__attribute__((target("avx2")))
static void paired_blocks(Hash *hash, const unsigned char *p, size_t count) {
    const __m128i order = _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12);
    const __m256i big_endian = _mm256_broadcastsi128_si256(order);
    for (size_t n = 0; n < count; ++n, p += 128) {
        uint32_t words[128];
        __m256i input[4];
        for (unsigned i = 0; i < 4; ++i) {
            __m256i v = _mm256_set_m128i(load128(p + 64 + 16 * i), load128(p + 16 * i));
            input[i] = _mm256_shuffle_epi8(v, big_endian);
            store_pair(words + 4 * i, input[i]);
        }
        __m256i a = input[0], b = input[1], c = input[2], d = input[3];
        for (unsigned i = 16; i < 64; i += 16) {
            a = pair_words(a, b, c, d);
            store_pair(words + i, a);
            b = pair_words(b, c, d, a);
            store_pair(words + i + 4, b);
            c = pair_words(c, d, a, b);
            store_pair(words + i + 8, c);
            d = pair_words(d, a, b, c);
            store_pair(words + i + 12, d);
        }
        scalar_words(hash, words);
        scalar_words(hash, words + 64);
    }
}
#endif

static void compress(Hash *hash, const unsigned char *p, size_t count) {
#if defined(__x86_64__)
    if (supports_sha()) {
        native_blocks(hash, p, count);
        return;
    }
    if (count >= 2 && __builtin_cpu_supports("avx2")) {
        paired_blocks(hash, p, count / 2);
        p += count / 2 * 128;
        count &= 1;
    }
#endif
    for (size_t i = 0; i < count; ++i, p += 64) scalar_block(hash, p);
}

Hash hash_start(void) {
    return (Hash){.state = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                            0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19}};
}

void hash_bytes(Hash *hash, const void *data, size_t length) {
    if (!length) return;
    const unsigned char *p = data;
    size_t used = hash->length % 64;
    hash->length += length;
    if (used) {
        size_t take = length < 64 - used ? length : 64 - used;
        memcpy(hash->block + used, p, take);
        if (used + take < 64) return;
        compress(hash, hash->block, 1);
        p += take;
        length -= take;
    }
    if (length >= 64) {
        compress(hash, p, length / 64);
        p += length / 64 * 64;
        length %= 64;
    }
    if (length) memcpy(hash->block, p, length);
}

void hash_field(Hash *hash, const void *data, size_t length) {
    hash_bytes(hash, &length, sizeof(length));
    hash_bytes(hash, data, length);
}

void hash_string(Hash *hash, const char *text) {
    hash_field(hash, text, strlen(text));
}

Digest hash_end(Hash *hash) {
    size_t used = hash->length % 64;
    unsigned char *block = hash->block;
    block[used++] = 0x80;
    if (used > 56) {
        memset(block + used, 0, 64 - used);
        compress(hash, block, 1);
        used = 0;
    }
    memset(block + used, 0, 56 - used);
    uint64_t bits = hash->length * 8;
    for (unsigned j = 0; j < 8; ++j) block[63 - j] = (unsigned char)(bits >> (j * 8));
    compress(hash, block, 1);
    Digest out;
    for (unsigned j = 0; j < 32; ++j)
        out.bytes[j] = (unsigned char)(hash->state[j / 4] >> (24 - j % 4 * 8));
    return out;
}

Digest digest(const void *data, size_t length) {
    Hash hash = hash_start();
    hash_bytes(&hash, data, length);
    return hash_end(&hash);
}

char *digest_hex(Digest value) {
    static const char digits[] = "0123456789abcdef";
    char *out = allocate(65);
    for (size_t i = 0; i < 32; ++i) {
        unsigned byte = value.bytes[i];
        out[2 * i] = digits[byte >> 4];
        out[2 * i + 1] = digits[byte & 15];
    }
    return out;
}
