#ifndef QS_QUANTITY_H
#define QS_QUANTITY_H

#include "check.h"
#include "unit.h"

Ref quantity_scalar(Ref value);
Ref quantity_convert(Check *s, Token *site, Ref value, Type target, bool cast);
Ref quantity_operation(Check *s, Token *site, Operator op, Ref left, Ref right);
Type quantity_principal_operation(Token *site, Operator op, Ref left, Ref right);
bool quantity_principal_convertible(Token *site, Type from, Type to, bool cast);
Type quantity_principal_to(Token *site, Ref value, Unit *target, unsigned mode);
Ref quantity_method(Check *s, Node *n, Ref value);
Ref quantity_format(Check *s, Token *site, Ref value);

#endif
