#include "artifact.h"
#include "foreign.h"
#include "native_machine.h"
#include "risc_decode.h"
#include <elf.h>
#include <stddef.h>

typedef struct {
    const unsigned char *bytes;
    size_t size, base;
    ImageError *error;
} File;

typedef struct {
    const unsigned char *names;
    size_t bytes, count;
} ArchiveIndex;

static bool invalid(File f, size_t offset, const char *message) {
    f.error->offset = f.base + (offset < f.size ? offset : f.size);
    f.error->message = message;
    return false;
}

static bool contains(File f, size_t at, size_t n) {
    return at <= f.size && n <= f.size - at;
}

static bool matches(File f, size_t at, const void *expected, size_t n, const char *why) {
    if (!contains(f, at, n)) return invalid(f, f.size, why);
    const unsigned char *bytes = expected;
    if (n && memcmp(f.bytes + at, bytes, n)) {
        size_t i = 0;
        while (i < n && f.bytes[at + i] == bytes[i]) ++i;
        return invalid(f, at + i, why);
    }
    return true;
}

static bool profile(File f, size_t start, size_t limit, size_t data, unsigned cpu, bool compact) {
    const char *mark = compact ? "qs unverified x86-64-v" :
                       "Quicksand 0.1 linux-amd64 development unverified panic=result x86-64-v";
    size_t length = strlen(mark);
    if (data && (data <= start || data >= limit))
        return invalid(f, start, "invalid code and constant boundary");
    size_t pos = data ? data : start + 1;
    const char suffix[] = ": output setup failed\n";
    for (; pos < limit && length + 2 <= limit - pos; ++pos) {
        if (!data) {
            const unsigned char *at = memchr(f.bytes + pos, mark[0], limit - pos - length - 1);
            if (!at) break;
            pos = (size_t)(at - f.bytes);
        }
        if (!memcmp(f.bytes + pos, mark, length)) {
            size_t at = pos + length;
            unsigned version = f.bytes[at] - '0';
            if (!version || version > 4 || (cpu && version != cpu))
                return invalid(f, at, "wrong processor profile");
            if (!f.bytes[at + 1]) return true;
            if (compact && sizeof(suffix) - 1 <= limit - at - 1)
                return matches(f, at + 1, suffix, sizeof(suffix) - 1, "invalid output message");
            return invalid(f, at + 1, "unterminated build profile");
        }
        if (data) break;
    }
    return invalid(f, data ? data : start, "missing development profile");
}

static bool segment(File f, unsigned i, uint32_t type, uint32_t flags, size_t offset,
                    size_t addr, size_t length, size_t memory, size_t align) {
    Elf64_Phdr p = {
        .p_type = type, .p_flags = flags, .p_offset = offset, .p_vaddr = addr,
        .p_paddr = addr, .p_filesz = length, .p_memsz = memory, .p_align = align
    };
    return matches(f, sizeof(Elf64_Ehdr) + i * sizeof(p), &p, sizeof(p), "invalid segment or permissions");
}

static bool stack(File f, unsigned i) {
    return segment(f, i, PT_GNU_STACK, PF_R | PF_W, 0, 0, 0, 0, 16);
}

static Elf64_Shdr descriptor(File f, size_t table, size_t index) {
    Elf64_Shdr header;
    memcpy(&header, f.bytes + table + index * sizeof(header), sizeof(header));
    return header;
}

static bool payload_name(File f, size_t *offset, size_t limit, const char *prefix) {
    size_t start = *offset;
    if (start >= limit || f.bytes[start] != '.') return invalid(f, start, "invalid section name");
    size_t pos = start + 1;
    bool component = false;
    while (pos < limit && f.bytes[pos]) {
        unsigned c = f.bytes[pos];
        if (c == '.' && component) component = false;
        else if (c == '_' || (c | 32u) - 'a' < 26 || (c - '0' < 10 && (component || prefix))) component = true;
        else return invalid(f, pos, "invalid section name");
        ++pos;
    }
    if (pos == limit || !component) return invalid(f, pos, "unterminated section name");
    if (prefix) {
        size_t n = strlen(prefix);
        if (pos - start < n || memcmp(f.bytes + start, prefix, n))
            return invalid(f, start, "unexpected section name");
        if (pos - start > n) {
            if (f.bytes[start + n] != '.') return invalid(f, start + n, "invalid section suffix");
            for (size_t j = start + n + 1; j < pos; ++j)
                if ((unsigned)f.bytes[j] - '0' >= 10) return invalid(f, j, "invalid section suffix");
        }
    }
    *offset = pos + 1;
    return true;
}

