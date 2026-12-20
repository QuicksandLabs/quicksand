int panic(IntegerOverflow) twice(int x) { return x + x }
int? nonzero(int x) { if x == 0 { return none } return x }
int panic(DivisionByZero | IntegerOverflow) floor_ratio(int x, int y) { return floordiv(x, y) }
int panic(IntegerOverflow) sum6(int a, int b, int c, int d, int e, int f) { return a+b+c+d+e+f }
