#include "server_protocol.h"
#include "source_queue.h"
#include "incremental.h"
#include "coverage_data.h"
#include <unistd.h>

static void prefix(Buffer *out, const Request *request) {
    q_write(out, "{\"jsonrpc\":\"2.0\",\"id\":");
    json_id(out, request->id);
}

static Buffer error_response(const Request *request, int code, const char *reason) {
    Buffer out = {0};
    prefix(&out, request);
    q_write(&out, format(",\"error\":{\"code\":%d,\"message\":", code));
    json_quote(&out, reason);
    q_write(&out, "}}");
    return out;
}

static void replacements(Workspace *workspace, const Request *request) {
    const Json *params = request->params;
    const Json *files = json_get(params, "files"), *patch = json_get(params, "patch");
    const Json *text = json_get(params, "text");
    if ((!!files + !!patch + !!text) > 1) fatal("expected one of files, text, or patch");
    if (text) {
        if (text->type != JSON_TEXT || !workspace_update(workspace, request->path, text->text, NULL))
            fatal("invalid proposed source");
    } else if (files) apply_changes(workspace, files);
    else if (patch) {
        if (patch->type != JSON_TEXT) fatal("expected a unified diff");
        apply_diff(workspace, patch->text, strlen(patch->text));
    }
}

static void compile_source(Analysis *analysis, Session *session, const Request *request) {
    Program *program = analysis->program = allocate(sizeof(Program));
    program->jobs = session->jobs;
    const Json *target = json_get(request->params, "target");
    if (target && target->type != JSON_TEXT) fatal("expected a target name");
    const Json *cpu = json_get(request->params, "cpu");
    if (cpu) {
        if (cpu->type != JSON_TEXT || (program->model = machine_model(cpu->text)) == UINT32_MAX)
            fatal("unsupported CPU model");
    }
    const Json *placement = json_get(request->params, "numa");
    if (placement && placement->type != JSON_BOOL) fatal("expected a boolean for numa");
    program->numa_target = placement && placement->number;
    select_target(program, target ? target->text : NULL);
    program->proof_budget = DEFAULT_PROOF_BUDGET;
    program->written_budget = DEFAULT_WRITTEN_BUDGET;
    program->start_ns = nanos();
    program->querying = !q_same(request->method, "build");
    program->proof_report = program->querying && !q_same(request->method, "check") &&
                            !request->publish && !q_same(request->method, "textDocument/diagnostic");
    const Json *uncached = json_get(request->params, "noCache");
    if (uncached && uncached->type != JSON_BOOL) fatal("expected a boolean for noCache");
    program->no_cache = uncached && uncached->number;
    workspace_enter(&session->workspace);
    if (!request->uri) replacements(&session->workspace, request);
    const char *entry = request->uri ? project_source(program, session->entry, request->path) : request->path;
    cache_open(program, entry, program->querying ? "query" : "executable");
    Failure *failure = analysis->failure = allocate(sizeof(Failure));
    Failure *outer = catch_errors(failure);
    if (!setjmp(failure->resume)) {
        begin_incremental(program);
        program->root = parse(program, (char *)entry, NULL);
        analyze(program);
        analysis->valid = true;
        if (program->querying && (!snapshot_active() || server_stage_writable())) finish_incremental(program);
    }
    catch_errors(outer);
    finish_pool(program);
    if (program->proof_report) {
        analysis->index = query_index(analysis->valid ? program : NULL);
        if (analysis->valid && q_same(request->method, "query"))
            cover_join(program, analysis->index, cache_load(program, cache_key(program, "coverage")));
        for (Notice *n = program->notices; n; n = n->next) {
            Token *t = n->where;
            query_diagnostic(analysis->index, "warning", n->message, t->source->path, t->line, t->column);
        }
        if (!analysis->valid) {
            Token *t = &failure->location;
            query_diagnostic(analysis->index, "error", failure->message,
                             t->source ? t->source->path : request->path, t->line, t->column);
        }
    }
}

static void diagnostic(Buffer *out, const Workspace *workspace, const char *path, const char *kind,
                       const char *message, const Token *where) {
    if (where->source && where->source->path) path = where->source->path;
    size_t n = strlen(workspace->root);
    if (!strncmp(path, workspace->root, n) && path[n] == '/') path += n + 1;
    q_write(out, "{\"kind\":");
    json_quote(out, kind);
    q_write(out, ",\"message\":");
    json_quote(out, message);
    q_write(out, ",\"file\":");
    json_quote(out, path);
    q_write(out, format(",\"line\":%u,\"column\":%u}", where->line, where->column));
}

