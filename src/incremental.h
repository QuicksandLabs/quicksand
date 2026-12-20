#ifndef QS_INCREMENTAL_H
#define QS_INCREMENTAL_H

#include "cache.h"

struct Reuse {
    Buffer ir, code;
    Digest machine_key;
    bool stable_dependencies, restored_layout;
};

void begin_incremental(Program *p);
void hash_tokens(Hash *h, Token *start, Token *end);
bool restore_body(Program *p, Function *f, Token **at, Token *end);
Node *function_body(Program *p, Function *f);
bool review_clauses(Function *f);
bool independent_body(Function *f);
void save_leaf_layout(Instance *i, Buffer *out);
bool restore_leaf_layout(Instance *i, Buffer registers);
Node *parse_block(Program *p, Function *f, Token *open);
void group_inputs(Program *p);
bool restore_checks(Program *p, Instance *i);
void save_checks(Program *p, Instance *i);
void instance_keys(Program *p);
void finish_incremental(Program *p);

#endif
