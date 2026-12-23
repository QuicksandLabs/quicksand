#include "listing.h"
#include "pipeline.h"
#include "x86.h"
#include "image.h"
#include <assert.h>

static X86 instruction(const unsigned char *bytes, size_t size, const char *expected) {
    X86 x;
    char line[192];
    assert(x86_decode(bytes, size, &x));
    assert(x.length && x.length <= size && x.length <= 15 && x.count <= 4);
    assert(x86_render(&x, 0x100, line, sizeof(line)));
    if (expected) {
        assert(x.length == size);
        assert(!strcmp(line, expected));
        assert(!x86_render(&x, 0x100, line, strlen(expected)));
        assert(x86_render(&x, 0x100, line, strlen(expected) + 1));
        assert(!strcmp(line, expected));
    }
    for (size_t k = 0; k < x.length; ++k) {
        X86 truncated;
        assert(!x86_decode(bytes, k, &truncated));
    }
    return x;
}

static size_t helpers(const RuntimeImage *image) {
    size_t instructions = 0;
    assert(!image->blocks[0].length);
    for (unsigned i = 1; i < RT_COUNT; ++i) {
        unsigned id = image->helpers[i];
        assert(id < image->count);
        if (id) assert(image->blocks[id].executable);
    }
    for (unsigned i = 1; i < image->count; ++i) {
        const RuntimeBlock *block = image->blocks + i;
        assert(block->length && block->offset && block->offset < sizeof(runtime_data));
        assert(block->length <= sizeof(runtime_data) - block->offset);
        assert(block->first <= image->link_count && block->count <= image->link_count - block->first);
        for (unsigned j = 0; j < block->count; ++j) {
            const RuntimeLink *link = &image->links[block->first + j];
            assert(link->target && link->target < image->count);
            assert(block->length >= 4 && link->offset <= block->length - 4);
        }
        if (!block->executable) continue;
        assert(block->label < sizeof(runtime_data) && runtime_data[block->label]);
        assert(memchr(runtime_data + block->label, 0, sizeof(runtime_data) - block->label));
        for (size_t j = 0; j < block->length;) {
            X86 x = instruction(runtime_data + block->offset + j, block->length - j, NULL);
            j += x.length;
            ++instructions;
        }
    }
    return instructions;
}

static void boundaries(unsigned char displacement, size_t entry, size_t end, const char *expected) {
    Listing listing = {0};
    Program p = {.listing = &listing, .artifact = {.kind = EXECUTABLE, .data = 12, .entry = entry}};
    unsigned char data[] = {0x00, 0x00, 0xeb, displacement, 0x48, 0x89, 0xd8, 0xc3, 0x00, 0x00, 0x90, 0xc3, 0x00};
    Buffer image = {.data = data, .size = sizeof(data)};
    list_region(&p, 2, end, "start");
    list_region(&p, 10, 12, "finish");
    Failure *failure = allocate(sizeof(*failure));
    Failure *previous = catch_errors(failure);
    if (setjmp(failure->resume)) assert(expected && strstr(failure->message, expected));
    else {
        check_listing(&p, image, false);
        assert(!expected);
    }
    catch_errors(previous);
    release_all();
}

static void random_inputs(void) {
    uint32_t state = 0xff5671ab;
    unsigned char data[23];
    X86 x;
    for (unsigned i = 0; i < 1000000; ++i) {
        for (unsigned j = 0; j < sizeof(data); ++j) {
            state = state * 1664525u + 1013904223u;
            data[j] = (unsigned char)(state >> 24);
        }
        size_t size = state % (sizeof(data) + 1);
        if (!x86_decode(data, size, &x)) continue;
        assert(x.length <= 15 && x.length && x.length <= size && x.count <= 4);
        char text[192];
        assert(x86_render(&x, INT64_MAX, text, sizeof(text)));
        assert(!x86_render(&x, INT64_MIN, text, 1));
        assert(!x86_decode(data, x.length - 1, &x));
    }
    memset(data, 0x66, sizeof(data));
    data[15] = 0x90;
    assert(!x86_decode(data, sizeof(data), &x));
    assert(x86_decode(data + 1, sizeof(data) - 1, &x) && x.length == 15);
}

#define check(expected, ...) instruction((unsigned char[]){__VA_ARGS__}, sizeof((unsigned char[]){__VA_ARGS__}), expected)

