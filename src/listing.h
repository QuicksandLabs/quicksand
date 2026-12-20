#ifndef QS_LISTING_H
#define QS_LISTING_H

#include "compiler.h"

typedef struct {
    size_t start, end;
    const char *name;
    Token *site;
} ImageRegion;

typedef struct Listing {
    Buffer regions, constants;
    size_t offset, object;
    bool layout;
} Listing;

void list_region(Program *p, size_t start, size_t end, const char *name);
void list_function(Program *p, size_t start, size_t end, const char *name, Token *site);
void list_data(Program *p, size_t start, size_t end, const char *name, Token *site);
void check_listing(Program *p, Buffer image, bool print);
void print_layout(Program *p, Buffer image);

#endif