static bool executable_sections(File f, Elf64_Ehdr h, bool compact, size_t start, size_t *load, size_t *data, size_t *alignment) {
    size_t count = h.e_shnum;
    size_t bytes = count * sizeof(Elf64_Shdr);
    if (count < 5 || count >= SHN_LORESERVE || h.e_shstrndx != count - 1)
        return invalid(f, offsetof(Elf64_Ehdr, e_shnum), "invalid executable section directory");
    size_t table = h.e_shoff;
    if (table % 8 || !contains(f, table, bytes) || bytes != f.size - table)
        return invalid(f, offsetof(Elf64_Ehdr, e_shoff), "invalid executable section bounds");
    if (!matches(f, table, &(Elf64_Shdr){0}, sizeof(Elf64_Shdr), "invalid null section")) return false;
    Elf64_Shdr names = descriptor(f, table, count - 1);
    if (names.sh_offset < start || names.sh_offset >= table || !names.sh_size ||
        names.sh_size > table - names.sh_offset || table - names.sh_offset - names.sh_size >= 8)
        return invalid(f, table - 1, "invalid section string bounds");
    size_t limit = names.sh_offset + names.sh_size;
    for (size_t j = limit; j < table; ++j)
        if (f.bytes[j]) return invalid(f, j, "nonzero section directory padding");
    *load = names.sh_offset;
    if (f.bytes[*load]) return invalid(f, *load, "invalid section name prefix");
    size_t name = *load + 1;
    size_t pos = start;
    for (size_t i = 1; i + 1 < count; ++i) {
        size_t at = table + i * sizeof(Elf64_Shdr);
        Elf64_Shdr s = descriptor(f, table, i);
        bool constants = i + 2 == count;
        bool text = i + 3 == count;
        size_t align = s.sh_addralign;
        if (!align || align >= (128u << 20) || (align & (align - 1)) || ((text || constants) && align != 1))
            return invalid(f, at, "invalid executable section alignment");
        if (*alignment < align) *alignment = align;
        size_t gap = (align - pos % align) % align;
        if (gap > *load - pos) return invalid(f, at, "section padding exceeds executable");
        for (size_t j = 0; j < gap; ++j)
            if (f.bytes[pos + j]) return invalid(f, pos + j, "nonzero section padding");
        pos += gap;
        if (s.sh_size > *load - pos) return invalid(f, at, "section exceeds executable");
        if (text && (h.e_entry < pos || h.e_entry >= pos + s.sh_size))
            return invalid(f, at, "entry point outside generated code");
        if (constants) *data = pos;
        size_t delta = constants && !compact && pos % 4096 ? 4096 : 0;
        Elf64_Shdr expected = {
            .sh_name = (Elf64_Word)(name - *load), .sh_type = SHT_PROGBITS,
            .sh_flags = SHF_ALLOC | (constants ? 0 : SHF_EXECINSTR), .sh_addr = pos + delta,
            .sh_offset = pos, .sh_size = s.sh_size, .sh_addralign = align
        };
        if (!matches(f, at, &expected, sizeof(expected), "invalid executable section")) return false;
        if (!payload_name(f, &name, limit, constants ? ".rodata" : text ? ".text" : NULL)) return false;
        pos += s.sh_size;
    }
    if (pos != *load) return invalid(f, pos, "unexpected executable payload");
    if (limit - name != sizeof(".shstrtab") || memcmp(f.bytes + name, ".shstrtab", sizeof(".shstrtab")))
        return invalid(f, name, "invalid section name table");
    Elf64_Shdr expected = {
        .sh_type = SHT_STRTAB, .sh_name = (Elf64_Word)(name - *load), .sh_offset = *load,
        .sh_size = names.sh_size, .sh_addralign = 1
    };
    return matches(f, table + bytes - sizeof(expected), &expected, sizeof(expected), "invalid section name table");
}

