#ifndef QS_EFFECTS_H
#define QS_EFFECTS_H

#include "compiler.h"

enum {
    EFFECT_ALLOC, EFFECT_PANIC, EFFECT_READ, EFFECT_WRITE, EFFECT_RANDOM, EFFECT_DB_READ,
    EFFECT_DB_WRITE, EFFECT_FS_READ, EFFECT_FS_WRITE, EFFECT_FS_CREATE, EFFECT_FS_DELETE,
    EFFECT_CONNECT, EFFECT_LISTEN, EFFECT_RESOLVE, EFFECT_IPC_CONNECT, EFFECT_IPC_LISTEN,
    EFFECT_IPC_SHARE, EFFECT_REMOTE_CONNECT, EFFECT_REMOTE_LISTEN, EFFECT_SPAWN, EFFECT_EXIT,
    EFFECT_ENV, EFFECT_TIME, EFFECT_SLEEP, EFFECT_THREAD, EFFECT_FFI, EFFECT_ASM,
    EFFECT_UNSAFE, EFFECT_DB_VALIDATE, EFFECT_DB_APPEND, EFFECT_DB_ENQUEUE, EFFECT_ATOMIC, EFFECT_COUNT
};

const char *effect_name(unsigned index);
unsigned effect_mask(Token *family, Token *member);
void record_discard(Node *call, Instruction *first);
unsigned direct_effect(Instruction *op);
void check_effects(Program *program);
void check_waitfree(Program *program);

#endif
