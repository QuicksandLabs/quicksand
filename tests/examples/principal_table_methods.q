// TARGETS: x86-64
// EXPECT: exclusive: alloc
generic T
set(T) err unique(T x) { mut set(T) result=set(T)(); result.add(x); return result }
generic T
exclusive(set(T) first,set(T) second) {return first.union(second).difference(second)}
generic K,V
take(dict(K,V) source,dict(K,V) more,K key,V fallback) {
    mut dict(K,V) result=source
    result.update(more)
    let value=result.pop(key)??fallback
    result.clear()
    return value,result.len()
}
print(2 in unique(2), exclusive({1,2},{2,3}), take({"a":1},{"b":2},"b",0))
