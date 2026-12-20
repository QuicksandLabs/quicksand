#ifndef QS_TYPE_LABELS_H
#define QS_TYPE_LABELS_H

#include "compiler.h"

const char *fixed_label(Type type, unsigned shape);
const char *field_label(Record *owner, Field *field);
const char *parameter_label(Function *f, Instance *instance, int index, bool named);
const char *declared_result_label(Function *f);
const char *pointer_summary(Function *f, Instance *instance);
const char *projected_parameter(Instance *instance, int index);

#endif
