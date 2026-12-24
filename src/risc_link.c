#include "risc.h"
#include "risc_relocation.h"
#include "artifact.h"
#include "listing.h"
#include <elf.h>

typedef struct {
    RPatch *entries;
    size_t count;
} Patches;

static size_t mapped(Patches patches, size_t offset) {
    size_t lo = 0, hi = patches.count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (patches.entries[mid].at < offset) lo = mid + 1;
        else hi = mid;
    }
    return offset - (lo ? patches.entries[lo - 1].removed : 0);
}

static bool fits(int64_t n, unsigned bits) {
    int64_t end = INT64_C(1) << (bits - 1);
    return n >= -end && n < end;
}

static size_t arrange(Risc *e, Patches patches) {
    size_t removed = 0;
    for (unsigned pass = 0;; ++pass) {
        removed = 0;
        for (size_t j = 0; j < patches.count; ++j) {
            RPatch *p = patches.entries + j;
            removed += 4u * (p->original - p->width);
            p->removed = removed;
        }
        if (e->aligned || pass == 8) break;
        bool changed = false;
        for (size_t j = 0; j < patches.count; ++j) {
            RPatch *p = patches.entries + j;
            if (p->width == 1 || p->kind == RP_ADDRESS) continue;
            size_t from = p->at - (j ? patches.entries[j - 1].removed : 0);
            int64_t delta = (int64_t)mapped(patches, p->target->position) - (int64_t)from;
            unsigned width;
            if (e->arm) width = fits(delta, 21) ? 1 : 2;
            else if (p->kind != RP_TEST) width = fits(delta, 21) ? 1 : 2;
            else width = fits(delta, 13) ? 1 : fits(delta - 4, 21) ? 2 : 3;
            if (width >= p->width) continue;
            p->width = (uint8_t)width;
            changed = true;
        }
        if (!changed) break;
    }
    return e->code.size - removed;
}

static void arm_reference(RPatch *p, uint32_t *words, size_t from, size_t to) {
    if (p->kind == RP_ADDRESS) {
        words[0] = 0x90000000 | p->a;
        words[1] = 0x91000000 | ((unsigned)p->a << 5) | p->a;
        if (!arm_page_offset(words, from, to)) fatal("AArch64 page reference exceeds 4 GiB");
        return;
    }
    int64_t delta = (int64_t)to - (int64_t)from;
    if (p->kind == RP_TEST) {
        unsigned invert = p->width > 1;
        int64_t step = invert ? 8 : delta;
        if (p->b == 31) *words = 0xb4000000 | ((p->condition ^ invert) << 24) | p->a;
        else *words = 0x54000000 | (r_arm_condition(p->condition) ^ invert);
        if (!arm_branch_offset(words++, step, true)) fatal("invalid AArch64 conditional branch");
        if (!invert) return;
        delta -= 4;
    }
    *words = p->kind == RP_CALL ? 0x94000000u : 0x14000000u;
    if (!arm_branch_offset(words, delta, false)) fatal("AArch64 branch exceeds 128 MiB");
}

static void rv_reference(RPatch *p, uint32_t *words, size_t from, size_t to) {
    int64_t delta = (int64_t)to - (int64_t)from;
    unsigned width = p->width;
    if (p->kind == RP_TEST) {
        static const uint8_t conditions[] = {0, 1, 6, 7, 4, 5};
        unsigned invert = width > 1;
        int64_t step = invert ? 4 * width : delta;
        *words = 0x63 | ((conditions[p->condition] ^ invert) << 12) |
                 ((unsigned)p->a << 15) | ((unsigned)p->b << 20);
        if (!rv_branch_offset(words++, step)) fatal("invalid RISC-V conditional branch");
        if (!invert) return;
        --width;
        delta -= 4;
    }
    unsigned dst = p->kind == RP_CALL;
    if (width == 1) {
        *words = 0x6f | (dst << 7);
        if (!rv_jump_offset(words, delta)) fatal("RISC-V jump exceeds 1 MiB");
        return;
    }
    unsigned base = p->kind == RP_ADDRESS ? p->a : 31;
    words[0] = 0x17 | (base << 7);
    words[1] = (p->kind == RP_ADDRESS ? 0x13 | (base << 7) : 0x67 | (dst << 7)) | (base << 15);
    if (!rv_paired_offset(words, delta)) fatal("RISC-V reference exceeds 2 GiB");
}

