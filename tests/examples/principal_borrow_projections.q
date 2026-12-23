// TARGETS: x86-64
// EXPECT: param: no alloc
struct Pair { int left; int right }
struct Box { int id; Pair nested }
put(int *p,int value) { *p=value; return *p }
param(value, next) { return put(&value,next) }
field(initial, next) {
    mut storage=initial
    put(&storage.nested.right,next)
    return storage.nested.right
}
whole(Pair initial) {
    p=&initial
    p->right+=2
    return p->right
}
element(values,index,next) {
    mut storage=values
    return put(&storage[index],next)
}
int *project(Pair *p) { return &p->right }
const int *project_const(const Pair *p) { return &p->right }
print(param(4,9),field(Box(1,Pair(2,3)),10),whole(Pair(5,7)),element([1,2,3],1,11))
p=Pair(4,8)
print(put(project(&p),12),*project_const(&p))
