// TARGETS: x86-64
// EXPECT: make: alloc
noinline make(int n) { return "value "+str(n) }
noinline fail(int n) { message=make(n); err(message) }
noinline slice(int n) { message="value "+str(n); panic(copy(message[6:])) }
match fail(42) { err(e)=>print(e) }
match fail(-7) { err(e)=>print(e) }
match slice(123) { panic(e)=>print(e) }
