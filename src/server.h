#ifndef QS_SERVER_H
#define QS_SERVER_H

#include "compiler.h"

typedef int (*CompileCommand)(Program *, int, char **);

unsigned worker_count(int argc, char **argv, int *index);
int serve(Program *program, int argc, char **argv);
int watch(Program *program, int argc, char **argv, CompileCommand command);
void check_patch(const char *entry, const char *patch, bool use_server, const char *root);
char *source_path(const char *path, Token *site);
bool source_overlay(const char *path, Source *out);
int source_open(const char *path);
bool snapshot_active(void);
bool watching(void);

#endif
