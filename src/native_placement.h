#ifndef QS_NATIVE_PLACEMENT_H
#define QS_NATIVE_PLACEMENT_H

#include "compiler.h"

typedef struct SectionSlot {
    struct CodeSection *section;
    struct SectionSlot *next;
    size_t index;
} SectionSlot;

typedef struct CodeSection {
    const char *name;
    Token *site;
    size_t hash, alignment, limit, offset, size;
    SectionSlot *first, *last;
    struct CodeSection *next;
} CodeSection;

typedef struct CodeSections {
    CodeSection *first, *last, **entries;
    size_t count, capacity, alignment;
} CodeSections;

CodeSection *declare_section(Program *p, Token *site, const char *name, bool executable, unsigned alignment);
void section_member(CodeSection *section, Function *function);
const char *placement_text(Function *function);
Instance **link_order(Program *p);
void finish_sections(Program *p, Buffer *image);

#endif
