#include "x86.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>

typedef struct {
    char *cursor;
    size_t remaining;
} Writer;

__attribute__((format(printf, 2, 3)))
static bool write_text(Writer *w, const char *format, ...) {
    va_list args;
    va_start(args, format);
    int length = vsnprintf(w->cursor, w->remaining, format, args);
    va_end(args);
    if (length < 0 || (size_t)length >= w->remaining) return false;
    w->cursor += length;
    w->remaining -= (size_t)length;
    return true;
}

static const char *register_name(unsigned index, unsigned width, bool rex) {
    static const char *const registers[][16] = {
        {"al","cl","dl","bl","spl","bpl","sil","dil","r8b","r9b","r10b","r11b","r12b","r13b","r14b","r15b"},
        {"ax","cx","dx","bx","sp","bp","si","di","r8w","r9w","r10w","r11w","r12w","r13w","r14w","r15w"},
        {"eax","ecx","edx","ebx","esp","ebp","esi","edi","r8d","r9d","r10d","r11d","r12d","r13d","r14d","r15d"},
        {"rax","rcx","rdx","rbx","rsp","rbp","rsi","rdi","r8","r9","r10","r11","r12","r13","r14","r15"}
    };
    static const char *const high[] = {"ah", "ch", "dh", "bh"};
    if (width == 8 && !rex && index >= 4 && index < 8) return high[index - 4];
    return registers[width == 8 ? 0 : width == 16 ? 1 : width == 32 ? 2 : 3][index];
}

static const char *qualifier(unsigned width) {
    switch (width) {
    case 8: return "byte ";
    case 16: return "word ";
    case 32: return "dword ";
    case 64: return "qword ";
    case 128: return "oword ";
    case 256: return "yword ";
    case 512: return "zword ";
    default: return "";
    }
}

static bool number(Writer *w, int64_t value) {
    if (value < 0) return write_text(w, "-0x%" PRIx64, 0 - (uint64_t)value);
    if (value < 10) return write_text(w, "%" PRId64, value);
    return write_text(w, "0x%" PRIx64, (uint64_t)value);
}

static bool memory(Writer *w, const X86 *x, X86Operand a) {
    const char *segment = x->segment == 0x64 ? "fs:" : x->segment == 0x65 ? "gs:" : "";
    if (x->base >= 16 || x->index >= 16 || !write_text(w, "%s%s[", qualifier(a.width), segment)) return false;
    bool base = x->rip || x->base >= 0;
    if (x->rip && !write_text(w, "%s", x->address_width == 32 ? "eip" : "rip")) return false;
    if (x->base >= 0 && !write_text(w, "%s", register_name((unsigned)x->base, x->address_width, true))) return false;
    if (x->index >= 0) {
        if (!write_text(w, "%s%s", base ? "+" : "", register_name((unsigned)x->index, x->address_width, true)))
            return false;
        if (x->scale > 1 && !write_text(w, "*%u", x->scale)) return false;
        base = true;
    }
    if (a.value > 0 && base && !write_text(w, "+")) return false;
    if ((!base || a.value) && !number(w, a.value)) return false;
    return write_text(w, "]");
}

bool x86_render(const X86 *x, int64_t address, char *text, size_t size) {
    Writer w = {text, size};
    if (!x->name || x->count > 4 || !size) return false;
    if (x->lock && !write_text(&w, "lock ")) return false;
    if (x->repeat && !write_text(&w, "rep ")) return false;
    if (x->notrack && !write_text(&w, "notrack ")) return false;
    if (!write_text(&w, "%s%s", x->vex ? "v" : "", x->name)) return false;
    for (unsigned i = 0; i < x->count; ++i) {
        X86Operand a = x->operands[i];
        if (!write_text(&w, "%s", i ? ", " : " ")) return false;
        switch (a.kind) {
        case X86_REGISTER:
            if ((uint64_t)a.value >= 16 ||
                !write_text(&w, "%s", register_name((unsigned)a.value, a.width, x->rex))) return false;
            break;
        case X86_VECTOR:
            if (!write_text(&w, "%cmm%" PRId64, a.width == 128 ? 'x' : a.width == 256 ? 'y' : 'z', a.value))
                return false;
            break;
        case X86_MASK:
            if (!write_text(&w, "k%" PRId64, a.value)) return false;
            break;
        case X86_MEMORY:
            if (!memory(&w, x, a)) return false;
            break;
        case X86_IMMEDIATE:
            if (!number(&w, a.value)) return false;
            break;
        case X86_RELATIVE:
            if (!write_text(&w, "0x%" PRIx64, (uint64_t)address + x->length + (uint64_t)a.value)) return false;
            break;
        default: return false;
        }
        if (!i && x->mask && !write_text(&w, "{k%u}%s", x->mask, x->zero ? "{z}" : "")) return false;
    }
    return true;
}
