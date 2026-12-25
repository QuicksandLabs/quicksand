#include <elf.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_OBJECT = 8 << 20 };

typedef struct {
    uint32_t offset, length, first, count, alignment, id, label;
    uint16_t *targets;
    const char *name;
    unsigned avx2, guarded;
} Section;

typedef struct {
    const char *name;
    uint32_t section;
} Helper;

typedef struct {
    size_t size;
    unsigned char *object;
    Elf64_Ehdr header;
    Elf64_Shdr *sections;
    Section *blocks;
    Helper *helpers;
    unsigned helper_capacity, count, packed;
} Image;

static void require(int ok, const char *what) {
    if (ok) return;
    fprintf(stderr, "invalid runtime object: %s\n", what);
    exit(1);
}

static const void *bytes(Image *image, size_t start, size_t length) {
    require(start <= image->size && length <= image->size - start, "object bounds");
    return image->object + start;
}

static Elf64_Shdr *section(Image *image, unsigned index) {
    require(index && index < image->header.e_shnum, "section index");
    return image->sections + index;
}

static Elf64_Sym symbol(Image *image, unsigned table, unsigned index) {
    Elf64_Shdr *s = section(image, table);
    Elf64_Sym sym;
    require(s->sh_type == SHT_SYMTAB && index < s->sh_size / sizeof(sym), "invalid symbol");
    memcpy(&sym, bytes(image, s->sh_offset + index * sizeof(sym), sizeof(sym)), sizeof(sym));
    return sym;
}

static int order(const void *a, const void *b) {
    return strcmp(((const Helper *)a)->name, ((const Helper *)b)->name);
}

static void symbols(Image *image, unsigned table) {
    Elf64_Shdr *s = section(image, table);
    Elf64_Shdr *strings = section(image, s->sh_link);
    const char *names = bytes(image, strings->sh_offset, strings->sh_size);
    unsigned symbols=(unsigned)(s->sh_size/sizeof(Elf64_Sym));
    require(symbols<=UINT_MAX-image->count,"helper count");
    unsigned capacity=image->count+symbols;
    if (capacity>image->helper_capacity) {
        Helper *helpers=realloc(image->helpers,(size_t)capacity*sizeof(*helpers));
        require(helpers!=NULL,"no memory for runtime helpers");
        image->helpers=helpers;
        image->helper_capacity=capacity;
    }
    for (unsigned j = 1; j < symbols; ++j) {
        Elf64_Sym sym = symbol(image, table, j);
        require(sym.st_shndx != SHN_UNDEF, "unresolved symbol");
        if (ELF64_ST_BIND(sym.st_info) != STB_GLOBAL) continue;
        require(sym.st_name < strings->sh_size &&
                memchr(names + sym.st_name, 0, strings->sh_size - sym.st_name), "symbol name");
        const char *name = names + sym.st_name;
        if (strncmp(name, "rt_", 3)) continue;
        require(sym.st_value == 0 && (section(image, sym.st_shndx)->sh_flags & SHF_EXECINSTR),
                "runtime entry must start a function section");
        require(image->count < image->helper_capacity, "helper count");
        image->helpers[image->count++] = (Helper){name, sym.st_shndx};
    }
    qsort(image->helpers, image->count, sizeof(Helper), order);
}

