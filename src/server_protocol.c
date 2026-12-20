#include "server_protocol.h"
#include <stdlib.h>

static void invalid(Request *r, int code, const char *message) {
    r->code = code;
    r->error = message;
}

static bool position(const Json *location, const char *text, size_t length, size_t *offset) {
    unsigned line, character;
    return json_number(location, "line", &line) && json_number(location, "character", &character) &&
           text_offset(text, length, line, character, offset);
}

static bool update_document(Workspace *workspace, const Request *r, const Json *version) {
    const Document *doc = workspace_find(workspace, r->path);
    const Json *changes = json_get(r->params, "contentChanges");
    if (!doc || !version || version->type != JSON_INT || !changes || changes->type != JSON_ARRAY ||
        !changes->items) return false;
    char *copy = NULL;
    const char *text = doc->text;
    size_t length = doc->length, work = 0;
    bool ok = false;
    for (const Json *edit = changes->items; edit; edit = edit->next) {
        const char *replacement = json_string(edit, "text");
        if (!replacement) goto done;
        size_t add = strlen(replacement);
        const Json *range = json_get(edit, "range");
        if (!range) {
            text = replacement;
            length = add;
            continue;
        }
        size_t first, end;
        work += length + add;
        if (work > 256u << 20 || !position(json_get(range, "start"), text, length, &first) ||
            !position(json_get(range, "end"), text, length, &end) || end < first ||
            length - (end - first) + add > MAX_SOURCE) goto done;
        char *next = malloc(length - (end - first) + add + 1);
        if (!next) goto done;
        memcpy(next, text, first);
        memcpy(next + first, replacement, add);
        memcpy(next + first + add, text + end, length - end + 1);
        length = length - (end - first) + add;
        free(copy);
        text = copy = next;
    }
    ok = workspace_update(workspace, r->path, text, version);
done:
    free(copy);
    return ok;
}

static void editor_request(Session *session, Request *request) {
    const Json *doc = json_get(request->params, "textDocument");
    request->uri = json_string(doc, "uri");
    char path[PATH_MAX];
    Workspace *workspace = &session->workspace;
    if (!uri_path(request->uri, path) || !workspace_path(workspace, path, request->path)) {
        invalid(request, -32602, "expected a source file inside the workspace");
        return;
    }
    const Json *version = json_get(doc, "version");
    const char *method = request->method;
    if (q_same(method, "textDocument/didOpen")) {
        if (!version || !workspace_update(workspace, request->path, json_string(doc, "text"), version)) {
            invalid(request, -32602, "invalid document or version");
            return;
        }
        request->publish = true;
    } else if (q_same(method, "textDocument/didChange")) {
        if (!update_document(workspace, request, version)) {
            invalid(request, -32602, "invalid edit range or stale document version");
            return;
        }
        request->publish = true;
    } else if (q_same(method, "textDocument/didSave")) {
        const char *text = json_string(request->params, "text");
        if ((json_get(request->params, "text") && !text) ||
            (text && !workspace_update(workspace, request->path, text, NULL))) {
            invalid(request, -32602, "invalid document");
            return;
        }
        request->publish = true;
    } else if (q_same(method, "textDocument/didClose")) {
        workspace_close(workspace, request->path);
        request->publish = request->clear = true;
    } else if (!q_same(method, "textDocument/hover") && !q_same(method, "textDocument/definition") &&
               !q_same(method, "textDocument/references") && !q_same(method, "textDocument/documentSymbol") &&
               !q_same(method, "textDocument/documentHighlight") && !q_same(method, "textDocument/completion") &&
               !q_same(method, "textDocument/diagnostic")) {
        invalid(request, -32601, "unsupported editor method");
    }
    const Document *document = workspace_find(workspace, request->path);
    if (document && document->versioned) {
        request->versioned = true;
        request->version = document->version;
    }
}

static bool supported_parameter(const char *key, bool query, bool shorthand) {
    if (shorthand && (q_same(key, "method") || q_same(key, "op") || q_same(key, "id") || q_same(key, "jsonrpc")))
        return true;
    if (query && (q_same(key, "sql") || q_same(key, "args"))) return true;
    return q_same(key, "file") || q_same(key, "target") || q_same(key, "cpu") || q_same(key, "numa") ||
           q_same(key, "noCache") || q_same(key, "files") || q_same(key, "patch") || q_same(key, "text");
}