static bool risc_program(File f, Elf64_Ehdr h, Artifact wanted) {
    bool arm = wanted.arch == ARCH_AARCH64;
    size_t page = arm ? 65536 : 4096;
    if ((h.e_phnum != 2 && h.e_phnum != 3) || h.e_shnum || f.size > INT32_MAX)
        return invalid(f, offsetof(Elf64_Ehdr, e_phnum), "invalid native executable layout");
    if (!segment(f, 0, PT_LOAD, PF_R | PF_X, 0, 0, f.size, f.size, page) || !stack(f, h.e_phnum - 1)) return false;
    size_t globals = 0, global_bytes = 0;
    if (h.e_phnum == 3) {
        Elf64_Phdr writable;
        memcpy(&writable, f.bytes + sizeof(h) + sizeof(writable), sizeof(writable));
        globals = (f.size + page - 1) & ~(page - 1);
        global_bytes = writable.p_memsz;
        if (!global_bytes || global_bytes % 8 || global_bytes > (128u << 20) || (wanted.kind && wanted.bss != global_bytes))
            return invalid(f, sizeof(h) + sizeof(writable), "invalid writable extent");
        if (!segment(f, 1, PT_LOAD, PF_R | PF_W, globals, globals, 0, global_bytes, page)) return false;
    } else if (wanted.bss) return invalid(f, offsetof(Elf64_Ehdr, e_phnum), "invalid native executable layout");
    const char *stamp = arm ? "qs unverified aarch64" : "qs unverified riscv64";
    size_t start = sizeof(h) + h.e_phnum * sizeof(Elf64_Phdr);
    size_t data = wanted.data, len = strlen(stamp) + 1;
    if (!data) {
        data = start + 8;
        while (contains(f, data, len) && memcmp(f.bytes + data, stamp, len)) data += 8;
    }
    if (data <= start || data % 8) return invalid(f, data, "invalid constant boundary");
    if (!matches(f, data, stamp, len, "missing development profile")) return false;
    size_t end = data;
    uint32_t last;
    memcpy(&last, f.bytes + data - 4, 4);
    if (!last) end -= 4;
    if (h.e_entry < start || h.e_entry >= end || h.e_entry % 4 || (wanted.kind && h.e_entry != wanted.entry))
        return invalid(f, offsetof(Elf64_Ehdr, e_entry), "invalid entry point");
    for (size_t at = start; at < end; at += 4) {
        RInstruction op;
        if (!risc_decode(wanted.arch, f.bytes, start, end, at, &op, NULL, 0))
            return invalid(f, at, "unknown or truncated instruction");
        uint64_t to = (uint64_t)op.target;
        if (op.branch && (to < start || to >= end || to % 4))
            return invalid(f, at, "branch outside instruction boundaries");
        if (op.address && (to < data || to >= f.size) && (!globals || to < globals || to >= globals + global_bytes))
            return invalid(f, at, "invalid constant reference");
    }
    return true;
}

static bool program(File f, Elf64_Ehdr h, Artifact wanted, unsigned cpu) {
    if (wanted.arch != ARCH_AMD64) return risc_program(f, h, wanted);
    if (h.e_phnum < 2 || h.e_phnum > 4)
        return invalid(f, offsetof(Elf64_Ehdr, e_phnum), "wrong program header count");
    size_t start = sizeof(h) + h.e_phnum * sizeof(Elf64_Phdr);
    if (start > f.size) return invalid(f, f.size, "truncated program headers");
    Elf64_Phdr last;
    size_t at = sizeof(h) + (h.e_phnum - 2) * sizeof(last);
    memcpy(&last, f.bytes + at, sizeof(last));
    bool writable = last.p_type == PT_LOAD && last.p_flags == (PF_R | PF_W);
    if (h.e_phnum < 2 + writable || h.e_phnum > 3 + writable)
        return invalid(f, at, "invalid writable segment");
    bool compact = h.e_phnum == 2 + writable;
    Elf64_Phdr first;
    memcpy(&first, f.bytes + sizeof(h), sizeof(first));
    size_t load = f.size, data = wanted.data, alignment = 4096;
    if (h.e_shnum) {
        if (!executable_sections(f, h, compact, start, &load, &data, &alignment)) return false;
        if (wanted.kind && wanted.data != data) return invalid(f, data, "inconsistent constant boundary");
    }
    size_t end = compact ? load : first.p_filesz;
    if (end <= start || end > load || (!compact && (end == load || end % 64)))
        return invalid(f, sizeof(h) + offsetof(Elf64_Phdr, p_filesz), "invalid executable extent");
    if (h.e_entry < start || h.e_entry >= end || (wanted.kind && h.e_entry != wanted.entry))
        return invalid(f, offsetof(Elf64_Ehdr, e_entry), "invalid entry point");
    if (!segment(f, 0, PT_LOAD, PF_R | PF_X, 0, 0, end, end, alignment)) return false;
    if (!compact) {
        size_t addr = end % 4096 ? end + 4096 : end;
        if (data && data != end) return invalid(f, end, "inconsistent data segment");
        if (!segment(f, 1, PT_LOAD, PF_R, end, addr, load - end, load - end, 4096)) return false;
    }
    if (writable) {
        size_t address = (load + (!compact && end % 4096 ? 4096 : 0) + 4095) & ~(size_t)4095;
        if (!last.p_memsz || last.p_memsz % 8 || last.p_memsz > (128u << 20))
            return invalid(f, at, "invalid writable extent");
        if (!segment(f, h.e_phnum - 2, PT_LOAD, PF_R | PF_W, address, address, 0, last.p_memsz, 4096))
            return false;
    }
    if (wanted.kind && wanted.bss != (writable ? last.p_memsz : 0))
        return invalid(f, at, "inconsistent writable extent");
    return stack(f, h.e_phnum - 1) &&
           profile(f, h.e_entry, load, compact ? data : end, cpu, compact);
}

