#ifndef QS_SERVER_WORKSPACE_H
#define QS_SERVER_WORKSPACE_H

#include "server.h"
#include "server_json.h"
#include <limits.h>

enum { WORKSPACE_BYTES = 64 << 20, MESSAGE_BYTES = 40 << 20 };

typedef struct {
    char *path, *text;
    size_t length;
    int64_t version;
    bool versioned, deleted;
} Document;

typedef struct {
    char root[PATH_MAX];
    Document documents[MAX_FILES];
    unsigned count;
    size_t bytes;
    int root_fd;
    uint64_t device, inode;
    bool readonly;
    Source (*read_snapshot)(const char *path);
    unsigned (*markers)(const char *directory);
} Workspace;

const Workspace *source_workspace(void);
void workspace_enter(Workspace *workspace);
void workspace_free(Workspace *workspace);
bool workspace_root(Workspace *workspace, const char *path);
bool workspace_path(const Workspace *workspace, const char *input, char *result);
bool uri_path(const char *uri, char *result);
const char *file_uri(const char *path);
const Document *workspace_find(const Workspace *workspace, const char *path);
bool workspace_update(Workspace *workspace, const char *path, const char *text, const Json *version);
void workspace_close(Workspace *workspace, const char *path);
bool text_offset(const char *text, size_t length, unsigned line, unsigned character, size_t *offset);
void apply_changes(Workspace *workspace, const Json *changes);
void apply_diff(Workspace *workspace, const char *data, size_t length);
void watch_source(const char *path);

#endif