static size_t resolve_code(Risc *e, Patches patches) {
    if (e->code.size > INT32_MAX || e->data.size > INT32_MAX - e->code.size)
        fatal("native output exceeds 2 GiB");
    for (size_t j = 0; j < patches.count; ++j) {
        RPatch *p = patches.entries + j;
        if (p->kind == RP_ADDRESS) {
            if (p->data >= (p->b ? e->program->global_bytes : e->data.size)) fatal("invalid constant reference");
        } else if (!p->target || !p->target->bound || p->target->position >= e->code.size ||
                   p->target->position % 4) fatal("unbound native branch");
    }
    size_t size = arrange(e, patches);
    size_t data = (size + 7) & ~(size_t)7;
    size_t page = e->arm ? 65536 : 4096;
    e->globals_at = e->program->global_bytes ? (data + e->data.size + page - 1) & ~(page - 1) : 0;
    size_t src = 0, dst = 0;
    unsigned char *raw = e->code.data;
    for (size_t j = 0; j < patches.count; ++j) {
        RPatch *p = patches.entries + j;
        if (p->at < src || p->at > e->code.size || 4u * p->original > e->code.size - p->at)
            fatal("invalid native relocation");
        size_t bytes = p->at - src;
        if (src != dst) memmove(raw + dst, raw + src, bytes);
        dst += bytes;
        src = p->at + 4u * p->original;
        size_t target = p->kind != RP_ADDRESS ? mapped(patches, p->target->position) :
                        p->b ? e->globals_at + p->data : data + p->data;
        uint32_t words[3] = {0};
        if (e->arm) arm_reference(p, words, dst, target);
        else rv_reference(p, words, dst, target);
        memcpy(raw + dst, words, p->width * 4);
        dst += p->width * 4;
    }
    if (src != dst) memmove(raw + dst, raw + src, e->code.size - src);
    if (dst + (e->code.size - src) != size) fatal("inconsistent native instruction extent");
    e->code.size = size;
    if (size < data) r_word(e, 0);
    return data;
}

Buffer r_image(Risc *e, size_t entry) {
    Program *p = e->program;
    Patches patches = {(RPatch *)(void *)e->patches.data, e->patches.size / sizeof(RPatch)};
    size_t data = resolve_code(e, patches);
    entry = mapped(patches, entry);
    if (p->listing) {
        Buffer list = p->listing->regions;
        ImageRegion *regions = (ImageRegion *)(void *)list.data;
        for (size_t j = 0; j < list.size / sizeof(ImageRegion); ++j) {
            regions[j].start = mapped(patches, regions[j].start);
            regions[j].end = mapped(patches, regions[j].end);
        }
    }
    for (Instance *i = p->instances; p->risc && i; i = i->next) {
        if (!i->address) continue;
        RiscSize *size = p->risc + i->ordinal;
        size_t end = mapped(patches, i->address + size->code);
        i->address = mapped(patches, i->address);
        size->code = end - i->address;
    }
    append(&e->code, e->data.data, e->data.size);
    Elf64_Ehdr header = {
        .e_ident = {ELFMAG0, ELFMAG1, ELFMAG2, ELFMAG3, ELFCLASS64, ELFDATA2LSB, EV_CURRENT},
        .e_type = ET_DYN, .e_machine = e->arm ? EM_AARCH64 : EM_RISCV, .e_version = EV_CURRENT,
        .e_flags = e->arm ? 0 : EF_RISCV_FLOAT_ABI_DOUBLE, .e_entry = entry,
        .e_phoff = sizeof(Elf64_Ehdr), .e_ehsize = sizeof(Elf64_Ehdr),
        .e_phentsize = sizeof(Elf64_Phdr), .e_phnum = e->globals_at ? 3 : 2
    };
    size_t page = e->arm ? 65536 : 4096;
    Elf64_Phdr segments[3] = {
        {.p_type = PT_LOAD, .p_flags = PF_R | PF_X, .p_filesz = e->code.size,
         .p_memsz = e->code.size, .p_align = page}
    };
    unsigned count = 1;
    if (e->globals_at)
        segments[count++] = (Elf64_Phdr){.p_type = PT_LOAD, .p_flags = PF_R | PF_W, .p_offset = e->globals_at,
                                         .p_vaddr = e->globals_at, .p_paddr = e->globals_at,
                                         .p_memsz = p->global_bytes, .p_align = page};
    segments[count++] = (Elf64_Phdr){.p_type = PT_GNU_STACK, .p_flags = PF_R | PF_W, .p_align = 16};
    size_t headers = sizeof(header) + count * sizeof(Elf64_Phdr);
    if (entry < headers || entry >= data) fatal("invalid native entry point");
    memcpy(e->code.data, &header, sizeof(header));
    memcpy(e->code.data + sizeof(header), segments, headers - sizeof(header));
    p->artifact = (Artifact){.kind = EXECUTABLE, .arch = p->arch, .entry = entry, .data = data,
                             .bss = p->global_bytes};
    p->footprint.headers = headers;
    p->footprint.startup = e->startup_end ? mapped(patches, e->startup_end) - headers : 0;
    p->footprint.instructions = data - headers - p->footprint.startup;
    p->footprint.helpers = data - mapped(patches, e->helper_start);
    p->footprint.data = e->data.size;
    p->footprint.total = e->code.size;
    return checked_image(p, e->code);
}