static void prepare(Session *session, Request *r, const Json *root) {
    if (!root || root->type != JSON_OBJECT) {
        invalid(r, -32600, "expected a JSON request object");
        return;
    }
    r->id = json_get(root, "id");
    if (r->id && ((r->id->type != JSON_INT && r->id->type != JSON_TEXT && r->id->type != JSON_NULL) ||
                  (r->id->type == JSON_TEXT && strlen(r->id->text) > 512))) {
        invalid(r, -32600, "invalid request id");
        r->id = NULL;
        return;
    }
    const char *rpc = json_string(root, "jsonrpc");
    if ((r->lsp || json_get(root, "jsonrpc")) && (!rpc || !q_same(rpc, "2.0"))) {
        invalid(r, -32600, "expected JSON-RPC 2.0");
        return;
    }
    const char *method = json_string(root, "method");
    if (!method && !r->lsp) method = json_string(root, "op");
    if (!method) {
        invalid(r, -32600, "missing request method");
        return;
    }
    if (!strncmp(method, "quicksand/", 10)) method += 10;
    r->method = method;
    r->params = json_get(root, "params");
    if (!r->params) r->params = root;
    if (r->params->type != JSON_OBJECT &&
        !(r->params->type == JSON_NULL && (q_same(method, "exit") || q_same(method, "shutdown")))) {
        invalid(r, -32602, "expected an object for request parameters");
        return;
    }
    if (q_same(method, "exit")) {
        r->ignore = session->exit_requested = true;
        return;
    }
    if (session->shutdown) {
        invalid(r, -32600, "server shutdown requested");
        return;
    }
    if (q_same(method, "initialize")) {
        if (session->initialized) {
            invalid(r, -32600, "server already initialized");
            return;
        }
        const char *uri = json_string(r->params, "rootUri");
        const Json *root_uri = json_get(r->params, "rootUri");
        char root_path[PATH_MAX];
        if ((!uri && root_uri && root_uri->type != JSON_NULL) ||
            (uri && (!uri_path(uri, root_path) || !workspace_root(&session->workspace, root_path)))) {
            invalid(r, -32602, "root URI outside the workspace");
            return;
        }
        session->initialized = true;
        return;
    }
    if (r->lsp && !session->initialized) {
        invalid(r, -32002, "server not initialized");
        return;
    }
    if (q_same(method, "initialized") || q_same(method, "$/cancelRequest") || q_same(method, "$/setTrace")) {
        r->ignore = true;
        return;
    }
    if (q_same(method, "shutdown")) {
        session->shutdown = true;
        session->exit_requested = !r->lsp;
        return;
    }
    if (q_same(method, "status") || q_same(method, "ping")) return;
    if (q_same(method, "workspace/symbol")) {
        if (!json_string(r->params, "query") || !workspace_path(&session->workspace, session->entry, r->path))
            invalid(r, -32602, "expected a workspace symbol query");
        return;
    }
    if (!strncmp(method, "textDocument/", 13)) {
        editor_request(session, r);
        return;
    }
    if (!q_same(method, "query") && !q_same(method, "check") && !q_same(method, "build")) {
        invalid(r, -32601, "unsupported server method");
        return;
    }
    const char *path = json_string(r->params, "file");
    if (!path && json_get(r->params, "file")) {
        invalid(r, -32602, "expected source file name");
        return;
    }
    if (!path) path = session->entry;
    if (!workspace_path(&session->workspace, path, r->path)) {
        invalid(r, -32602, "expected a source file inside the workspace");
        return;
    }
    for (const Json *item = r->params->items; item; item = item->next) {
        if (supported_parameter(item->key, q_same(method, "query"), r->params == root)) continue;
        invalid(r, -32602, "unsupported compiler request parameter");
        return;
    }
}

Request prepare_request(Session *session, const JsonDoc *doc, bool lsp) {
    Request r = {.lsp = lsp};
    if (doc->error) invalid(&r, -32700, doc->error);
    else prepare(session, &r, doc->root);
    if (lsp && r.method && !r.id && !r.publish) r.ignore = true;
    return r;
}
