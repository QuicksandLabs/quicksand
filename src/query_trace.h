#ifndef QS_QUERY_TRACE_H
#define QS_QUERY_TRACE_H

#include "query.h"
#include "cache.h"

typedef enum {
    Q_EXPRESSION, Q_REFERENCE, Q_READ, Q_WRITE, Q_MUTATE, Q_MOVE, Q_END, Q_DB_READ, Q_DB_WRITE
} QueryEvent;

typedef struct QueryFact {
    struct QueryFact *next;
    Token *site;
    union {
        Node *expression;
        Token *declaration;
        struct { int from, to; } flow;
    };
    Type type;
    QueryEvent kind;
    union {
        int slot;
        uint32_t shape;
        Instruction *operation;
    };
} QueryFact;

bool query_save_trace(Instance *instance, Buffer *out);
bool query_restore_trace(Instance *instance, Reader *input, int slots);

#endif
