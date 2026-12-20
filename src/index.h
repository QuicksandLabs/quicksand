#ifndef QS_INDEX_H
#define QS_INDEX_H

#include "query.h"

typedef struct {
    Digest request, key;
    Buffer output;
    bool publish;
} QueryMemo;

QueryIndex *project_index(Program *program, const char *path, bool update, QueryMemo *memo);
void save_query_result(Program *program, QueryMemo *memo, Buffer result);

#endif