static uint32_t big_endian(const unsigned char *b) {
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}

static bool member(File f, size_t at, const char *name, size_t *bytes) {
    if (!contains(f, at, 60)) return invalid(f, f.size, "truncated archive header");
    size_t n = 0;
    for (size_t i = 48; i < 58 && f.bytes[at + i] >= '0' && f.bytes[at + i] <= '9'; ++i)
        n = 10 * n + f.bytes[at + i] - '0';
    char text[61];
    int length = snprintf(text, sizeof(text), "%-16s0           0     0     100644  %-10zu" "\x60\n", name, n);
    if (length != 60) return invalid(f, at, "invalid archive header");
    if (!matches(f, at, text, 60, "invalid archive header")) return false;
    if (!contains(f, at + 60, n + n % 2)) return invalid(f, f.size, "truncated archive member");
    if ((n & 1) && f.bytes[at + 60 + n] != '\n') return invalid(f, at + 60 + n, "invalid archive padding");
    *bytes = n;
    return true;
}

static bool archive_object(File *object, ArchiveIndex *index) {
    File f = *object;
    size_t length, size;
    if (!member(f, 8, "/", &length)) return false;
    if (length < 4) return invalid(f, 68, "missing archive index");
    size_t n = big_endian(f.bytes + 68);
    if (!n || n > MAX_INSTANCES || n > (length - 4) / 4) return invalid(f, 68, "invalid archive index size");
    size_t second = 68 + length + length % 2;
    for (size_t j = 0; j < n; ++j)
        if (big_endian(f.bytes + 72 + 4 * j) != second) return invalid(f, 72 + 4 * j, "wrong object address");
    if (!member(f, second, "quicksand.o/", &size)) return false;
    size_t start = second + 60;
    if (start + size + size % 2 != f.size) return invalid(f, start + size, "extra archive members");
    *index = (ArchiveIndex){f.bytes + 72 + 4 * n, length - 4 - 4 * n, n};
    *object = (File){f.bytes + start, size, start, f.error};
    return true;
}

typedef struct {
    Elf64_Shdr sections[8];
    size_t offset, name, table;
    unsigned count, end;
    bool shared;
} Directory;

static bool section(File f, Directory *d, const char *name, uint32_t type, uint64_t flags,
                    unsigned align, unsigned width, unsigned link, unsigned info) {
    unsigned index = ++d->count;
    if (index > d->end) return invalid(f, d->table, "missing section");
    const Elf64_Shdr *s = d->sections + index;
    size_t at = d->table + index * sizeof(*s);
    size_t start = (d->offset + align - 1) / align * align;
    if (start > d->table) return invalid(f, at, "invalid section alignment");
    if (type != SHT_NOBITS && s->sh_size > d->table - start)
        return invalid(f, at + offsetof(Elf64_Shdr, sh_size), "section exceeds file");
    for (size_t j = d->offset; j < start; ++j)
        if (f.bytes[j]) return invalid(f, j, "nonzero section padding");
    size_t offset = type == SHT_NOBITS && d->shared ? s->sh_offset : start;
    Elf64_Shdr expected = {
        .sh_name = d->name, .sh_type = type, .sh_flags = flags, .sh_offset = offset, .sh_size = s->sh_size,
        .sh_addr = d->shared && (flags & SHF_ALLOC) ? offset : 0, .sh_link = link, .sh_info = info,
        .sh_addralign = align, .sh_entsize = width
    };
    if (!matches(f, at, &expected, sizeof(expected), "invalid section attributes")) return false;
    const Elf64_Shdr *names = &d->sections[d->end];
    size_t bytes = strlen(name) + 1;
    if (d->name + bytes > names->sh_size) return invalid(f, at, "invalid section name offset");
    if (!matches(f, names->sh_offset + d->name, name, bytes, "unexpected section name")) return false;
    d->name += bytes;
    d->offset = start + (type == SHT_NOBITS ? 0 : s->sh_size);
    return true;
}

