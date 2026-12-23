// TARGETS: x86-64
// CHECK: <rt_collect_static_text_keys>
d={"alpha":1,"beta":2,"gamma":3}
keys=d.keys()
print(keys)
print(keys.len(),keys.join("|"))