static void summary(Buffer *out, const Workspace *workspace, const Request *request, const Analysis *analysis) {
    Program *p = analysis->program;
    q_write(out, analysis->valid ? "{\"valid\":true" : "{\"valid\":false");
    q_write(out, ",\"diagnostics\":[");
    for (Notice *n = p->notices; n; n = n->next) {
        if (n != p->notices) append(out, ",", 1);
        diagnostic(out, workspace, request->path, "warning", n->message, n->where);
    }
    if (!analysis->valid) {
        if (p->notices) append(out, ",", 1);
        diagnostic(out, workspace, request->path, "error", analysis->failure->message, &analysis->failure->location);
    }
    q_write(out, format("],\"modules\":%d,\"instances\":%d,\"reused\":{\"syntax\":%u,\"checks\":%u}",
                        p->module_count, p->instance_count, p->parsed_hits, p->checked_hits));
    if (analysis->valid && q_same(request->method, "build")) {
        Buffer image = executable(p);
        if (!snapshot_active()) save_result(p, image, (Buffer){0});
        q_write(out, format(",\"bytes\":%zu,\"hash\":\"%s\"", image.size, digest_hex(digest(image.data, image.size))));
    }
    append(out, "}", 1);
}

static void query(Buffer *out, const Request *request, QueryIndex *index) {
    const Json *args = json_get(request->params, "args");
    const char *sql = json_string(request->params, "sql");
    if (!sql || !*sql || (args && args->type != JSON_ARRAY)) fatal("expected sql and optional string args");
    const char *values[Q_MAX_COLUMNS];
    int count = 0;
    for (const Json *v = args ? args->items : NULL; v; v = v->next) {
        if (v->type != JSON_TEXT || count == Q_MAX_COLUMNS) fatal("expected at most 256 string parameters");
        values[count++] = v->text;
    }
    q_json_table(out, q_evaluate(index, sql, count, values));
}

static void status(Buffer *out, const Session *session) {
    ServerStats stats = session->cache;
    q_write(out, format("{\"pid\":%ld,\"documents\":%u,\"cache\":{\"mode\":\"%s\",\"entries\":%u,\"snapshots\":%u,\"bytes\":%zu,"
                        "\"hits\":%llu,\"misses\":%llu}}", (long)getppid(), session->workspace.count, session->cache_mode,
                        stats.entries, stats.snapshots, stats.bytes,
                        (unsigned long long)stats.hits, (unsigned long long)stats.misses));
}

static Buffer response(Session *session, const Request *request) {
    Buffer out = {0};
    const char *method = request->method;
    if (request->error) return error_response(request, request->code, request->error);
    if (!request->publish) {
        prefix(&out, request);
        q_write(&out, ",\"result\":");
    }
    if (q_same(method, "initialize")) {
        q_write(&out, "{\"capabilities\":{\"positionEncoding\":\"utf-16\","
                      "\"textDocumentSync\":{\"openClose\":true,\"change\":2,\"save\":{\"includeText\":true}},"
                      "\"hoverProvider\":true,\"definitionProvider\":true,\"referencesProvider\":true,"
                      "\"documentHighlightProvider\":true,\"workspaceSymbolProvider\":true,"
                      "\"completionProvider\":{\"triggerCharacters\":[\".\"]},"
                      "\"documentSymbolProvider\":true,\"diagnosticProvider\":{\"interFileDependencies\":true,"
                      "\"workspaceDiagnostics\":false}},\"serverInfo\":{\"name\":\"quicksand\"}}");
    } else if (q_same(method, "ping")) q_write(&out, "\"pong\"");
    else if (q_same(method, "status")) status(&out, session);
    else if (q_same(method, "shutdown")) q_write(&out, "null");
    else {
        Analysis analysis = {0};
        if (!request->clear) compile_source(&analysis, session, request);
        if (request->publish || q_same(method, "textDocument/diagnostic"))
            editor_diagnostics(&out, request, &analysis);
        else if (request->uri || q_same(method, "workspace/symbol")) editor_result(&out, request, &analysis);
        else if (q_same(method, "query")) query(&out, request, analysis.index);
        else summary(&out, &session->workspace, request, &analysis);
        if (analysis.program) cache_close(analysis.program);
    }
    if (!request->publish) append(&out, "}", 1);
    return out;
}

Buffer server_response(Session *session, const Request *request) {
    Failure *failure = allocate(sizeof(Failure));
    Failure *outer = catch_errors(failure);
    if (setjmp(failure->resume)) {
        catch_errors(outer);
        return error_response(request, -32602, failure->message);
    }
    Buffer out = response(session, request);
    catch_errors(outer);
    if (out.size > MESSAGE_BYTES) return error_response(request, -32603, "response too large, use a smaller LIMIT");
    return out;
}
