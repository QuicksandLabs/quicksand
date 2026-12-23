// TARGETS: x86-64
// Requires principal recursive seed
// EXPECT: plus: no alloc
// EXPECT: positive: no alloc
generic T,U
apply(T x, fn(T) -> U panic f) { return f(x) }
generic T,U
recur(int n,T x,fn(T) -> U panic f) {
    if n>0 { return recur(n-1,x,f) }
    return f(x)
}
generic T
pipeline(list(fn(T) -> T panic) stages, fn(T) -> T panic last, T value) {
    mut list(fn(T) -> T panic) all=stages
    all.append(last)
    mut v=value
    for f in all { v=f(v) }
    return v
}
int panic plus(int x,int by=1) { return x+by }
bool positive(int n) { return n>0 }
let list(fn(int) -> int panic) stages=[plus]
print(apply(4,plus),recur(2,-1,positive),pipeline(stages,plus,7))
