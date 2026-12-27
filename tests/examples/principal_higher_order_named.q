// TARGETS: x86-64 aarch64 riscv64
// EXPECT: inc: no alloc
apply_named(f,x) { return f(step=5,x=x),f(...(x=x,step=1),step=7),f(x=x) }
inc(int x, step=2) { return x+step }
identity(x) { return x }
apply_poly(f) { return f(x=3),f(x=true) }
combine(int x,int y) { return x+y }
apply_tuple(f, values) { return f(...values) }
sum_rest(int ...xs) { return xs.sum() }
apply_rest(f,list(int) values) { return f(...values) }
run(int x) { return apply_named(inc,x),apply_poly(identity),apply_tuple(combine,(x,9)),apply_rest(sum_rest,[x,2,3]) }
print(run(3))
