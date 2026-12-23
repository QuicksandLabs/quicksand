dict(int,str) names={1:"alpha",2:"beta",3:"gamma"}
copy_names=copy(names)
names[2]="delta"
print(names,copy_names,names==copy_names)
print(names.values().join("|"))
for k,v in names.items() {print(k,v)}
dict(int,utf16) wide={1:"hé😀",2:"漢字"}
print(wide,wide[1].len())
