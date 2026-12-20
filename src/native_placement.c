#include "native_placement.h"
#include <elf.h>

static size_t name_hash(const char *name) {
    Hash h = hash_start();
    hash_string(&h, name);
    Digest digest = hash_end(&h);
    size_t value;
    memcpy(&value, digest.bytes, sizeof(value));
    return value;
}

static CodeSection **lookup(CodeSections *all, const char *name, size_t hash) {
    size_t mask = all->capacity - 1;
    size_t at = hash & mask;
    while (all->entries[at] && strcmp(all->entries[at]->name, name)) at = (at + 1) & mask;
    return all->entries + at;
}

static void grow(CodeSections *all) {
    all->capacity = all->capacity ? all->capacity * 2 : 16;
    all->entries = allocate(all->capacity * sizeof(*all->entries));
    for (CodeSection *s = all->first; s; s = s->next) *lookup(all, s->name, s->hash) = s;
}

CodeSection *declare_section(Program *p, Token *site, const char *name, bool executable, unsigned alignment) {
    if (p->library) error(site, "named code sections require an executable output");
    if (!strcmp(name, ".shstrtab")) error(site, "'.shstrtab' is reserved for ELF section names");
    if (!p->sections) p->sections = allocate(sizeof(CodeSections));
    CodeSections *all = p->sections;
    if (all->count * 2 >= all->capacity) grow(all);
    size_t hash = name_hash(name);
    CodeSection **entry = lookup(all, name, hash);
    if (*entry) {
        if (alignment && alignment != (*entry)->alignment)
            error(site, "alignment conflicts with the first declaration of section '%s'", name);
        return *entry;
    }
    if (!executable) error(site, "a code section needs the 'exec' attribute");
    if (all->count + 5 >= SHN_LORESERVE) error(site, "too many named ELF sections");
    CodeSection *section = allocate(sizeof(*section));
    section->name = name;
    section->site = site;
    section->hash = hash;
    section->alignment = alignment ? alignment : 1;
    if (all->alignment < section->alignment) all->alignment = section->alignment;
    *entry = section;
    if (all->last) all->last->next = section;
    else all->first = section;
    all->last = section;
    ++all->count;
    return section;
}

void section_member(CodeSection *section, Function *function) {
    if (function->placement) error(function->name, "hot and cold cannot override explicit section order");
    SectionSlot *slot = allocate(sizeof(*slot));
    slot->section = section;
    function->section = slot;
    if (section->last) section->last->next = slot;
    else section->first = slot;
    section->last = slot;
}

const char *placement_text(Function *function) {
    const char *where = NULL;
    if (function->section) {
        CodeSection *s = function->section->section;
        where = format("section %s exec align=%zu", s->name, s->alignment);
    } else if (function->placement == HOT_CODE) where = "hot";
    else if (function->placement == COLD_CODE) where = "cold";
    if (!function->optimize_size) return where;
    return where ? format("%s, opt(size)", where) : "opt(size)";
}

static size_t section_order(Program *p, Instance **order) {
    CodeSections *all = p->sections;
    if (!all) return 0;
    for (CodeSection *s = all->first; s; s = s->next)
        for (SectionSlot *slot = s->first; slot; slot = slot->next) slot->index = 0;
    for (int j = 0; j < p->instance_count; ++j) {
        SectionSlot *slot = p->ordered[j]->function->section;
        if (slot) ++slot->index;
    }
    size_t n = 0;
    for (CodeSection *s = all->first; s; s = s->next) {
        for (SectionSlot *slot = s->first; slot; slot = slot->next) {
            size_t count = slot->index;
            slot->index = n;
            n += count;
        }
        s->limit = n;
    }
    for (int j = 0; j < p->instance_count; ++j) {
        Instance *i = p->ordered[j];
        SectionSlot *slot = i->function->section;
        if (slot) order[slot->index++] = i;
    }
    return n;
}

