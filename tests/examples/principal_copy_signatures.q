// TARGETS: x86-64
// EXPECT: scalar: no alloc
scalar(copy int n=4) { return n }
use_default() { return scalar() }
invoke_fn(f,x) { return f(x) }
identity(copy x) { return x }
through(int x) { return invoke_fn(identity,x) }
change(copy list(int) values,int next) {
    values[0]=next
    return values
}
caller(list(int) values) { return change(values,9) }
values=[1,2]
print(use_default(),through(7),caller(values),values)
