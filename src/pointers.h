#ifndef QS_POINTERS_H
#define QS_POINTERS_H

#include "check.h"

typedef struct {
    int list, descriptor, identity;
    int position;
    unsigned flags;
    Type type;
    bool known, relative;
    uint64_t index;
    Instruction *start;
} Element;

typedef struct Pointer {
    Variable *root;
    Element *element;
    struct LinkOrigin *node;
    int low, high;
    int payload;
    unsigned parameter, field, output;
    struct Pointer *next;
} Pointer;

typedef struct BorrowField {
    Type type;
    unsigned offset;
    const char *path;
} BorrowField;

PointerSummary *pointer_info(Check *s);
void include_pointer(Pointer **set, Pointer value);
Ref pointer_field(Check *s, Ref parent, BorrowField *field);
void borrow_parameter(Check *s, Variable *var, unsigned index);
void record_writes(Check *s, Pointer *p);
void pointer_use(Check *s, Token *site, Ref value);
int index_identity(Check *s, Node *n);
bool separate_indices(Check *s, const Element *a, const Element *b);
bool separate_pointers(Check *s, Ref a, Ref b);
bool pointer_overlap(Check *s, Ref a, Ref b);

#endif
