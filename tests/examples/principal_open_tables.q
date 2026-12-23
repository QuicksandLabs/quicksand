// TARGETS: x86-64
// Requires principal recursive seed
// EXPECT: contains: no alloc
generic K,V
dict(K,V) err singleton(K key,V value) {mut dict(K,V) out=dict(K,V)(); out[key]=value; return out}
generic K,V
struct Directory { dict(K,V) entries }
generic K,V
lookup(Directory(K,V) info,K key,V fallback) {return info.entries[key] ?? fallback}
generic T
contains(set(T) items,T key) {return key in items}
generic K,V
recur(int n,K key,V value) {if n>0 {return recur(n-1,key,value)}; return singleton(key,value)}
info=Directory(singleton("key",7))
print(lookup(info,"key",0),lookup(info,"missing",0),contains({1,2},2),recur(3,1,true)[1]??false)
