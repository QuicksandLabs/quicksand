#include "listing.h"
#include "native_placement.h"
#include <elf.h>

typedef struct {
    const ImageRegion *regions;
    size_t index, count, base;
} LayoutCursor;

typedef struct {
    Buffer image;
    size_t position, loaded;
    LayoutCursor code, data;
} ImageLayout;

static void describe(ImageLayout *l, size_t end, size_t address, const char *section,
                     const char *name, Token *site) {
    if (end < l->position || end > l->image.size) fatal("inconsistent output layout");
    printf("%08zx  ", l->position);
    if (address == SIZE_MAX) fputs("--------", stdout);
    else printf("%08zx", address);
    printf("  %8zu  %-14s  %s", end - l->position, section, name);
    if (site && site->source) printf("  %s:%u", site->source->path, site->line);
    putchar('\n');
    l->position = end;
}

static void gap(ImageLayout *l, size_t to, size_t address, const char *section, Token *site) {
    if (l->position == to) return;
    if (l->position > to || to > l->image.size) fatal("inconsistent layout gap");
    for (size_t j = l->position; j < to; ++j)
        if (l->image.data[j]) fatal("unaccounted byte at file offset 0x%zx", j);
    describe(l, to, address, section, "alignment gap", site);
}

static void block(ImageLayout *l, LayoutCursor *cursor, size_t end, size_t address,
                  const char *section, Token *site) {
    size_t start = l->position;
    while (cursor->index < cursor->count) {
        const ImageRegion *region = cursor->regions + cursor->index;
        size_t offset = cursor->base + region->start;
        if (offset >= end) break;
        size_t limit = cursor->base + region->end;
        if (limit > end || offset >= limit) fatal("region crosses section boundary");
        gap(l, offset, address + (l->position - start), section, region->site);
        describe(l, limit, address + (offset - start), section, region->name, region->site);
        ++cursor->index;
    }
    gap(l, end, address + (l->position - start), section, site);
}

static Elf64_Shdr entry(Buffer image, size_t directory, size_t index) {
    Elf64_Shdr section;
    memcpy(&section, image.data + directory + index * sizeof(section), sizeof(section));
    return section;
}

static void headers(ImageLayout *l, const Elf64_Ehdr *header, size_t base, bool archive) {
    if (base) describe(l, base, SIZE_MAX, "archive", "index and member header", NULL);
    describe(l, base + sizeof(*header), archive ? SIZE_MAX : 0, "ELF", "file header", NULL);
    if (!header->e_phnum) return;
    describe(l, base + sizeof(*header) + header->e_phnum * sizeof(Elf64_Phdr),
             sizeof(*header), "ELF", "program headers", NULL);
    Elf64_Phdr first;
    memcpy(&first, l->image.data + base + header->e_phoff, sizeof(first));
    l->loaded = first.p_filesz;
}

static void sections(ImageLayout *l, const Elf64_Ehdr *header, size_t base, CodeSection *custom) {
    size_t directory = base + header->e_shoff;
    Elf64_Shdr names = entry(l->image, directory, header->e_shstrndx);
    const char *strings = (const char *)l->image.data + base + names.sh_offset;
    for (size_t i = 1; i < header->e_shnum; ++i) {
        Elf64_Shdr s = entry(l->image, directory, i);
        const char *section = strings + s.sh_name;
        if (s.sh_type == SHT_NOBITS) {
            describe(l, l->position, s.sh_addr, section, format("memory only, %zu bytes", (size_t)s.sh_size), NULL);
            continue;
        }
        size_t offset = base + s.sh_offset;
        size_t end = offset + s.sh_size;
        Token *site = custom ? custom->site : NULL;
        if (custom) custom = custom->next;
        gap(l, offset, l->position < l->loaded ? l->position : SIZE_MAX, "-", site);
        if (!s.sh_size || s.sh_type != SHT_PROGBITS || !(s.sh_flags & SHF_ALLOC)) {
            describe(l, end, (s.sh_flags & SHF_ALLOC) ? s.sh_addr : SIZE_MAX, section, "section", site);
            continue;
        }
        if (s.sh_flags & SHF_EXECINSTR)
            block(l, &l->code, end < l->data.base ? end : l->data.base, s.sh_addr, section, site);
        if (end > l->data.base)
            block(l, &l->data, end, s.sh_addr + (l->position - offset), section, site);
    }
    gap(l, directory, SIZE_MAX, "-", NULL);
    describe(l, l->image.size, SIZE_MAX, "ELF", "section headers", NULL);
}

void print_layout(Program *p, Buffer image) {
    Listing *listing = p->listing;
    size_t base = listing->object;
    Elf64_Ehdr header;
    memcpy(&header, image.data + base, sizeof(header));
    ImageLayout l = {
        .image = image,
        .code = {(const ImageRegion *)listing->regions.data, 0, listing->regions.size / sizeof(ImageRegion),
                 listing->offset},
        .data = {(const ImageRegion *)listing->constants.data, 0, listing->constants.size / sizeof(ImageRegion),
                 listing->offset + p->artifact.data}
    };
    puts("Offset    Address      Bytes  Section         Region");
    headers(&l, &header, base, p->artifact.kind == STATIC_ARCHIVE);
    if (header.e_shnum) sections(&l, &header, base, p->sections ? p->sections->first : NULL);
    else {
        block(&l, &l.code, l.data.base, l.position, ".text", NULL);
        size_t address = l.position;
        if (header.e_phnum == 3 + !!p->artifact.bss) {
            Elf64_Phdr data;
            memcpy(&data, image.data + header.e_phoff + sizeof(data), sizeof(data));
            address = data.p_vaddr;
        }
        block(&l, &l.data, image.size, address, ".rodata", NULL);
    }
    if (l.position != image.size || l.code.index != l.code.count || l.data.index != l.data.count)
        fatal("incomplete output layout");
    if (ferror(stdout) || fflush(stdout)) fatal("cannot write output layout");
}
