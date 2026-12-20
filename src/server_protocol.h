#ifndef QS_SERVER_PROTOCOL_H
#define QS_SERVER_PROTOCOL_H

#include "pipeline.h"
#include "query_data.h"
#include "server_cache.h"
#include "server_workspace.h"

typedef struct {
    Workspace workspace;
    const char *entry;
    const char *cache_mode;
    ServerStages *stages;
    unsigned jobs;
    bool initialized, shutdown, exit_requested;
    ServerStats cache;
} Session;

typedef struct {
    const Json *id, *params;
    const char *method, *uri, *error;
    int code;
    char path[PATH_MAX];
    int64_t version;
    bool lsp, publish, clear, ignore, versioned;
} Request;

typedef struct {
    Program *program;
    Failure *failure;
    bool valid;
    QueryIndex *index;
} Analysis;

Request prepare_request(Session *session, const JsonDoc *doc, bool lsp);
Buffer server_response(Session *session, const Request *request);
void editor_result(Buffer *out, const Request *request, const Analysis *analysis);
void editor_diagnostics(Buffer *out, const Request *request, const Analysis *analysis);
void editor_completion(Buffer *out, const Analysis *analysis, Module *module, const char *file, unsigned cursor);

#endif