static bool identifier(const unsigned char *text, size_t length) {
    if (!length) return false;
    for (size_t j = 0; j < length; ++j) {
        unsigned char c = text[j];
        if (c != '_' && !(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') &&
            !(j && c >= '0' && c <= '9')) return false;
    }
    return true;
}

static bool symbols(File f, const Directory *d, ArchiveIndex index, const ImageSource *source, size_t data) {
    const Elf64_Shdr *code = d->sections + 1;
    const Elf64_Shdr *table = d->sections + d->count;
    const Elf64_Shdr *names = table - 1;
    size_t at = table->sh_offset, first = table->sh_info;
    size_t count = table->sh_size / sizeof(Elf64_Sym);
    if (table->sh_size % sizeof(Elf64_Sym) || count <= first || count - first > MAX_INSTANCES)
        return invalid(f, at, "invalid symbol count");
    if (!names->sh_size || f.bytes[names->sh_offset]) return invalid(f, names->sh_offset, "invalid string table");
    if (!matches(f, at, &(Elf64_Sym){0}, sizeof(Elf64_Sym), "invalid null symbol")) return false;
    if (first == 2) {
        Elf64_Sym local = {.st_info = ELF64_ST_INFO(STB_LOCAL, STT_SECTION), .st_shndx = 2};
        if (!matches(f, at + sizeof(local), &local, sizeof(local), "invalid BSS symbol")) return false;
    }
    if (!d->shared && (index.count != count - first || index.bytes != names->sh_size - 1 ||
                       memcmp(index.names, f.bytes + names->sh_offset + 1, index.bytes)))
        return invalid(f, names->sh_offset, "archive index and exports disagree");
    size_t off = 1, lower = 0;
    Instance *entries = source ? source->instances : NULL;
    for (size_t j = first; j < count; ++j) {
        Elf64_Sym sym;
        size_t pos = at + j * sizeof(sym);
        memcpy(&sym, f.bytes + pos, sizeof(sym));
        const unsigned char *name = f.bytes + names->sh_offset + off;
        const unsigned char *end = memchr(name, 0, names->sh_size - off);
        if (!end || !identifier(name, (size_t)(end - name)))
            return invalid(f, names->sh_offset + off, "invalid export name");
        size_t wrapper = sym.st_value - code->sh_addr;
        size_t limit = data ? data : code->sh_size;
        if (wrapper < lower || wrapper % 16 || wrapper >= limit || limit - wrapper < 4)
            return invalid(f, pos + offsetof(Elf64_Sym, st_value), "export address outside wrapper code");
        size_t at_entry = code->sh_offset + wrapper;
        uint32_t reserve = 0;
        if (limit - wrapper >= 7 && !memcmp(f.bytes + at_entry, "\x48\x81\xec", 3)) {
            memcpy(&reserve, f.bytes + at_entry + 3, sizeof(reserve));
            if (reserve < 128) return invalid(f, at_entry + 3, "invalid export stack frame");
        } else {
            if (!matches(f, at_entry, "\x48\x83\xec", 3, "invalid export entry")) return false;
            reserve = f.bytes[at_entry + 3];
            if (reserve >= 128) return invalid(f, at_entry + 3, "invalid export stack frame");
        }
        bool direct = reserve % 16 == 8 && reserve <= MAX_ARGS * 8 + 8;
        bool frame = reserve <= MAX_STACK && reserve >= sizeof(ForeignFrame) + SLOT_SIZE &&
                     !((reserve - sizeof(ForeignFrame)) % SLOT_SIZE);
        bool typed_frame = reserve >= sizeof(ForeignFrame) &&
                           reserve <= native_outcome_export_reserve(2 * MAX_ARGS) &&
                           !((reserve - sizeof(ForeignFrame)) % 16);
        if (!direct && !frame && !typed_frame) return invalid(f, at_entry + 3, "invalid export stack frame");
        if (source) {
            while (entries && !entries->exported) entries = entries->next;
            if (!entries || entries->wrapper != wrapper ||
                strcmp((const char *)name, entries->function->name->text))
                return invalid(f, pos, "export differs from source declaration");
            if (!source->exports || !source->storage || entries->ordinal >= source->count)
                return invalid(f, pos, "missing export signature");
            const ForeignExport *abi = source->exports + entries->ordinal;
            size_t required = abi->scalar
                ? foreign_reserve(entries->args, entries->function->count, source->storage)
                : abi->typed_plan ? native_outcome_export_reserve((unsigned)entries->arguments)
                : abi->plan && abi->word_packet
                    ? native_outcome_export_reserve((unsigned)(entries->arguments + entries->results))
                : abi->plan ? sizeof(ForeignFrame) + (size_t)(entries->arguments + entries->results) * SLOT_SIZE : 40;
            if (reserve != required || abi->reserve != required)
                return invalid(f, at_entry + 3, "export stack frame differs from source declaration");
            entries = entries->next;
        }
        Elf64_Sym expected = {
            .st_name = off, .st_info = ELF64_ST_INFO(STB_GLOBAL, STT_FUNC), .st_shndx = 1, .st_value = sym.st_value
        };
        if (!matches(f, pos, &expected, sizeof(sym), "invalid exported symbol")) return false;
        off += (size_t)(end - name) + 1;
        lower = wrapper + 4;
    }
    while (entries && !entries->exported) entries = entries->next;
    if (entries || off != names->sh_size) return invalid(f, at, "incomplete exports");
    return true;
}

static bool shared_metadata(File f, Directory *d, size_t bss) {
    unsigned sym = d->count, str = sym - 1;
    const Elf64_Shdr *s = d->sections;
    if (!section(f, d, ".hash", SHT_HASH, SHF_ALLOC, 4, 4, sym, 0)) return false;
    size_t hash = s[d->count].sh_offset;
    size_t count = s[sym].sh_size / sizeof(Elf64_Sym);
    if (s[d->count].sh_size != (count + 3) * 4) return invalid(f, hash, "invalid symbol hash size");
    for (size_t i = 0; i < count + 3; ++i) {
        uint32_t value = i == 1 ? count : i < 3 ? 1 : i == 3 || i == count + 2 ? 0 : i - 2;
        if (!matches(f, hash + 4 * i, &value, 4, "invalid symbol hash chain")) return false;
    }
    if (!section(f, d, ".dynamic", SHT_DYNAMIC, SHF_ALLOC, 8, sizeof(Elf64_Dyn), str, 0)) return false;
    size_t dynamic = s[d->count].sh_offset;
    static const int tags[] = {DT_HASH, DT_STRTAB, DT_STRSZ, DT_SYMTAB, DT_SYMENT, DT_NULL};
    size_t values[] = {hash, s[str].sh_offset, s[str].sh_size, s[sym].sh_offset, sizeof(Elf64_Sym), 0};
    size_t n = sizeof(tags) / sizeof(*tags), bytes = n * sizeof(Elf64_Dyn);
    if (s[d->count].sh_size != bytes) return invalid(f, dynamic, "invalid dynamic table size");
    for (size_t j = 0; j < n; ++j) {
        Elf64_Dyn entry = {.d_tag = tags[j], .d_un.d_val = values[j]};
        if (!matches(f, dynamic + j * sizeof(entry), &entry, sizeof(entry), "invalid dynamic entry")) return false;
    }
    if (!segment(f, 0, PT_LOAD, PF_R | PF_X, 0, 0, d->offset, d->offset, 4096) ||
        !segment(f, 1, PT_DYNAMIC, PF_R, dynamic, dynamic, bytes, bytes, 8) || !stack(f, 2)) return false;
    if (bss) {
        size_t addr = (d->offset + 4095) & ~(size_t)4095;
        if (s[2].sh_addr != addr) return invalid(f, d->table + 2 * sizeof(*s), "invalid BSS address");
        if (!segment(f, 3, PT_LOAD, PF_R | PF_W, addr, addr, 0, bss, 4096)) return false;
    }
    return true;
}

static bool archive_metadata(File f, Directory *d, size_t bss, size_t limit) {
    unsigned sym = d->count;
    if (!section(f, d, ".note.GNU-stack", SHT_PROGBITS, 0, 1, 0, 0, 0)) return false;
    if (d->sections[d->count].sh_size) return invalid(f, d->offset, "invalid stack note");
    if (!bss) return true;
    if (!section(f, d, ".rela.text", SHT_RELA, SHF_INFO_LINK, 8, sizeof(Elf64_Rela), sym, 1)) return false;
    Elf64_Shdr *rel = d->sections + d->count;
    if (!rel->sh_size || rel->sh_size % sizeof(Elf64_Rela)) return invalid(f, rel->sh_offset, "invalid relocations");
    size_t previous = 0;
    for (size_t pos = rel->sh_offset; pos < d->offset; pos += sizeof(Elf64_Rela)) {
        Elf64_Rela r;
        memcpy(&r, f.bytes + pos, sizeof(r));
        if (r.r_info != ELF64_R_INFO(1, R_X86_64_PC32) || r.r_addend != -4 || r.r_offset < previous + 3 ||
            r.r_offset >= limit || limit - r.r_offset < 4) return invalid(f, pos, "invalid CPU table relocation");
        size_t off = d->sections[1].sh_offset + r.r_offset;
        bool owner = !memcmp(f.bytes + off - 3, "\x48\x8d\x3d\0\0\0\0", 7);
        if (!owner && (bss < sizeof(MachineSnapshot) || memcmp(f.bytes + off - 3, "\x4c\x8d\x0d\0\0\0\0", 7)))
            return invalid(f, off - 3, "invalid relocation site");
        previous = r.r_offset + 4;
    }
    return true;
}

static bool library(File f, Elf64_Ehdr h, ArchiveIndex index, Artifact wanted, unsigned cpu, const ImageSource *source) {
    bool shared = h.e_type == ET_DYN;
    if (h.e_shnum < 6 || h.e_shnum > 8 || h.e_shstrndx + 1 != h.e_shnum)
        return invalid(f, offsetof(Elf64_Ehdr, e_shnum), "invalid section directory");
    size_t bytes = h.e_shnum * sizeof(Elf64_Shdr);
    if (!contains(f, h.e_shoff, bytes) || h.e_shoff % 8 || h.e_shoff + bytes != f.size)
        return invalid(f, offsetof(Elf64_Ehdr, e_shoff), "invalid section table bounds");
    Directory d = {
        .offset = sizeof(h) + h.e_phnum * sizeof(Elf64_Phdr), .name = 1, .table = h.e_shoff,
        .end = h.e_shstrndx, .shared = shared
    };
    memcpy(d.sections, f.bytes + d.table, bytes);
    const Elf64_Shdr *names = d.sections + d.end;
    if (!contains(f, names->sh_offset, names->sh_size) || !names->sh_size || f.bytes[names->sh_offset])
        return invalid(f, d.table + bytes - sizeof(*names), "invalid section name table");
    if (!matches(f, d.table, &(Elf64_Shdr){0}, sizeof(*names), "invalid null section")) return false;
    if (!section(f, &d, ".text", SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, 64, 0, 0, 0)) return false;
    size_t code = d.sections[1].sh_offset;
    if (wanted.data >= d.offset - code || (wanted.data && wanted.data % 64))
        return invalid(f, code, "invalid text extent");
    if (!profile(f, code, d.offset, wanted.data ? code + wanted.data : 0, cpu, false)) return false;
    size_t bss = 0;
    if (d.sections[2].sh_type == SHT_NOBITS) {
        if (!section(f, &d, ".bss", SHT_NOBITS, SHF_ALLOC | SHF_WRITE, _Alignof(MachineSnapshot), 0, 0, 0))
            return false;
        bss = d.sections[2].sh_size;
        if ((bss != sizeof(uintptr_t) && bss < sizeof(MachineSnapshot)) || bss % sizeof(uintptr_t) ||
            bss > sizeof(MachineSnapshot) + MAX_INSTANCES * sizeof(uintptr_t))
            return invalid(f, d.table + 2 * sizeof(Elf64_Shdr), "invalid CPU table size");
    }
    if ((wanted.kind && wanted.bss != bss) || (shared && h.e_phnum != 3 + (bss != 0)))
        return invalid(f, offsetof(Elf64_Ehdr, e_phnum), "inconsistent CPU table mapping");
    unsigned flags = shared ? SHF_ALLOC : 0;
    if (!section(f, &d, shared ? ".dynstr" : ".strtab", SHT_STRTAB, flags, 1, 0, 0, 0) ||
        !section(f, &d, shared ? ".dynsym" : ".symtab", shared ? SHT_DYNSYM : SHT_SYMTAB,
                 flags, 8, sizeof(Elf64_Sym), d.count, !shared && bss ? 2 : 1)) return false;
    if (!symbols(f, &d, index, source, wanted.data)) return false;
    if (shared) {
        if (!shared_metadata(f, &d, bss)) return false;
    } else if (!archive_metadata(f, &d, bss, wanted.data ? wanted.data : d.sections[1].sh_size)) return false;
    if (!section(f, &d, ".shstrtab", SHT_STRTAB, 0, 1, 0, 0, 0)) return false;
    if (d.end != d.count || d.name != names->sh_size || d.table - d.offset >= 8)
        return invalid(f, d.offset, "unexpected section contents");
    while (d.offset < d.table) {
        if (f.bytes[d.offset]) return invalid(f, d.offset, "nonzero table padding");
        ++d.offset;
    }
    return true;
}

ArtifactKind check_image(Buffer file, Artifact wanted, unsigned cpu, const ImageSource *source, ImageError *failure) {
    File f = {file.data, file.size, 0, failure};
    ArchiveIndex index = {0};
    bool archive = contains(f, 0, 8) && !memcmp(f.bytes, "!<arch>\n", 8);
    if (archive && !archive_object(&f, &index)) return false;
    Elf64_Ehdr h;
    if (f.size < sizeof(h)) return invalid(f, f.size, "truncated ELF header");
    memcpy(&h, f.bytes, sizeof(h));
    ArtifactKind kind = archive ? STATIC_ARCHIVE : h.e_shnum && !h.e_entry ? SHARED_LIBRARY : EXECUTABLE;
    if (wanted.kind && (wanted.kind != kind || !wanted.data)) return invalid(f, 0, "unexpected output kind");
    unsigned machine = EM_X86_64;
    if (wanted.arch != ARCH_AMD64) {
        if (kind != EXECUTABLE) return invalid(f, 0, "unexpected output kind");
        machine = wanted.arch == ARCH_AARCH64 ? EM_AARCH64 : EM_RISCV;
    }
    Elf64_Ehdr expected = {
        .e_ident = {ELFMAG0, ELFMAG1, ELFMAG2, ELFMAG3, ELFCLASS64, ELFDATA2LSB, EV_CURRENT},
        .e_version = EV_CURRENT, .e_machine = (Elf64_Half)machine, .e_type = archive ? ET_REL : ET_DYN,
        .e_flags = wanted.arch == ARCH_RISCV64 ? EF_RISCV_FLOAT_ABI_DOUBLE : 0,
        .e_ehsize = sizeof(h), .e_entry = kind == EXECUTABLE ? h.e_entry : 0,
        .e_phoff = archive ? 0 : sizeof(h), .e_phentsize = archive ? 0 : sizeof(Elf64_Phdr),
        .e_phnum = archive ? 0 : h.e_phnum, .e_shoff = h.e_shnum ? h.e_shoff : 0,
        .e_shnum = h.e_shnum, .e_shstrndx = h.e_shnum ? h.e_shstrndx : 0,
        .e_shentsize = h.e_shnum ? sizeof(Elf64_Shdr) : 0
    };
    if (!matches(f, 0, &expected, sizeof(h), "invalid ELF header")) return false;
    bool valid = kind == EXECUTABLE ? program(f, h, wanted, cpu) :
                 library(f, h, index, wanted, cpu, source);
    return valid ? kind : NO_IMAGE;
}

Buffer checked_output(Program *p, Buffer file, const ImageSource *source) {
    ImageError error;
    if (p->artifact.arch != p->arch) fatal("invalid compiler output architecture");
    if (!source && p->artifact.kind != EXECUTABLE) fatal("missing compiler output signatures");
    if (!check_image(file, p->artifact, p->cpu, source, &error))
        fatal("invalid compiler output at file offset 0x%zx: %s", error.offset, error.message);
    return file;
}
