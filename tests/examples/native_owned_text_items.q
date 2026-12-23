// TARGETS: x86-64
// CHECK: <rt_put_native_owned_item_table>
dict(int,str) d={}
for i in 1..3 {d[i]=str(i*10)}
e=copy(d)
d.clear()
for k,v in e.items() {print(k,v,v.len())}
x=e.pop(2)
print(x,e)
