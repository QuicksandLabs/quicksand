#include "risc.h"
#include "risc_float.h"
#include "risc_decode.h"
#include <assert.h>
#include <elf.h>

static void failure_outputs(void) {
    Instruction op = {.op = FAIL, .dst = 3, .imm = R_ABSENT, .reasons = ABSENT_MASK};
    assert(valid_failure_output(&op, 2));
    assert(!valid_failure_output(&op, 3));
    op.reasons |= 1u << P_OVERFLOW;
    assert(!valid_failure_output(&op, 2));
    op.reasons = ABSENT_MASK;
    op.a = 1;
    assert(!valid_failure_output(&op, 2));
    op.a = 0;
    op.imm = E_CUSTOM;
    assert(!valid_failure_output(&op, 2));
    op.dst = 0;
    assert(valid_failure_output(&op, 2));
}

static void instructions(bool arm) {
    static const uint32_t a64[] = {
        0x8b020020, 0xcb0600a4, 0x9b057c83, 0x9bc27c20, 0x9b427c20,
        0xd350fc20, 0x937ffc20, 0xd371c020, 0xd3401c20, 0x93407c20,
        0xeb01001f, 0x9a9f17e2, 0x9ac50c83, 0x9ac50883, 0xf90203e1,
        0x395ffc22, 0x92800060, 0xd10083ff, 0x8b3063ff
    };
    static const uint32_t rv64[] = {
        0x00c58533, 0x41078733, 0x02f706b3, 0x02c5b533, 0x02c59533,
        0x0105d513, 0x43f5d513, 0x00f59513, 0x0ff5f513, 0x0005851b,
        0x00b54633, 0x00163613, 0x02f746b3, 0x02f756b3, 0x40b13023,
        0x7ff5c603, 0xffc00513, 0xfe010113, 0x01f10133
    };
    Risc e = {.arm = arm};
    r_binary(&e, ADD, RR_A0, RR_A1, RR_A2);
    r_binary(&e, SUB, RR_A4, RR_A5, RR_A6);
    r_binary(&e, MUL, RR_A3, RR_A4, RR_A5);
    r_binary(&e, R_UMULH, RR_A0, RR_A1, RR_A2);
    r_binary(&e, R_SMULH, RR_A0, RR_A1, RR_A2);
    r_shift(&e, R_LSR, RR_A0, RR_A1, 16);
    r_shift(&e, RIGHT, RR_A0, RR_A1, 63);
    r_shift(&e, LEFT, RR_A0, RR_A1, 15);
    r_extend(&e, RR_A0, RR_A1, 8, true);
    r_extend(&e, RR_A0, RR_A1, 32, false);
    r_set(&e, RC_EQ, RR_A2, RR_A0, RR_A1);
    r_binary(&e, R_SDIV, RR_A3, RR_A4, RR_A5);
    r_binary(&e, R_UDIV, RR_A3, RR_A4, RR_A5);
    r_memory(&e, false, 8, RR_A1, RR_SP, 1024);
    r_memory(&e, true, 1, RR_A2, RR_A1, 2047);
    r_load(&e, RR_A0, UINT64_C(0) - 4);
    r_step(&e, RR_SP, RR_SP, -32);
    r_binary(&e, ADD, RR_SP, RR_SP, RR_IP);
    assert(e.code.size == sizeof(a64) && sizeof(a64) == sizeof(rv64));
    assert(!memcmp(e.code.data, arm ? a64 : rv64, e.code.size));
    Architecture arch = arm ? ARCH_AARCH64 : ARCH_RISCV64;
    for (size_t at = 0; at < e.code.size; at += 4) {
        char line[128];
        RInstruction op;
        assert(risc_decode(arch, e.code.data, 0, e.code.size, at, &op, line, sizeof(line)));
        assert(!op.branch && !op.address && line[0]);
        assert(!risc_decode(arch, e.code.data, 0, e.code.size, at, &op, line, strlen(line)));
        assert(!risc_decode(arch, e.code.data, 0, e.code.size, at + 1, &op, NULL, 0));
        for (size_t n = 0; n < 4; ++n)
            assert(!risc_decode(arch, e.code.data, 0, at + n, at, &op, NULL, 0));
    }
    release_all();
}

