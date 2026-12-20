#include "server_json.h"
#include "query_data.h"
#include <errno.h>
#include <limits.h>
#include <setjmp.h>
#include <stdlib.h>

enum { CHUNK_SIZE = 128, NODE_LIMIT = 131072, DEPTH_LIMIT = 64 };

typedef struct JsonChunk {
    struct JsonChunk *next;
    Json nodes[CHUNK_SIZE];
} JsonChunk;

typedef struct {
    jmp_buf failure;
    JsonDoc *doc;
    char *at;
    unsigned nodes;
} Parser;

static _Noreturn void fail(Parser *p, const char *reason) {
    p->doc->error = reason;
    longjmp(p->failure, 1);
}

static Json *node(Parser *p) {
    unsigned i = p->nodes++ % CHUNK_SIZE;
    if (p->nodes > NODE_LIMIT) fail(p, "too many JSON values");
    if (!i) {
        JsonChunk *chunk = calloc(1, sizeof(JsonChunk));
        if (!chunk) fail(p, "cannot allocate JSON value");
        chunk->next = p->doc->chunks;
        p->doc->chunks = chunk;
    }
    return p->doc->chunks->nodes + i;
}

static void spaces(Parser *p) {
    while (*p->at == ' ' || *p->at == '\r' || *p->at == '\n' || *p->at == '\t') ++p->at;
}

static bool take(Parser *p, char c) {
    spaces(p);
    if (*p->at != c) return false;
    ++p->at;
    return true;
}

static unsigned hex_code(Parser *p) {
    unsigned code = 0;
    for (unsigned i = 0; i < 4; ++i) {
        unsigned c = (unsigned char)*p->at;
        if (c >= '0' && c <= '9') c -= '0';
        else if (c >= 'a' && c <= 'f') c -= 'a' - 10;
        else if (c >= 'A' && c <= 'F') c -= 'A' - 10;
        else fail(p, "invalid JSON Unicode escape");
        ++p->at;
        code = code * 16 + c;
    }
    return code;
}

static char *unicode(Parser *p, char *dst) {
    unsigned code = hex_code(p);
    if (!code) fail(p, "embedded NUL in JSON text");
    if (code >= 0xd800 && code < 0xdc00) {
        if (strncmp(p->at, "\\u", 2)) fail(p, "missing low surrogate in JSON text");
        p->at += 2;
        unsigned low = hex_code(p);
        if (low < 0xdc00 || low >= 0xe000) fail(p, "invalid low surrogate in JSON text");
        code = 0x10000 + ((code - 0xd800) << 10) + (low - 0xdc00);
    } else if (code >= 0xdc00 && code < 0xe000) fail(p, "unpaired low surrogate in JSON text");
    if (code < 128) *dst++ = (char)code;
    else {
        if (code >= 65536) {
            *dst++ = (char)(0xf0 | (code >> 18));
            *dst++ = (char)(0x80 | ((code >> 12) & 63));
        } else if (code >= 2048) *dst++ = (char)(0xe0 | (code >> 12));
        if (code >= 2048) *dst++ = (char)(0x80 | ((code >> 6) & 63));
        else *dst++ = (char)(0xc0 | (code >> 6));
        *dst++ = (char)(0x80 | (code & 63));
    }
    return dst;
}

static const char *string_value(Parser *p) {
    if (!take(p, '"')) fail(p, "expected a JSON string");
    char *text = p->at, *dst = text;
    while (*p->at != '"') {
        if ((unsigned char)*p->at < 32) fail(p, "control character or end of input in JSON string");
        if (*p->at != '\\') {
            *dst++ = *p->at++;
            continue;
        }
        ++p->at;
        char c = *p->at;
        if (!c) fail(p, "unterminated JSON escape");
        ++p->at;
        switch (c) {
        case '"': case '\\': case '/': *dst++ = c; break;
        case 'b': *dst++ = '\b'; break;
        case 'f': *dst++ = '\f'; break;
        case 'n': *dst++ = '\n'; break;
        case 'r': *dst++ = '\r'; break;
        case 't': *dst++ = '\t'; break;
        case 'u': dst = unicode(p, dst); break;
        default: fail(p, "invalid JSON escape");
        }
    }
    ++p->at;
    *dst = 0;
    return text;
}

static void digits(Parser *p) {
    if (*p->at < '0' || *p->at > '9') fail(p, "invalid JSON number");
    do ++p->at; while (*p->at >= '0' && *p->at <= '9');
}

