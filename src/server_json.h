#ifndef QS_SERVER_JSON_H
#define QS_SERVER_JSON_H

#include "compiler.h"

typedef enum {
    JSON_NULL, JSON_BOOL, JSON_INT, JSON_REAL, JSON_TEXT, JSON_OBJECT, JSON_ARRAY
} JsonType;

typedef struct Json Json;

struct Json {
    JsonType type;
    const char *key;
    union {
        int64_t number;
        const char *text;
        Json *items;
    };
    Json *next;
};

typedef struct {
    char *text;
    struct JsonChunk *chunks;
    Json *root;
    const char *error;
} JsonDoc;

bool json_parse(JsonDoc *doc, const char *data, size_t length);
void json_free(JsonDoc *doc);
const Json *json_get(const Json *object, const char *key);
const char *json_string(const Json *object, const char *key);
bool json_number(const Json *object, const char *key, unsigned *number);
void json_quote(Buffer *out, const char *text);
void json_id(Buffer *out, const Json *id);

#endif
