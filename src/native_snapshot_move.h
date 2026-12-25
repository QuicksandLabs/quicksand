#ifndef QS_NATIVE_SNAPSHOT_MOVE_H
#define QS_NATIVE_SNAPSHOT_MOVE_H
#include "compiler.h"

bool native_snapshot_move_available(Instance *fn, Instruction *view, size_t *budget);
void select_native_snapshot_moves(Program *program);

#endif
