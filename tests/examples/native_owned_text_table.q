// TARGETS: x86-64
// CHECK: <rt_put_native_owned_text_table>
dict(str,int) d={}
for i in 1..3 { d[str(i)]=i*2 }
e=copy(d)
d.clear()
sum=0
for i in 1..3 {sum+=e[str(i)]??0}
print(sum,d.len(),e.len())
