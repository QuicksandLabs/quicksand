#ifndef QS_WORK_TREE_H
#define QS_WORK_TREE_H

#include "work.h"
#include "revisions.h"

typedef struct WorkMember WorkMember;
typedef struct WorkFile WorkFile;
typedef struct WorkEdge WorkEdge;

struct WorkMember {
    const char *name, *reason;
    unsigned kind;
    WorkFile *entry;
    WorkEdge *consumers;
    WorkMember *other;
};

struct WorkFile {
    const char *name, *id;
    Source source;
    WorkMember *owner;
    bool link, reading, visited;
};

struct WorkEdge {
    WorkMember *from, *to;
    WorkFile *file;
    Token *site;
    WorkEdge *next;
};

typedef struct {
    const char *root;
    WorkFile *files;
    WorkMember *members;
    WorkEdge **edges;
    Token **http;
    size_t count, projects, imports, services, bytes;
    size_t file_capacity, member_capacity, edge_capacity, service_capacity;
    bool historical;
    Program resolver;
} WorkTree;

WorkTree *work_tree(const char *root);
WorkTree *work_snapshot(const char *root, Workspace *repository, const char *commit);
WorkMember *work_member(WorkTree *tree, const char *name);
WorkFile *work_file(WorkTree *tree, const char *path);
Source *work_source(WorkTree *tree, WorkFile *file);
const char *work_relative(WorkTree *tree, const char *path);
void work_imports(WorkTree *tree);
void work_affected(WorkTree *tree, const char *since);
void *work_expand(void *items, size_t *capacity, size_t width, size_t limit);

#endif
