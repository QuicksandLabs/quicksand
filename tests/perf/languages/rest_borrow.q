// A call-local rest packet whose returned range remains in the caller frame.
noinline trim(int ...xs) { return xs[1:] }
noinline sample(int i) { return trim(i,i+1,i+2).sum() }
n=read_int(stdin)
assert n > 0
assert n <= 16000000
int64 total=0
for i in 1..n { total += sample(i) }
print(total)