static void number(Parser *p, Json *result) {
    const char *start = p->at;
    if (*p->at == '-') ++p->at;
    if (*p->at == '0') ++p->at;
    else digits(p);
    result->type = JSON_INT;
    if (*p->at == '.') {
        ++p->at;
        digits(p);
        result->type = JSON_REAL;
    }
    if (*p->at == 'e' || *p->at == 'E') {
        ++p->at;
        if (*p->at == '-' || *p->at == '+') ++p->at;
        digits(p);
        result->type = JSON_REAL;
    }
    if (result->type == JSON_INT) {
        errno = 0;
        result->number = strtoll(start, NULL, 10);
        if (errno) fail(p, "JSON integer out of range");
    }
}

static Json *value(Parser *p, unsigned depth) {
    if (depth == DEPTH_LIMIT) fail(p, "JSON nesting too deep");
    Json *result = node(p);
    spaces(p);
    char c = *p->at;
    if (c == '{' || c == '[') {
        ++p->at;
        bool object = c == '{';
        char end = object ? '}' : ']';
        result->type = object ? JSON_OBJECT : JSON_ARRAY;
        if (take(p, end)) return result;
        Json **tail = &result->items;
        unsigned count = 0;
        do {
            const char *key = NULL;
            if (object) {
                if (++count > 512) fail(p, "too many JSON object members");
                key = string_value(p);
                if (json_get(result, key)) fail(p, "duplicate JSON object member");
                if (!take(p, ':')) fail(p, "expected ':' in JSON object");
            }
            *tail = value(p, depth + 1);
            (*tail)->key = key;
            tail = &(*tail)->next;
        } while (take(p, ','));
        if (!take(p, end)) fail(p, "unterminated JSON container");
    } else if (c == '"') {
        result->type = JSON_TEXT;
        result->text = string_value(p);
    } else if (c == '-' || (c >= '0' && c <= '9')) number(p, result);
    else if (!strncmp(p->at, "true", 4)) {
        result->type = JSON_BOOL;
        result->number = 1;
        p->at += 4;
    } else if (!strncmp(p->at, "false", 5)) {
        result->type = JSON_BOOL;
        p->at += 5;
    } else if (!strncmp(p->at, "null", 4)) p->at += 4;
    else fail(p, "expected a JSON value");
    return result;
}

bool json_parse(JsonDoc *doc, const char *data, size_t length) {
    *doc = (JsonDoc){0};
    if (!data || !length || length > (40u << 20)) {
        doc->error = "invalid JSON frame size";
        return false;
    }
    for (size_t i = 0; i < length;) {
        size_t n = scalar_width((const unsigned char *)data + i, length - i);
        if (!n || !data[i]) {
            doc->error = "invalid UTF-8 in JSON frame";
            return false;
        }
        i += n;
    }
    doc->text = malloc(length + 1);
    if (!doc->text) {
        doc->error = "cannot allocate JSON frame";
        return false;
    }
    memcpy(doc->text, data, length);
    doc->text[length] = 0;
    Parser p = {.doc = doc, .at = doc->text};
    if (setjmp(p.failure)) return false;
    doc->root = value(&p, 0);
    spaces(&p);
    if (*p.at) fail(&p, "unexpected data after JSON value");
    return true;
}

void json_free(JsonDoc *doc) {
    while (doc->chunks) {
        JsonChunk *next = doc->chunks->next;
        free(doc->chunks);
        doc->chunks = next;
    }
    free(doc->text);
    *doc = (JsonDoc){0};
}

const Json *json_get(const Json *object, const char *key) {
    if (!object || object->type != JSON_OBJECT) return NULL;
    for (const Json *v = object->items; v; v = v->next)
        if (!strcmp(v->key, key)) return v;
    return NULL;
}

const char *json_string(const Json *object, const char *key) {
    const Json *v = json_get(object, key);
    return v && v->type == JSON_TEXT ? v->text : NULL;
}

bool json_number(const Json *object, const char *key, unsigned *number_out) {
    const Json *v = json_get(object, key);
    if (!v || v->type != JSON_INT || v->number < 0 || v->number > UINT_MAX) return false;
    *number_out = (unsigned)v->number;
    return true;
}

void json_quote(Buffer *out, const char *text) {
    if (text) q_json_string(out, text);
    else q_write(out, "null");
}

void json_id(Buffer *out, const Json *id) {
    if (id && id->type == JSON_TEXT) json_quote(out, id->text);
    else if (id && id->type == JSON_INT) q_write(out, format("%lld", (long long)id->number));
    else q_write(out, "null");
}