static void neon(void) {
    static const uint32_t expected[] = {
        0x4e010c64, 0x4f000405, 0x3cc10507, 0x6e238c41,
        0x4e2028a4, 0x4e6068e6, 0x4eb1b841, 0x4e042c60,
        0xdac01020, 0xdac00062, 0xdac01042, 0x9e670023,
        0x0e205823, 0x0e31b823, 0x0e013c23, 0x9b028403
    };
    Risc e = {.arm = true};
    r_neon(&e, RN_DUP_BYTES, 4, 3, 0);
    r_neon(&e, RN_ZERO_WORDS, 5, 0, 0);
    r_neon(&e, RN_LOAD_BYTES, 7, 8, 0);
    r_neon(&e, RN_EQ_BYTES, 1, 2, 3);
    r_neon(&e, RN_SUM_BYTES, 4, 5, 0);
    r_neon(&e, RN_ACCUMULATE, 6, 7, 0);
    r_neon(&e, RN_SUM_WORDS, 1, 2, 0);
    r_neon(&e, RN_EXTRACT, 0, 3, 0);
    r_arm_clz(&e, RR_A0, RR_A1, false);
    r_arm_clz(&e, RR_A2, RR_A3, true);
    r_float(&e, RF_D_FROM_X, 3, 1, 0, 0);
    r_neon(&e, RN_COUNT_BITS, 3, 1, 0);
    r_neon(&e, RN_SUM_LOWER, 3, 1, 0);
    r_neon(&e, RN_FIRST_BYTE, 3, 1, 0);
    r_msub(&e, RR_A3, RR_A0, RR_A2, RR_A1);
    assert(e.code.size == sizeof(expected) && !memcmp(e.code.data, expected, sizeof(expected)));
    for (size_t at = 0; at < e.code.size; at += 4) {
        char line[128];
        RInstruction op;
        assert(risc_decode(ARCH_AARCH64, e.code.data, 0, e.code.size, at, &op, line, sizeof(line)));
        assert(!op.branch && !op.address && line[0]);
    }
    release_all();
}

static void real_instructions_test(bool arm) {
    static const uint32_t a64[] = {
        0x9e670130, 0x9e66020b, 0x1e270130, 0x1e26020b, 0x1e624230,
        0x1e22c230, 0x9e620130, 0x9e630130, 0x9e220130, 0x9e230130,
        0x9e78020b, 0x9e79020b, 0x1e722a30, 0x1e723a30, 0x1e720a30,
        0x1e721a30, 0x1e322a30, 0x1e323a30, 0x1e320a30, 0x1e321a30,
        0x1f524e30, 0x1f124e30, 0x1e61c230, 0x1e21c230, 0x1e614230,
        0x1e60c230, 0x1e654230, 0x1e644230, 0x1e722220, 0x1e604230,
        0x1e204230, 0x1e214230, 0x1e20c230
    };
    static const uint32_t rv64[] = {
        0xf2028053, 0xe20003d3, 0xf0028053, 0xe00003d3, 0x40108053,
        0x42008053, 0xd2228053, 0xd2328053, 0xd0228053, 0xd0328053,
        0xc22013d3, 0xc23013d3, 0x02208053, 0x0a208053, 0x12208053,
        0x1a208053, 0x00208053, 0x08208053, 0x10208053, 0x18208053,
        0x1a208043, 0x18208043, 0x5a008053, 0x58008053, 0x22109053,
        0x2210a053, 0xc22023d3, 0xc22003d3, 0xa220a3d3, 0xa22093d3,
        0xa22083d3, 0x22108053, 0x20108053, 0x20109053, 0x2010a053
    };
    Risc e = {.arm = arm};
    Architecture arch = arm ? ARCH_AARCH64 : ARCH_RISCV64;
    unsigned f = r_temporary_float(&e, 0);
    unsigned source = r_physical(&e, RR_T0), target = r_physical(&e, RR_T2);
    for (RFOperation op = 0; op < RF_COUNT; ++op) {
        const RFForm *form = real_instructions + op;
        const char *name = arm ? form->arm_name : form->rv_name;
        if (!name) continue;
        size_t n = strlen(form->operands);
        bool to_integer = strchr("xw", form->operands[0]) != NULL;
        unsigned d = op == RF_COMPARE ? 0 : to_integer ? target : f;
        unsigned x = strchr("xw", form->operands[1]) ? source : to_integer && n == 2 ? f : f + 1;
        r_float(&e, op, d, x, n >= 3 ? f + 2 : 0, n == 4 ? f + 3 : 0);
        char line[128];
        RInstruction decoded;
        assert(risc_decode(arch, e.code.data, 0, e.code.size, e.code.size - 4, &decoded, line, sizeof(line)));
        assert(!decoded.branch && !decoded.address && !strncmp(line, name, strlen(name)));
    }
    assert(e.code.size == (arm ? sizeof(a64) : sizeof(rv64)));
    assert(!memcmp(e.code.data, arm ? a64 : rv64, e.code.size));
    release_all();
}

