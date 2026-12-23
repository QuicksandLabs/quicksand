#ifndef QS_WORK_H
#define QS_WORK_H

#include "cache.h"

enum {
    MEMBER_APP = 1, MEMBER_LIBRARY = 2, MEMBER_DUNE = 4, MEMBER_NESTED = 8, MEMBER_ERROR = 16,
    WORK_DEPTH = 128, WORK_ENTRIES = 262144, WORK_PROJECTS = 8192
};

typedef bool (*WorkVisitor)(void *context, const char *path, const char *leaf, bool symlink);

typedef struct {
    const char *since, *inference;
    char *listing;
    bool affected;
} WorkOptions;

enum { WORK_SELECTED = -1, WORK_CHECK = -2 };

bool work_option(Program *program, WorkOptions *options, int argc, char **argv, int *index);
int work_select(Program *program, WorkOptions *options, const char *command, char **path, bool batch);
int work_graph(Program *program, int argc, char **argv);
int work_batch(Program *program, const char *root, const char *command, WorkOptions *options);
bool work_inside(const char *root, const char *path);
bool work_skip(const char *component, size_t length);
char *work_join(const char *root, const char *name);
char *work_parent(const char *path);
const char *work_default(const char *entry);
unsigned work_markers(const char *directory);
int work_scan(const char *directory, WorkVisitor visit, void *context);
char *import_path(Program *program, Token *site);
char *resolve_source(Program *program, char *requested, Token *site);
const char *import_root(Program *program);
bool work_dependency(Program *program, const char *path, Token *site);
void save_owners(Program *program, Buffer *out);
bool current_owners(Program *program, Reader *r);

#endif