int main(void) {
    check("syscall", 0x0f, 0x05);
    check("cpuid", 0x0f, 0xa2);
    check("xgetbv", 0x0f, 0x01, 0xd0);
    check("mov ah, 0xff", 0xb4, 0xff);
    check("mov spl, 0xff", 0x40, 0xb4, 0xff);
    check("movzx r9d, byte [r8+r10*8-0x80]", 0x47, 0x0f, 0xb6, 0x4c, 0xd0, 0x80);
    check("mov rax, qword [rip-0x80000000]", 0x48, 0x8b, 0x05, 0, 0, 0, 0x80);
    check("mov eax, dword [ecx*2+4]", 0x67, 0x8b, 0x04, 0x4d, 4, 0, 0, 0);
    check("lea rax, [rsp]", 0x48, 0x8d, 0x04, 0x24);
    check("cmp eax, -0x4", 0x83, 0xf8, 0xfc);
    check("jne 0xff", 0x75, 0xfd);
    check("call 0x109", 0xe8, 4, 0, 0, 0);
    check("rep movsb", 0xf3, 0xa4);
    check("popcnt r9, r8", 0xf3, 0x4d, 0x0f, 0xb8, 0xc8);
    check("lock cmpxchg qword [rdi+8], rcx", 0xf0, 0x48, 0x0f, 0xb1, 0x4f, 8);
    check("movnti dword [rdx+rcx*4+8], r11d", 0x44, 0x0f, 0xc3, 0x5c, 0x8a, 8);
    check("movnti qword [rdx+rcx*8+8], rax", 0x48, 0x0f, 0xc3, 0x44, 0xca, 8);
    check("sfence", 0x0f, 0xae, 0xf8);
    check("stmxcsr dword [rsp]", 0x0f, 0xae, 0x1c, 0x24);
    check("ldmxcsr dword [rsp+4]", 0x0f, 0xae, 0x54, 0x24, 4);
    X86 invalid;
    assert(!x86_decode((unsigned char[]){0x0f, 0xae, 0xd0}, 3, &invalid));
    assert(!x86_decode((unsigned char[]){0x0f, 0xae, 0x1c}, 3, &invalid));
    assert(!x86_decode((unsigned char[]){0x0f, 0xc3, 0xc0}, 3, &invalid));
    assert(!x86_decode((unsigned char[]){0x66, 0x0f, 0xc3, 0x01}, 4, &invalid));
    assert(!x86_decode((unsigned char[]){0xf0, 0x0f, 0xc3, 0x01}, 4, &invalid));
    check("pextrw edi, xmm5, 4", 0x66, 0x0f, 0xc5, 0xfd, 4);
    check("pextrw r15d, xmm13, 7", 0x66, 0x45, 0x0f, 0xc5, 0xfd, 7);
    check("vpextrw eax, xmm1, 2", 0xc5, 0xf9, 0xc5, 0xc1, 2);
    check("psubusw xmm3, xmm1", 0x66, 0x0f, 0xd9, 0xd9);
    check("paddusb xmm2, oword [rax]", 0x66, 0x0f, 0xdc, 0x10);
    check("pminub xmm0, xmm9", 0x66, 0x41, 0x0f, 0xda, 0xc1);
    check("pavgw xmm1, xmm2", 0x66, 0x0f, 0xe3, 0xca);
    check("pmulhw xmm4, xmm5", 0x66, 0x0f, 0xe5, 0xe5);
    check("pmaxsw xmm6, xmm7", 0x66, 0x0f, 0xee, 0xf7);
    check("vpsubusw xmm3, xmm3, xmm1", 0xc5, 0xe1, 0xd9, 0xd9);
    check("movlps qword [r14+0x478], xmm0", 0x41, 0x0f, 0x13, 0x86, 0x78, 4, 0, 0);
    check("movhpd qword [rax], xmm1", 0x66, 0x0f, 0x17, 0x08);
    assert(!x86_decode((unsigned char[]){0x0f, 0x13, 0xc0}, 3, &invalid));
    assert(!x86_decode((unsigned char[]){0x66, 0x0f, 0xc5, 0x05, 0, 0, 0, 0, 4}, 9, &invalid));
    assert(!x86_decode((unsigned char[]){0xc5, 0xfd, 0xc5, 0xc1, 2}, 5, &invalid));
    assert(!x86_decode((unsigned char[]){0xc5, 0xf1, 0xc5, 0xc1, 2}, 5, &invalid));
    check("vzeroupper", 0xc5, 0xf8, 0x77);
    check("vfmadd213sd xmm0, xmm1, xmm2", 0xc4, 0xe2, 0xf1, 0xa9, 0xc2);
    check("vpmovzxdq ymm0, xmm0", 0xc4, 0xe2, 0x7d, 0x35, 0xc0);
    check("vpslld ymm2, ymm2, 0x1f", 0xc4, 0xe1, 0x6d, 0x72, 0xf2, 0x1f);
    check("vinsertf128 ymm0, ymm0, xmm7, 1", 0xc4, 0xe3, 0x7d, 0x18, 0xc7, 1);
    check("vextracti128 xmm0, ymm1, 1", 0xc4, 0xe3, 0x7d, 0x39, 0xc8, 1);
    check("vaddps zmm8, zmm14, zmm11", 0x62, 0x51, 0x0c, 0x48, 0x58, 0xc3);
    check("vaddps xmm8, xmm14, xmm11", 0x62, 0x51, 0x0c, 0x08, 0x58, 0xc3);
    check("vaddps ymm8, ymm14, ymm11", 0x62, 0x51, 0x0c, 0x28, 0x58, 0xc3);
    check("vmovups xmm0, oword [rbx-0x10]", 0x62, 0xf1, 0x7c, 0x08, 0x10, 0x43, 0xff);
    check("vmovups ymm0, yword [rbx-0x20]", 0x62, 0xf1, 0x7c, 0x28, 0x10, 0x43, 0xff);
    check("vinsertf32x4 ymm0, ymm0, xmm7, 1", 0x62, 0xf3, 0x7d, 0x28, 0x18, 0xc7, 1);
    check("vpcmpd k1, xmm0, xmm1, 0", 0x62, 0xf3, 0x7d, 0x08, 0x1f, 0xc9, 0);
    check("vptestmd k1, xmm9, xmm9", 0x62, 0xd2, 0x35, 0x08, 0x27, 0xc9);
    check("vpaddd xmm10, xmm8, xmm9", 0x62, 0x51, 0x3d, 0x08, 0xfe, 0xd1);
    check("vpmulld xmm8, xmm0, xmm1", 0x62, 0x72, 0x7d, 0x08, 0x40, 0xc1);
    check("vfmadd213sd xmm0, xmm1, xmm2", 0x62, 0xf2, 0xf5, 0x08, 0xa9, 0xc2);
    check("vcmpsd k1, xmm0, xmm1, 2", 0x62, 0xf1, 0xff, 0x08, 0xc2, 0xc9, 2);
    check("vucomisd xmm0, xmm1", 0x62, 0xf1, 0xfd, 0x08, 0x2e, 0xc1);
    check("vcvttsd2si rax, xmm0", 0x62, 0xf1, 0xff, 0x08, 0x2c, 0xc0);
    assert(!x86_decode((unsigned char[]){0x62, 0x51, 0x0c, 0x68, 0x58, 0xc3}, 6, &invalid));
    assert(!x86_decode((unsigned char[]){0x62, 0xf3, 0x7d, 0x08, 0x18, 0xc7, 1}, 7, &invalid));
    assert(!x86_decode((unsigned char[]){0x62, 0xf1, 0xff, 0x28, 0xc2, 0xc9, 2}, 7, &invalid));
    check("vshufpd zmm1, zmm14, zmm14, 0x55", 0x62, 0xd1, 0x8d, 0x48, 0xc6, 0xce, 0x55);
    check("vshufps zmm1, zmm14, zmm14, 0xb1", 0x62, 0xd1, 0x0c, 0x48, 0xc6, 0xce, 0xb1);
    check("vshuff32x4 zmm1, zmm0, zmm0, 0xb1", 0x62, 0xf3, 0x7d, 0x48, 0x23, 0xc8, 0xb1);
    check("vptestmd k1, zmm14, zmm14", 0x62, 0xd2, 0x0d, 0x48, 0x27, 0xce);
    check("kmovw eax, k1", 0xc5, 0xf8, 0x93, 0xc1);
    check("shlx r15, r12, rcx", 0xc4, 0x42, 0xf1, 0xf7, 0xfc);
    check("sarx r8d, r9d, r10d", 0xc4, 0x42, 0x2a, 0xf7, 0xc1);
    check("shrx eax, dword [rdi+8], edx", 0xc4, 0xe2, 0x6b, 0xf7, 0x47, 8);
    assert(!x86_decode((unsigned char[]){0xc4, 0x42, 0xf5, 0xf7, 0xfc}, 5, &invalid));
    check("vsubpd zmm0, zmm1, zmm2", 0x62, 0xf1, 0xf5, 0x48, 0x5c, 0xc2);
    check("vmovups zmm0, zword [rbx-0x40]", 0x62, 0xf1, 0x7c, 0x48, 0x10, 0x43, 0xff);
    check("vmovups zword [rsp+0x123], zmm10", 0x62, 0x71, 0x7c, 0x48, 0x11, 0x94, 0x24, 0x23, 1, 0, 0);
    check("vbroadcastsd zmm0, xmm0", 0x62, 0xf2, 0xfd, 0x48, 0x19, 0xc0);
    check("vextractf32x4 xmm7, zmm0, 2", 0x62, 0xf3, 0x7d, 0x48, 0x19, 0xc7, 2);
    check("vinsertf32x4 zmm14, zmm14, xmm7, 3", 0x62, 0x73, 0x0d, 0x48, 0x18, 0xf7, 3);
    check("vcmpps k1, zmm0, zmm1, 4", 0x62, 0xf1, 0x7c, 0x48, 0xc2, 0xc9, 4);
    check("vpternlogd zmm0{k1}{z}, zmm0, zmm0, 0xff", 0x62, 0xf3, 0x7d, 0xc9, 0x25, 0xc0, 0xff);
    check("vpmovsxdq zmm0, ymm0", 0x62, 0xf2, 0x7d, 0x48, 0x25, 0xc0);
    check("vpsllq zmm2, zmm2, 0x3f", 0x62, 0xf1, 0xed, 0x48, 0x73, 0xf2, 0x3f);
    check("vfmadd213ps zmm1, zmm0, zmm2", 0x62, 0xf2, 0x7d, 0x48, 0xa8, 0xca);
    check("vpbroadcastb zmm7, r10d", 0x62, 0xd2, 0x7d, 0x48, 0x7a, 0xfa);
    check("vpbroadcastb zmm5, byte [rbp+0xc]", 0x62, 0xf2, 0x7d, 0x48, 0x78, 0x6d, 0x0c);
    check("vpcmpeqb k3, zmm1, zword [r11+0x40]", 0x62, 0xd1, 0x75, 0x48, 0x74, 0x5b, 1);
    check("vpcmpub k3, zmm12, zword [rbx], 0", 0x62, 0xf3, 0x1d, 0x48, 0x3e, 0x1b, 0);
    check("kmovq r11, k6", 0xc4, 0x61, 0xfb, 0x93, 0xde);
    check("kmovq k2, r12", 0xc4, 0xc1, 0xfb, 0x92, 0xd4);
    check("kortestq k1, k1", 0xc4, 0xe1, 0xf8, 0x98, 0xc9);
    check("vpmovb2m k0, zmm5", 0x62, 0xf2, 0x7e, 0x48, 0x29, 0xc5);
    check("vmovdqa64 zword [rbp-0x130], zmm5", 0x62, 0xf1, 0xfd, 0x48, 0x7f, 0xad, 0xd0, 0xfe, 0xff, 0xff);
    check("vmovdqa32 zmm0, zword [rax+0x40]", 0x62, 0xf1, 0x7d, 0x48, 0x6f, 0x40, 1);
    check("vmovdqu8 zmm7, zword [r8+0x40]", 0x62, 0xd1, 0x7f, 0x48, 0x6f, 0x78, 1);
    assert(!x86_decode((unsigned char[]){0x62, 0xf1, 0x78, 0x48, 0x58, 0xc3}, 6, &invalid));
    assert(!x86_decode((unsigned char[]){0x62, 0xf1, 0x7c, 0xc8, 0x58, 0xc3}, 6, &invalid));
    boundaries(0, 2, 8, NULL);
    boundaries(6, 2, 8, NULL);
    boundaries(254, 2, 8, NULL);
    boundaries(255, 2, 8, "misses instruction");
    boundaries(1, 2, 8, "misses instruction");
    boundaries(5, 2, 8, "misses instruction");
    boundaries(8, 2, 8, "leaves code");
    boundaries(128, 2, 8, "leaves code");
    boundaries(0, 3, 8, "startup");
    boundaries(0, 2, 6, "truncated");
    boundaries(0, 2, 14, "region");
    size_t count = helpers(&baseline) + helpers(&avx2) + helpers(&team) + helpers(&team_avx2);
    count += helpers(&numa) + helpers(&numa_avx2) + helpers(&numa_team) + helpers(&numa_team_avx2);
    assert(count);
    random_inputs();
    printf("%zu runtime instructions and 1000000 decoder inputs passed\n", count);
    return 0;
}
