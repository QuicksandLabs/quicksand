#ifndef QS_QUANTITY_H
#define QS_QUANTITY_H

#include "check.h"
#include "unit.h"

Ref quantity_scalar(Ref value);
Ref quantity_convert(Check *s, Token *site, Ref value, Type target, bool cast);
Ref quantity_operation(Check *s, Token *site, Operator op, Ref left, Ref right);
Ref quantity_method(Check *s, Node *n, Ref value);
Ref quantity_format(Check *s, Token *site, Ref value);

#endif
