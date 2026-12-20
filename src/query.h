#ifndef QS_QUERY_H
#define QS_QUERY_H

#include "compiler.h"

typedef struct QueryIndex QueryIndex;

void query_expression(Program *program, Instance *instance, Node *node, Type type, int slot);
void query_reference(Program *program, Instance *instance, Token *use, Token *declaration, Type type);
void query_local(Instance *instance, Token *use, Token *declaration, Type type, uint32_t shape);
void query_flow(Program *program, Instance *instance, Instruction *instruction);
void query_database(Instance *instance, Node *expression, Type receiver, Instruction *operation);
QueryIndex *query_index(Program *program);
Buffer query_snapshot(const QueryIndex *index);
QueryIndex *query_restore(Buffer bytes);
void query_diagnostic(QueryIndex *index, const char *kind, const char *message,
                      const char *file, unsigned line, unsigned column);
void query_run(Program *program, const char *path, bool update, const char *sql, const char *format,
               int count, const char *const *params);

#endif
