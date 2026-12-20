#ifndef QS_QUERY_FACTS_H
#define QS_QUERY_FACTS_H

#include "query_data.h"
#include "query_trace.h"

typedef struct {
    Module *module;
    const char *path, *hash;
    unsigned *close;
} QFile;

typedef struct {
    QFile *file;
    unsigned line, column;
    const char *span;
} QLocation;

typedef struct QFunction QFunction;
typedef struct QInstance QInstance;

typedef struct QEdge {
    QInstance *target;
    struct QEdge *next;
} QEdge;

struct QInstance {
    Instance *instance;
    QFunction *owner;
    const char *key, *context;
    QEdge *edges, *last;
    unsigned visited;
};

struct QFunction {
    Function *function;
    QFile *file;
    const char *name, *symbol;
    QLocation where;
    unsigned visited, first, count;
    bool tested, generated;
    QList *covers;
};

typedef struct {
    QueryIndex *index;
    QFile *files;
    QFunction *functions, **slots;
    QInstance *instances;
    struct QNames *names;
    unsigned instance_count;
    unsigned file_count, count, capacity;
} QFacts;

#define Q_AT(pos) q_text((pos).file->path), q_int((pos).line), q_int((pos).column), \
                  q_text(""), q_text((pos).span), q_text((pos).file->hash)

QLocation q_location(QFacts *facts, Token *token);
QLocation q_call_location(QFacts *facts, Token *token);
QLocation q_expression_span(QFacts *facts, Node *node);
void q_expression_bounds(QFile *file, Node *node, Token **first, unsigned *end);
unsigned q_token_index(const Tokens *tokens, const Token *site);
void q_collect_bindings(QFacts *facts);
void q_add_reference(QFacts *facts, QFunction *info, QueryFact *event, QList *types, const char *type,
                     QValue key, QValue context);
QFunction *q_find_function(QFacts *facts, Function *f);
QList *q_parameter_types(Function *f, Instance *inst);
void q_collect_files(QFacts *facts, Program *p);
void q_collect_calls(QFacts *facts);

#endif