static Image *load(const char *path) {
    Image *image = calloc(1, sizeof(Image));
    require(image != NULL, "no memory for image");
    FILE *in = fopen(path, "rb");
    require(in && !fseek(in, 0, SEEK_END), "cannot open file");
    long size = ftell(in);
    require(size > 0 && size <= MAX_OBJECT && !fseek(in, 0, SEEK_SET), "file length");
    image->size = (size_t)size;
    image->object = malloc(image->size);
    require(image->object && fread(image->object, 1, image->size, in) == image->size, "read error");
    require(!fclose(in), "close error");
    Elf64_Ehdr *h = &image->header;
    memcpy(h, bytes(image, 0, sizeof(*h)), sizeof(*h));
    require(!memcmp(h->e_ident, ELFMAG, SELFMAG) && h->e_ident[EI_CLASS] == ELFCLASS64 &&
            h->e_ident[EI_DATA] == ELFDATA2LSB && h->e_machine == EM_X86_64 && h->e_type == ET_REL,
            "expected a Linux amd64 relocatable file");
    // Ordinary ELF64 section numbering already bounds section and
    // helper block IDs. Size storage from the validated object instead
    // of imposing an unrelated 4096-section compiler build ceiling.
    require(h->e_shnum && h->e_shnum<SHN_LORESERVE && h->e_shentsize == sizeof(Elf64_Shdr), "section table");
    size_t n = h->e_shnum * sizeof(Elf64_Shdr);
    const void *table=bytes(image,h->e_shoff,n);
    image->sections=malloc(n);
    image->blocks=calloc(h->e_shnum,sizeof(*image->blocks));
    require(image->sections && image->blocks,"no memory for section table");
    memcpy(image->sections,table,n);
    Elf64_Shdr *names = section(image, h->e_shstrndx);
    require(names->sh_type == SHT_STRTAB, "section name table");
    const char *strings = bytes(image, names->sh_offset, names->sh_size);
    for (unsigned i = 1; i < h->e_shnum; ++i) {
        Elf64_Shdr *s = section(image, i);
        if (!s->sh_size) continue;
        bytes(image, s->sh_offset, s->sh_size);
        if (s->sh_type == SHT_SYMTAB) symbols(image, i);
        if (!(s->sh_flags & SHF_ALLOC)) continue;
        require(s->sh_type == SHT_PROGBITS && !(s->sh_flags & SHF_WRITE), "mutable runtime state");
        require(s->sh_addralign && s->sh_addralign <= 64 && !(s->sh_addralign & (s->sh_addralign - 1)),
                "section alignment");
        image->blocks[i].length = (uint32_t)s->sh_size;
        image->blocks[i].alignment = (uint32_t)s->sh_addralign;
        require(s->sh_name < names->sh_size && memchr(strings + s->sh_name, 0, names->sh_size - s->sh_name),
                "section name");
        const char *label = strings + s->sh_name;
        if (s->sh_flags & SHF_EXECINSTR) {
            if (!strcmp(label, ".text")) label = "linux_call";
            else if (!strncmp(label, ".text.", 6)) label += 6;
            require(*label && strlen(label) <= 256 &&
                    strspn(label, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.$") == strlen(label),
                    "invalid runtime code label");
            image->blocks[i].name = label;
        }
        image->blocks[i].avx2 = !strncmp(strings + s->sh_name, ".text.avx2.", 11);
        image->blocks[i].guarded = !strncmp(strings + s->sh_name, ".text.guarded.", 14);
    }
    require(image->count > 0, "empty runtime");
    return image;
}

typedef struct {
    const unsigned char *data;
    unsigned length, offset;
} Chunk;

typedef struct {
    Chunk *chunks;
    unsigned mask, offset, limit;
} Storage;

static unsigned store(Storage *s, const unsigned char *data, unsigned length) {
    unsigned hash = 2166136261u;
    for (unsigned j = 0; j < length; ++j) hash = (hash ^ data[j]) * 16777619u;
    unsigned pos = hash & s->mask;
    while (s->chunks[pos].data) {
        Chunk *c = &s->chunks[pos];
        if (c->length == length && !memcmp(c->data, data, length)) return c->offset;
        pos = (pos + 1) & s->mask;
    }
    require(length <= s->limit - s->offset, "runtime data exceeds input limit");
    Chunk *c = &s->chunks[pos];
    *c = (Chunk){data, length, s->offset};
    for (unsigned j = 0; j < length; ++j) {
        printf("%u,", data[j]);
        if (++s->offset % 24 == 0) putchar('\n');
    }
    return c->offset;
}

static void pack(Image **images, unsigned count) {
    unsigned capacity=1,sections=0;
    for (unsigned j=0;j<count;++j) sections+=images[j]->header.e_shnum;
    while (capacity<sections*4) capacity*=2;
    Storage s = {calloc(capacity, sizeof(Chunk)), capacity - 1, 1, count * MAX_OBJECT};
    require(!!s.chunks, "no memory for runtime data");
    puts("static const unsigned char runtime_data[] = {0,");
    for (unsigned n = 0; n < count; ++n) {
        Image *image = images[n];
        image->packed = 1;
        for (unsigned i = 1; i < image->header.e_shnum; ++i) {
            Section *b = &image->blocks[i];
            if (!b->length) continue;
            b->id = image->packed++;
            b->offset = store(&s, bytes(image, section(image, i)->sh_offset, b->length), b->length);
            if (b->name) b->label = store(&s, (const unsigned char *)b->name, (unsigned)strlen(b->name) + 1);
        }
    }
    puts("\n};");
    free(s.chunks);
}

static void emit(Image *image, const char *name, int baseline) {
    printf("static const RuntimeLink %s_links[] = {\n", name);
    unsigned count = 0;
    for (unsigned i = 1; i < image->header.e_shnum; ++i) {
        Elf64_Shdr *s = section(image, i);
        if (s->sh_type != SHT_RELA) continue;
        require(s->sh_info < image->header.e_shnum && !(s->sh_size % sizeof(Elf64_Rela)), "relocation section");
        Section *block = &image->blocks[s->sh_info];
        if (!block->length) continue;
        require(!block->count, "duplicate relocation section");
        block->first = count;
        if (!s->sh_size) continue;
        block->targets = calloc(s->sh_size / sizeof(Elf64_Rela), sizeof(*block->targets));
        require(block->targets != NULL, "no memory for runtime graph");
        for (unsigned j = 0; j < s->sh_size / sizeof(Elf64_Rela); ++j) {
            Elf64_Rela r;
            memcpy(&r, bytes(image, s->sh_offset + j * sizeof(r), sizeof(r)), sizeof(r));
            unsigned kind = ELF64_R_TYPE(r.r_info);
            require(kind == R_X86_64_PC32 || kind == R_X86_64_PLT32, "unsupported relocation");
            Elf64_Sym sym = symbol(image, s->sh_link, (unsigned)ELF64_R_SYM(r.r_info));
            require(sym.st_shndx < image->header.e_shnum && image->blocks[sym.st_shndx].length &&
                    sym.st_value <= image->blocks[sym.st_shndx].length, "invalid relocation target");
            require(block->length >= 4 && r.r_offset <= block->length - 4 &&
                    r.r_addend >= INT32_MIN && r.r_addend <= INT32_MAX - (int64_t)sym.st_value, "relocation bounds");
            printf("{%" PRIu64 ",%u,%" PRId64 "},\n", r.r_offset,
                   image->blocks[sym.st_shndx].id, (int64_t)sym.st_value + r.r_addend);
            ++count;
            block->targets[block->count++] = sym.st_shndx;
        }
    }
    printf("};\nstatic const RuntimeBlock %s_blocks[] = {{0},\n", name);
    for (unsigned i = 1; i < image->header.e_shnum; ++i) {
        Section *b = &image->blocks[i];
        if (!b->length) continue;
        require(b->count <= UINT16_MAX, "too many relocations per block");
        printf("{%u,%u,%u,%u,%u,%u,%u},\n", b->offset, b->length, b->first, b->label,
               b->count, b->alignment, (unsigned)!!(image->sections[i].sh_flags & SHF_EXECINSTR));
    }
    unsigned changed;
    do {
        changed = 0;
        for (unsigned i = 1; i < image->header.e_shnum; ++i) {
            Section *b = image->blocks + i;
            if (b->avx2 || b->guarded) continue;
            for (unsigned j = 0; j < b->count; ++j) {
                if (!image->blocks[b->targets[j]].avx2) continue;
                b->avx2 = changed = 1;
                break;
            }
        }
    } while (changed);
    for (unsigned i = 1; i < image->header.e_shnum; ++i) free(image->blocks[i].targets);
    printf("};\nstatic const RuntimeImage %s = {%s_links,%s_blocks,%u,%u,{0,", name, name, name, image->packed, count);
    for (unsigned i = 0; i < image->count; ++i) printf("%u,", image->blocks[image->helpers[i].section].id);
    printf("},{0,");
    for (unsigned i = 0; i < image->count; ++i) {
        unsigned needed = image->blocks[image->helpers[i].section].avx2;
        require(!needed || !baseline, "specialized instruction reachable from baseline");
        printf("%u,", needed);
    }
    puts("}};");
}

static void match_helpers(Image *image, const Image *reference, unsigned features) {
    if (image->helper_capacity<reference->count) {
        Helper *helpers=realloc(image->helpers,(size_t)reference->count*sizeof(*helpers));
        require(helpers!=NULL,"no memory for matched runtime helpers");
        image->helpers=helpers;
        image->helper_capacity=reference->count;
    }
    unsigned rest = image->count;
    for (unsigned i = reference->count; i; --i) {
        const char *name = reference->helpers[i - 1].name;
        if (rest && !strcmp(image->helpers[rest - 1].name, name))
            image->helpers[i - 1] = image->helpers[--rest];
        else {
            require((!(features & 2) && !strncmp(name, "rt_thread_", 10)) ||
                    (!(features & 4) && !strncmp(name, "rt_numa_", 8)), "inconsistent helper name");
            image->helpers[i - 1] = (Helper){name, 0};
        }
    }
    require(!rest, "inconsistent helper count");
    image->count = reference->count;
}

int main(int argc, char **argv) {
    const char *names[] = {"baseline", "avx2", "team", "team_avx2",
                           "numa", "numa_avx2", "numa_team", "numa_team_avx2"};
    enum { COUNT = sizeof(names) / sizeof(*names) };
    require(argc == COUNT + 1, "expected all target and allocator variants");
    Image *images[COUNT];
    for (unsigned i = 0; i < COUNT; ++i) images[i] = load(argv[i + 1]);
    Image *reference = images[COUNT - 2];
    for (unsigned i = 0; i < COUNT; ++i) match_helpers(images[i], reference, i);
    puts("enum { rt_missing,");
    for (unsigned i = 0; i < reference->count; ++i) printf("%s,\n", reference->helpers[i].name);
    puts("RT_COUNT };");
    puts("typedef struct { uint32_t offset, target; int32_t addend; } RuntimeLink;");
    puts("typedef struct { uint32_t offset, length, first, label; uint16_t count; uint8_t alignment, executable; } RuntimeBlock;");
    puts("typedef struct { const RuntimeLink *links; const RuntimeBlock *blocks;");
    puts("unsigned count, link_count; uint16_t helpers[RT_COUNT]; unsigned char avx2[RT_COUNT]; } RuntimeImage;");
    pack(images, COUNT);
    for (unsigned i = 0; i < COUNT; ++i) {
        emit(images[i], names[i], !(i % 2));
        free(images[i]->object);
        free(images[i]->sections);
        free(images[i]->blocks);
        free(images[i]->helpers);
        free(images[i]);
    }
    return ferror(stdout) || fflush(stdout);
}
