#include "artifact.h"
#include "relocation.h"
#include "listing.h"
#include "native_machine.h"
#include <elf.h>
#include <string.h>

static void write_text(Buffer *b, const char *s) {
    append(b, s, strlen(s));
}

typedef struct {
    Buffer image, names, strings;
    Elf64_Shdr sections[8];
    unsigned count;
    bool shared;
} Object;

static unsigned section(Object *obj, const char *name, unsigned type, unsigned flags,
                        size_t align, const void *data, size_t size) {
    unsigned index = ++obj->count;
    if (index >= sizeof(obj->sections) / sizeof(*obj->sections)) fatal("too many library sections");
    Elf64_Shdr *s = obj->sections + index;
    s->sh_type = type;
    s->sh_flags = flags;
    s->sh_name = obj->names.size;
    append(&obj->names, name, strlen(name) + 1);
    while (obj->image.size % align) append(&obj->image, "", 1);
    s->sh_addralign = align;
    s->sh_offset = obj->image.size;
    if (obj->shared && (flags & SHF_ALLOC)) s->sh_addr = s->sh_offset;
    s->sh_size = size;
    append(&obj->image, data, size);
    return index;
}

static void dynamic(Object *obj, unsigned str, unsigned sym, unsigned count, unsigned bss) {
    uint32_t *hash = allocate((count + 3) * sizeof(uint32_t));
    hash[0] = 1;
    hash[1] = count;
    hash[2] = 1;
    for (unsigned i = 1; i + 1 < count; ++i) hash[3 + i] = i + 1;
    unsigned table = section(obj, ".hash", SHT_HASH, SHF_ALLOC, 4, hash, (count + 3) * 4);
    obj->sections[table].sh_link = sym;
    obj->sections[table].sh_entsize = 4;
    Elf64_Dyn entries[] = {
        {DT_HASH, {.d_ptr = obj->sections[table].sh_addr}},
        {DT_STRTAB, {.d_ptr = obj->sections[str].sh_addr}},
        {DT_STRSZ, {.d_val = obj->strings.size}},
        {DT_SYMTAB, {.d_ptr = obj->sections[sym].sh_addr}},
        {DT_SYMENT, {.d_val = sizeof(Elf64_Sym)}},
        {DT_NULL, {.d_val = 0}}
    };
    unsigned dyn = section(obj, ".dynamic", SHT_DYNAMIC, SHF_ALLOC, 8, entries, sizeof(entries));
    Elf64_Shdr *s = &obj->sections[dyn];
    s->sh_link = str;
    s->sh_entsize = sizeof(Elf64_Dyn);
    Elf64_Phdr segments[4] = {
        {.p_type = PT_LOAD, .p_flags = PF_R | PF_X, .p_filesz = obj->image.size,
         .p_memsz = obj->image.size, .p_align = 4096},
        {.p_type = PT_DYNAMIC, .p_flags = PF_R, .p_offset = s->sh_offset,
         .p_vaddr = s->sh_addr, .p_paddr = s->sh_addr, .p_filesz = s->sh_size,
         .p_memsz = s->sh_size, .p_align = 8},
        {.p_type = PT_GNU_STACK, .p_flags = PF_R | PF_W, .p_align = 16}
    };
    if (bss) {
        Elf64_Shdr *data = obj->sections + bss;
        data->sh_addr = data->sh_offset = (obj->image.size + 4095) & ~(size_t)4095;
        segments[3] = (Elf64_Phdr){
            .p_type = PT_LOAD, .p_flags = PF_R | PF_W, .p_offset = data->sh_offset,
            .p_vaddr = data->sh_addr, .p_paddr = data->sh_addr, .p_memsz = data->sh_size, .p_align = 4096
        };
    }
    memcpy(obj->image.data + sizeof(Elf64_Ehdr), segments, (bss ? 4 : 3) * sizeof(*segments));
}

static void machine_relocations(Object *obj, Buffer slots, unsigned text, unsigned bss, unsigned sym) {
    Buffer records = {0};
    Elf64_Shdr *code = &obj->sections[text];
    for (size_t pos = 0; pos < slots.size; pos += sizeof(size_t)) {
        size_t offset;
        memcpy(&offset, slots.data + pos, sizeof(offset));
        if (offset > code->sh_size || code->sh_size - offset < 4) fatal("invalid machine snapshot reference");
        if (obj->shared) {
            uint64_t origin = code->sh_addr + offset + 4;
            uint64_t target = obj->sections[bss].sh_addr;
            if (target < origin || !put_relative32(obj->image.data, obj->image.size, code->sh_offset + offset,
                                                   origin, target))
                fatal("machine snapshot out of reach");
        } else {
            Elf64_Rela record = {
                .r_offset = offset, .r_info = ELF64_R_INFO(1, R_X86_64_PC32), .r_addend = -4
            };
            append(&records, &record, sizeof(record));
        }
    }
    if (!records.size) return;
    unsigned rel = section(obj, ".rela.text", SHT_RELA, SHF_INFO_LINK, 8, records.data, records.size);
    obj->sections[rel].sh_link = sym;
    obj->sections[rel].sh_info = text;
    obj->sections[rel].sh_entsize = sizeof(Elf64_Rela);
}

