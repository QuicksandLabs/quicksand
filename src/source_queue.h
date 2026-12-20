#ifndef QS_SOURCE_QUEUE_H
#define QS_SOURCE_QUEUE_H

#include "compiler.h"

Module *read_module(Program *program, const char *path);
void read_imports(Program *program, Module *module);
char *planned_path(Program *program, Token *site);
bool current_inputs(Program *program, Module *modules);
const char *project_source(Program *program, const char *entry, const char *document);

#endif