static void jumps(bool arm, unsigned words) {
    Program p = {.arch = arm ? ARCH_AARCH64 : ARCH_RISCV64};
    Risc e = {.arm = arm, .program = &p};
    unsigned char headers[sizeof(Elf64_Ehdr) + 2 * sizeof(Elf64_Phdr)] = {0};
    append(&e.code, headers, sizeof(headers));
    const char *stamp = arm ? "qs unverified aarch64" : "qs unverified riscv64";
    append(&e.data, stamp, strlen(stamp) + 1);
    Label start = {0}, far = {0};
    r_bind(&e, &start);
    r_branch(&e, RC_EQ, RR_A0, RR_ZERO, &far);
    r_call(&e, &far);
    r_address(&e, RR_T0, 0);
    for (unsigned j = 0; j < words; ++j) r_word(&e, arm ? 0xd503201f : 0x13);
    r_bind(&e, &far);
    r_branch(&e, RC_NE, RR_A0, RR_ZERO, &start);
    r_jump(&e, &start);
    r_return(&e);
    e.helper_start = e.code.size;
    Buffer image = r_image(&e, sizeof(headers));
    size_t branches = 0, forward = 0, reverse = 0, addresses = 0;
    bool long_jump = words >= 262144, long_test = arm ? long_jump : words >= 1024;
    size_t jump = long_jump && !arm ? 8 : 4;
    size_t test = long_test ? 4 + jump : 4;
    size_t target = sizeof(headers) + test + jump + 8 + words * 4;
    size_t end = target + test + jump + 4;
    assert(p.artifact.data == ((end + 7) & ~(size_t)7));
    for (size_t at = sizeof(headers); at < end; at += 4) {
        RInstruction op;
        assert(risc_decode(p.arch, image.data, sizeof(headers), end, at, &op, NULL, 0));
        if (op.address) {
            assert((size_t)op.target == p.artifact.data);
            ++addresses;
        }
        if (op.branch) {
            ++branches;
            if ((size_t)op.target == target) ++forward;
            else if ((size_t)op.target == sizeof(headers)) ++reverse;
            else assert(long_test && (size_t)op.target == at + test);
        }
    }
    assert(branches == (long_test ? 6 : 4) && addresses == 1 && forward == 2 && reverse == 2);
    release_all();
}

static void decoder_inputs(bool arm) {
    uint32_t state = 0x941e23b;
    Architecture arch = arm ? ARCH_AARCH64 : ARCH_RISCV64;
    for (unsigned j = 0; j < 500000; ++j) {
        uint32_t words[3];
        for (unsigned k = 0; k < 3; ++k)
            words[k] = state = state * 1664525u + 1013904223u;
        unsigned char image[13];
        memcpy(image + 1, words, sizeof(words));
        RInstruction first, second;
        char line[128];
        bool valid = risc_decode(arch, image + 1, 0, sizeof(words), 4, &first, NULL, 0);
        assert(valid == risc_decode(arch, image + 1, 0, sizeof(words), 4, &second, line, sizeof(line)));
        if (valid) {
            assert(line[0] && first.target == second.target);
            assert(first.branch == second.branch && first.address == second.address);
        }
    }
}

int main(void) {
    failure_outputs();
    neon();
    for (int arm = 0; arm < 2; ++arm) {
        instructions(arm);
        real_instructions_test(arm);
        jumps(arm, 0);
        jumps(arm, 1024);
        jumps(arm, 262144);
        decoder_inputs(arm);
    }
    puts("AArch64 and RV64 encodings, relocations and 1000000 decoder inputs passed");
    return 0;
}
