#ifndef QS_BUILD_DIFF_DATA_H
#define QS_BUILD_DIFF_DATA_H

#include "build_diff.h"
#include "cache.h"
#include "query_data.h"
#include "server_workspace.h"

enum {
    BUILD_RECORD_BYTES = 24 << 20, BUILD_RECORD_ROWS = 1 << 19, BUILD_FIELD_BYTES = 1 << 20,
    BUILD_ATOMS = 127, BUILD_FIXED_ROWS = 7, BUILD_NATIVE_ROWS = 2
};

typedef struct {
    Program *program;
    Buffer body;
    const char *entry, *subject, *file;
    const char *atoms[BUILD_ATOMS];
    const char **instances;
    size_t prefix;
    unsigned count, line, column;
    bool full;
} BuildWriter;

typedef struct {
    const char *subject, *field, *value, *file;
    unsigned line, column;
    bool native;
} BuildFact;

typedef struct {
    Digest input;
    BuildFact *facts;
    unsigned count;
    bool emitted, full;
} BuildReport;

typedef struct {
    Buffer previous, last;
} BuildHistory;

void build_fact(BuildWriter *writer, const char *subject, const char *key, const char *value, Token *site, bool native);
void build_instance(BuildWriter *writer, const char *subject, Instance *instance, const char *result);
bool build_unpack_instance(Reader *r, BuildFact *first, bool fragment);
const char *build_path(BuildWriter *writer, const char *path);
void build_outcomes(BuildWriter *writer, bool shared, Buffer image, Buffer header);
bool read_build_report(Buffer bytes, BuildReport *report);
bool build_matches(Buffer bytes, Digest input);
BuildHistory build_history(Program *program, const char *path);

#endif
