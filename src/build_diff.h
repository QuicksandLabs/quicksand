#ifndef QS_BUILD_DIFF_H
#define QS_BUILD_DIFF_H

#include "compiler.h"

bool build_range(const char *range);
void build_capture(Program *program, Buffer image, Buffer header, bool shared);
void print_build_record(Program *program);
void build_publish(Program *program, const char *path);
void build_diff(Program *program, const char *path, bool shared, const char *range);

#endif
