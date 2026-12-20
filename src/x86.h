#ifndef QS_X86_H
#define QS_X86_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { X86_REGISTER, X86_VECTOR, X86_MASK, X86_IMMEDIATE, X86_RELATIVE, X86_MEMORY } X86Kind;

typedef struct {
    X86Kind kind;
    unsigned width;
    int64_t value;
} X86Operand;

typedef struct {
    const char *name;
    X86Operand operands[4];
    int base, index;
    unsigned length, count, scale, address_width;
    unsigned char mask, segment;
    bool rip, rex, lock, repeat, notrack, vex, zero;
} X86;

bool x86_decode(const unsigned char *data, size_t size, X86 *out);
bool x86_render(const X86 *instruction, int64_t address, char *text, size_t size);

#endif