static size_t place_callees(Instance **order, bool *seen, size_t count, Instance *root) {
    size_t start = count;
    order[count++] = root;
    seen[root->ordinal] = true;
    for (; start < count; ++start) {
        Instance *caller = order[start];
        if (!caller->retained) continue;
        for (Instruction *op = native_body(caller)->first; op; op = op->next) {
            if (op->inactive) continue;
            for (size_t j = 0; j < target_count(op); ++j) {
                Instance *callee = target_at(op, j);
                if (!callee->retained || callee->function->placement != HOT_CODE || seen[callee->ordinal]) continue;
                seen[callee->ordinal] = true;
                order[count++] = callee;
            }
        }
    }
    return count;
}

Instance **link_order(Program *p) {
    if (!p->sections && !p->place_functions) return p->ordered;
    size_t total = (size_t)p->instance_count;
    Instance **order = allocate(total * sizeof(*order));
    size_t n = section_order(p, order);
    bool *seen = p->place_functions ? allocate(total * sizeof(bool)) : NULL;
    for (unsigned kind = ORDINARY_CODE; kind <= COLD_CODE; ++kind) {
        for (size_t j = 0; j < total; ++j) {
            Instance *i = p->ordered[j];
            if (i->function->section || i->function->placement != kind) continue;
            if (!seen) order[n++] = i;
            else if (!seen[i->ordinal]) n = place_callees(order, seen, n, i);
        }
        if (!seen) break;
    }
    if (n != total) fatal("incomplete native function order");
    return order;
}

static const char *automatic_name(CodeSections *sections, const char *base) {
    const char *name = base;
    for (unsigned j = 0; *lookup(sections, name, name_hash(name)); ++j) name = format("%s.%u", base, j);
    return name;
}

static void payload(Elf64_Shdr *out, Buffer *names, const char *name, size_t offset, size_t size,
                    size_t alignment, size_t address, bool executable) {
    *out = (Elf64_Shdr){
        .sh_name = (Elf64_Word)names->size, .sh_type = SHT_PROGBITS,
        .sh_flags = SHF_ALLOC | (executable ? SHF_EXECINSTR : 0),
        .sh_addr = address, .sh_offset = offset, .sh_size = size, .sh_addralign = alignment
    };
    append(names, name, strlen(name) + 1);
}

void finish_sections(Program *p, Buffer *image) {
    CodeSections *sections = p->sections;
    if (!sections) return;
    size_t file_size = image->size;
    size_t count = sections->count + 4;
    Elf64_Shdr *table = allocate(count * sizeof(*table));
    Buffer names = {0};
    append(&names, "", 1);
    size_t index = 1;
    for (CodeSection *s = sections->first; s; s = s->next)
        payload(table + index++, &names, s->name, s->offset, s->size, s->alignment, s->offset, true);
    Elf64_Ehdr header;
    Elf64_Phdr segments[2];
    memcpy(&header, image->data, sizeof(header));
    memcpy(segments, image->data + sizeof(header), sizeof(segments));
    if (sections->alignment > segments[0].p_align) {
        segments[0].p_align = sections->alignment;
        memcpy(image->data + sizeof(header), segments, sizeof(segments));
    }
    size_t text = sections->last->offset + sections->last->size;
    size_t data = p->artifact.data;
    size_t address = p->scalar_image ? data : segments[1].p_vaddr;
    payload(table + index++, &names, automatic_name(sections, ".text"), text, data - text, 1, text, true);
    payload(table + index++, &names, automatic_name(sections, ".rodata"), data, file_size - data, 1, address, false);
    size_t label = names.size;
    append(&names, ".shstrtab", sizeof(".shstrtab"));
    table[index] = (Elf64_Shdr){
        .sh_type = SHT_STRTAB, .sh_offset = file_size, .sh_name = (Elf64_Word)label,
        .sh_size = names.size, .sh_addralign = 1
    };
    append(image, names.data, names.size);
    uint64_t zeros = 0;
    append(image, &zeros, (8 - image->size % 8) % 8);
    header.e_shstrndx = (Elf64_Half)index;
    header.e_shoff = image->size;
    header.e_shnum = (Elf64_Half)count;
    header.e_shentsize = sizeof(*table);
    append(image, table, count * sizeof(*table));
    memcpy(image->data, &header, sizeof(header));
    p->footprint.headers += image->size - file_size;
    p->footprint.total = image->size;
}
