#ifndef QS_USAGE_H
#define QS_USAGE_H

#include "compiler.h"

typedef struct LocalNotice {
    Token *name;
    bool unchanged;
    struct LocalNotice *next;
} LocalNotice;

static inline size_t import_bytes(Module *m) {
    return (m->import_count + 7u) / 8u;
}

void local_notice(Instance *i, Token *name, bool unchanged);
void use_import(Check *s, Import *item);
void report_usage(Program *program);

#endif
