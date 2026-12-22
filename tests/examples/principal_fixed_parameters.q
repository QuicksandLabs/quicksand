// TARGETS: x86-64
// EXPECT: length: no alloc
generic T,N
first(T values[N]) { return values[0] }
generic N
length(int values[N], n=N) { return n }
int middle(int values[3]) { return values[1] }
checked(list(int) xs) { return middle(xs) }
print(first([true,false]), length([1,2,3]), checked([7,8,9]))
match checked([1,2]) { panic(e) => print(e) ok(v) => print(v) }
