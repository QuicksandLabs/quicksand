#ifndef QS_EXPLICIT_DATA_H
#define QS_EXPLICIT_DATA_H

#include "explicit.h"
#include "failure_names.h"
#include "server_workspace.h"
#include "query_trace.h"
#include <sys/stat.h>

typedef struct {
    size_t position, skip;
    unsigned order;
    const char *text;
} Insertion;

typedef struct {
    char *name, *path, *patch, *original, *source;
    struct stat pin;
    size_t length;
    bool selected, asset, dependency;
    unsigned *lines;
    Module *module;
    Insertion *edits;
    size_t count, capacity, added;
} ExplicitFile;

typedef struct {
    Instruction **slots;
    unsigned capacity;
} ExplicitCalls;

typedef struct ExplicitDirectory {
    const char *name;
    struct stat pin;
    struct ExplicitDirectory *next;
} ExplicitDirectory;

typedef struct {
    Workspace workspace, dependencies;
    ExplicitOptions options;
    ExplicitFile *files;
    ExplicitCalls *calls;
    ExplicitDirectory *directories;
    Digest *checks;
    bool *conflicts;
    unsigned check_count;
    char *entry;
    size_t count, capacity, bytes, sources;
    unsigned entries;
    bool directory, omit_bindings, minimal;
} ExplicitProject;

typedef struct {
    Type type;
    bool mixed, changed, bound;
    Token *declaration;
    Node *assignment;
} ExplicitBinding;

typedef struct {
    ExplicitProject *project;
    ExplicitFile *file;
    Function *function;
    ExplicitBinding *bindings;
    bool notes, open, writable;
    unsigned level;
} ExplicitScope;

void explicit_load(ExplicitProject *project, const char *path, bool library);
ExplicitFile *explicit_import(ExplicitProject *project, const char *name);
int explicit_parent(int root, const char *name, bool create);
bool explicit_same(const struct stat *pin, const struct stat *st, bool moved);
bool explicit_membership(ExplicitProject *project);
void explicit_publish(ExplicitProject *project);
void explicit_validate(ExplicitFile *file);
void explicit_diff(ExplicitFile *file);
void explicit_insert(ExplicitFile *file, size_t at, unsigned order, const char *text);
void explicit_note(ExplicitFile *file, Token *at, unsigned level, const char *text);
Buffer explicit_edited(ExplicitFile *file);
Digest explicit_identity(Program *program, ExplicitProject *project);
void explicit_edits(ExplicitProject *project, Program *program, bool notes);
ExplicitBinding *explicit_binding(ExplicitScope *scope, Token *token);
Instruction *explicit_call(ExplicitScope *scope, Instance *instance, Node *call);
const char *explicit_type(ExplicitScope *scope, Type type);
const char *explicit_shape(ExplicitScope *scope, Type type, unsigned outcomes, Failures failures);
const char *explicit_effects(unsigned effects);
void explicit_parameters(ExplicitScope *scope);
const char *explicit_requirement(ExplicitScope *scope, int index);
bool explicit_shared(ExplicitScope *scope, int left, int right);
void explicit_facts(ExplicitScope *scope);
void explicit_build_facts(ExplicitProject *project, Program *program);

#endif
