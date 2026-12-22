// A small fixed sample window forwarded to a read-only separate routine.
noinline inspect(int values[5]) {
    return values[0]+values.sum()+values.count(values[2])
}
noinline sample(int index) {
    base = index & 255
    int values[5] = [base,base+1,base+2,base+3,base+4]
    return inspect(values)
}
n=read_int(stdin)
assert n > 0
assert n <= 16000000
int64 total=0
for i in 1..n { total += sample(i) }
print(total)
