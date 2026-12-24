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
bool database_principal_layout(Type type, unsigned *rights, Type *row, bool *protected_source);
Type database_principal_transaction(Type type);
Type database_principal_only(Type type);
Type database_principal_restrict(Type type);
Type database_principal_protected_handle(Type type);
Type database_principal_open(Type type);
void database_principal_row(Token *site, Type type);

#endif