static void big_endian(Buffer *b, uint32_t x) {
    unsigned char raw[] = {x >> 24, x >> 16, x >> 8, x};
    append(b, raw, sizeof(raw));
}

static void member(Buffer *b, const char *name, size_t size) {
    write_text(b, format("%-16s%-12d%-6d%-6d%-8s%-10zu" "\x60\n", name, 0, 0, 0, "100644", size));
}

static Buffer archive(Object *obj, unsigned count) {
    Buffer out = {0};
    write_text(&out, "!<arch>\n");
    size_t names = obj->strings.size - 1;
    size_t index = (1 + count) * 4 + names;
    member(&out, "/", index);
    big_endian(&out, count);
    for (unsigned j = 0; j < count; ++j) big_endian(&out, 68 + index + index % 2);
    append(&out, obj->strings.data + 1, names);
    if (index % 2) write_text(&out, "\n");
    member(&out, "quicksand.o/", obj->image.size);
    append(&out, obj->image.data, obj->image.size);
    if (obj->image.size % 2) write_text(&out, "\n");
    return out;
}

Buffer library_file(Program *program, bool shared) {
    Object obj = {.shared = shared};
    Buffer slots = {0};
    Buffer code = library_code(program, &slots);
    Elf64_Ehdr header = {
        .e_ident = {ELFMAG0, ELFMAG1, ELFMAG2, ELFMAG3, ELFCLASS64, ELFDATA2LSB, EV_CURRENT},
        .e_type = shared ? ET_DYN : ET_REL, .e_machine = EM_X86_64, .e_version = EV_CURRENT,
        .e_phoff = shared ? sizeof(Elf64_Ehdr) : 0, .e_ehsize = sizeof(Elf64_Ehdr),
        .e_phentsize = shared ? sizeof(Elf64_Phdr) : 0, .e_phnum = shared ? 3 + (slots.size != 0) : 0,
        .e_shentsize = sizeof(Elf64_Shdr)
    };
    unsigned char reserved[sizeof(Elf64_Ehdr) + 4 * sizeof(Elf64_Phdr)] = {0};
    append(&obj.image, reserved, sizeof(header) + header.e_phnum * sizeof(Elf64_Phdr));
    append(&obj.names, "", 1);
    append(&obj.strings, "", 1);
    unsigned text = section(&obj, ".text", SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, 64, code.data, code.size);
    Elf64_Sym *symbols = allocate((program->instance_count + 2) * sizeof(Elf64_Sym));
    unsigned count = 1;
    unsigned bss = 0;
    if (slots.size) {
        bss = section(&obj, ".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE, _Alignof(MachineSnapshot), NULL, 0);
        obj.sections[bss].sh_size = program->artifact.bss;
        if (!shared) symbols[count++] = (Elf64_Sym){
            .st_info = ELF64_ST_INFO(STB_LOCAL, STT_SECTION), .st_shndx = bss
        };
    }
    unsigned first_global = count;
    for (Instance *i = program->instances; i; i = i->next) {
        if (!i->exported) continue;
        Token *t = i->function->name;
        symbols[count++] = (Elf64_Sym){
            .st_name = obj.strings.size, .st_info = ELF64_ST_INFO(STB_GLOBAL, STT_FUNC),
            .st_shndx = text, .st_value = obj.sections[text].sh_addr + i->wrapper
        };
        append(&obj.strings, t->text, t->length + 1);
    }
    unsigned flags = shared ? SHF_ALLOC : 0;
    unsigned str = section(&obj, shared ? ".dynstr" : ".strtab", SHT_STRTAB, flags, 1,
                           obj.strings.data, obj.strings.size);
    unsigned sym = section(&obj, shared ? ".dynsym" : ".symtab", shared ? SHT_DYNSYM : SHT_SYMTAB,
                           flags, 8, symbols, sizeof(Elf64_Sym) * count);
    obj.sections[sym].sh_link = str;
    obj.sections[sym].sh_info = first_global;
    obj.sections[sym].sh_entsize = sizeof(Elf64_Sym);
    if (shared) dynamic(&obj, str, sym, count, bss);
    else section(&obj, ".note.GNU-stack", SHT_PROGBITS, 0, 1, NULL, 0);
    if (bss) machine_relocations(&obj, slots, text, bss, sym);
    header.e_shstrndx = section(&obj, ".shstrtab", SHT_STRTAB, 0, 1, NULL, 0);
    obj.sections[header.e_shstrndx].sh_size = obj.names.size;
    append(&obj.image, obj.names.data, obj.names.size);
    while (obj.image.size % 8) append(&obj.image, "", 1);
    header.e_shoff = obj.image.size;
    header.e_shnum = obj.count + 1;
    append(&obj.image, obj.sections, sizeof(Elf64_Shdr) * header.e_shnum);
    memcpy(obj.image.data, &header, sizeof(header));
    program->artifact.kind = shared ? SHARED_LIBRARY : STATIC_ARCHIVE;
    Buffer image = shared ? obj.image : archive(&obj, count - first_global);
    if (program->listing) {
        program->listing->object = image.size - obj.image.size;
        program->listing->offset = program->listing->object + obj.sections[text].sh_offset;
    }
    ImageSource source = image_source(program);
    return checked_output(program, image, &source);
}
