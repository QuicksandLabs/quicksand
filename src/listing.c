#include "listing.h"
#include "risc_decode.h"
#include "x86.h"

void list_function(Program *p, size_t start, size_t end, const char *name, Token *site) {
    if (!p->listing) return;
    ImageRegion region = {start, end, name, site};
    append(&p->listing->regions, &region, sizeof(region));
}

void list_region(Program *p, size_t start, size_t end, const char *name) {
    list_function(p, start, end, name, NULL);
}

void list_data(Program *p, size_t start, size_t end, const char *name, Token *site) {
    if (!p->listing || !p->listing->layout || start == end) return;
    ImageRegion region = {start, end, name, site};
    append(&p->listing->constants, &region, sizeof(region));
}

static const ImageRegion *lookup(const ImageRegion *regions, size_t count, size_t start) {
    size_t left = 0;
    while (left < count) {
        size_t mid = left + (count - left) / 2;
        if (regions[mid].start == start) return regions + mid;
        if (regions[mid].start < start) left = mid + 1;
        else count = mid;
    }
    return NULL;
}

static void mark(unsigned char *bits, size_t index) {
    bits[index / 8] |= (unsigned char)(1u << (index % 8));
}

static unsigned decode(Architecture arch, Buffer image, size_t start, size_t end, size_t at,
                       RInstruction *op, char *line, size_t bytes) {
    if (arch != ARCH_AMD64)
        return risc_decode(arch, image.data, start, end, at, op, line, bytes) ? 4 : 0;
    X86 x;
    if (!x86_decode(image.data + at, end - at, &x)) return 0;
    op->branch = x.count && x.operands[0].kind == X86_RELATIVE;
    if (op->branch) op->target = (int64_t)at + x.length + x.operands[0].value;
    if (line && !x86_render(&x, (int64_t)at, line, bytes)) return 0;
    return x.length;
}

static void check_targets(Architecture arch, const ImageRegion *regions, size_t count, Buffer image,
                          size_t offset, size_t size) {
    size_t n = (size + 7) / 8;
    unsigned char *starts = allocate(n);
    unsigned char *targets = allocate(n);
    size_t previous = 0;
    for (size_t r = 0; r < count; ++r) {
        const ImageRegion *region = regions + r;
        size_t at = region->start;
        if (at < previous || at >= region->end || region->end > size)
            fatal("invalid code region at file offset 0x%zx", offset + at);
        for (; at < region->end;) {
            RInstruction op;
            unsigned bytes = decode(arch, image, offset + region->start, offset + region->end,
                                    offset + at, &op, NULL, 0);
            if (!bytes)
                fatal("unknown or truncated instruction in %s at file offset 0x%zx", region->name, offset + at);
            mark(starts, at);
            if (op.branch) {
                int64_t to = op.target - (int64_t)offset;
                if (to < 0 || (uint64_t)to >= size)
                    fatal("branch leaves code at file offset 0x%zx", offset + at);
                mark(targets, (size_t)to);
            }
            at += bytes;
        }
        previous = region->end;
    }
    for (size_t i = 0; i < n; ++i) {
        unsigned bad = targets[i] & ~starts[i];
        if (bad) fatal("branch misses instruction boundary at file offset 0x%zx", offset + i * 8 + __builtin_ctz(bad));
    }
}

static void byte_column(Buffer image, size_t at, unsigned length) {
    static const char hex[] = "0123456789abcdef";
    char bytes[33];
    for (unsigned j = 0; j < length; ++j) {
        unsigned value = image.data[at + j];
        bytes[j * 2] = hex[value >> 4];
        bytes[j * 2 + 1] = hex[value & 15];
    }
    bytes[length * 2] = 0;
    printf("%08zx  %-32s  ", at, bytes);
}

static void data_bytes(Buffer image, size_t start, size_t end) {
    for (size_t at = start; at < end;) {
        unsigned n = end - at > 16 ? 16 : (unsigned)(end - at);
        byte_column(image, at, n);
        fputs("db ", stdout);
        for (unsigned j = 0; j < n; ++j) printf("%s0x%02x", j ? ", " : "", image.data[at + j]);
        putchar('\n');
        at += n;
    }
}

static void render(Architecture arch, const ImageRegion *regions, size_t count, Buffer image, size_t offset) {
    size_t previous = 0;
    for (size_t r = 0; r < count; ++r) {
        const ImageRegion *region = regions + r;
        data_bytes(image, previous, offset + region->start);
        printf("%s:\n", region->name);
        for (size_t at = region->start; at < region->end;) {
            RInstruction op;
            char line[192];
            unsigned bytes = decode(arch, image, offset + region->start, offset + region->end,
                                    offset + at, &op, line, sizeof(line));
            if (!bytes)
                fatal("cannot render instruction at file offset 0x%zx", offset + at);
            byte_column(image, offset + at, bytes);
            fputs(line, stdout);
            if (op.branch) {
                size_t to = (size_t)(op.target - (int64_t)offset);
                const ImageRegion *label = lookup(regions, count, to);
                if (label) printf(" <%s>", label->name);
            }
            putchar('\n');
            at += bytes;
        }
        previous = offset + region->end;
    }
    data_bytes(image, previous, image.size);
    if (ferror(stdout) || fflush(stdout)) fatal("cannot write assembly listing");
}

void check_listing(Program *p, Buffer image, bool print) {
    Listing *listing = p->listing;
    const ImageRegion *regions = (const ImageRegion *)listing->regions.data;
    size_t count = listing->regions.size / sizeof(ImageRegion);
    size_t offset = listing->offset, size = p->artifact.data;
    if (!count || offset > image.size || size > image.size - offset) fatal("invalid code boundaries");
    check_targets(p->arch, regions, count, image, offset, size);
    if (p->artifact.kind == EXECUTABLE) {
        if (!lookup(regions, count, p->artifact.entry)) fatal("invalid startup instruction boundary");
    } else {
        for (Instance *i = p->instances; i; i = i->next) {
            if (i->exported && !lookup(regions, count, i->wrapper)) fatal("invalid export instruction boundary");
        }
    }
    if (print) render(p->arch, regions, count, image, offset);
}
