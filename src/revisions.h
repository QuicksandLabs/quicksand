#ifndef QS_REVISIONS_H
#define QS_REVISIONS_H

#include "server_workspace.h"

typedef Buffer (*RevisionAnalysis)(Program *program, const char *path, const void *options);

typedef struct {
    const char *path, *id;
    bool file, link;
} RevisionFile;

Buffer revision_listing(Workspace *workspace, const char *commit, const char *const *paths);
Buffer revision_blobs(Workspace *workspace, Buffer requests, size_t limit);
bool revision_next(Buffer *listing, RevisionFile *file);
void revision_root(Workspace *workspace);
void revision_at(Workspace *workspace, const char *path);
const char *revision_entry(Workspace *workspace, const char *path);
const char *revision_commit(Workspace *workspace, const char *revision);
Buffer revision_read(Workspace *workspace, Program *program, const char *path, const char *commit,
                     size_t limit, RevisionAnalysis analyze_revision, const void *options);

#endif
