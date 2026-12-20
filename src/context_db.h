#ifndef QS_CONTEXT_DB_H
#define QS_CONTEXT_DB_H

#include "compiler.h"

typedef struct {
    Node node;
    Function function;
} TransactionBody;

void validate_database(Program *p);
Token *database_origin(Type type, const char **table);
Token *database_row(Type type);
bool database_transaction(Type type);

#endif
